/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FightEnthusiasm.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "BotTraitMgr.h"
#include "CellImpl.h"
#include "Chat.h"
#include "Creature.h"
#include "DBCStores.h"
#include "EventLog.h"
#include "FightLinkRules.h"
#include "FleeConfig.h"
#include "FleeRules.h"
#include "FlightTools.h"
#include "GameGraveyard.h"
#include "GameTime.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "HinderRules.h"
#include "Map.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpFlag.h"
#include "PvpKeep.h"
#include "PvpPlace.h"
#include "Random.h"
#include "ReachRule.h"
#include "ScriptMgr.h"
#include "SidePlan.h"
#include "Spell.h"
#include "Steering.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPvp.h"

namespace WorldPvp
{
namespace
{
// The one-off edits' event rows (world-log.md): source the cause, id the value before, amount the value after; a
// death's second row carries the victim's plain join threshold. The engaged row: id the value at the rising engaged
// edge, amount 1 for a PvpTest forced fighter (pvptest), else 0. The disengaged row on the falling edge: id the value
// there, amount the whole seconds engaged (rounded to the nearest); none for a forced fighter
constexpr char const* SOURCE_DEATH_JOIN = "death_join";
constexpr char const* SOURCE_ENGAGED = "engaged";
constexpr char const* SOURCE_DISENGAGED = "disengaged";
// The entering rows' choices (fight_start, fight_join)
constexpr char const* CHOICE_START = "start";
constexpr char const* CHOICE_JOIN = "join";
// The entering rows' reasons (world-log.md)
constexpr char const* REASON_ENTHUSIASM = "enthusiasm";
constexpr char const* REASON_FACTION = "faction_attacked";
constexpr char const* REASON_GROUP = "group_attacked";
// The leaving row (world-log.md): choice leave, reason fled (an enemy player attacks the bot) or resumed (none does)
constexpr char const* CHOICE_LEAVE = "leave";
constexpr char const* REASON_FLED = "fled";
constexpr char const* REASON_RESUMED = "resumed";
// The row of an enemy player left alone for want of a way (target; world-log.md)
constexpr char const* CHOICE_PVP_LEFT = "pvp_left";
constexpr char const* REASON_NO_WAY = "no_way";
// The distinct enemy players counted as attacking the bot (the leaving row's attackers)
constexpr size_t ATTACKERS_COUNTED = 8;
// Where the bot is now; its persistence read uncached (one atomic load), no master term; PvpTest's fighters carry
// the constraint row onsight
BotPlace PlaceOf(PlayerbotAI* botAI)
{
    BotPlace place;
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    Map const* const map = bot ? bot->GetMap() : nullptr;
    if (!map)
        return place;
    place.openWorld = !map->Instanceable();
    place.battleground = SidePlans::InMatch(bot);  // Wintergrasp's war, too: its sides are there to fight
    if (!place.openWorld || place.battleground)
        return place;
    place.persistent = botAI->IsPersistentBot();
    place.forced = place.persistent && TestConstraints::OnSight(botAI->testConstraints);
    return place;
}

// The yards from `object` to the nearest graveyard (spirit healers stand at them) of its map
float GraveyardYards(WorldObject const* object)
{
    // The graveyards of each map (their 2D places), copied once from the graveyard store and read-only afterwards
    static std::once_flag graveyardsOnce;
    static std::unordered_map<uint32, std::vector<Point>> graveyards;
    std::call_once(graveyardsOnce,
                   []()
                   {
                       for (auto const& [id, graveyard] : sGraveyard->GetGraveyardData())
                           graveyards[graveyard.Map].push_back({graveyard.x, graveyard.y});
                   });
    auto const found = graveyards.find(object->GetMapId());
    return found == graveyards.end() ? FAR_YARDS
                                     : NearestYards(found->second, object->GetPositionX(), object->GetPositionY());
}

// The leave: the bot stops attacking, no victim, no current target, no selection
void DropFightTarget(PlayerbotAI* botAI, Player* bot)
{
    bot->AttackStop();
    // Its shots repeat by themselves: a mage that left untouched stood there and kept both in combat with its wand
    bot->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
    // A player's selection outlives AttackStop; another bot reads it as an attack (LeftAlone)
    bot->SetSelection(ObjectGuid::Empty);
    botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(nullptr);
}

// The values of the last config load (one pointer load): a published copy is never changed or freed, so a map thread
// holding a reference across a reload stays valid; a reload leaks the old copy (a few hundred bytes, rare)
ConfigValues const defaultValues{WorldPvpConfig{}};
std::atomic<ConfigValues const*> publishedValues{&defaultValues};

EnthusiasmValues const& Values() { return publishedValues.load(std::memory_order_acquire)->enthusiasm; }

// Whether the two fight a duel now: a challenge alone ends no fight they already have
bool Duels(Player const* player, Player const* other)
{
    return player->duel && player->duel->Opponent == other && player->duel->State == DUEL_STATE_IN_PROGRESS;
}

// In PvP combat with somebody it fights (IsFoe), by himself or by his pet
bool InPvpFight(Player* player)
{
    auto const& references = player->GetCombatManager().GetPvPCombatRefs();
    return std::any_of(references.begin(), references.end(),
                       [player](auto const& entry)
                       {
                           Unit* const unit = entry.second->GetOther(player);
                           Player* const other = unit ? unit->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
                           return !other || IsFoe(other->GetTeamId() != player->GetTeamId(),
                                                  other->IsFFAPvP() && player->IsFFAPvP(), Duels(player, other));
                       });
}

// Whether what the player holds as its attack target is an alive enemy player or its pet
bool HoldsEnemy(Player const* player, Unit const* held)
{
    Player const* const enemy = held && held->IsAlive() ? held->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
    return enemy && enemy->IsAlive() && enemy->GetTeamId() != player->GetTeamId() && !Duels(player, enemy);
}

// In PvP combat or holding an alive enemy player (or its pet) as its attack target, on an open-world map
// (battlegrounds, arenas, Wintergrasp's war and duels leave the value alone). The target is the victim, or what the AI
// holds as its current target: a caster has no victim, and one whose casts do not reach a runner has no PvP combat
// either, so it chased without draining (wp-leave run 4: a shaman and a priest)
bool EngagedNow(PlayerbotAI* botAI, Player* bot)
{
    Map const* const map = bot->GetMap();
    bool const openWorld = map && !map->Instanceable() && !SidePlans::InMatch(bot);
    bool const pvpCombat = openWorld && InPvpFight(bot);
    // The target only when the references do not answer already (most ticks of an engaged bot)
    Unit* held = openWorld && !pvpCombat ? bot->GetVictim() : nullptr;
    if (openWorld && !pvpCombat && !held)
        held = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    return EngagedBy(openWorld, pvpCombat, HoldsEnemy(bot, held));
}

// Whether `unit`, in PvP combat with `bot`, attacks it (FightLinkRules::Threatens): its victim is the bot or one of its
// pets, or its selected target is the bot or its pet (a caster has no victim)
bool Threatens(Unit* unit, Player* bot)
{
    Unit* const victim = unit->GetVictim();
    return FightLinkRules::Threatens(victim && victim->GetCharmerOrOwnerPlayerOrPlayerItself() == bot,
                                     unit->GetTarget().GetRawValue(), bot->GetGUID().GetRawValue(),
                                     bot->GetPetGUID().GetRawValue());
}

// Whether the unit has a cast bar, a channel or an automatic shot on the bot
bool ShootsAt(Unit const* unit, Player const* bot)
{
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL, CURRENT_AUTOREPEAT_SPELL})
        if (Spell const* const spell = unit->GetCurrentSpell(type))
            if (spell->m_targets.GetUnitTargetGUID() == bot->GetGUID())
                return true;
    return false;
}

// The enemy players (alive, of the other team, on the bot's map) in PvP combat with the bot that attack it, by
// themselves or by a pet (a totem does not count); distinct players, up to ATTACKERS_COUNTED, and the nearest
struct Attackers
{
    uint32 count = 0;
    Player const* nearest = nullptr;
};

