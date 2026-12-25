/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CombatTrace.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <string_view>

#include "Action.h"
#include "AiFactory.h"
#include "AiObjectContext.h"
#include "Awareness.h"
#include "AwarenessStore.h"
#include "ChooseTargetActions.h"
#include "CombatRecord.h"
#include "CombatTally.h"
#include "Creature.h"
#include "DBCStores.h"
#include "EventLog.h"
#include "GenericSpellActions.h"
#include "Group.h"
#include "ItemUsable.h"
#include "LastSpellCastValue.h"
#include "MovementActions.h"
#include "NewRpgSoughtTarget.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotSpellRepository.h"
#include "Playerbots.h"
#include "ReachTargetActions.h"
#include "SpecTableStrategy.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

namespace
{
constexpr std::string_view TARGET_NONE = "none";
constexpr std::string_view TARGET_SELF = "self";
constexpr std::string_view CHOICE_KNOWN = "known";
constexpr std::string_view CHOICE_EXECUTED = "executed";
constexpr std::string_view CHOICE_OVERLOOKED = "overlooked";
constexpr std::string_view CHOICE_STACKS = "stacks";  // a Renewal row's stack target (CF.79)
constexpr std::string_view OFFENGINE_OPEN = "open";
constexpr std::string_view OFFENGINE_STILL = "still";
constexpr std::string_view OFFENGINE_RAN = "ran";
constexpr std::string_view OFFENGINE_REST = "rest";
constexpr std::string_view OFFENGINE_UNIT = "unit";
constexpr std::string_view OFFENGINE_RETURN = "return";
constexpr std::string_view OFFENGINE_CAST_WAIT = "cast_wait";
// the salts of combat_offengine's other marks: a unit's guid, a return's word, a cast's spell
constexpr std::size_t SALT_UNIT = 0x756e6974u;
constexpr std::size_t SALT_RETURN = 0x726574u;
constexpr std::size_t SALT_CAST = 0x63617374u;
constexpr std::size_t SALT_HOLD = 0x686f6c64u;
constexpr std::size_t SALT_RELIEVE = 0x72656c76u;
constexpr std::array<std::string_view, 15> REJECT_WORDS = {
    "unknown",    "useless", "vetoed",   "not_known",  "cooldown", "range", "sight",     "target",
    "impossible", "failed",  "no_power", "power_gate", "reagents", "held",  "overlooked"};

static_assert(static_cast<uint8>(CombatTally::PowerKind::Mana) == POWER_MANA);
static_assert(static_cast<uint8>(CombatTally::PowerKind::Rage) == POWER_RAGE);
static_assert(static_cast<uint8>(CombatTally::PowerKind::Focus) == POWER_FOCUS);
static_assert(static_cast<uint8>(CombatTally::PowerKind::Energy) == POWER_ENERGY);
static_assert(static_cast<uint8>(CombatTally::PowerKind::RunicPower) == POWER_RUNIC_POWER);
static_assert(REJECT_WORDS.size() == static_cast<std::size_t>(CombatTrace::RejectReason::Overlooked) + 1);

CombatTally::TickReading ReadingOf(Player* player)
{
    Powers const power = player->getPowerType();
    CombatTally::TickReading reading;
    reading.healthPct = static_cast<uint32>(player->GetHealthPct());
    reading.powerPct = CombatTally::Percent(player->GetPower(power), player->GetMaxPower(power));
    return reading;
}

// combat_offengine's choice on open and still rows: the bot's state (BOT_STATE_REACTION has no word in MEASURES §1;
// its enum's own name)
std::string_view StateWord(BotState state)
{
    switch (state)
    {
        case BOT_STATE_NON_COMBAT:
            return "non_combat";
        case BOT_STATE_DEAD:
            return "dead";
        case BOT_STATE_REACTION:
            return "reaction";
        default:
            return "combat";
    }
}

// The core's combat references of the bot (PvE + PvP), the tally's enemy count
float CombatRefs(Player* bot)
{
    CombatManager const& combat = bot->GetCombatManager();
    return static_cast<float>(combat.GetPvECombatRefs().size() + combat.GetPvPCombatRefs().size());
}

// combat_offengine's marks share the record's table with combat_reject's (the first time in a fight, then once every
// REJECT_REPEAT_MS); a salt of their own keeps the two kinds' pairs apart. reason: a RejectReason, or past them ran.
bool OffEngineDue(PlayerbotAI* botAI, std::string const& name, std::size_t reason)
{
    std::size_t const pair = (std::hash<std::string>{}(name) ^ 0x6f6666u) * 37 + reason;
    return CombatRecord::StateOf(botAI).RejectDue(pair, getMSTime());
}

// The same table for a unit, a return or a cast (CFM13b): the key with its kind's salt, past the reject words' pairs
bool MarkDue(PlayerbotAI* botAI, std::size_t key, std::size_t salt, uint32 nowMs)
{
    return CombatRecord::StateOf(botAI).RejectDue((key ^ salt) * 37 + REJECT_WORDS.size() + 1, nowMs);
}

// Since the combat engine's last traced tick (the fight's open when it has not ticked)
uint32 SinceCombatTick(PlayerbotAI* botAI, uint32 nowMs)
{
    return getMSTimeDiff(CombatRecord::StateOf(botAI).combatTickMs, nowMs);
}

// AttackersValue::IsPossibleTarget's clauses (1) to (3) for a creature (AttackersValue.cpp:214-244)
bool Claimable(PlayerbotAI* botAI, Player* bot, Creature* creature)
{
    Player* const master = botAI->GetMaster();
    bool const leaderHasThreat = bot->GetGroup() && master && creature->GetThreatMgr().GetThreat(master) != 0.0f;
    if (leaderHasThreat || creature->isTappedBy(bot) || creature->IsInCombatWith(bot))
        return true;

    if (!creature->hasLootRecipient())
    {
        Unit* const victim = creature->GetVictim();
        Player* const victimOwner = victim ? victim->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        if (!victim || !victimOwner || victimOwner == bot || victimOwner == master ||
            (bot->GetGroup() && bot->GetGroup() == victimOwner->GetGroup()))
            return true;
    }

    return botAI->HasStrategy("attack tagged", BOT_STATE_NON_COMBAT);
}

// The attackers value's tests of a unit, each as AttackersValue.cpp makes it (the lines in UnitFacts), read without
// calling the value: its PvP branch stops pets (:185-199)
CombatRecordRules::UnitFacts FactsOf(PlayerbotAI* botAI, Player* bot, Unit* unit, bool onThreatList)
{
    CombatRecordRules::UnitFacts facts;
    facts.onThreatList = onThreatList;
    facts.validAttack = bot->IsValidAttackTarget(unit);
    facts.inRange = bot->GetDistance2d(unit) < sPlayerbotAIConfig.SightDistance;
    facts.realThreat = unit->IsInWorld() && unit->IsAlive() && !unit->IsFriendlyTo(bot);
    facts.visible = unit->IsVisible() && unit->IsInWorld() && unit->GetMapId() == bot->GetMapId();
    facts.dead = unit->isDead() || unit->HasSpiritOfRedemptionAura();
    facts.nonAttackable = unit->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NON_ATTACKABLE_2);
    facts.immunePc = unit->HasUnitFlag(UNIT_FLAG_IMMUNE_TO_PC);
    facts.notSelectable = unit->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE);
    facts.immuneAll =
        unit->IsImmunedToDamage(SPELL_SCHOOL_MASK_NORMAL) && unit->IsImmunedToDamage(SPELL_SCHOOL_MASK_MAGIC);
    facts.friendly = unit->IsFriendlyTo(bot);
    facts.critter = unit->GetCreatureType() == CREATURE_TYPE_CRITTER && !unit->IsInCombat() &&
                    !SoughtTarget::Engaging(botAI->rpgInfo, unit->GetGUID());
    facts.seen = bot->CanSeeOrDetect(unit);
    bool const duelOpponent = bot->duel && bot->duel->Opponent == unit;
    facts.pvpProhibited = (unit->GetGUID().IsPlayer() || unit->GetGUID().IsPet()) && !duelOpponent &&
                          (sPlayerbotAIConfig.IsPvpProhibited(unit->GetZoneId(), unit->GetAreaId()) ||
                           sPlayerbotAIConfig.IsPvpProhibited(bot->GetZoneId(), bot->GetAreaId()));
    facts.unflagged = unit->IsPlayer() && !unit->IsPvP() && !unit->IsFFAPvP() && !duelOpponent;
    if (Creature* const creature = unit->ToCreature())
    {
        facts.creature = true;
        facts.evading = creature->IsInEvadeMode();
        facts.claimable = Claimable(botAI, bot, creature);
    }
    facts.inSight = Steering::SeesToAct(bot, unit);
    return facts;
}

