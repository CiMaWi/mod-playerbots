/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "AwarenessInternal.h"
#include "BotEvents.h"
#include "BotSkill.h"
#include "BotTravel.h"
#include "BotWatch.h"
#include "CastPayNow.h"
#include "CombatManager.h"
#include "CombatRecord.h"
#include "CombatTally.h"
#include "Creature.h"
#include "EventLog.h"
#include "EventWanted.h"
#include "GenericSpellActions.h"
#include "Group.h"
#include "GroupClaimsBot.h"
#include "HeldTrip.h"
#include "HiddenMemory.h"
#include "HoldFirstRules.h"
#include "HoldRules.h"
#include "ItemUsable.h"
#include "MotionMaster.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PullAsk.h"
#include "ReachRule.h"
#include "SpecTableStrategy.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "TravelLegRules.h"
#include "Upkeep.h"
#include "WayRoundRules.h"
#include "World.h"
#include "WorldLog.h"

namespace Awareness
{
AwarenessRules::PointAnswer JudgePoint(PlayerbotAI* botAI, Position const& position, bool deepPoint)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness point", nullptr) : nullptr;
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    AwarenessRules::PointAnswer answer;
    if (bot && bot->IsInWorld())
    {
        float const z = position.GetPositionZ();
        answer = AwarenessRules::JudgePoint(picture, position.GetPositionX(), position.GetPositionY(), nullptr,
                                            deepPoint || picture.self.deepWater ? &z : nullptr);
    }
    if (pmo)
        pmo->finish();
    return answer;
}

AwarenessRules::SidesAnswer JudgeSides(PlayerbotAI* botAI, std::uint64_t unitGuid)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness sides", nullptr) : nullptr;
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    AwarenessRules::SidesAnswer answer;
    std::int16_t const slot = unitGuid ? AwarenessRules::SlotOf(picture, unitGuid) : AwarenessRules::THE_BOT;
    // A unit not in the picture is in no fight the picture knows: it holds with theirs 0, the answer's default
    if (bot && bot->IsInWorld() && slot != AwarenessRules::NOT_IN_PICTURE)
        answer = AwarenessRules::JudgeSides(picture, slot);
    if (pmo)
        pmo->finish();
    return answer;
}

AwarenessRules::TargetAnswer JudgePlain(PlayerbotAI* botAI, std::uint64_t targetGuid)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness target", nullptr) : nullptr;
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    AwarenessRules::TargetAnswer answer;
    if (bot && bot->IsInWorld())
    {
        // The joiners on this same picture: another Look could rebuild it between and renumber the slots
        std::int16_t const slot = AwarenessRules::SlotOf(picture, targetGuid);
        AwarenessRules::UnitList const joins = JoinersIn(bot, picture, slot, AwarenessRules::CallReach::Chain);
        answer = AwarenessRules::JudgeTarget(picture, AwarenessRules::THE_BOT, slot, joins, CareStretch(botAI),
                                             EndBlindIn(bot, picture, slot, joins));
    }
    if (pmo)
        pmo->finish();
    return answer;
}

AwarenessRules::TargetAnswer JudgeTarget(PlayerbotAI* botAI, std::uint64_t targetGuid, PullAsk pull)
{
    AwarenessRules::TargetAnswer answer = JudgePlain(botAI, targetGuid);
    if (pull != PullAsk::None && !answer.take && answer.reason == AwarenessRules::TargetReason::Many)
        AnswerCompany(botAI, targetGuid, answer, pull == PullAsk::Now);
    KeepHold(botAI, targetGuid, answer);
    return answer;
}

bool LeftAsTown(PlayerbotAI* botAI, std::uint64_t targetGuid)
{
    Picture const& picture = Read(botAI, true);
    return AwarenessRules::LeftAsTown(picture, AwarenessRules::SlotOf(picture, targetGuid));
}

// AX7d2: a target left as `many`: whether it can be pulled out of its group, and only when that is answered with no,
// whether the bot takes it with one neighbour held first. The order is the user's (AX.1): alone, pull, hold
void AnswerCompany(PlayerbotAI* botAI, std::uint64_t targetGuid, AwarenessRules::TargetAnswer& answer, bool mayCall)
{
    Steering::AnswerPull(botAI, targetGuid, answer, mayCall);
    Player* const bot = botAI->GetBot();
    if (answer.pull || answer.asks || answer.mates || !bot || !bot->IsInWorld())
        return;
    // A call for a pull may have made the picture anew
    Picture const& picture = Look(botAI);
    std::int16_t const slot = AwarenessRules::SlotOf(picture, targetGuid);
    if (slot < 0)
        return;
    AwarenessRules::UnitList const joins = JoinersIn(bot, picture, slot, AwarenessRules::CallReach::Chain);
    AwarenessRules::HoldSet const holds = HoldsFor(botAI, picture, slot, joins);
    if (!holds.count)
        return;
    AwarenessRules::TargetAnswer const held =
        AwarenessRules::JudgeTarget(picture, AwarenessRules::THE_BOT, slot, joins, CareStretch(botAI),
                                    EndBlindIn(bot, picture, slot, joins), {}, holds);
    if (held.take)
        answer = held;
}

void KeepHold(PlayerbotAI* botAI, std::uint64_t targetGuid, AwarenessRules::TargetAnswer const& answer)
{
    Store& store = OwnStore(botAI);
    store.answeredHold =
        HoldFirstRules::Answered(store.answeredHold, targetGuid, answer.take ? answer.holds : 0, answer.holdSpell);
}

std::uint32_t WorthHundredths(PlayerbotAI* botAI) { return static_cast<std::uint32_t>(WorthNow(botAI) * 100.0 + 0.5); }

float FightSeconds(PlayerbotAI* botAI)
{
    // AT61b: a test's bot under `firstfight` is priced as one that has won no fight yet
    if (!botAI || !botAI->awareness || TestConstraints::FirstFight(botAI->testConstraints))
        return AwarenessRules::FIGHT_SECONDS_FIRST;
    return AwarenessRules::FightSecondsOf(botAI->awareness->fightTime);
}

// AW5, the record: the world log rows FightScene, FightEnemy and DeathScene, read off the picture

namespace
{
// Tuning value: how far an entering unit may have moved beyond an engine radius (the assist and flee calls) between
// the call and the engine tick that sees it
constexpr float ENTRY_MARGIN_YARDS = 2.0f;
// The units of the enter edge besides the first that get their row with the scene (the edge names one, rarely more)
constexpr std::size_t OPEN_ROWS = 8;
}  // namespace

Store& OwnStore(PlayerbotAI* botAI)
{
    std::unique_ptr<Store>& own = botAI->awareness;
    if (!own)
        own = std::make_unique<Store>();
    return *own;
}