Attackers AttackersOf(Player* bot)
{
    Attackers attackers;
    std::array<Player const*, ATTACKERS_COUNTED> seen{};
    size_t count = 0;
    for (auto const& [guid, reference] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* const unit = reference->GetOther(bot);
        Player* const enemy = unit && !unit->IsTotem() ? unit->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        if (!enemy || !enemy->IsAlive() || enemy->GetTeamId() == bot->GetTeamId() || enemy->GetMap() != bot->GetMap() ||
            Duels(bot, enemy))
            continue;
        if (!Threatens(unit, bot) && (enemy == unit || !Threatens(enemy, bot)))
            continue;
        if (std::find(seen.begin(), seen.begin() + count, enemy) != seen.begin() + count)
            continue;
        seen[count++] = enemy;
        if (!attackers.nearest || bot->GetExactDistSq(enemy) < bot->GetExactDistSq(attackers.nearest))
            attackers.nearest = enemy;
        if (count == seen.size())
            break;
    }
    attackers.count = static_cast<uint32>(count);
    return attackers;
}

// The group row: a member other than the bot, within reach (ReachRule), alive, within groupHoldYards and engaged: in
// PvP combat or with an enemy player as its victim (GroupMemberHolds). Whether one of them is a person; also whether a
// person is within reach at all and shows its PvP flag (WP59). Engine state only, never a member's AI
GroupHold GroupHoldAround(Player* bot, EnthusiasmValues const& values)
{
    Group* const group = bot->GetGroup();
    Map const* const map = bot->GetMap();
    GroupHold hold;
    if (!group || !map)
        return hold;
    for (GroupReference* reference = group->GetFirstMember(); reference; reference = reference->next())
    {
        Player* const member = reference->GetSource();
        if (!member || member == bot || !ReachRule::InReach(bot, member))
            continue;
        GroupMember entry;
        entry.alive = member->IsAlive();
        entry.yards = bot->GetExactDist(member);
        // One that runs after its enemy lands no blow for a while, and the core ends its PvP combat after 5 s: the
        // victim it still has keeps it in the fight, as with the bot itself (EngagedNow)
        entry.engaged = !map->Instanceable() && (InPvpFight(member) || HoldsEnemy(member, member->GetVictim()));
        entry.person = IsPersonPlayer(member);
        entry.flagged = entry.person && member->IsPvP();
        entry.raid = group->isBGGroup() || group->isBFGroup();
        hold.Add(entry, values);
        if (hold.Full())
            break;
    }
    return hold;
}

uint32 NowSeconds() { return static_cast<uint32>(GameTime::GetGameTime().count()); }

// The bot's enthusiasm, made on first use: from what the bot kept (WP60), else seeded at random
BotEnthusiasm& Of(PlayerbotAI* botAI, uint32 nowMs, EnthusiasmValues const& values)
{
    std::unique_ptr<BotEnthusiasm>& own = botAI->enthusiasm;
    if (!own)
    {
        own = std::make_unique<BotEnthusiasm>();
        if (std::optional<PvpKeep::Kept> const kept = FindKept(botAI))
            Restore(*own, *kept, nowMs, NowSeconds(), values);
    }
    Seed(*own, rand32(), nowMs, values);
    return *own;
}

void ReadContext(PlayerbotAI* botAI, Player* bot, BotEnthusiasm& state, uint32 nowMs, EnthusiasmValues const& values)
{
    float aggression = 0.0f;
    float caution = 0.0f;
    float helpfulness = 0.0f;
    float confidence = 0.0f;
    if (std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter()))
    {
        aggression = TraitRules::Unit(*traits, TraitRules::Trait::Aggression);
        caution = TraitRules::Unit(*traits, TraitRules::Trait::Caution);
        // LC.47: the helpfulness trait is gone; the bot's zeal for its faction feeds the term, which keeps its name
        helpfulness = TraitRules::Unit(*traits, TraitRules::Trait::FactionZeal);
        confidence = TraitRules::Unit(*traits, TraitRules::Trait::Confidence);
    }
    state.killers = PvpKeep::Live(state.killers, NowSeconds());
    NewTraits(state, aggression, caution, helpfulness, confidence, nowMs, values);
    state.realMaster = RealMasterOf(botAI).has;
    // From the published view: the group's person may be on another map
    std::optional<GroupPurposeMgr::ViewEntry> const purpose =
        Enabled() && bot->GetGroup() ? GroupPurposeMgr::Instance().PurposeOf(bot) : std::nullopt;
    state.personsGroup = purpose && (purpose->kind == GroupPurposeRules::Kind::Company || purpose->withPerson);
    state.prohibitedZone = sPlayerbotAIConfig.IsPvpProhibited(bot->GetZoneId(), bot->GetAreaId());
}

// The group read once a second: the hold, and with the switch on the flag of the person the bot plays with (WP59)
void ReadGroup(PlayerbotAI* botAI, Player* bot, BotEnthusiasm& state, uint32 nowMs, EnthusiasmValues const& values)
{
    NewGroup(state, GroupHoldAround(bot, values), nowMs, values);
    if (!Enabled())
        return;
    if (state.personFlagged)
        Raise(botAI, FlagReason::Company);
    else
        Drop(botAI, FlagReason::Company);
}

// Takes the bot's choice back once it no longer holds (WP59, DropsWilling)
void CheckWilling(PlayerbotAI* botAI, BotEnthusiasm const& state, uint32 nowMs, EnthusiasmValues const& values,
                  DropFacts facts = {})
{
    if (!HasReason(Reasons(botAI), FlagReason::Willing))
        return;
    facts.company = InCompany(state);
    facts.value = ValueAt(state, nowMs, values);
    facts.line = state.line;
    if (DropsWilling(facts))
        Drop(botAI, FlagReason::Willing);
}

// Whether the picture shows an enemy player, flagged or not. A full array that left an enemy or a neutral out cannot
// say that there is none
bool ShowsEnemyPlayer(AwarenessRules::Picture const& picture)
{
    using AwarenessRules::Side;
    if (picture.leftOut[static_cast<std::size_t>(Side::Enemy)] ||
        picture.leftOut[static_cast<std::size_t>(Side::Neither)])
        return true;
    return std::any_of(picture.units.begin(), picture.units.begin() + picture.count,
                       [](AwarenessRules::Seen const& seen)
                       { return seen.type == AwarenessRules::UnitType::Player && seen.side != Side::Ally; });
}

// Whether the bot goes for its group's dungeon or elite goal: the purpose it serves, the one it is on its way to join,
// or a stop of the group's route that lists only for the party
bool ForGroupGoal(PlayerbotAI* botAI, Player* bot)
{
    using GroupPurposeRules::Kind;
    auto const asksGroup = [](Kind kind) { return kind == Kind::Dungeon || kind == Kind::EliteQuest; };
    NewRpgInfo::RpgData const& data = botAI->rpgInfo.data;
    if (auto const* const quest = std::get_if<NewRpgInfo::DoQuest>(&data); quest && quest->order.order.party)
        return true;
    auto const* const join = std::get_if<NewRpgInfo::DoJoin>(&data);
    if (!join && !bot->GetGroup())
        return false;
    std::shared_ptr<GroupPurposeMgr::View const> const view = GroupPurposeMgr::Instance().CurrentView();
    if (std::optional<GroupPurposeMgr::ViewEntry> const own = GroupPurposeMgr::PurposeIn(*view, bot);
        own && asksGroup(own->kind))
        return true;
    auto const asked = join ? view->byAsker.find(join->asker) : view->byAsker.end();
    return asked != view->byAsker.end() && asksGroup(asked->second.kind);
}

// The living players within balanceYards: LocalBalance over the bot, its side and the enemies it sees, and its allies
// (StandsWith)
struct Around
{
    float balance = EVEN_BALANCE;
    uint32 allies = 0;
    uint32 own = 0;  // the players of each side that the balance counted, the bot included
    uint32 foes = 0;
};

// The lists are the thread's, kept between calls
Around LookAround(PlayerbotAI* botAI, Player* bot, EnthusiasmValues const& values)
{
    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "WorldPvp balance")
                                                    : nullptr);
    thread_local std::vector<Player*> players;
    thread_local std::vector<BalanceEntry> entries;
    players.clear();
    entries.clear();
    Acore::AnyPlayerInObjectRangeCheck check(bot, values.balanceYards, true, true);
    // The picture's players while it holds everyone near (VW4), else the search
    AwarenessRules::Picture const* const picture = Awareness::OpenWorldPicture(botAI);
    if (picture && AwarenessRules::HoldsEveryone(*picture) && values.balanceYards <= AwarenessRules::PICTURE_YARDS)
    {
        for (std::size_t i = 0; i < picture->count; ++i)
        {
            AwarenessRules::Seen const& seen = picture->units[i];
            Player* const player = seen.type == AwarenessRules::UnitType::Player
                                       ? ObjectAccessor::GetPlayer(*bot, ObjectGuid(seen.guid))
                                       : nullptr;
            if (player && check(player))
                players.push_back(player);
        }
    }
    else
    {
        Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(bot, players, check);
        Cell::VisitObjects(bot, searcher, values.balanceYards);
    }
    Around around;
    uint32 const level = bot->GetLevel();
    entries.push_back({true, Colour::Yellow, bot->GetHealthPct() / 100.0f});
    ++around.own;
    for (Player* const player : players)
    {
        if (player == bot)
            continue;
        bool const ownSide = player->GetTeamId() == bot->GetTeamId();
        if (!ownSide && !bot->CanSeeOrDetect(player))
            continue;
        Colour const colour = ColourOf(level, player->GetLevel());
        entries.push_back({ownSide, colour, player->GetHealthPct() / 100.0f});
        ++(ownSide ? around.own : around.foes);
        if (ownSide && Enabled() &&
            StandsWith(colour, bot->GetExactDist(player), player->IsPvP(), bot->IsInSameGroupWith(player), values))
            ++around.allies;
    }
    around.balance = LocalBalance(entries, level, values);
    return around;
}