CombatRecordRules::UnitVictim VictimOf(Player* bot, Unit* victim)
{
    using CombatRecordRules::UnitVictim;
    if (!victim)
        return UnitVictim::None;
    if (victim == bot)
        return UnitVictim::Bot;
    return victim->GetCharmerOrOwnerGUID() == bot->GetGUID() ? UnitVictim::Pet : UnitVictim::Other;
}

// The cast wait row's target: none, the bot, its victim, another unit
enum class CastAim : uint8
{
    None,
    Bot,
    Victim,
    Other
};

CastAim AimOf(Player* bot, Unit* target)
{
    if (!target)
        return CastAim::None;
    if (target == bot)
        return CastAim::Bot;
    return target == bot->GetVictim() ? CastAim::Victim : CastAim::Other;
}

std::string_view TargetKind(Player* bot, Unit* target)
{
    if (!target)
        return TARGET_NONE;
    if (target == bot)
        return TARGET_SELF;

    bool const player = target->IsPlayer();
    if (bot->IsFriendlyTo(target))
        return player ? "friend_player" : "friend_npc";
    return player ? "enemy_player" : "enemy_npc";
}
}  // namespace

namespace CombatTally
{
void OnEnter(Player* player, Unit* enemy)
{
    if (!player)
        return;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
    if (!botAI)
        return;

    // awareness AW5: the fight's picture at its start (FightScene, FightEnemy); AW57 (AW.55): its fight, worth and
    // judgement with the log off too, so it opens by its own state, before the tally's gate (not twice: it resets the
    // fight's enemies)
    if (!botAI->awareness || !botAI->awareness->fightOpen)
    {
        // CF.208: item use's fight serial advances where the fight opens; AU22b: first, so the open's judgement asks
        // the big cooldown rule with this fight's serial
        ItemUse::OnFightOpen(botAI);
        Awareness::OnFightOpen(botAI);
    }
    if (!WorldLog::Active())
        return;

    Group const* group = player->GetGroup();
    uint32 const now = getMSTime();
    bool const opens = !botAI->fightTally.IsOpen();
    botAI->fightTally.Open(now, group ? group->GetMembersCount() : 1, ReadingOf(player), PlayerbotAI::IsRanged(player));
    // FightActs (CFD1): a big cooldown known and ready, read once at the open; the first enemy's rank
    if (opens && CombatRecord::BigCooldownReady(player))
        botAI->fightTally.NoteBigReady();
    botAI->fightTally.NoteRank(CombatRecord::RankOf(enemy));
    if (botAI->combatRecord)
    {
        botAI->combatRecord->NewFight();
        // before CombatRecord::OnEnter reads the taken total; only at the open, not at a later enter edge
        if (opens)
        {
            std::lock_guard<std::mutex> guard(botAI->combatRecord->lock);
            botAI->combatRecord->dealt.ClearStale(now);
        }
    }
    // casttrace: the state at the pull, and the sample clock starts; a fight that opens outside the combat engine
    if (TestConstraints::CombatTraced(botAI->testConstraints))
    {
        CombatRecord::OnEnter(botAI, now);
        if (opens)
            CombatTrace::OffEngineOpen(botAI, enemy);
    }
}

void OnLeave(Player* player, bool logout)
{
    if (!player)
        return;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
    if (!botAI)
        return;

    // AW57 (AW.55): awareness's fight closes with the log off too, before the tally (a repeated edge closes nothing)
    Awareness::OnFightClose(botAI);
    // Unit::ClearInCombat can repeat the leave edge, and a logout follows its own: the second close returns nothing
    std::optional<Summary> const fight = botAI->fightTally.Close(getMSTime());
    if (!fight)
        return;
    // CF.30: a part under 0.1 s writes no row; its counts and damage table are cleared all the same
    bool const written = Written(fight->lengthMs);
    if (TestConstraints::CombatTraced(botAI->testConstraints))
        CombatTrace::Rows(botAI, written);

    if (written)
        Write(player, *fight, logout ? "logout" : (player->IsAlive() ? "alive" : "died"));
    // casttrace: the damage rows follow the Fight pair
    if (botAI->combatRecord)
        CombatRecord::WriteDealt(player, *botAI->combatRecord, written);
}

void OnUpdate(PlayerbotAI* botAI)
{
    uint32 const now = getMSTime();
    if (!botAI->fightTally.SplitDue(now))
        return;

    // a running part lasts SPLIT_MS, never under 0.1 s: always written
    Player* const bot = botAI->GetBot();
    if (std::optional<Summary> const part = botAI->fightTally.Split(now, ReadingOf(bot)))
        Write(bot, *part, "running");
}

void Write(Player* player, Summary const& fight, char const* outcome)
{
    uint32 const counts = WorldLogFormat::PackVisitCounts(fight.casts, fight.maxEnemies, fight.groupSize);
    EventLog::Emit(player, EventLog::EventType::Fight, outcome, FightId(counts),
                   static_cast<int64>(FightAmount(fight)));

    Powers const power = player->getPowerType();
    uint32 const more =
        MoreId(player->GetLevel(), player->getClass(), AiFactory::GetPlayerSpecTab(player), power,
               fight.lowestHealthPct, Percent(player->GetPower(power), player->GetMaxPower(power)), !fight.ticked);
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player);
    std::uint64_t const moreAmount = MoreAmount(fight) | SkillBand(botAI ? botAI->GetPvpSkill() : 0);
    EventLog::Emit(player, EventLog::EventType::FightMore, outcome, more, static_cast<int64>(moreAmount));
    EventLog::Emit(player, EventLog::EventType::FightActs, outcome, ActsId(fight),
                   static_cast<int64>(ActsAmount(fight)));
    if (HasStops(fight))
        EventLog::Emit(player, EventLog::EventType::FightStops, outcome, StopsId(fight),
                       static_cast<int64>(StopsAmount(fight)));
}