// One unit described as the fill describes it, without a grid visit
Seen DescribeOne(Player* bot, Store& store, Unit* unit)
{
    Worker const worker{bot, bot->GetGroup(), store};
    return worker.Describe(unit, unit->ToCreature());
}

namespace
{
bool InFight(Store const& store, std::uint64_t guid)
{
    for (std::uint8_t i = 0; i < store.fightEnemyCount; ++i)
        if (store.fightEnemies[i] == guid)
            return true;
    return false;
}

// Among the joiners `target` named for this fight's target at the pick (AW54)
bool NamedAtPull(Store const& store, std::uint64_t guid)
{
    if (!store.fightNamed)
        return false;
    for (std::uint8_t i = 0; i < store.namedCount; ++i)
        if (store.namedJoiners[i] == guid)
            return true;
    return false;
}
}  // namespace

std::uint32_t RoseSeconds(Store const& store, std::uint32_t nowMs)
{
    if (!store.rose)
        return AwarenessRules::ROSE_NONE;
    return std::min<std::uint32_t>(getMSTimeDiff(store.roseMs, nowMs) / 1000, AwarenessRules::ROSE_NONE);
}

std::uint32_t Rounded(float value) { return static_cast<std::uint32_t>(std::max(0.0f, value) + 0.5f); }

namespace
{
// A creature fleeing for help (the engine's assistance movement)
bool SeekingHelp(Unit* unit)
{
    MovementGeneratorType const type = unit->GetMotionMaster()->GetCurrentMovementGeneratorType();
    return type == ASSISTANCE_MOTION_TYPE || type == ASSISTANCE_DISTRACT_MOTION_TYPE;
}

// Why a unit is in the fight (AwarenessRules::WhyInFight): from the last picture before it entered (the stored one,
// not rebuilt) and the fight's earlier enemies. The engine picks a call's helpers where the caller stood when it
// called and runs them in after a delay (CONFIG_CREATURE_FAMILY_ASSISTANCE_DELAY), while the caller chases the bot: an
// assist counts the two units' places in that picture as well as where they stand now (AW5 run 2: two of three joiners
// 6 yd from the pulled unit read "other" on the live places alone); a flee call, made at the helper, the live ones
AwarenessRules::Reason ReasonOf(Player* bot, Store const& store, Seen const& now, bool chosen, bool struckFirst)
{
    Picture const& last = store.picture;
    bool const tells = AwarenessRules::PictureTellsEntry(store.built, getMSTimeDiff(last.builtMs, getMSTime()));
    std::int16_t const slot = tells ? AwarenessRules::SlotOf(last, now.guid) : AwarenessRules::NOT_IN_PICTURE;
    Seen const* was = slot >= 0 ? &last.units[slot] : nullptr;
    AwarenessRules::EntryFacts facts;
    facts.inLastPicture = was != nullptr || !tells;
    facts.lastBusy = was ? was->busy : Busy::Idle;
    facts.chosen = chosen;
    facts.struckFirst = struckFirst;
    // An evading creature's reach is the one it has at home (AW7): it would not attack now. A player attacks by its own
    // choice, never because the bot came within its reach (WP66)
    Seen const& used = was ? *was : now;
    facts.reached = used.type == UnitType::Creature && used.busy != Busy::Evading &&
                    AwarenessRules::Covers(used, bot->GetPositionX(), bot->GetPositionY(), REACH_BOUND_YARDS);
    bool const free = !was || was->busy == Busy::Idle || was->busy == Busy::OnPath;
    if (now.type != UnitType::Creature || !free)
        return AwarenessRules::WhyInFight(facts);

    float const assist = AssistRadius();
    float const flee = sWorld->getFloatConfig(CONFIG_CREATURE_FAMILY_FLEE_ASSISTANCE_RADIUS);
    for (std::uint8_t i = 0; i < store.fightEnemyCount; ++i)
    {
        Unit* other = ObjectAccessor::GetUnit(*bot, ObjectGuid(store.fightEnemies[i]));
        if (!other || !other->IsAlive() || !other->IsCreature())
            continue;
        float const yards = AwarenessRules::PlanarDistance(now.x, now.y, other->GetPositionX(), other->GetPositionY());
        std::int16_t const otherSlot =
            tells ? AwarenessRules::SlotOf(last, store.fightEnemies[i]) : AwarenessRules::NOT_IN_PICTURE;
        float pictured = yards;
        if (was && otherSlot >= 0)
        {
            Seen const& caller = last.units[otherSlot];
            pictured = AwarenessRules::PlanarDistance(was->x, was->y, caller.x, caller.y);
        }
        facts.assisted = facts.assisted || (assist > 0.0f && std::min(yards, pictured) <= assist + ENTRY_MARGIN_YARDS);
        facts.called = facts.called || (flee > 0.0f && SeekingHelp(other) && yards <= flee + ENTRY_MARGIN_YARDS);
    }
    return AwarenessRules::WhyInFight(facts);
}

struct EnemyLine
{
    std::uint32_t entry = 0;
    char const* word = "?";
    std::uint64_t amount = 0;
};

// A unit that enters the fight: its row, and it joins the fight's enemies (false when they are full)
bool Enter(Player* bot, Store& store, Unit* unit, bool chosen, bool struckFirst, std::uint32_t nowMs, EnemyLine& line)
{
    if (store.fightEnemyCount >= FIGHT_ENEMIES_KEPT)
        return false;
    Seen const now = DescribeOne(bot, store, unit);
    AwarenessRules::Reason const reason = ReasonOf(bot, store, now, chosen, struckFirst);
    // The picture before it joined (not rebuilt): its kind before the chase the fight began
    std::int16_t const slot =
        store.built ? AwarenessRules::SlotOf(store.picture, now.guid) : AwarenessRules::NOT_IN_PICTURE;
    Seen const* pictured = slot >= 0 ? &store.picture.units[slot] : nullptr;
    // AW54, AT4a: F, the enemies' price as each entered; a player or a pet among them leaves the fight unlearned
    store.fightPriced[store.fightEnemyCount] = AwarenessRules::PricedOf(now);
    store.fightRaise = now.healthRaise;
    store.fightEnemies[store.fightEnemyCount++] = now.guid;
    store.fightCreaturesOnly = store.fightCreaturesOnly && now.type == UnitType::Creature;
    AwarenessRules::EnemyRow row;
    row.tenths = getMSTimeDiff(store.fightStartMs, nowMs) / 100;
    row.levelDiff = now.levelDiff;
    row.rank = now.rank;
    row.casts = now.casts;
    row.creatureType = now.creatureType;
    row.healthPct = Rounded(now.healthPct);
    row.type = now.type;
    row.motion = AwarenessRules::MotionAtJoin(now.motion, pictured, getMSTimeDiff(store.picture.builtMs, nowMs));
    row.named = NamedAtPull(store, now.guid);
    row.botPct = Rounded(bot->GetHealthPct());
    line = EnemyLine{now.entry, AwarenessRules::Word(reason), AwarenessRules::EnemyAmount(row)};
    return true;
}

void Write(Player* bot, EnemyLine const& line)
{
    EventLog::Emit(bot, EventLog::EventType::FightEnemy, line.word, line.entry, static_cast<int64>(line.amount));
}

std::uint32_t CombatRefs(Player* bot)
{
    CombatManager const& combat = bot->GetCombatManager();
    return static_cast<std::uint32_t>(combat.GetPvECombatRefs().size() + combat.GetPvPCombatRefs().size());
}
}  // namespace