// The pet's react state, as the pet command sets it (SetPetStanceAction): the creature's and the one its bar shows
void SetPetReact(Pet* pet, ReactStates react)
{
    pet->SetReactState(react);
    if (CharmInfo* const charmInfo = pet->GetCharmInfo())
        charmInfo->SetPlayerReactState(react);
}

// The leave's pet step (WP38a): the pet stops and follows, passive until the disengaged edge, so a defensive pet does
// not answer a later hit and fight on after both sides have left (wp-leave run 3: a hunter's pet on a mage 30 s after
// both had left). A passive pet defends nobody: an attacked bot flees (FleesNow)
void SetPetPassive(PlayerbotAI* botAI, Player* bot, BotEnthusiasm& state)
{
    if (Pet* const pet = bot->GetPet())
    {
        SavePetReact(state, static_cast<uint8_t>(pet->GetReactState()));
        SetPetReact(pet, REACT_PASSIVE);
    }
    botAI->PetFollow();
}

// The leave's guardian step (WP38a-5, DismissedAtLeave): the bot's guardians and its fire totem are unsummoned
// (gathered first: the unsummon takes them out of m_Controlled)
void DismissGuardians(Player* bot)
{
    std::vector<Creature*> guardians;
    for (Unit* const controlled : bot->m_Controlled)
    {
        Creature* const creature = controlled ? controlled->ToCreature() : nullptr;
        if (creature && DismissedAtLeave(creature->IsGuardian(), creature->IsPet(),
                                         creature->GetGUID() == bot->m_SummonSlot[SUMMON_SLOT_TOTEM_FIRE]))
            guardians.push_back(creature);
    }
    for (Creature* const guardian : guardians)
        guardian->DespawnOrUnsummon();
}

// On the disengaged edge: the bot's pet gets its react state back if it is still passive. Not by guid: a pet that was
// unsummoned and summoned again meanwhile comes back passive under a new guid (Pet saves its react state), and a new
// one is held passive (PetStaysBack); a pet whose stance somebody ordered meanwhile stays as it is
void RestorePet(Player* bot, uint8_t react)
{
    Pet* const pet = react != NO_PET_REACT ? bot->GetPet() : nullptr;
    if (pet && pet->HasReactState(REACT_PASSIVE))
        SetPetReact(pet, static_cast<ReactStates>(react));
}

// The engaged row on the rising edge (world-log.md): the value there, and the pvptest tag
void RecordEngaged(Player* bot, bool onSight, BotEnthusiasm const& state, uint32 nowMs, EnthusiasmValues const& values)
{
    if (!WorldLog::Active())
        return;
    EventLog::Emit(bot, EventLog::EventType::PvpEnthusiasm, SOURCE_ENGAGED,
                   static_cast<uint32>(std::lround(std::max(0.0, ValueAt(state, nowMs, values)))), onSight ? 1 : 0);
}

// The engaged edge (its row on the rising one), the context when due, the group hold when due (cheap: most bots have no
// group), and the balance and (while engaged) who attacks the bot and what its pet attacks when due while the bot is
// engaged or could enter
// (`force`: all of it now, for the command)
// The disengaged row on the falling edge: the value there and the whole seconds engaged; no row for a forced fighter
void RecordDisengaged(Player* bot, bool onSight, BotEnthusiasm const& state, uint32 startMs, uint32 nowMs,
                      EnthusiasmValues const& values)
{
    if (!WorldLog::Active() || onSight)
        return;
    EventLog::Emit(bot, EventLog::EventType::PvpEnthusiasm, SOURCE_DISENGAGED,
                   static_cast<uint32>(std::lround(std::max(0.0, ValueAt(state, nowMs, values)))),
                   static_cast<int64>(std::lround(static_cast<uint32>(nowMs - startMs) / 1000.0)));
}

void Refresh(PlayerbotAI* botAI, Player* bot, BotEnthusiasm& state, uint32 nowMs, EnthusiasmValues const& values,
             bool force)
{
    // Observe resets engagedMs on every edge: keep the rising time for the falling edge's row
    uint32 const startMs = state.engagedMs;
    bool const left = state.left;
    bool const onSight = TestConstraints::OnSight(botAI->testConstraints);
    if (Observe(state, EngagedNow(botAI, bot), nowMs, values))
    {
        if (state.engaged)
            RecordEngaged(bot, onSight, state, nowMs, values);
        else
        {
            RecordDisengaged(bot, onSight, state, startMs, nowMs, values);
            RestorePet(bot, RestoredPetReact(state));
            SaveKept(botAI);
            NoteFightOver(botAI, left);
        }
    }
    if (force || ContextDue(state, nowMs))
        ReadContext(botAI, bot, state, nowMs, values);
    if (force || GroupDue(state, nowMs))
        ReadGroup(botAI, bot, state, nowMs, values);
    if (force || (BalanceDue(state, nowMs) && (state.engaged || !SkipsScan(state, nowMs, values))))
    {
        Around const around = LookAround(botAI, bot, values);
        NewBalance(state, around.balance, GraveyardYards(bot) <= values.graveyardYards, nowMs, values);
        state.allies = around.allies;
        state.balanceOwn = around.own;
        state.balanceFoes = around.foes;
        state.attacked = state.engaged && AttackersOf(bot).count != 0;
    }
    CheckWilling(botAI, state, nowMs, values);
}

// The rules' reads (ScanSkipped, MayEnter, NoteEntering; WP39) refresh the state they read: made and seeded on first
// use, then Refresh (cheap when nothing is due; PerfMonitor "WorldPvp balance" when the balance is)
BotEnthusiasm& Fresh(PlayerbotAI* botAI, uint32 nowMs, EnthusiasmValues const& values)
{
    BotEnthusiasm& state = Of(botAI, nowMs, values);
    Refresh(botAI, botAI->GetBot(), state, nowMs, values, false);
    return state;
}

// The player whom `unit` attacks (its victim, or that pet's owner), nullptr for none
Player* AttackedBy(Unit* unit)
{
    Unit* const victim = unit->GetVictim();
    return victim ? victim->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
}

// Whether `unit`, or `side`, the player it belongs to, is in combat with `guid`. Only the enemy's combat references are
// read (it is on the bot's map): group members may be on another map's thread, so they are named by guid
bool Fights(Unit* unit, Player* side, Map const* map, ObjectGuid guid)
{
    return guid && (unit->GetCombatManager().IsInCombatWith(guid) ||
                    (side != unit && side->FindMap() == map && side->GetCombatManager().IsInCombatWith(guid)));
}

bool FightsGroup(Unit* unit, Player* side, Map const* map, Group const* group)
{
    if (!group)
        return false;
    Group::MemberSlotList const& members = group->GetMemberSlots();
    return std::any_of(members.begin(), members.end(),
                       [&](Group::MemberSlot const& slot) { return Fights(unit, side, map, slot.guid); });
}

// Whether this creature keeps a town of the bot's side against the enemy's. Its PvP flag, which its faction gives it,
// says that it defends the place: the guard flag is missing on most towns' defenders (Honor Hold, Thrallmar,
// Southshore)
bool KeepsTown(Creature const* creature, Player const* bot, Player const* enemy)
{
    if (!creature || !creature->IsAlive() || !creature->IsPvP() || creature->IsControlledByPlayer())
        return false;
    FactionTemplateEntry const* const faction = creature->GetFactionTemplateEntry();
    auto const maskOf = [](Player const* player)
    { return player->GetTeamId() == TEAM_ALLIANCE ? FACTION_MASK_ALLIANCE : FACTION_MASK_HORDE; };
    return faction && DefendsSide(faction->friendlyMask, faction->hostileMask, maskOf(bot), maskOf(enemy));
}