bool IsCast(Action* action) { return dynamic_cast<CastSpellAction*>(action) != nullptr; }

bool IsMove(Action* action) { return dynamic_cast<MovementAction*>(action) != nullptr; }
}  // namespace CombatTally

namespace CombatTrace
{
namespace
{
// KC32: a heal reach that failed only because its own walk still runs is no reject
bool HealReachWalks(Action* action, RejectReason reason)
{
    if (reason != RejectReason::Failed)
        return false;
    ReachPartyMemberToHealAction const* const reach = dynamic_cast<ReachPartyMemberToHealAction const*>(action);
    return reach && reach->Walks();
}
}  // namespace

void Rejects::Add(PlayerbotAI* botAI, Action* action, std::string const& name, RejectReason reason, float relevance,
                  std::string const& veto, float vetoValue)
{
    if (count >= REJECTS_PER_TICK || HealReachWalks(action, reason))
        return;

    Reject& row = rows[count++];
    row.name = name;
    row.veto = veto;
    row.relevance = relevance;
    row.vetoValue = vetoValue;
    row.spell = SpellOf(botAI, action);
    row.reason = reason;
}

std::string FailedCause(PlayerbotAI* botAI, float& value)
{
    if (int32 const result = botAI->LastPrepareResult(); result >= 0)
    {
        value = static_cast<float>(result);
        return "prepare";
    }

    value = 1.0f;
    char const* const wait = CombatRecord::StateOf(botAI).castWait;
    return wait ? wait : "";
}

RejectReason ReasonOf(CombatTally::CastRefusal refusal)
{
    switch (refusal)
    {
        case CombatTally::CastRefusal::NotKnown:
            return RejectReason::NotKnown;
        case CombatTally::CastRefusal::Cooldown:
            return RejectReason::Cooldown;
        case CombatTally::CastRefusal::Range:
            return RejectReason::Range;
        case CombatTally::CastRefusal::Sight:
            return RejectReason::Sight;
        case CombatTally::CastRefusal::Target:
            return RejectReason::Target;
        case CombatTally::CastRefusal::PowerGate:
            return RejectReason::PowerGate;
        case CombatTally::CastRefusal::Reagents:
            return RejectReason::Reagents;
        case CombatTally::CastRefusal::Held:
            return RejectReason::Held;
        default:
            return RejectReason::Impossible;
    }
}

void AddPowerGate(PlayerbotAI* botAI, Rejects& rejects)
{
    std::uint16_t const row = botAI->powerGate.Row();
    if (row == CombatTally::NO_ROW)
        return;

    SpecTableStrategy* const table = SpecTableStrategy::Of(botAI);
    if (!table || row >= table->Table().count)
        return;

    rejects.Add(botAI, nullptr, std::string(table->Table().rows[row].action), RejectReason::PowerGate, 0.0f);
}

uint32 SpellOf(PlayerbotAI* botAI, Action* action)
{
    CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action);
    if (!botAI || !cast)
        return 0;