// The fight judgement's input (§3.10 part 1): the units on the bot's combat references now, alive and not evading
// (never the stored guids: those may be dead), at most FIGHT_UNITS_MAX. AU51b (§3.9): the units beside it, from the
// picture as it stands (no rebuild): another player striking one of them (a pet strikes for its owner) or a group
// member that StandsBy the bot, each at its learned worth (Seen::worthHundredths) and health, their guids in
// memberGuids; helped is a striker the picture does not weigh now (a creature, a guard, a unit outside the picture),
// which the store's `fightBeside` keeps for the lesson
// AS11b: the bot as the forecast reads it (AS.27): its health, its pace on foot without a slow, and the slow on it now
// for its remaining length (a root or stun takes all of it; an aura without an end lasts FLIGHT_NEVER_MS)
AwarenessRules::FlightSelf BotFlightSelf(Player* bot)
{
    AwarenessRules::FlightSelf self;
    self.x = bot->GetPositionX();
    self.y = bot->GetPositionY();
    self.health = bot->GetMaxHealth() ? static_cast<double>(bot->GetHealth()) / bot->GetMaxHealth() : 0.0;
    auto lasting = [bot](AuraType type)
    {
        std::uint32_t ms = 0;
        for (AuraEffect const* effect : bot->GetAuraEffectsByType(type))
        {
            int32 const left = effect->GetBase()->GetDuration();
            ms = std::max(ms, left < 0 ? AwarenessRules::FLIGHT_NEVER_MS : static_cast<std::uint32_t>(left));
        }
        return ms;
    };
    float const pace = bot->GetSpeed(MOVE_RUN);
    std::uint32_t const held = std::max(lasting(SPELL_AURA_MOD_ROOT), lasting(SPELL_AURA_MOD_STUN));
    float const share = std::clamp(
        -static_cast<float>(bot->GetMaxNegativeAuraModifier(SPELL_AURA_MOD_DECREASE_SPEED)) / 100.0f, 0.0f, 1.0f);
    self.speed = held || share >= 1.0f ? (held ? pace : AwarenessRules::FLIGHT_RUN_YARDS) : pace / (1.0f - share);
    self.slowShare = held ? 1.0f : share;
    self.slowMs = held ? held : (share > 0.0f ? lasting(SPELL_AURA_MOD_DECREASE_SPEED) : 0);
    return self;
}

bool StateLetsCast(Player* bot, SpellInfo const* info)
{
    return !bot->HasUnitState(UNIT_STATE_CONTROLLED) && !AuraBarsCast(bot, info) &&
           !(info->PreventionType == SPELL_PREVENTION_TYPE_SILENCE && bot->HasUnitFlag(UNIT_FLAG_SILENCED)) &&
           !(info->PreventionType == SPELL_PREVENTION_TYPE_PACIFY && bot->HasUnitFlag(UNIT_FLAG_PACIFIED)) &&
           CanPayNow(bot, info);
}

namespace
{
// The spell a table row casts for the bot now, null for none
SpellInfo const* SpellOfRow(AiObjectContext* context, spec::Row const& row)
{
    CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(context->GetAction(std::string(row.action)));
    uint32 const id = cast ? context->GetValue<uint32>("spell id", cast->getSpell())->Get() : 0;
    return id ? sSpellMgr->GetSpellInfo(id) : nullptr;
}

// StateLetsCast for a table row's spell, which the bot also knows
bool CastableNow(Player* bot, SpecTableStrategy* strategy, std::size_t row, SpellInfo const* info, uint32 now)
{
    return strategy->StandingAt(row, now) == spec::Standing::Known && StateLetsCast(bot, info);
}

// AU22b (§3.9): the table's big Damage rows (an Instead row's own trigger decides it), each spell once, as the leave
// counts them: ready (off its cooldown; a school lockout is one), castable by the bot's own state (known, paid, not
// silenced, pacified or held; range and facing are not asked, the fight brings the target in reach), running (its aura
// on the bot) and presses (item use's answer on its knowledge as it stands, asked only for an entry that could count;
// a bot that overlooks its big cooldowns for the moment, Overlook.h, presses none). Per judgement, O(rows)
void FillCooldowns(Player* bot, Unit* target, AwarenessRules::FightInput& fight)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    SpecTableStrategy* const strategy = botAI ? SpecTableStrategy::Of(botAI) : nullptr;
    if (!strategy)
        return;
    AiObjectContext* const context = botAI->GetAiObjectContext();
    spec::TableView const& view = strategy->Table();
    uint32 const now = getMSTime();
    bool const overlooked = botAI->GetBotSkill().Overlooks(Overlook::Kind::Cooldown);
    std::array<uint32, AwarenessRules::FIGHT_COOLDOWNS_MAX> ids{};
    for (std::size_t i = 0; i < view.count && fight.cooldownCount < AwarenessRules::FIGHT_COOLDOWNS_MAX; ++i)
    {
        spec::Row const& row = view.rows[i];
        if (row.kind != spec::Kind::Cooldown || row.use != spec::CooldownUse::Damage || !row.instead.empty())
            continue;
        SpellInfo const* const info = SpellOfRow(context, row);
        uint32 const id = info ? info->Id : 0;
        if (!CombatRecord::BigCooldown(info) ||
            std::find(ids.begin(), ids.begin() + fight.cooldownCount, id) != ids.begin() + fight.cooldownCount)
            continue;
        AwarenessRules::FightCooldown& cooldown = fight.cooldowns[fight.cooldownCount];
        cooldown.use = static_cast<std::uint8_t>(row.use);
        cooldown.ready = !bot->GetSpellHistory()->HasCooldown(id);
        cooldown.castable = CastableNow(bot, strategy, i, info, now);
        cooldown.running = bot->HasAura(id);
        cooldown.presses = cooldown.ready && cooldown.castable && !cooldown.running && !overlooked &&
                           ItemUse::PressesForLeave(botAI, target, id);
        ids[fight.cooldownCount++] = id;
    }
}