// Whether the bot would defend a town of its side against this enemy (WP.36): it stands in a town, whose defenders say
// whose it is (the area's team is 0 for nearly every town), and the enemy attacks a player of its faction or a defender
bool DefendsTown(PlayerbotAI* botAI, Player* bot, Player* enemy, bool faction)
{
    AreaTableEntry const* const area = sAreaTableStore.LookupEntry(bot->GetAreaId());
    if (!area || !(area->flags & AREA_FLAG_TOWN))
        return false;
    Unit const* const victim = enemy->GetVictim();
    if (victim && KeepsTown(victim->ToCreature(), bot, enemy))
        return true;
    AwarenessRules::Picture const* const picture = faction ? Awareness::OpenWorldPicture(botAI) : nullptr;
    return picture &&
           std::any_of(picture->units.begin(), picture->units.begin() + picture->count,
                       [&](AwarenessRules::Seen const& seen)
                       {
                           return seen.type == AwarenessRules::UnitType::Creature &&
                                  KeepsTown(ObjectAccessor::GetCreature(*bot, ObjectGuid(seen.guid)), bot, enemy);
                       });
}

// The bans, the join threshold and the check for one enemy, from what the bot sees of it now: whether its victim is
// a player of the bot's faction, of its group or its real master. With the switch on a start needs the bot's own
// choice, and a bot in a person's group starts none (WP59)
Entering Evaluate(PlayerbotAI* botAI, Player* bot, BotEnthusiasm const& state, Player* enemy, uint32 nowMs,
                  EnthusiasmValues const& values)
{
    Entering entering;
    // WP35: no new pick while the bot fights (its combat engine runs): that engine has no action that attacks an
    // enemy player the bot does not fight yet, so such a pick lapsed unattacked and came back every PICK_MS. An open
    // pick holds (MayEnter and NoteEntering ask IsPick first); whoever attacks the bot reaches it by its combat
    // references
    if (botAI->GetState() == BOT_STATE_COMBAT)
        return entering;
    // One it has no way to is left alone for a while
    if (NoWay::IsLeft(state.noWay, enemy->GetGUID().GetRawValue(), nowMs))
        return entering;
    Colour const colour = ColourOf(bot->GetLevel(), enemy->GetLevel());
    Player* const victimPlayer = AttackedBy(enemy);
    bool const faction = victimPlayer && victimPlayer->GetTeamId() == bot->GetTeamId();
    Group* const group = bot->GetGroup();
    bool const groupAttacked = faction && group && victimPlayer != bot && victimPlayer->GetGroup() == group;
    bool const choice = Enabled();
    bool const company = choice && InCompany(state);
    // A person's fight is joined also when the person began it and the enemy attacks nobody (yet, or it only casts)
    entering.facts =
        FactsFor(state, colour, faction, groupAttacked || (company && FightsGroup(enemy, enemy, bot->GetMap(), group)),
                 enemy->GetGUID().GetCounter(), NowSeconds());
    entering.facts.defendsTown = entering.facts.nearGraveyard && DefendsTown(botAI, bot, enemy, faction);

    BanFacts ban;
    ban.colour = colour;
    ban.targetAttacksFaction = faction;
    ban.prohibitedZone = state.prohibitedZone;
    ban.onTransport = bot->GetTransport() != nullptr;
    ban.inInstance = bot->GetMap()->Instanceable();
    ban.realMaster = state.realMaster;
    Player* const master = state.realMaster ? RealMasterOf(botAI).master : nullptr;
    ban.mastersFight = MastersFight(state.realMaster, victimPlayer ? victimPlayer->GetGUID().GetRawValue() : 0,
                                    master ? master->GetGUID().GetRawValue() : 0);
    ban.starts = !FightOngoing(entering.facts);
    ban.company = company;
    ban.unwilling = choice && !ChoseToFight(Reasons(botAI), state.atObjective);
    entering.ban = Banned(ban);
    if (entering.ban == BanReason::None)
        Judge(entering, state, nowMs, choice, values);
    return entering;
}

// The entering row: fight_start (reason enthusiasm) or fight_join (faction_attacked, group_attacked) with the value,
// the join threshold, the colour, the terms applied, the balance used and the players it counted (`heads`: 100 for each
// of the bot's side, itself included, and 1 for each enemy; a row has no sixth place)
void RecordEntering(Player* bot, BotEnthusiasm const& state, Entering const& entering, EnthusiasmValues const& values,
                    uint32 targetCounter)
{
    if (!WorldLog::Active())
        return;

    bool const joining = FightOngoing(entering.facts);
    WorldLogFormat::Alternatives alternatives{WorldLogFormat::Alternative{"join", entering.join}};
    alternatives.Add({"colour", static_cast<float>(entering.facts.colour)});
    alternatives.Add({"terms", static_cast<float>(JoinTerms(entering.facts, values))});
    alternatives.Add({"balance", entering.facts.balance});
    alternatives.Add({"heads", static_cast<float>(100 * state.balanceOwn + std::min(state.balanceFoes, 99u))});
    char const* const reason = !joining                            ? REASON_ENTHUSIASM
                               : entering.facts.targetAttacksGroup ? REASON_GROUP
                                                                   : REASON_FACTION;
    WorldLog::Decision(
        bot, joining ? WorldLogFormat::DecisionKind::FightJoin : WorldLogFormat::DecisionKind::FightStart,
        joining ? CHOICE_JOIN : CHOICE_START, reason, static_cast<float>(entering.value), alternatives, targetCounter);
}

// The leaving row: fight_leave, reason fled or resumed, the value, the flee threshold used, its terms (1: the group
// hold applied, 2: it was losing, 8: with allies; its chances: 4 a way out ready, 16 it got away as they stood, 32
// outnumbered; 64: none, its wait was over), the enemy players attacking the bot, and its own health and the nearest
// one's
void RecordLeave(Player* bot, BotEnthusiasm const& state, double value, float threshold, FightCourse const& course,
                 bool chance)
{
    if (!WorldLog::Active())
        return;
    WorldLogFormat::Alternatives alternatives{WorldLogFormat::Alternative{"flee", threshold}};
    bool const losing = threshold > state.fleeNow;
    uint32 const terms = (state.groupEngaged ? 1 : 0) | (losing ? 2 : 0) | (course.wayOut ? 4 : 0) |
                         (course.allies ? 8 : 0) | (course.getsAway ? 16 : 0) | (Outnumbered(course) ? 32 : 0) |
                         (chance ? 0 : 64);
    alternatives.Add({"terms", static_cast<float>(terms)});
    alternatives.Add({"attackers", static_cast<float>(course.attackers)});
    alternatives.Add({"own", 100.0f * course.ownHealth});
    alternatives.Add({"foe", course.attackers ? 100.0f * course.foeHealth : 0.0f});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::FightLeave, CHOICE_LEAVE,
                       course.attackers ? REASON_FLED : REASON_RESUMED, static_cast<float>(value), alternatives, 0);
}

// Whether `unit` of the player `side` attacks the bot from where it can harm it. One that is as far away as a flight
// goes and does not shoot attacks nobody: the bot would walk back to it and flee again
bool Attacks(Unit* unit, Player* side, Player* bot)
{
    bool const close =
        bot->GetExactDist2d(unit) < static_cast<float>(sPlayerbotAIConfig.Flee.EscapeYards) || ShootsAt(unit, bot);
    return close && (Threatens(unit, bot) || (side != unit && Threatens(side, bot)));
}

// The bot leaves the enemy alone for want of a way: its pick on him ends, and the row. `stoodMs`: how long it tried
void LeaveNoWay(Player* bot, BotEnthusiasm& state, Player* enemy, uint32 stoodMs, uint32 nowMs)
{
    uint64 const guid = enemy->GetGUID().GetRawValue();
    NoWay::Leave(state.noWay, guid, nowMs);
    if (state.pickGuid == guid)
        state.pickGuid = 0;
    if (!WorldLog::Active())
        return;
    WorldLogFormat::Alternatives alternatives{
        WorldLogFormat::Alternative{"tried", static_cast<float>(stoodMs) / IN_MILLISECONDS}};
    alternatives.Add({"height", enemy->GetPositionZ() - bot->GetPositionZ()});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, CHOICE_PVP_LEFT, REASON_NO_WAY,
                       bot->GetExactDist2d(enemy), alternatives, enemy->GetGUID().GetCounter());
}