    AiObjectContext* const context = botAI->GetAiObjectContext();
    return context ? context->GetValue<uint32>("spell id", cast->getSpell())->Get() : 0;
}

void Executed(PlayerbotAI* botAI, Action* action, float relevance, int16 row)
{
    if (!botAI || !action || !WorldLog::Active())
        return;

    Player* const bot = botAI->GetBot();
    std::string const name = action->getName();
    // CF.150 (1): a cast at another unit names the unit the press cast at, kept at the press by PlayerbotAI::CastSpell;
    // a new read of the action's value would pick again after the cast began. A cast at the bot or at a place (both
    // keep the bot) and an action that casts nothing read the action's target as before
    uint32 const spellId = SpellOf(botAI, action);
    Unit* target = nullptr;
    bool pressed = false;
    if (spellId)
    {
        LastSpellCast const& last = botAI->GetAiObjectContext()->GetValue<LastSpellCast&>("last spell cast")->Get();
        if (last.id == spellId && !last.target.IsEmpty() && last.target != bot->GetGUID() &&
            last.timer + 1 >= GetEpochTime().count())
        {
            target = ObjectAccessor::GetUnit(*bot, last.target);
            pressed = true;
        }
    }
    if (!pressed)
        target = action->GetTarget();
    // drop target (CF.89): the unit it dropped and its cause, read at its execute (it has cleared its target)
    DropTargetAction const* const drop = dynamic_cast<DropTargetAction const*>(action);
    uint32 const unit = drop ? drop->DroppedUnit() : (target ? target->GetGUID().GetCounter() : 0);
    std::string_view const reason = drop ? std::string_view(drop->DroppedCause()) : TargetKind(bot, target);
    // the resource and health at a cast: the target's key, the bot's health % and power in points
    WorldLogFormat::Alternatives numbers;
    numbers.Add({"unit", CombatRecordRules::KeyNumber(unit)});
    numbers.Add({"hp", bot->GetHealthPct()});
    numbers.Add({"power", static_cast<float>(CombatRecord::PowerOf(bot))});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatAction, name, reason, relevance, numbers, spellId);

    // The row that pushed the press; the name guards against a row of a table the bot no longer has
    if (row < 0)
        return;

    if (SpecTableStrategy* const table = SpecTableStrategy::Of(botAI))
        if (static_cast<std::size_t>(row) < table->Table().count && table->Table().rows[row].action == name)
            table->CountExecuted(static_cast<std::size_t>(row));
}