// AX7c: whether the spell holds a creature by its effects: a stun, a confusion, a root or Hex. No fear (the feared one
// runs for its neighbours) and no trap (it lies in the way of whoever comes first). `roots`: it holds by a root alone
bool HoldsCreature(SpellInfo const* info, bool& roots)
{
    bool stops = GroupClaims::CappedHold(info);
    roots = false;
    for (SpellEffectInfo const& effect : info->Effects)
    {
        if (effect.Effect != SPELL_EFFECT_APPLY_AURA)
            continue;
        if (effect.ApplyAuraName == SPELL_AURA_MOD_FEAR)
            return false;
        stops = stops || effect.ApplyAuraName == SPELL_AURA_MOD_STUN || effect.ApplyAuraName == SPELL_AURA_MOD_CONFUSE;
        roots = roots || effect.ApplyAuraName == SPELL_AURA_MOD_ROOT;
    }
    roots = roots && !stops;
    return stops || roots;
}

// AX7c: the bot's tools that hold one creature through its usual fight and are ready now: those its table casts before
// the fight (spec::HoldFirst); a hold no row casts first is none the take may count (AX7d2). O(rows)
constexpr std::size_t HOLD_TOOLS_MAX = 6;

std::size_t ToolsOf(PlayerbotAI* botAI, Player* bot, float fightSeconds,
                    std::array<HoldRules::Tool, HOLD_TOOLS_MAX>& tools)
{
    SpecTableStrategy* const strategy = SpecTableStrategy::Of(botAI);
    if (!strategy)
        return 0;
    spec::TableView const& view = strategy->Table();
    uint32 const now = getMSTime();
    std::size_t count = 0;
    for (std::size_t i = 0; i < view.count && count < tools.size(); ++i)
    {
        spec::Row const& row = view.rows[i];
        if (!spec::IsHoldFirst(row))
            continue;
        SpellInfo const* const info = SpellOfRow(botAI->GetAiObjectContext(), row);
        HoldRules::Tool tool;
        if (!info || !HoldsCreature(info, tool.roots))
            continue;
        tool.spell = info->Id;
        tool.holdMs = bot->CalcSpellDuration(info);
        tool.castMs = info->CalcCastTime(bot);
        tool.cooldownMs = std::max(info->RecoveryTime, info->CategoryRecoveryTime);
        tool.stealthOnly = info->HasAttribute(SPELL_ATTR0_ONLY_STEALTHED);
        // In combat the bot cannot go into stealth for it
        tool.ready = HoldRules::Lasts(tool, fightSeconds) && !bot->GetSpellHistory()->HasCooldown(tool.spell) &&
                     !(tool.stealthOnly && bot->IsInCombat() && !bot->HasStealthAura()) &&
                     CastableNow(bot, strategy, i, info, now);
        if (tool.ready)
            tools[count++] = tool;
    }
    return count;
}

// AX2: it lives and does not flee, as the bot may read it now (the picture may be older)
bool MemberStands(Player* bot, ObjectGuid guid)
{
    Player* const member = ObjectAccessor::GetPlayer(*bot, guid);
    return member && ReachRule::InReach(bot, member) && member->IsAlive() && !Fleeing(GET_PLAYERBOT_AI(member));
}

}  // namespace

// AX7c: what JudgeTarget needs to count one neighbour as held: for each of `joins` (the engine's joiners on `slot`,
// JoinersIn) the first of the bot's tools, in its table's order, that fits it and lands on it, with whom the held one's
// own call and formation bring. Slots of `picture`, the bot's current picture. Empty without a ready tool, before any
// creature is looked up. On the bot's map thread
AwarenessRules::HoldSet HoldsFor(PlayerbotAI* botAI, Picture const& picture, std::int16_t slot,
                                 AwarenessRules::UnitList const& joins)
{
    AwarenessRules::HoldSet holds;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->IsInWorld() || !joins.size || slot < 0 || slot >= picture.count)
        return holds;
    float const fightSeconds = FightSeconds(botAI);
    std::array<HoldRules::Tool, HOLD_TOOLS_MAX> tools{};
    std::size_t const count = ToolsOf(botAI, bot, fightSeconds, tools);
    bool const stays = botAI->HasStrategy("stay", BOT_STATE_COMBAT) || botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT);
    for (std::uint8_t i = 0; count && i < joins.size; ++i)
    {
        std::int16_t const ref = joins.refs[i];
        if (ref < 0 || ref >= picture.count || ref == slot)
            continue;
        Seen const& unit = picture.units[ref];
        Creature* const creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(unit.guid));
        if (!creature || !creature->IsAlive())
            continue;
        for (std::size_t t = 0; t < count; ++t)
        {
            SpellInfo const* const info = sSpellMgr->GetSpellInfo(tools[t].spell);
            if (!HoldRules::Fits(tools[t], unit, fightSeconds) || !info->CheckTargetCreatureType(creature) ||
                creature->IsImmunedToSpell(info) || !GroupClaims::ControlLands(info, creature, bot))
                continue;
            // awareness-6 AY6 (AY.7): told to stay, the bot walks to no hold
            if (stays &&
                !HoldFirstRules::Promisable(stays, bot->IsWithinCombatRange(creature, info->GetMaxRange(false, bot)) &&
                                                       Steering::Sees(botAI, creature)))
                continue;
            HoldRules::Add(holds, ref, tools[t].spell, JoinersIn(bot, picture, ref));
            break;
        }
    }
    return holds;
}