FightCourse CourseOf(Player* bot, BotEnthusiasm const& state)
{
    Attackers const attackers = AttackersOf(bot);
    FightCourse course;
    course.ownHealth = bot->GetHealthPct() / 100.0f;
    course.foeHealth = attackers.nearest ? attackers.nearest->GetHealthPct() / 100.0f : 0.0f;
    course.attackers = attackers.count;
    course.allies = state.allies;
    return course;
}

// Whether the bot gets away from every enemy player and pet it sees attacking it (FleeRules::GetsAway); true when
// nobody does. A walk over the bot's PvP combat references, asked only below the flee threshold
bool GetsAway(Player* bot)
{
    constexpr auto CONTACT = HinderRules::Pursuer::Contact;
    FleeRules::Leaver const leaver{bot->HasUnitState(UNIT_STATE_CONTROLLED | UNIT_STATE_ROOT),
                                   bot->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED)};
    for (auto const& [guid, reference] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Unit* const unit = reference->GetOther(bot);
        Player* const enemy = unit && !unit->IsTotem() ? unit->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        if (!enemy || !unit->IsAlive() || enemy->GetTeamId() == bot->GetTeamId() || unit->GetMap() != bot->GetMap() ||
            Duels(bot, enemy))
            continue;
        bool const shoots = ShootsAt(unit, bot);
        if ((!shoots && !Threatens(unit, bot)) || !bot->CanSeeOrDetect(unit))
            continue;
        FleeRules::Pursuer pursuer;
        pursuer.yards = bot->GetExactDist2d(unit);
        // A shaman who does not swing shoots between two of his casts too
        bool const casts = unit->HasUnitState(UNIT_STATE_CASTING) ||
                           (enemy->getClass() == CLASS_SHAMAN && !unit->HasUnitState(UNIT_STATE_MELEE_ATTACKING));
        pursuer.atHand = !shoots && (unit != enemy || HinderRules::PursuerOf(enemy->getClass(), enemy->IsInFeralForm(),
                                                                             casts) == CONTACT);
        pursuer.helpless = unit->HasUnitState(UNIT_STATE_STUNNED | UNIT_STATE_CONFUSED | UNIT_STATE_FLEEING);
        pursuer.rooted = unit->HasUnitState(UNIT_STATE_ROOT);
        pursuer.slowed = unit->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED);
        if (!FleeRules::GetsAway(pursuer, leaver))
            return false;
    }
    return true;
}

// The leave check (PLAN 3.5, 3.11), after the refresh: once per engaged episode an engaged bot below its flee threshold
// that has a chance to get away, or has waited LEAVE_WAIT_MS for one, leaves in one act (it stops its attack, clears
// its selection and current target, ends its pick, sets its pet passive until the disengaged edge and dismisses its
// guardians) and writes its row; the flight follows by the trigger when it is attacked. Until then it fights on. With
// world PvP off no fight counts as lost, and only getting away as they stand is a chance
void CheckLeave(PlayerbotAI* botAI, Player* bot, BotEnthusiasm& state, uint32 nowMs, EnthusiasmValues const& values)
{
    // Cheap first: the flags, then the value, then the rules. The fight is read only where the losing term could
    // decide, and what chance the bot has only once that would matter
    bool const on = Enabled();
    double const value = state.engaged && !state.left ? ValueAt(state, nowMs, values) : 0.0;
    float threshold = on ? LeaveThreshold(state, 1.0f, values) : state.fleeNow;
    FightCourse course;
    bool chance = false;
    bool wants = Leaves(state, value, bot->IsAlive(), true, threshold);
    if (wants)
    {
        course = CourseOf(bot, state);
        course.getsAway = true;
        // One drained is below its plain threshold however the fight goes
        auto const holds = [&]
        {
            return MustLeave(value, state.fleeNow) ? state.fleeNow
                                                   : LeaveThreshold(state, LosingShare(course, values), values);
        };
        wants = MustLeave(value, holds()) && StartsByRules(botAI);
        if (wants)
        {
            course.getsAway = GetsAway(bot);
            course.wayOut = on && FlightTools::Ready(botAI);
            chance = on ? HasChance(course) : course.getsAway;
            threshold = holds();
            wants = MustLeave(value, threshold);
        }
    }
    if (!LeavesNow(state, wants, chance, nowMs))
        return;
    CheckWilling(botAI, state, nowMs, values, {.leavesFight = true});
    SettleLeave(state, value, nowMs);
    MarkLeft(state, course.attackers != 0, nowMs);
    NoteLeavesFight(botAI);
    DropFightTarget(botAI, bot);
    SetPetPassive(botAI, bot, state);
    DismissGuardians(bot);
    RecordLeave(bot, state, value, threshold, course, chance);
}

// The enemy player attacking the bot now, the nearest of them; guid 0 for none
OpenedOnRules::Opener OpenerOf(Player* bot, BotEnthusiasm const& state, uint32 nowMs)
{
    Player const* opener = nullptr;
    for (auto const& [guid, reference] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        Player* const enemy = reference->GetOther(bot)->ToPlayer();
        if (!enemy || !enemy->IsAlive() || enemy->GetTeamId() == bot->GetTeamId() || enemy->GetMap() != bot->GetMap() ||
            (!Threatens(enemy, bot) && !ShootsAt(enemy, bot)))
            continue;
        if (!opener || bot->GetExactDistSq(enemy) < bot->GetExactDistSq(opener))
            opener = enemy;
    }
    if (!opener)
        return {};
    auto const hurts = [](Player const* player)
    {
        return HinderRules::PursuerOf(player->getClass(), player->IsInFeralForm(),
                                      player->HasUnitState(UNIT_STATE_CASTING));
    };
    uint64 const guid = opener->GetGUID().GetRawValue();
    // A pick made while the bot looks who it was is its answer to him
    OpenedOnRules::State const& opened = state.opened;
    bool const answers =
        opened.phase == OpenedOnRules::Phase::Looks && static_cast<int32>(state.pickMs - opened.sinceMs) >= 0;
    return {guid, IsPick(state, guid, nowMs) && !answers, OpenedOnRules::AimOf(hurts(bot), hurts(opener))};
}

// The moment the bot is opened on, once an update of its fight; at an end without an answer its fight_answer row
void CheckOpened(Player* bot, BotEnthusiasm& state, uint32 nowMs)
{
    OpenedOnRules::State& opened = state.opened;
    bool const looks = opened.phase == OpenedOnRules::Phase::None || opened.phase == OpenedOnRules::Phase::Looks;
    // Past it only the fight's end counts
    if (!state.engaged ? opened.phase == OpenedOnRules::Phase::None : opened.phase == OpenedOnRules::Phase::Past)
        return;
    OpenedOnRules::Opener const opener = state.engaged && looks ? OpenerOf(bot, state, nowMs) : OpenedOnRules::Opener();
    Player* by = opened.by ? ObjectAccessor::GetPlayer(*bot, ObjectGuid(opened.by)) : nullptr;
    OpenedOnRules::Edge const edge =
        OpenedOnRules::Update(opened, state.engaged, opener, by && by->IsAlive(), bot->GetHealthPct(), nowMs);
    if (edge != OpenedOnRules::Edge::Ends || !WorldLog::Active())
        return;
    WorldLogFormat::Alternatives alternatives;
    if (by)
    {
        alternatives.Add({"class", static_cast<float>(by->getClass())});
        alternatives.Add({"levels", static_cast<float>(by->GetLevel()) - static_cast<float>(bot->GetLevel())});
    }
    alternatives.Add({"lost", std::max(0.0f, opened.healthPct - bot->GetHealthPct())});
    alternatives.Add({"aim", static_cast<float>(opened.aim)});
    uint32 const lastedMs = nowMs - opened.sinceMs;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::FightAnswer, "none",
                       lastedMs >= OpenedOnRules::PHASE_MS ? "no_tool" : "over", static_cast<float>(lastedMs),
                       alternatives, by ? by->GetGUID().GetCounter() : 0);
}

// A plain threshold of the command and the death row: a yellow target, nobody of the bot's side attacked, no
// graveyard row unless asked, the cached balance
float PlainJoin(BotEnthusiasm const& state, bool faction, bool group, bool graveyard, Colour colour,
                EnthusiasmValues const& values)
{
    JoinFacts facts = FactsFor(state, colour, faction, group);
    facts.nearGraveyard = graveyard;
    return JoinThreshold(facts, values);
}