void Rejected(PlayerbotAI* botAI, Rejects const& rejects, std::size_t limit, uint32 nowMs, bool swinging,
              bool skipImpossible)
{
    if (!botAI || !WorldLog::Active())
        return;

    Player* const bot = botAI->GetBot();
    CombatRecord::State& state = CombatRecord::StateOf(botAI);
    std::size_t taken = 0;
    for (std::size_t i = 0; i < rejects.count && taken < limit; ++i)
    {
        Reject const& row = rejects.rows[i];
        if (skipImpossible && row.reason == RejectReason::Impossible)
            continue;
        ++taken;
        std::size_t const pair = std::hash<std::string>{}(row.name) * 31 + static_cast<std::size_t>(row.reason);
        if (!state.RejectDue(pair, nowMs))
            continue;

        WorldLogFormat::Alternatives alternatives;
        if (!row.veto.empty())
            alternatives.Add({row.veto, row.vetoValue});
        if (swinging && row.reason != RejectReason::Vetoed)
            alternatives.Add({"swinging", 1.0f});
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatReject, row.name,
                           REJECT_WORDS[static_cast<std::size_t>(row.reason)], row.relevance, alternatives, row.spell);
    }
}

void Overlooked(PlayerbotAI* botAI, std::string const& action, uint32 nowMs)
{
    Rejects rejects;
    rejects.Add(botAI, nullptr, action, RejectReason::Overlooked, 0.0f);
    Rejected(botAI, rejects, rejects.count, nowMs);
}