AwarenessRules::FightInput FightInputOf(Player* bot, Store& store, AwarenessRules::FightWhy why,
                                        std::array<std::uint64_t, AwarenessRules::FIGHT_MEMBERS_MAX>& memberGuids)
{
    AwarenessRules::FightInput fight;
    fight.why = why;
    fight.healthPct = bot->GetHealthPct();
    fight.worth = AwarenessRules::WorthOf(store.worth);
    fight.gear = ConditionFactorOf(bot, WornBy(bot));
    FillSide(bot, &store, fight.petShare, fight.petPct);
    fight.playerClass = bot->getClass();
    fight.level = static_cast<std::uint8_t>(bot->GetLevel());
    fight.instanced = bot->GetMap() && bot->GetMap()->Instanceable();
    fight.fled = store.fleeing || AwarenessRules::FlightClosed(store.fightFlightEnd, YardsFromTakes(bot, store));
    AwarenessRules::FlightSelf const self = BotFlightSelf(bot);
    fight.speed = self.speed;
    fight.slowShare = self.slowShare;
    fight.slowMs = self.slowMs;
    fight.x = bot->GetPositionX();
    fight.y = bot->GetPositionY();
    ObjectGuid const own = bot->GetGUID();
    // AU51b: who strikes the bot's enemies besides it and what it owns (a pet or guardian by its owner), at most
    // STRIKERS_KEPT; one more is an ally the list cannot weigh
    constexpr std::size_t STRIKERS_KEPT = 16;
    std::array<std::uint64_t, STRIKERS_KEPT> strikers{};
    std::size_t strikerCount = 0;
    bool unweighed = false;
    auto struck = [&](Unit const* striker)
    {
        ObjectGuid const guid = striker->IsControlledByPlayer() && !striker->ToPlayer()
                                    ? striker->GetCharmerOrOwnerGUID()
                                    : striker->GetGUID();
        if (guid == own)
            return;
        std::uint64_t const raw = guid.GetRawValue();
        if (std::find(strikers.begin(), strikers.begin() + strikerCount, raw) != strikers.begin() + strikerCount)
            return;
        if (strikerCount < strikers.size())
            strikers[strikerCount++] = raw;
        else
            unweighed = true;
    };
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    auto add = [&](auto const& refs)
    {
        for (auto const& [guid, ref] : refs)
        {
            Unit* unit = ref->GetOther(bot);
            if (!unit)
                continue;
            // A hidden player or pet: only that a player is in the fight, and that scope needs no record
            if (HiddenMemory::Judge(botAI, unit).by != HiddenRules::Answer::Live)
            {
                fight.player = true;
                continue;
            }
            if (!unit->IsAlive() || fight.count >= AwarenessRules::FIGHT_UNITS_MAX)
                continue;
            Creature const* creature = unit->ToCreature();
            if (creature && creature->IsInEvadeMode())
                continue;
            Seen const seen = DescribeOne(bot, store, unit);
            fight.player = fight.player || seen.type != UnitType::Creature;
            Position const leash = LeashPoint(unit);
            fight.units[fight.count++] = AwarenessRules::FightUnit{
                seen.guid, seen.levelDiff, seen.rank, seen.healthPct, leash.GetPositionX(), leash.GetPositionY(),
                seen.x,    seen.y};
            fight.units[fight.count - 1].healthRaise = seen.healthRaise;
            // AS28 (AS.43): a creature's casting, strike reach and pace for the forecast; a player and a pet as melee
            if (creature && !unit->IsControlledByPlayer())
            {
                AwarenessRules::FightUnit& added = fight.units[fight.count - 1];
                Casting const casting = CastingOf(creature);
                added.casts = casting.casts;
                added.reachYards = std::max(creature->GetMeleeRange(bot), casting.reachYards);
                added.pace = creature->GetSpeed(MOVE_RUN);
            }
            fight.units[fight.count - 1].acting = AwarenessRules::ActingOf(StatesOf(bot, unit));
            for (Unit const* striker : unit->getAttackers())
                if (striker != bot)
                    struck(striker);
        }
    };
    CombatManager const& combat = bot->GetCombatManager();
    add(combat.GetPvECombatRefs());
    add(combat.GetPvPCombatRefs());
    // AU51b: the members, from the picture's allied players; a striker no member names is of unknown strength
    std::array<bool, STRIKERS_KEPT> named{};
    Picture const& picture = store.picture;
    for (std::size_t i = 0; store.built && i < picture.count && fight.memberCount < AwarenessRules::FIGHT_MEMBERS_MAX;
         ++i)
    {
        Seen const& seen = picture.units[i];
        if (seen.side != Side::Ally || seen.type != UnitType::Player || seen.guid == own.GetRawValue() ||
            (seen.kind != Kind::Group && seen.kind != Kind::Player))
            continue;
        auto const at = std::find(strikers.begin(), strikers.begin() + strikerCount, seen.guid);
        bool const fights = at != strikers.begin() + strikerCount && seen.busy != Busy::Dead;
        bool const standsBy =
            AwarenessRules::StandsBy(seen, fight.x, fight.y) && MemberStands(bot, ObjectGuid(seen.guid));
        if (!fights && !standsBy)
            continue;
        if (fights)
            named[static_cast<std::size_t>(at - strikers.begin())] = true;
        bool const inGroup = seen.kind == Kind::Group;
        memberGuids[fight.memberCount] = seen.guid;
        fight.members[fight.memberCount++] =
            AwarenessRules::FightMember{inGroup ? seen.worthHundredths : 0u,
                                        seen.busy == Busy::Dead ? 0.0f : seen.healthPct, inGroup, fights, standsBy};
    }
    for (std::size_t i = 0; i < strikerCount && !unweighed; ++i)
        unweighed = !named[i];
    fight.helped = unweighed;
    Unit const* victim = bot->GetVictim();
    fight.target = AwarenessRules::FightTargetOf(victim ? victim->GetGUID().GetRawValue() : 0,
                                                 bot->GetTarget().GetRawValue(), fight);
    fight.waitTarget = store.finishWait.target;
    fight.waitedMs = getMSTime() - store.finishWait.sinceMs;
    Unit* const target = fight.target ? ObjectAccessor::GetUnit(*bot, ObjectGuid(fight.target)) : nullptr;
    FillCooldowns(bot, HiddenMemory::Shown(botAI, target) ? target : nullptr, fight);
    return fight;
}

namespace
{
// AX2: who of the members who fought beside the bot stands now, a bit each (at most FIGHT_MEMBERS_MAX)
std::uint8_t MembersStanding(Player* bot, Store const& store)
{
    std::uint8_t stand = 0;
    for (std::uint8_t i = 0; i < store.fightMemberCount; ++i)
        if (MemberStands(bot, ObjectGuid(store.fightMemberGuids[i])))
            stand |= static_cast<std::uint8_t>(1u << i);
    return stand;
}

// AT5a: a chaser judged as not acting acts now (one dead or gone is the edge `fewer`'s); O(1) with none watched
bool ActsAgain(Player* bot, Store const& store)
{
    AwarenessRules::FightAnswer const& answer = store.fightAnswer;
    for (std::uint8_t i = 0; answer.still && i < answer.chaserCount; ++i)
    {
        if (!((answer.still >> i) & 1u))
            continue;
        Unit* unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(answer.chasers[i]));
        if (HiddenMemory::Shown(GET_PLAYERBOT_AI(bot), unit) && unit->IsAlive() &&
            AwarenessRules::ActingOf(StatesOf(bot, unit)) == AwarenessRules::Acting::Acts)
            return true;
    }
    return false;
}
}  // namespace

float YardsFromTakes(Player const* bot, Store const& store)
{
    return AwarenessRules::YardsFromTakes(store.fightTakes,
                                          {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY()});
}