// One one-off edit on a bot that starts by the rules, with its row(s), and its save; `killer`: who killed the bot, in a
// death edit
void EditOne(Player* player, EditCause cause, uint32 nowMs, EnthusiasmValues const& values, Player* killer = nullptr)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(player);
    if (!botAI || (!botAI->enthusiasm && !StartsByRules(botAI)))
        return;

    BotEnthusiasm& state = Of(botAI, nowMs, values);
    if (ContextDue(state, nowMs))
        ReadContext(botAI, player, state, nowMs, values);
    double const before = EditBy(state, cause, nowMs, values);
    double const after = ValueAt(state, nowMs, values);
    CheckWilling(botAI, state, nowMs, values, {.killedByPlayer = cause == EditCause::Death});
    if (killer)
        NoteKiller(state, killer->GetGUID().GetCounter(), NowSeconds(), values);
    SaveKept(botAI);
    EventLog::Emit(player, EventLog::EventType::PvpEnthusiasm, Word(cause), static_cast<uint32>(std::lround(before)),
                   static_cast<int64>(std::lround(after)));
    if (cause == EditCause::Death)
        EventLog::Emit(player, EventLog::EventType::PvpEnthusiasm, SOURCE_DEATH_JOIN, 0,
                       static_cast<int64>(
                           std::lround(PlainJoin(state, false, false, state.nearGraveyard, Colour::Yellow, values))));
}

// The PvP-kill edits (the killed player's map thread): the victim's death and the victim's group members' group death
void NoteEnthusiasmDeath(Player* killer, Player* killed)
{
    if (!killer || !killed || killer == killed)
        return;
    uint32 const nowMs = getMSTime();
    EnthusiasmValues const& values = Values();
    EditOne(killed, EditCause::Death, nowMs, values, killer);
    // Only members within the victim's reach: a member elsewhere may be another thread's
    Group* const group = killed->GetGroup();
    if (!group)
        return;
    for (GroupReference* reference = group->GetFirstMember(); reference; reference = reference->next())
    {
        Player* const member = reference->GetSource();
        if (member && member != killed && member != killer && ReachRule::InReach(killed, member) &&
            member->IsWithinDist(killed, values.groupDeathYards))
            EditOne(member, EditCause::GroupDeath, nowMs, values);
    }
}

// A death there drains the willingness; one in a match, Wintergrasp's war too, does not
bool DiedInOpenWorld(Player const* killed)
{
    Map const* const map = killed->GetMap();
    return map && !map->Instanceable() && !SidePlans::InMatch(killed);
}

class WorldPvpPlayerScript : public PlayerScript
{
public:
    WorldPvpPlayerScript()
        : PlayerScript("WorldPvpPlayerScript", {PLAYERHOOK_ON_PVP_KILL, PLAYERHOOK_ON_PLAYER_KILLED_BY_CREATURE})
    {
    }

    // The player's map thread
    void OnPlayerPVPKill(Player* killer, Player* killed) override
    {
        if (!killer || !killed || !DiedInOpenWorld(killed))
            return;
        PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "WorldPvp hooks")
                                                        : nullptr);
        NoteEnthusiasmDeath(killer, killed);
    }

    // The player's map thread; a killing blow by a player's pet, totem or guardian counts for its owner. The core
    // calls this hook instead of OnPlayerPVPKill when the killer is a creature, so no death is counted twice
    void OnPlayerKilledByCreature(Creature* killer, Player* killed) override
    {
        Player* const owner = killer ? killer->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        if (!owner || !killed || owner == killed || !DiedInOpenWorld(killed))
            return;
        PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "WorldPvp hooks")
                                                        : nullptr);
        NoteEnthusiasmDeath(owner, killed);
    }
};
}  // namespace

RealMasterFacts RealMasterOf(PlayerbotAI* botAI)
{
    if (!botAI)
        return RealMasterFacts();
    if (botAI->HasGameClientMaster())
        return {true, botAI->GetMaster()};
    if (!TestConstraints::HasRealMaster(botAI->testConstraints))
        return RealMasterFacts();
    Player* const bot = botAI->GetBot();
    Player* master = botAI->GetMaster();
    if (!master || master == bot)
        master = botAI->GetGroupLeader();
    return {true, master != bot ? master : nullptr};
}

bool StartsByRules(PlayerbotAI* botAI) { return StartsByRules(PlaceOf(botAI)); }

bool MayTake(PlayerbotAI* botAI, Unit* unit)
{
    // A pet or charm is on its player's side
    Player* const side = unit->GetCharmerOrOwnerPlayerOrPlayerItself();
    if (!side)
        return true;
    Player* const bot = botAI->GetBot();
    Map const* const map = bot->GetMap();
    TakeFacts facts;
    facts.pvpRealm = sWorld->IsPvPRealm();
    facts.openWorld = map && !map->Instanceable();
    facts.battleground = SidePlans::InMatch(bot);
    facts.duel = bot->duel && bot->duel->Opponent == side;
    if (MayTakePlayer(facts))
        return true;
    ChoiceFacts choice;
    choice.on = Enabled() && StartsByRules(botAI);
    if (choice.on)
    {
        choice.willing = ChoseToFight(Reasons(botAI), botAI->enthusiasm && botAI->enthusiasm->atObjective);
        choice.entered = IsEnteredTarget(botAI, side);
        Player const* victim = AttackedBy(unit);
        if (!victim && side != unit && side->FindMap() == map)
            victim = AttackedBy(side);
        choice.attacksFaction = victim && victim->GetTeamId() == bot->GetTeamId();
        choice.pet = side != unit;
    }
    facts.chosen = Chosen(choice);
    facts.fightsBot = Fights(unit, side, map, bot->GetGUID()) || Fights(unit, side, map, bot->GetPetGUID());
    if (MayTakePlayer(facts))
        return true;
    Player const* const master = botAI->GetMaster();
    facts.fightsGroup =
        (master && Fights(unit, side, map, master->GetGUID())) || FightsGroup(unit, side, map, bot->GetGroup());
    return MayTakePlayer(facts);
}

bool Reaches(Player* bot, Unit const* enemy)
{
    return InReach(bot->GetPositionZ() - enemy->GetPositionZ(),
                   [bot, enemy]() { return Steering::SeesToAct(bot, enemy); });
}

bool ScanSkipped(PlayerbotAI* botAI)
{
    uint32 const nowMs = getMSTime();
    EnthusiasmValues const& values = Values();
    return SkipsScan(Fresh(botAI, nowMs, values), nowMs, values);
}

bool MayEnter(PlayerbotAI* botAI, Unit* unit, char const* refusal)
{
    Player* const bot = botAI->GetBot();
    Player* const enemy = unit->ToPlayer();
    if (!enemy || refusal || !enemy->IsAlive() || enemy->GetTeamId() == bot->GetTeamId())
        return false;
    uint32 const nowMs = getMSTime();
    EnthusiasmValues const& values = Values();
    BotEnthusiasm const& state = Fresh(botAI, nowMs, values);
    return ReadsEnter(state, enemy->GetGUID().GetRawValue(), nowMs,
                      [&]()
                      {
                          if (!bot->IsWithinDist(enemy, static_cast<float>(sPlayerbotAIConfig.WorldPvp.ScanYards)))
                              return Entering();
                          return Evaluate(botAI, bot, state, enemy, nowMs, values);
                      });
}

bool WouldJoin(PlayerbotAI* botAI, Player* enemy)
{
    Player* const bot = botAI->GetBot();
    Player* const victim = AttackedBy(enemy);
    if (!victim || victim->GetTeamId() != bot->GetTeamId())
        return false;
    uint32 const nowMs = getMSTime();
    Entering const entering = Evaluate(botAI, bot, ReadEnthusiasm(botAI, nowMs), enemy, nowMs, Values());
    return entering.enters && FightOngoing(entering.facts);
}