void OffEngineOpen(PlayerbotAI* botAI, Unit* enemy)
{
    Player* const bot = botAI->GetBot();
    BotState const state = botAI->GetState();
    if (state == BOT_STATE_COMBAT || !WorldLog::Active())
        return;

    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatOffengine, StateWord(state), OFFENGINE_OPEN,
                       CombatRefs(bot),
                       {{"mounted", bot->IsMounted() ? 1.0f : 0.0f}, {"moving", bot->isMoving() ? 1.0f : 0.0f}},
                       enemy && !enemy->IsPlayer() ? enemy->GetEntry() : 0);
}

void OffEngineStill(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    BotState const state = botAI->GetState();
    if (state == BOT_STATE_COMBAT || !WorldLog::Active())
        return;

    // Get(), not the cached list (MEASURES §1): the bot's own update, a traced bot only
    std::size_t const attackers = botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers")->Get().size();
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatOffengine, StateWord(state), OFFENGINE_STILL,
                       CombatRefs(bot),
                       {{"attackers", static_cast<float>(attackers)},
                        {"mounted", bot->IsMounted() ? 1.0f : 0.0f},
                        {"moving", bot->isMoving() ? 1.0f : 0.0f}});
}

void OffEngineUnits(PlayerbotAI* botAI, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    BotState const state = botAI->GetState();
    if (!WorldLog::Active() || (state == BOT_STATE_COMBAT && SinceCombatTick(botAI, nowMs) < ENGINE_STALL_MS))
        return;

    // The units first, then their tests (pointers of this call only): no test walks the maps they came from
    struct Held
    {
        Unit* unit = nullptr;
        bool pvp = false;
        bool suppressed = false;
    };
    std::array<Held, UNITS_PER_SAMPLE> held{};
    std::size_t count = 0;
    CombatManager const& combat = bot->GetCombatManager();
    for (auto const& [guid, ref] : combat.GetPvECombatRefs())
        if (count < held.size())
            held[count++] = {ref->GetOther(bot), false, ref->IsSuppressedFor(bot)};
    for (auto const& [guid, ref] : combat.GetPvPCombatRefs())
        if (count < held.size())
            held[count++] = {ref->GetOther(bot), true, ref->IsSuppressedFor(bot)};

    auto const& threatened = bot->GetThreatMgr().GetThreatenedByMeList();
    auto const onList = [&threatened](Unit const* unit)
    {
        return std::any_of(threatened.begin(), threatened.end(),
                           [unit](auto const& entry) { return entry.second && entry.second->GetOwner() == unit; });
    };
    for (auto const& [guid, ref] : threatened)
    {
        Unit* const owner = ref ? ref->GetOwner() : nullptr;
        if (!owner || count == held.size() ||
            std::any_of(held.begin(), held.begin() + count, [owner](Held const& h) { return h.unit == owner; }))
            continue;
        held[count++] = {owner, false, false};
    }

    using namespace CombatRecordRules;
    Unit* const botVictim = bot->GetVictim();
    for (std::size_t i = 0; i < count; ++i)
    {
        Unit* const unit = held[i].unit;
        if (!unit || !MarkDue(botAI, std::hash<uint64>{}(unit->GetGUID().GetRawValue()), SALT_UNIT, nowMs))
            continue;

        UnitFacts const facts = FactsOf(botAI, bot, unit, onList(unit));
        uint32 const mask =
            (unit->IsPlayer() ? UNIT_FACT_PLAYER : 0) | (held[i].pvp ? UNIT_FACT_PVP_REF : 0) |
            (facts.onThreatList ? UNIT_FACT_THREAT_LIST : 0) | (facts.inSight ? UNIT_FACT_IN_SIGHT : 0) |
            (facts.evading ? UNIT_FACT_EVADING : 0) | (facts.immunePc ? UNIT_FACT_IMMUNE_PC : 0) |
            (facts.notSelectable ? UNIT_FACT_NOT_SELECTABLE : 0) |
            (facts.nonAttackable ? UNIT_FACT_NON_ATTACKABLE : 0) | (facts.seen ? UNIT_FACT_SEEN : 0) |
            (held[i].suppressed ? UNIT_FACT_SUPPRESSED : 0) | (unit->IsInCombat() ? UNIT_FACT_IN_COMBAT : 0) |
            (unit == botVictim ? UNIT_FACT_BOT_VICTIM : 0);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatOffengine, UnitDropWord(FirstDrop(facts)),
                           OFFENGINE_UNIT, bot->GetDistance2d(unit),
                           {{"victim", static_cast<float>(VictimOf(bot, unit->GetVictim()))},
                            {"facts", static_cast<float>(mask)},
                            {"state", static_cast<float>(state)}},
                           unit->IsPlayer() ? 0 : unit->GetEntry());
    }
}