// Asks the fight judgement and keeps its answer; a `decision fight` row when the verdict changed (the open's start
// value is stay; AU22b: or the stay's debt to the cooldowns changed): choice the verdict, reason the moment (open,
// joined, hurt, fewer, acts, mate) or, for a stay the scope answered, the scope's word, `cooldown` for a stay the
// counted cooldowns make, value the units' strength, alternatives the two ends, the bot's worth (ours follows from the
// three) and the counted cooldowns, ref the units judged
void JudgeOpenFight(Player* bot, Store& store, AwarenessRules::FightWhy why)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness fight", nullptr) : nullptr;
    std::array<std::uint64_t, AwarenessRules::FIGHT_MEMBERS_MAX> memberGuids{};
    AwarenessRules::FightInput const input = FightInputOf(bot, store, why, memberGuids);
    AwarenessRules::FightAnswer const answer = AwarenessRules::JudgeFight(input);
    // AU51b: an ally of unknown strength keeps the fight from teaching; the members who fought, kept for the credit
    // at their worth and health as each first fought (OnFightClose, LessonShare)
    store.fightBeside = store.fightBeside || input.helped;
    for (std::size_t i = 0; i < input.memberCount; ++i)
    {
        if (!input.members[i].fights)
            continue;
        auto const end = store.fightMemberGuids.begin() + store.fightMemberCount;
        if (std::find(store.fightMemberGuids.begin(), end, memberGuids[i]) != end ||
            store.fightMemberCount >= AwarenessRules::FIGHT_MEMBERS_MAX)
            continue;
        store.fightMemberGuids[store.fightMemberCount] = memberGuids[i];
        store.fightMembers[store.fightMemberCount++] = input.members[i];
    }
    // AT5a: a finishing wait begun or ended writes its row too (stay `finishing`; at the kill leave, or stay dropped)
    bool const changed = answer.verdict != store.fightAnswer.verdict ||
                         answer.finishing != store.fightAnswer.finishing || answer.owed != store.fightAnswer.owed;
    double const worth = GearedWorth(&store, input.gear);
    // The leave the forecast refused (once, when the state turns true; a refused take already wrote its row)
    if (AwarenessRules::LeaveRefused(answer) && !AwarenessRules::LeaveRefused(store.fightAnswer))
        EventLog::Emit(bot, EventLog::EventType::Retreat, "refused", answer.chaserCount,
                       AwarenessRules::RetreatRefusedAmount(answer.leaveEnd, answer.stayEnd, answer.theirs, worth));
    store.fightAnswer = answer;
    // AZ12: a flight's turn names what changed since the judgement before it
    if (!store.fleeing)
        store.fightStand = AwarenessRules::StandOf(input, answer);
    store.finishWait = AwarenessRules::KeptWait(store.finishWait, input, answer.finishing, getMSTime());
    store.fightJudgedPct = input.healthPct;
    if (changed)
    {
        char const* reason = answer.scope != AwarenessRules::FightScope::Judged ? AwarenessRules::Word(answer.scope)
                             : answer.finishing                                 ? "finishing"
                             : answer.owed                                      ? "cooldown"
                                                                                : AwarenessRules::Word(answer.why);
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Fight, AwarenessRules::Word(answer.verdict), reason,
            static_cast<float>(Figure(answer.theirs)),
            {{"stay", static_cast<float>(answer.stayEnd)},
             {"leave", static_cast<float>(answer.leaveEnd)},
             {"worth", static_cast<float>(worth)},
             {"cd", static_cast<float>(AwarenessRules::CountedCooldowns(input))},
             {"share", static_cast<float>(AwarenessRules::StayShare(
                           input, AwarenessRules::FoughtWorth(input),
                           AwarenessRules::SidePct(input.healthPct, input.petShare, input.petPct) / 100.0))}},
            answer.chaserCount);
    }
    if (pmo)
        pmo->finish();
}

void NoteNamed(PlayerbotAI* botAI, std::uint64_t targetGuid)
{
    if (!botAI || !botAI->awareness || !EventLog::Wanted(EventLog::EventType::FightEnemy))
        return;
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
        return;
    Picture const& picture = Read(botAI, true);
    std::int16_t const slot = AwarenessRules::SlotOf(picture, targetGuid);
    // The joiners on this same picture, as JudgeTarget names them; a target outside the picture names none
    KeepNamed(*botAI->awareness, picture, targetGuid,
              slot == AwarenessRules::NOT_IN_PICTURE ? AwarenessRules::UnitList{}
                                                     : JoinersIn(bot, picture, slot, AwarenessRules::CallReach::Chain));
}

void NoteAttack(PlayerbotAI* botAI, std::uint64_t targetGuid, std::string_view action)
{
    if (!botAI || !EventLog::Wanted(EventLog::EventType::FightScene))
        return;
    Store& store = OwnStore(botAI);
    AwarenessRules::Caller const caller = AwarenessRules::CallerOf(action, Steering::AttackOnWay(botAI) != 0);
    store.notedCaller = AwarenessRules::KeptCaller(store.notedTarget, store.notedCaller, targetGuid, caller);
    store.notedTarget = targetGuid;
}