bool NoteEntering(PlayerbotAI* botAI, Player* enemy, std::function<bool()> const& findsWay)
{
    uint32 const nowMs = getMSTime();
    EnthusiasmValues const& values = Values();
    BotEnthusiasm& state = Fresh(botAI, nowMs, values);
    Player* const bot = botAI->GetBot();
    PickNote const note = NotePick(
        state, enemy->GetGUID().GetRawValue(), nowMs, values,
        [&]()
        {
            Entering entering = Evaluate(botAI, bot, state, enemy, nowMs, values);
            // The one path search, last: a refusal keeps the enemy out of the next checks (Evaluate)
            bool const aloft = bot->IsFlying() || bot->IsFalling() || Steering::UnderUncharted(bot) ||
                               bot->GetTransport() || enemy->IsFalling();
            if (entering.enters &&
                NoWay::AsksWay(!PlayerbotAI::IsRanged(bot), bot->GetDistance(enemy), botAI->GetRange("spell"), aloft) &&
                !findsWay())
            {
                LeaveNoWay(bot, state, enemy, 0, nowMs);
                entering.enters = false;
            }
            return entering;
        });
    if (note.opened)
        RecordEntering(bot, state, note.entering, values, enemy->GetGUID().GetCounter());
    // The start's cost (WP34), with its row: the value before and after
    if (note.charged)
    {
        EventLog::Emit(bot, EventLog::EventType::PvpEnthusiasm, Word(EditCause::Start),
                       static_cast<uint32>(std::lround(note.before)),
                       static_cast<int64>(std::lround(ValueAt(state, nowMs, values))));
        SaveKept(botAI);
    }
    return note.enters;
}

void NoteNoWay(PlayerbotAI* botAI, Unit* target)
{
    Player* const bot = botAI->GetBot();
    Player* const enemy = target->ToPlayer();
    if (!enemy || enemy->GetTeamId() == bot->GetTeamId() || !StartsByRules(botAI))
        return;
    uint32 const nowMs = getMSTime();
    BotEnthusiasm& state = Of(botAI, nowMs, Values());
    // Whoever attacks the bot is its business still: it answers or leaves by its enthusiasm
    if (state.realMaster || !NoWay::Refused(state.noWay, enemy->GetGUID().GetRawValue(), nowMs) ||
        Attacks(enemy, enemy, bot))
        return;
    LeaveNoWay(bot, state, enemy, NoWay::GIVE_UP_MS, nowMs);
    botAI->PetFollow();
}

bool IsEnteredTarget(PlayerbotAI* botAI, Unit* unit)
{
    BotEnthusiasm const* const state = botAI && unit ? botAI->enthusiasm.get() : nullptr;
    return state && IsPick(*state, unit->GetGUID().GetRawValue(), getMSTime());
}

void NoteEngaged(PlayerbotAI* botAI, Player* bot, uint32 nowMs)
{
    // A forced fighter's edges are tracked too (TracksEngaged): its engaged row carries the pvptest tag
    if (!botAI->enthusiasm && (!EngagedNow(botAI, bot) || !TracksEngaged(PlaceOf(botAI))))
        return;
    EnthusiasmValues const& values = Values();
    BotEnthusiasm& state = Of(botAI, nowMs, values);
    Refresh(botAI, bot, state, nowMs, values, false);
    CheckOpened(bot, state, nowMs);
    CheckLeave(botAI, bot, state, nowMs, values);
}

void NoteEpisode(PlayerbotAI* botAI, Player* bot, uint32 nowMs)
{
    // An open moment of being opened on wants its fight's end too, whoever saw the disengaged edge first
    if (!bot->GetCombatManager().GetPvPCombatRefs().empty() ||
        (botAI->enthusiasm &&
         (botAI->enthusiasm->engaged || botAI->enthusiasm->opened.phase != OpenedOnRules::Phase::None)))
        NoteEngaged(botAI, bot, nowMs);
    // After the engaged edge (a death passes it too; no enthusiasm needed); the value lookup only at the edge
    bool const episode =
        !bot->GetCombatManager().GetPvPCombatRefs().empty() || (botAI->enthusiasm && botAI->enthusiasm->engaged);
    if (FleeRules::EpisodeFell(botAI->pvpEpisode, episode))
        FleeRules::EpisodeEnd(botAI->GetAiObjectContext()->GetValue<FleeRules::Flight&>("flee flight")->Get());
}

void NoteObjective(PlayerbotAI* botAI, bool atObjective)
{
    // The end of a visit counts with the switch off too: it may have gone off meanwhile
    if (atObjective ? !Enabled() : !botAI->enthusiasm)
        return;
    EnthusiasmValues const& values = EnthusiasmConfigValues();
    SetObjective(Of(botAI, getMSTime(), values), atObjective, values);
}

void NoteSetOut(PlayerbotAI* botAI, bool setsOut, bool afterDanger)
{
    Player* const bot = botAI->GetBot();
    if (!Enabled() || !bot || !bot->IsInWorld() || HasReason(Reasons(botAI), FlagReason::Willing) ||
        !StartsByRules(botAI))
        return;
    uint32 const nowMs = getMSTime();
    EnthusiasmValues const& values = Values();
    BotEnthusiasm& state = Of(botAI, nowMs, values);
    // Read now, not at their cadence: the group may have changed with the status
    ReadContext(botAI, bot, state, nowMs, values);
    ReadGroup(botAI, bot, state, nowMs, values);
    RaiseFacts facts;
    facts.setsOut = setsOut;
    facts.afterDanger = afterDanger;
    facts.alive = bot->IsAlive();
    facts.inCombat = bot->IsInCombat();
    facts.prohibitedZone = state.prohibitedZone;
    facts.company = InCompany(state) || state.realMaster;
    facts.groupGoal = ForGroupGoal(botAI, bot);
    facts.value = ValueAt(state, nowMs, values);
    facts.line = state.line;
    facts.margin = values.flagMargin;
    if (!RaisesWilling(facts))
        return;
    // The one costly fact, asked last
    facts.enemyInView = EnemyPlayerNear(botAI, bot);
    if (!RaisesWilling(facts))
        return;
    NewView(state, false, nowMs, values);
    Raise(botAI, FlagReason::Willing);
}

void NoteChoice(PlayerbotAI* botAI, Player* bot, uint32 nowMs)
{
    BotEnthusiasm const* const own = botAI->enthusiasm.get();
    AwarenessRules::Picture const* const picture = Awareness::OpenWorldPicture(botAI);
    bool const newView = picture && (!own || !own->viewKnown || own->viewMs != picture->builtMs);
    // Also once more after the bot left the person's group
    bool const grouped = bot->GetGroup() || (own && own->personHere);
    bool const groupDue = grouped && (!own || GroupDue(*own, nowMs));
    if (!newView && !groupDue)
        return;
    EnthusiasmValues const& values = Values();
    BotEnthusiasm& state = Of(botAI, nowMs, values);
    if (newView)
    {
        state.viewKnown = true;
        state.viewMs = picture->builtMs;
        NewView(state, ShowsEnemyPlayer(*picture), nowMs, values);
    }
    if (groupDue)
    {
        ReadGroup(botAI, bot, state, nowMs, values);
        CheckWilling(botAI, state, nowMs, values);
    }
}

ChoiceNumbers ReadChoice(PlayerbotAI* botAI)
{
    uint32 const nowMs = getMSTime();
    EnthusiasmValues const& values = Values();
    BotEnthusiasm& state = Of(botAI, nowMs, values);
    if (ContextDue(state, nowMs))
        ReadContext(botAI, botAI->GetBot(), state, nowMs, values);
    return {ValueAt(state, nowMs, values), state.line, state.restored};
}

BotEnthusiasm const& ReadEnthusiasm(PlayerbotAI* botAI, uint32_t nowMs)
{
    EnthusiasmValues const& values = Values();
    BotEnthusiasm& state = Of(botAI, nowMs, values);
    if (ContextDue(state, nowMs))
        ReadContext(botAI, botAI->GetBot(), state, nowMs, values);
    if (!state.groupKnown && botAI->GetBot()->GetGroup())
        ReadGroup(botAI, botAI->GetBot(), state, nowMs, values);
    return state;
}

bool LeftAlone(PlayerbotAI* botAI, Unit* unit)
{
    BotEnthusiasm const* const state = botAI && unit ? botAI->enthusiasm.get() : nullptr;
    // Cheap first: most bots leave nobody alone; a battleground, arena or PvpTest fight keeps today's targets
    if (!state)
        return false;
    // A pet is on its owner's side; a unit that belongs to no player (a creature) is never left alone
    Player* const side = unit->GetCharmerOrOwnerPlayerOrPlayerItself();
    if (!side)
        return false;
    bool const noWay = LeftForNoWay(*state, side->GetGUID().GetRawValue(), getMSTime());
    if ((!state->left && !noWay) || !StartsByRules(botAI))
        return false;
    bool const attacks = Attacks(unit, side, botAI->GetBot());
    return LeftAloneBy(*state, attacks) || (noWay && !attacks);
}

bool PetStaysBack(PlayerbotAI* botAI, uint8_t react)
{
    return botAI && botAI->enthusiasm && PetStaysBack(*botAI->enthusiasm, react);
}