void OffEngineReturn(PlayerbotAI* botAI, std::string_view word)
{
    Player* const bot = botAI->GetBot();
    if (!bot || !botAI->combatRecord || !TestConstraints::CombatTraced(botAI->testConstraints) || !WorldLog::Active())
        return;

    uint32 const nowMs = getMSTime();
    if (!MarkDue(botAI, std::hash<std::string_view>{}(word), SALT_RETURN, nowMs))
        return;

    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatOffengine, word, OFFENGINE_RETURN,
                       static_cast<float>(botAI->CheckDelayMs()),
                       {{"state", static_cast<float>(botAI->GetState())},
                        {"refs", CombatRefs(bot)},
                        {"idle_ms", static_cast<float>(SinceCombatTick(botAI, nowMs))}});
}

void OffEngineCastWait(PlayerbotAI* botAI, std::string_view branch, uint32 spellId, Unit* target, uint32 ownLeftMs)
{
    Player* const bot = botAI->GetBot();
    if (!bot || !botAI->combatRecord || !TestConstraints::CombatTraced(botAI->testConstraints) || !WorldLog::Active() ||
        !MarkDue(botAI, spellId, SALT_CAST, getMSTime()))
        return;

    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatOffengine, branch, OFFENGINE_CAST_WAIT,
                       static_cast<float>(ownLeftMs),
                       {{"state", static_cast<float>(botAI->GetState())},
                        {"refs", CombatRefs(bot)},
                        {"target", static_cast<float>(AimOf(bot, target))}},
                       spellId);
}

void OffEngineRan(PlayerbotAI* botAI, Action* action, float relevance)
{
    if (!action || !WorldLog::Active())
        return;

    std::string const name = action->getName();
    if (!OffEngineDue(botAI, name, REJECT_WORDS.size()))
        return;

    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::CombatOffengine, name, OFFENGINE_RAN, relevance,
                       {}, SpellOf(botAI, action));
}

void OffEngineRest(PlayerbotAI* botAI, Action* action, float relevance)
{
    if (!action || !WorldLog::Active())
        return;

    std::string const name = action->getName();
    if (!OffEngineDue(botAI, name, REJECT_WORDS.size()))
        return;

    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::CombatOffengine, name, OFFENGINE_REST, relevance,
                       {}, SpellOf(botAI, action));
}

void OffEngineRejected(PlayerbotAI* botAI, Action* action, std::string const& name, RejectReason reason,
                       float relevance, std::string const& veto, float vetoValue)
{
    if (!WorldLog::Active() || HealReachWalks(action, reason) ||
        !OffEngineDue(botAI, name, static_cast<std::size_t>(reason)))
        return;

    WorldLogFormat::Alternatives alternatives;
    if (!veto.empty())
        alternatives.Add({veto, vetoValue});
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::CombatOffengine, name,
                       REJECT_WORDS[static_cast<std::size_t>(reason)], relevance, alternatives, SpellOf(botAI, action));
}

void Hold(PlayerbotAI* botAI, std::string_view word, std::string_view tool, uint32 spellId, Unit* unit, float danger,
          CombatTally::CastRefusal refusal, PassRow row)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->combatRecord || !TestConstraints::CombatTraced(botAI->testConstraints) || !WorldLog::Active())
        return;

    uint64 const guid = unit ? unit->GetGUID().GetRawValue() : 0;
    std::size_t const key = std::hash<uint64>{}(guid) ^ (std::hash<std::string_view>{}(word) * 31) ^
                            (static_cast<std::size_t>(spellId) * 131);
    bool const relieve = row == PassRow::Relieve;
    if (!MarkDue(botAI, key, relieve ? SALT_RELIEVE : SALT_HOLD, getMSTime()))
        return;

    WorldLogFormat::Alternatives alternatives{{"spell", static_cast<float>(spellId)},
                                              {"guid", unit ? static_cast<float>(unit->GetGUID().GetCounter()) : 0.0f}};
    if (refusal != CombatTally::CastRefusal::None)
        alternatives.Add({REJECT_WORDS[static_cast<std::size_t>(ReasonOf(refusal))], 1.0f});
    WorldLog::Decision(bot,
                       relieve ? WorldLogFormat::DecisionKind::CombatRelieve : WorldLogFormat::DecisionKind::CombatHold,
                       word, tool, danger, alternatives, unit && !unit->IsPlayer() ? unit->GetEntry() : 0);
}