void OnFightOpen(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->IsInWorld())
        return;
    Store& store = OwnStore(botAI);
    std::uint32_t const nowMs = getMSTime();
    Unit* first = bot->GetCombatManager().GetAnyTarget();
    std::uint64_t const firstGuid = first ? first->GetGUID().GetRawValue() : 0;
    AwarenessRules::BeginFacts facts;
    facts.firstEnemy = firstGuid;
    facts.notedTarget = store.notedTarget;
    facts.notedCaller = store.notedCaller;
    Unit* victim = bot->GetVictim();
    facts.victim = victim ? victim->GetGUID().GetRawValue() : 0;
    facts.selection = bot->GetTarget().GetRawValue();
    AwarenessRules::Beginning const beginning = AwarenessRules::HowBegan(facts);
    // AW54: the fight on the target the last pick took marks the joiners named there
    store.fightNamed = store.namedTarget && (store.namedTarget == facts.notedTarget ||
                                             store.namedTarget == facts.victim || store.namedTarget == firstGuid);
    store.notedTarget = 0;
    store.fightEnemyCount = 0;
    store.fightStartMs = nowMs;
    store.rest.Note(nowMs, false);  // AU.26: a fight ends the rest; its own time is FightedMs's
    // AW54: the fight as the worth reads it, kept whether or not a row is wanted; a fight's open ends the pick's wait
    store.fightOpen = true;
    store.fightCreaturesOnly = true;
    // AS.59: the fight's side, fixed at the open: the pet out and alive now, at its maximum health now
    Pet const* pet = SidePet(bot);
    store.fightPetGuid = pet ? pet->GetGUID().GetRawValue() : 0;
    store.fightPetShare = PetShareOf(bot, pet);
    store.fightOwnStartPct = bot->GetHealthPct();
    store.fightOwnLowestPct = store.fightOwnStartPct;
    store.fightStartPct =
        AwarenessRules::SidePct(store.fightOwnStartPct, store.fightPetShare, pet ? pet->GetHealthPct() : 0.0f);
    store.fightLowestPct = store.fightStartPct;
    store.fightGear = ConditionFactorOf(bot, WornBy(bot));
    EndWait(store, bot, AwarenessRules::ClockEvent::FightOpen);

    // The units in the fight now, judged against the picture before it (Look rebuilds it below)
    std::array<EnemyLine, OPEN_ROWS + 1> lines;
    std::size_t count = 0;
    bool const chosen = beginning.began == AwarenessRules::Began::Chosen;
    if (first && Enter(bot, store, first, chosen, !chosen, nowMs, lines[count]))
        ++count;
    CombatManager const& combat = bot->GetCombatManager();
    auto others = [&](auto const& refs)
    {
        for (auto const& [guid, ref] : refs)
            if (count < lines.size() && !InFight(store, guid.GetRawValue()) &&
                Enter(bot, store, ref->GetOther(bot), false, false, nowMs, lines[count]))
                ++count;
    };
    others(combat.GetPvECombatRefs());
    others(combat.GetPvPCombatRefs());

    Picture const& picture = Look(botAI);
    AwarenessRules::SceneCounts const counts = AwarenessRules::CountScene(picture, firstGuid);
    // AU51b: an ally of unknown strength, set by the judgements (FightInputOf); a group member or another player is
    // weighed there (before, WS.61's FightBeside: anyone beside the bot, a group in an instance)
    store.fightBeside = false;
    // AW57: the fight judgement at the open, from stay; AW17: a fight that opens during a flight is that flight's
    store.fightAnswer = AwarenessRules::FightAnswer{};
    store.finishWait = AwarenessRules::FinishWait{};
    store.fightRefs = CombatRefs(bot);
    store.fightFlightEnd = AwarenessRules::FlightOutcome::On;
    store.fightTakes.clear();
    if (store.fleeing)
        store.fightTakes.push_back({store.fleeMapId, store.takeX, store.takeY});
    // AV6b: a fight the bot did not begin under a run past, whoever noticed it: the flight's next tick heads on
    store.passCreature = 0;
    std::vector<WayRoundRules::Spot> ahead;
    if (!store.fleeing && !victim)
        store.passCreature = Steering::RunsPast(botAI, ahead);
    if (store.passCreature)
        store.passAhead = AwarenessRules::TrailAhead(
            bot->GetMapId(), std::span<WayRoundRules::Spot const>(ahead.data(), ahead.size()), nowMs);
    if (!store.fleeing)
    {
        store.lastFlight = AwarenessRules::LastFlight{};
        store.fightMemberCount = 0;
    }
    else
        AwarenessRules::OpenInFlight(store.lastFlight, store.fightStartPct);
    store.fightMembersStood = 0;
    // TT25: a fight the bot did not choose has no decision row; the watch gets the fact the scene's word carries,
    // ahead of the judgement's row, so "it attacked me" is said before a "Leaving the fight". A run past says its own
    if (!chosen && !store.passCreature)
        BotWatch::NoteAttacked(bot, first);
    JudgeOpenFight(bot, store, AwarenessRules::FightWhy::Open);
    if (!EventLog::Wanted(EventLog::EventType::FightScene))
        return;
    AwarenessRules::SceneRow row;
    row.level = picture.self.level;
    row.healthPct = Rounded(picture.self.healthPct);
    row.powerPct = Rounded(picture.self.powerPct);
    row.itemLevel = Rounded(picture.self.avgItemLevel);
    row.roseSeconds = RoseSeconds(store, nowMs);
    row.group = counts.group;
    row.guards = counts.guards;
    row.allies = counts.allies;
    row.nearby = counts.nearby;
    row.moving = bot->isMoving();
    // A held trip with no legs waits for a route: no leg under way
    HeldTrip const* trip = botAI->GetTravel().Trip();
    row.onLeg = trip && trip->CurrentLeg();
    row.worth = Rounded(static_cast<float>(picture.self.worth * 100.0));
    EventLog::Emit(bot, EventLog::EventType::FightScene, AwarenessRules::Word(beginning), AwarenessRules::SceneId(row),
                   static_cast<int64>(AwarenessRules::SceneAmount(row)));
    for (std::size_t i = 0; i < count; ++i)
        Write(bot, lines[i]);
}

std::uint32_t FightedMs(PlayerbotAI* botAI, std::uint32_t since, std::uint32_t now)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !since)
        return 0;
    if (!botAI->awareness)
        return bot->IsInCombat() ? now - since : 0;
    Store const& store = *botAI->awareness;
    if (!store.fightStartMs)
        return 0;
    // the last fight: from its open to its close, or to now while it is open; the span's part of it
    std::uint32_t const to = store.fightOpen ? now : store.fightCloseMs;
    std::uint32_t const from = static_cast<std::int32_t>(store.fightStartMs - since) > 0 ? store.fightStartMs : since;
    return static_cast<std::int32_t>(to - from) > 0 ? to - from : 0;
}

static_assert(TravelProgress::REST_PAUSE_MAX_MS >= AwarenessRules::RECOVER_NET_SECONDS * 1000,
              "a whole recovery is not walking time (AU.26)");

void NoteRest(PlayerbotAI* botAI)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->awareness)
        return;
    Store& store = *botAI->awareness;
    store.rest.Note(getMSTime(), bot->IsAlive() && !bot->IsInCombat() && (store.recovery.on || store.restingToFull));
}

void NoteRestToFull(PlayerbotAI* botAI, bool resting)
{
    if (!botAI->awareness && !resting)
        return;
    OwnStore(botAI).restingToFull = resting;
    NoteRest(botAI);
}

bool RestPauses(PlayerbotAI* botAI, std::uint32_t now)
{
    return botAI && botAI->awareness && botAI->awareness->rest.Pauses(now);
}

std::uint32_t RestedMs(PlayerbotAI* botAI, std::uint32_t now)
{
    return botAI && botAI->awareness ? botAI->awareness->rest.PausedMs(now) : 0;
}