bool LeavesFlee(PlayerbotAI* botAI)
{
    BotEnthusiasm const* const state = botAI ? botAI->enthusiasm.get() : nullptr;
    return state && FleesNow(*state);
}

OpenedOnRules::Phase OpenedOn(PlayerbotAI* botAI)
{
    return botAI && botAI->enthusiasm ? botAI->enthusiasm->opened.phase : OpenedOnRules::Phase::None;
}

uint32_t SinceOpened(PlayerbotAI* botAI, uint32_t nowMs)
{
    return OpenedOn(botAI) == OpenedOnRules::Phase::Opened ? nowMs - botAI->enthusiasm->opened.sinceMs : 0;
}

float LostSinceOpened(PlayerbotAI* botAI)
{
    return botAI && botAI->enthusiasm ? OpenedOnRules::Lost(botAI->enthusiasm->opened, botAI->GetBot()->GetHealthPct())
                                      : 0.0f;
}

void NoteAnswered(PlayerbotAI* botAI)
{
    if (botAI && botAI->enthusiasm)
        OpenedOnRules::Answered(botAI->enthusiasm->opened);
}

uint32_t SinceHeldOff(PlayerbotAI* botAI, uint32_t nowMs)
{
    return botAI && botAI->heldOffMs ? nowMs - botAI->heldOffMs : std::numeric_limits<uint32_t>::max();
}

void NoteHeldOff(PlayerbotAI* botAI, uint32_t nowMs)
{
    if (botAI)
        botAI->heldOffMs = nowMs;
}

bool HandleEnthusiasmCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    while (!rest.empty() && rest.front() == ' ')
        rest.remove_prefix(1);
    while (!rest.empty() && rest.back() == ' ')
        rest.remove_suffix(1);
    EnthusiasmValues const& values = Values();
    std::optional<double> set;
    bool rise = false;
    if (!rest.empty())
    {
        std::string_view const verb = rest.substr(0, rest.find(' '));
        std::string_view number = verb.size() < rest.size() ? rest.substr(verb.size() + 1) : std::string_view();
        while (!number.empty() && number.front() == ' ')
            number.remove_prefix(1);
        rise = verb == "rise";
        set = rise || verb == "set" ? Acore::StringTo<double>(number) : std::nullopt;
        if (!set || !std::isfinite(*set) || *set < 0.0 || *set > values.max)
        {
            handler->SendErrorMessage("Usage: .playerbots fight enthusiasm <bot> [set|rise <0..{:.0f}>]", values.max);
            return false;
        }
    }

    Player* const bot = botAI->GetBot();
    uint32 const nowMs = getMSTime();
    BotEnthusiasm& state = Of(botAI, nowMs, values);
    Refresh(botAI, bot, state, nowMs, values, true);
    if (set)
    {
        state.state = {*set, nowMs};
        // A set value counts as the one from before any enemy came in view; a risen one does not
        if (rise)
            KeepLowest(state);
        else
            NewView(state, false, nowMs, values);
        SaveKept(botAI);
    }

    std::string const prefix = "FIGHT enthusiasm: " + bot->GetName();
    double const value = ValueAt(state, nowMs, values);
    std::string seed;
    if (!state.seedShown)
    {
        seed = Acore::StringFormat(" seed {:.2f}", state.seed);
        state.seedShown = true;
    }
    handler->PSendSysMessage("{} value {:.2f}{}{}", prefix, value, seed, set ? " set" : "");
    handler->PSendSysMessage("{} flee {:.2f} caution {:.2f}", prefix, state.flee, state.caution);
    handler->PSendSysMessage("{} flee_group {:.2f} group {}", prefix, state.fleeLowest, state.groupEngaged ? 1 : 0);
    handler->PSendSysMessage("{} fleenow {:.2f} enter {:.2f}", prefix, state.fleeNow,
                             EnterFloor(state.fleeNow, values));
    handler->PSendSysMessage("{} join {:.2f} aggression {:.2f}", prefix,
                             PlainJoin(state, false, false, false, Colour::Yellow, values), state.aggression);
    handler->PSendSysMessage("{} join_faction {:.2f} helpfulness {:.2f}", prefix,
                             PlainJoin(state, true, false, false, Colour::Yellow, values), state.helpfulness);
    handler->PSendSysMessage("{} join_group {:.2f}", prefix,
                             PlainJoin(state, true, true, false, Colour::Yellow, values));
    handler->PSendSysMessage("{} join_graveyard {:.2f} near {}", prefix,
                             PlainJoin(state, false, false, true, Colour::Yellow, values), state.nearGraveyard ? 1 : 0);
    handler->PSendSysMessage("{} join_green {:.2f}", prefix,
                             PlainJoin(state, false, false, false, Colour::Green, values));
    // WP59: the fight line and the margin of the bot's own flag, and what a start counts with (-1: nothing yet)
    handler->PSendSysMessage("{} line {:.2f} margin {:.2f} willing {}", prefix, state.line, values.flagMargin,
                             HasReason(Reasons(botAI), FlagReason::Willing) ? 1 : 0);
    handler->PSendSysMessage("{} startvalue {:.2f} company {}", prefix,
                             state.startKnown ? StartValueAt(state, nowMs, values) : -1.0, InCompany(state) ? 1 : 0);
    handler->PSendSysMessage("{} lowest {:.2f} skips {}", prefix, state.lowestJoin,
                             SkipsScan(state, nowMs, values) ? 1 : 0);
    handler->PSendSysMessage("{} balance {:.2f} factor {:.2f} shift {:.2f}", prefix, state.balance, state.factor,
                             state.joinShift);
    handler->PSendSysMessage("{} engaged {} for {} s", prefix, state.engaged ? 1 : 0,
                             state.engaged ? (nowMs - state.engagedMs) / IN_MILLISECONDS : 0);
    handler->PSendSysMessage("{} cost {:.2f}", prefix, values.startCost);
    bool const picked = IsPick(state, state.pickGuid, nowMs);
    handler->PSendSysMessage("{} pick {} left {} s", prefix, picked ? ObjectGuid(state.pickGuid).GetCounter() : 0,
                             picked ? (PICK_MS - (nowMs - state.pickMs)) / IN_MILLISECONDS : 0);
    handler->PSendSysMessage("{} left {} attacked {} attackers {}", prefix, state.left ? 1 : 0, state.attacked ? 1 : 0,
                             AttackersOf(bot).count);
    // Open-world fights VW15: the moment it is opened on (0 none, 1 looks, 2 open, 3 past) and the health lost since
    handler->PSendSysMessage("{} opened {} lost {:.0f}", prefix, static_cast<uint32>(OpenedOn(botAI)),
                             LostSinceOpened(botAI));
    // The master whose fights a bot with a real master joins, 0 for none (a test can tell a vacuous realmaster case)
    Player* const master = state.realMaster ? RealMasterOf(botAI).master : nullptr;
    handler->PSendSysMessage("{} realmaster {} master {}", prefix, state.realMaster ? 1 : 0,
                             master ? master->GetGUID().GetCounter() : 0);
    // The config's base rates as built at the last config load (a test reads the reload through them)
    handler->PSendSysMessage("{} rate {:.2f} depletion {:.2f}", prefix, values.recoveryPerHour,
                             values.depletionPerMinute);
    // What the bot keeps (WP60): the killers it knows, the last one's guid, and whether the value came from the store
    handler->PSendSysMessage("{} killers {} last {} restored {}", prefix, PvpKeep::Count(state.killers, NowSeconds()),
                             PvpKeep::Latest(state.killers, NowSeconds()), state.restored ? 1 : 0);
    return true;
}

std::optional<PvpKeep::Kept> KeptNow(PlayerbotAI* botAI)
{
    BotEnthusiasm const* const state = botAI->enthusiasm.get();
    if (!state)
        return std::nullopt;
    return PvpKeep::Make(ValueAt(*state, getMSTime(), Values()), state->killers, NowSeconds());
}

void StartEnthusiasm(PlayerbotAI* botAI) { Of(botAI, getMSTime(), Values()); }

void PublishConfigValues(WorldPvpConfig const& config)
{
    // The previous copy stays (map threads may hold a reference to it): a reload is rare and a copy a few hundred bytes
    publishedValues.store(new ConfigValues(config), std::memory_order_release);
}

EnthusiasmValues const& EnthusiasmConfigValues() { return Values(); }
}  // namespace WorldPvp

void AddWorldPvpScripts() { new WorldPvp::WorldPvpPlayerScript(); }