void Known(PlayerbotAI* botAI)
{
    if (!botAI)
        return;

    botAI->combatKnownTraced = true;
    Player* const bot = botAI->GetBot();
    if (!bot || !WorldLog::Active())
        return;

    // As the spell list (ListSpellsAction): not removed, active, in the active spec, not passive; plus a class skill
    // line, and only the highest rank the bot knows
    for (auto const& [spellId, spell] : bot->GetSpellMap())
    {
        if (!spell || spell->State == PLAYERSPELL_REMOVED || !spell->Active ||
            !(spell->specMask & bot->GetActiveSpecMask()))
            continue;

        SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
        if (!info || info->IsPassive())
            continue;

        SkillLineAbilityEntry const* const ability = PlayerbotSpellRepository::Instance().GetSkillLine(spellId);
        SkillLineEntry const* const line = ability ? sSkillLineStore.LookupEntry(ability->SkillLine) : nullptr;
        if (!line || line->categoryId != SKILL_CATEGORY_CLASS)
            continue;

        SpellInfo const* const next = info->GetNextRankSpell();
        if (next && bot->HasSpell(next->Id))
            continue;

        // what the spell can answer (the spell data's kinds), its cooldown and its cost for this bot
        CombatRecord::Known const known = CombatRecord::KnownOf(bot, info);
        WorldLogFormat::Alternatives numbers;
        numbers.Add({"kinds", static_cast<float>(known.kinds)});
        numbers.Add({"cd", known.cd});
        numbers.Add({"cost", static_cast<float>(known.cost)});
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatKnown, CHOICE_KNOWN, info->SpellName[0],
                           static_cast<float>(bot->GetLevel()), numbers, spellId);
    }
}

void KnownChanged(Player* player)
{
    if (!player)
        return;

    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player))
        botAI->combatKnownTraced = false;
}

void Table(PlayerbotAI* botAI, bool first)
{
    SpecTableStrategy* const table = SpecTableStrategy::Of(botAI);
    if (!table || !WorldLog::Active())
        return;

    spec::TableView const& view = table->Table();
    uint32 const now = getMSTime();
    std::vector<spec::Standing> states;
    states.reserve(view.count);
    for (std::size_t i = 0; i < view.count; ++i)
        states.push_back(table->StandingAt(i, now));
    if (!first && table->tracedVersion == table->StandingVersion())
        return;

    table->tracedVersion = table->StandingVersion();
    Player* const bot = botAI->GetBot();
    std::vector<spec::Node> const nodes = spec::Nodes(view);
    for (std::size_t i = 0; i < view.count; ++i)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatTable, view.rows[i].action,
                           spec::StandingWord(states[i]), nodes[i].relevance, {}, static_cast<uint32>(i));
}

void Rows(PlayerbotAI* botAI, bool write)
{
    SpecTableStrategy* const table = SpecTableStrategy::Of(botAI);
    if (!table)
        return;

    if (write && WorldLog::Active())
    {
        spec::TableView const& view = table->Table();
        Player* const bot = botAI->GetBot();
        for (std::size_t i = 0; i < view.count; ++i)
        {
            SpecTableStrategy::RowCount const& count = table->Counts()[i];
            WorldLogFormat::Alternatives alternatives;
            alternatives.Add({CHOICE_EXECUTED, static_cast<float>(count.executed)});
            if (view.rows[i].kind == spec::Kind::Renewal)
                alternatives.Add({CHOICE_STACKS, static_cast<float>(view.rows[i].stacks)});
            if (count.overlooked)
                alternatives.Add({CHOICE_OVERLOOKED, static_cast<float>(count.overlooked)});
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::CombatRows, view.rows[i].action,
                               spec::KindWord(view.rows[i].kind), static_cast<float>(count.live), alternatives,
                               static_cast<uint32>(i));
        }
    }
    table->ClearCounts();
}
}  // namespace CombatTrace