void OnFightClose(PlayerbotAI* botAI)
{
    if (!botAI || !botAI->awareness)
        return;
    Store& store = *botAI->awareness;
    store.notedTarget = 0;
    Player* bot = botAI->GetBot();
    if (!bot || !store.fightOpen)
        return;
    // AS.59: the side's lowest with its health now (the fight's pet, 0 when it died or went)
    float const ownNow = bot->GetHealthPct();
    float const sideNow = AwarenessRules::SidePct(ownNow, store.fightPetShare, FightPetPct(bot, store));
    store.fightOpen = false;
    store.fightCloseMs = getMSTime();
    // More enemies than the store keeps: an F it does not know. AU.8: a lost fight teaches too (Learned)
    bool const many = store.fightEnemyCount >= FIGHT_ENEMIES_KEPT;
    // AW54 (§3.9 part 1): not from a fight the tally split (a running part lasts SPLIT_MS) or a logout closed
    bool const split = getMSTimeDiff(store.fightStartMs, getMSTime()) >= CombatTally::SPLIT_MS;
    bool const logout = bot->GetSession() && bot->GetSession()->PlayerLogout();
    AwarenessRules::FightLesson lesson;
    lesson.closed = !split && !logout;
    lesson.died = !bot->IsAlive();
    lesson.inWater = bot->IsInWater();
    AwarenessRules::SetFlight(lesson, store.lastFlight);
    lesson.startPct = store.fightStartPct;
    lesson.lowestPct = std::min(store.fightLowestPct, sideNow);
    lesson.beside = store.fightBeside;
    // AU51b (AU.11): an instance teaches nothing; the members who fought beside the bot share the credit
    lesson.instanced = bot->GetMap() && bot->GetMap()->Instanceable();
    lesson.members = store.fightMembers;
    lesson.memberCount = store.fightMemberCount;
    lesson.gear = store.fightGear;
    lesson.enemies = store.fightEnemyCount;
    lesson.creaturesOnly = store.fightCreaturesOnly;
    lesson.raise = store.fightRaise;
    lesson.strength = AwarenessRules::Price(store.fightPriced.data(), store.fightEnemyCount);
    AwarenessRules::Worth const next = many ? store.worth : AwarenessRules::Learned(store.worth, lesson);
    // AS.59: a row for every closed fight, its word the first gate that kept the worth from learning
    if (EventLog::Wanted(EventLog::EventType::FightLesson))
        EventLog::Emit(bot, EventLog::EventType::FightLesson, AwarenessRules::LessonWord(lesson, many, split, logout),
                       AwarenessRules::LessonId(lesson, store.fightPetShare),
                       static_cast<int64>(AwarenessRules::LessonAmount(lesson, AwarenessRules::WorthOf(next),
                                                                       store.fightOwnStartPct,
                                                                       std::min(store.fightOwnLowestPct, ownNow))));
    store.worth = next;
    // AT61: the fight's seconds, from its open to its close, toward the bot's own fight time
    store.fightTime = AwarenessRules::Timed(store.fightTime, lesson, getMSTimeDiff(store.fightStartMs, getMSTime()));
}

void OnFightTick(PlayerbotAI* botAI)
{
    Store* store = botAI->awareness.get();
    Player* bot = botAI->GetBot();
    if (!store || !bot)
        return;
    // AW54: the fight's lowest health, the worth's cost
    // AS.59: the side's, the fight's pet counting with 0 once it died or went
    if (store->fightOpen)
    {
        float const own = bot->GetHealthPct();
        store->fightOwnLowestPct = std::min(store->fightOwnLowestPct, own);
        store->fightLowestPct = std::min(store->fightLowestPct,
                                         AwarenessRules::SidePct(own, store->fightPetShare, FightPetPct(bot, *store)));
    }
    // AW57, AW17: a change of the units fighting the bot, a join (an enemy entered below, or more references than the
    // last tick: a fight past its kept enemies enters nobody) or a drop (fewer references and nobody entered)
    std::uint32_t const refs = CombatRefs(bot);
    std::uint32_t const lastRefs = store->fightRefs;
    store->fightRefs = refs;
    bool newcomer = false;
    if (store->fightEnemyCount < FIGHT_ENEMIES_KEPT)
    {
        // A tick that enters nobody compares the few combat references with the fight's few enemies and writes
        // nothing; an enemy enters the worth's fight whether or not its row is wanted
        bool const rows = EventLog::Wanted(EventLog::EventType::FightEnemy);
        CombatManager const& combat = bot->GetCombatManager();
        auto entered = [&](auto const& refs)
        {
            for (auto const& [guid, ref] : refs)
            {
                std::uint64_t const raw = guid.GetRawValue();
                EnemyLine line;
                if (InFight(*store, raw) ||
                    !Enter(bot, *store, ref->GetOther(bot), raw == store->notedTarget, false, getMSTime(), line))
                    continue;
                newcomer = true;
                if (rows)
                    Write(bot, line);
            }
        };
        entered(combat.GetPvECombatRefs());
        entered(combat.GetPvPCombatRefs());
    }
    if (!(botAI->GetWork() & BotWork::Hidden))
        for (auto const& [guid, ref] : bot->GetCombatManager().GetPvPCombatRefs())
            HiddenMemory::Meet(botAI, ref->GetOther(bot));
    // A dead bot's fight is not judged (its references drop at the death)
    AwarenessRules::FightWhy why = AwarenessRules::UnitsChanged(lastRefs, refs, newcomer);
    // AT5a: an enemy that could not act acts again: judged again, as at a join
    if (why == AwarenessRules::FightWhy::Count && store->fightOpen && store->fightAnswer.still &&
        ActsAgain(bot, *store))
        why = AwarenessRules::FightWhy::Acts;
    // AX2: a member's fall or flight takes his strength from the side, so the fight is judged again
    if (store->fightOpen && store->fightMemberCount)
    {
        std::uint8_t const stand = MembersStanding(bot, *store);
        why = AwarenessRules::MemberFell(why, store->fightMembersStood, stand);
        store->fightMembersStood = stand;
    }
    if (why != AwarenessRules::FightWhy::Count && store->fightOpen && bot->IsInWorld() && bot->IsAlive())
        JudgeOpenFight(bot, *store, why);
}

void OnFightHurt(PlayerbotAI* botAI)
{
    Store* store = botAI ? botAI->awareness.get() : nullptr;
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!store || !bot || !store->fightOpen || !bot->IsInWorld() || !bot->IsAlive())
        return;
    // AW17: a changed count of the units is the tick's change (a cast holds the bot's updates, so a joiner's first
    // blow or an enemy's death is judged here, before the engine reads the answer); else a fall
    if (CombatRefs(bot) != store->fightRefs)
        OnFightTick(botAI);
    else if (AwarenessRules::FallJudged(store->fightJudgedPct, bot->GetHealthPct()))
        JudgeOpenFight(bot, *store, AwarenessRules::FightWhy::Hurt);
}

AwarenessRules::FightAnswer const* FightJudgement(PlayerbotAI* botAI)
{
    Store const* store = botAI ? botAI->awareness.get() : nullptr;
    return store && store->fightOpen ? &store->fightAnswer : nullptr;
}
}  // namespace Awareness
