/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "AwarenessInternal.h"
#include "BattlefieldMgr.h"
#include "CellImpl.h"
#include "CombatManager.h"
#include "CombatRecord.h"
#include "CombatTarget.h"
#include "Creature.h"
#include "FightLinkRules.h"
#include "GearLevelRules.h"
#include "Group.h"
#include "HiddenMemory.h"
#include "ItemUsable.h"
#include "ItemUseIndex.h"
#include "Log.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "NewRpgHelpers.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PvpThreat.h"
#include "PvpThreatRules.h"
#include "ReachRule.h"
#include "SmartScriptMgr.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "Timer.h"
#include "UpkeepRules.h"
#include "WaypointMgr.h"
#include "WaypointMovementGenerator.h"
#include "WorldConfig.h"

namespace Awareness
{
// AS28 (S1): per SmartAI creature kind the engine keeps at a spell's range, the longest max range of the harmful spells
// its script casts on an enemy. Written once by LoadCasting before any map runs, read only afterwards

namespace
{
std::unordered_map<std::uint32_t, float> castingReach;

// Tuning value: the strike reach of a creature with mana whose C++ script cannot be read (AS28a: creature bolts of 30
// yd)
constexpr float CASTING_REACH_YARDS = 30.0f;

bool ScriptCast(SmartScriptHolder const& event, std::uint32_t& spellId, std::uint32_t& flags)
{
    if (event.GetActionType() == SMART_ACTION_CAST)
    {
        spellId = event.action.cast.spell;
        flags = event.action.cast.castFlags;
        return true;
    }
    if (event.GetActionType() == SMART_ACTION_CUSTOM_CAST)
    {
        spellId = event.action.castCustom.spell;
        flags = event.action.castCustom.flags;
        return true;
    }
    return false;
}

// The engine's range mode (SmartAI::InitializeAI, SetMainSpell): the first harmful main spell decides, else the first
// harmful combat-move spell; its max range when longer than melee, else 0
float ScriptMainRange(SmartAIEventList const& events)
{
    for (std::uint32_t const wanted :
         {static_cast<std::uint32_t>(SMARTCAST_MAIN_SPELL), static_cast<std::uint32_t>(SMARTCAST_COMBAT_MOVE)})
        for (SmartScriptHolder const& event : events)
        {
            std::uint32_t spellId = 0;
            std::uint32_t flags = 0;
            if (!ScriptCast(event, spellId, flags) || !(flags & wanted))
                continue;
            SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            if (info && info->IsPositive())
                continue;
            float const range = info ? info->GetMaxRange(false) : 0.0f;
            if (range > NOMINAL_MELEE_RANGE)
                return range;
            break;
        }
    return 0.0f;
}

// A script's strike reach: 0 for one the engine does not keep at range, else the longest max range of its harmful
// spells cast on an enemy (its victim, a hostile pick or the event's invoker), at least its main spell's
float ScriptReach(SmartAIEventList const& events)
{
    float reach = ScriptMainRange(events);
    if (!(reach > 0.0f))
        return 0.0f;
    for (SmartScriptHolder const& event : events)
    {
        std::uint32_t spellId = 0;
        std::uint32_t flags = 0;
        std::uint32_t const target = event.GetTargetType();
        if (!ScriptCast(event, spellId, flags) || target < SMART_TARGET_VICTIM || target > SMART_TARGET_ACTION_INVOKER)
            continue;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (info && !info->IsPositive())
            reach = std::max(reach, info->GetMaxRange(false));
    }
    return reach;
}
}  // namespace

void LoadCasting()
{
    std::uint32_t const started = getMSTime();
    castingReach.clear();
    for (auto const& [entry, info] : *sObjectMgr->GetCreatureTemplates())
    {
        if (info.AIName != "SmartAI")
            continue;
        float const reach =
            ScriptReach(sSmartScriptMgr->GetScript(static_cast<std::int32_t>(entry), SMART_SCRIPT_TYPE_CREATURE));
        if (reach > 0.0f)
            castingReach.emplace(entry, reach);
    }
    LOG_INFO("server.loading", ">> Awareness: {} creature kinds keep a spell's range by their scripts, in {} ms",
             castingReach.size(), GetMSTimeDiffToNow(started));
}

Casting CastingOf(Creature const* creature)
{
    Casting casting;
    if (!creature)
        return casting;
    float const distance = std::max(0.0f, creature->m_CombatDistance);
    if (creature->GetAIName() == "SmartAI")
    {
        auto const known = castingReach.find(creature->GetEntry());
        casting.reachYards = std::max(known != castingReach.end() ? known->second : 0.0f, distance);
    }
    else if (creature->GetScriptId() && !(distance > 0.0f))
        casting.reachYards = creature->GetMaxPower(POWER_MANA) > 0 ? CASTING_REACH_YARDS : 0.0f;
    else
        casting.reachYards = distance;
    casting.casts = casting.reachYards > 0.0f;
    return casting;
}

// AT5a: the engine's signs that a unit cannot act (AwarenessRules::EnemyState). Rooted counts only for a creature that
// fights in melee and stands out of the bot's reach; a creature's flight picture (MotionOf) does not tell fleeing
std::uint16_t StatesOf(Player* bot, Unit* unit)
{
    using AwarenessRules::EnemyState;
    using AwarenessRules::StateBit;
    std::uint16_t states = 0;
    if (unit->HasUnitState(UNIT_STATE_FLEEING))
        states |= StateBit(EnemyState::Fleeing);
    switch (unit->GetMotionMaster()->GetCurrentMovementGeneratorType())
    {
        case FLEEING_MOTION_TYPE:
            states |= StateBit(EnemyState::FearMotion);
            break;
        case TIMED_FLEEING_MOTION_TYPE:
            states |= StateBit(EnemyState::TimedFlight);
            break;
        case ASSISTANCE_MOTION_TYPE:
        case ASSISTANCE_DISTRACT_MOTION_TYPE:
            states |= StateBit(EnemyState::SeeksHelp);
            break;
        default:
            break;
    }
    if (unit->HasUnitState(UNIT_STATE_STUNNED) || unit->HasAuraType(SPELL_AURA_MOD_STUN))
        states |= StateBit(EnemyState::Stunned);
    if (unit->HasUnitState(UNIT_STATE_CONFUSED) || unit->HasAuraType(SPELL_AURA_MOD_CONFUSE))
        states |= StateBit(EnemyState::Confused);
    if (unit->HasAuraType(SPELL_AURA_MOD_FEAR))
        states |= StateBit(EnemyState::Feared);
    Creature const* creature = unit->ToCreature();
    if (creature && !unit->IsControlledByPlayer() &&
        (unit->HasUnitState(UNIT_STATE_ROOT) || unit->HasAuraType(SPELL_AURA_MOD_ROOT)) &&
        !unit->IsWithinMeleeRange(bot) && !CastingOf(creature).casts)
        states |= StateBit(EnemyState::RootedAway);
    // AX7c: Hex, by the one test of a held enemy (CombatTarget::ReadControl)
    if (CombatTarget::CappedHoldOn(unit))
        states |= StateBit(EnemyState::Hexed);
    return states;
}

// Totals since the server started; relaxed, they only count
std::atomic<std::uint64_t> reads{0};
std::atomic<std::uint64_t> fills{0};
std::atomic<std::uint64_t> fillsFull{0};
std::atomic<std::uint64_t> fillsAttackerLeftOut{0};
std::atomic<std::uint64_t> fillMicros{0};

namespace
{
// The tickperf window's start; read and written only by the world-thread console
std::uint64_t meterReads = 0;
std::uint64_t meterFills = 0;
std::uint64_t meterMicros = 0;
}  // namespace

std::size_t SideIndex(Side side) { return static_cast<std::size_t>(side); }

namespace
{
Rank RankOfTemplateRank(std::uint32_t rank)
{
    switch (rank)
    {
        case CREATURE_ELITE_ELITE:
            return Rank::Elite;
        case CREATURE_ELITE_RAREELITE:
        case CREATURE_ELITE_RARE:
            return Rank::Rare;
        case CREATURE_ELITE_WORLDBOSS:
            return Rank::Boss;
        default:
            return Rank::Normal;
    }
}
}  // namespace

Rank RankOf(Creature const* creature)
{
    return creature->IsDungeonBoss() ? Rank::Boss : RankOfTemplateRank(creature->GetCreatureTemplate()->rank);
}

namespace
{
Role RoleOf(Player* bot)
{
    if (PlayerbotAI::IsTank(bot))
        return Role::Tank;
    if (PlayerbotAI::IsHeal(bot))
        return Role::Healer;
    return PlayerbotAI::IsRanged(bot) ? Role::Ranged : Role::Melee;
}
}  // namespace

// A creature's kind of movement is its current generator (a pause keeps it); `generator` is unused for the others
Motion MotionOf(Unit const* unit, bool byGenerator, MovementGeneratorType generator)
{
    if (!byGenerator)
        return unit->isMoving() ? Motion::Other : Motion::Standing;
    switch (generator)
    {
        case IDLE_MOTION_TYPE:
            return Motion::Standing;
        case RANDOM_MOTION_TYPE:
        case ANIMAL_RANDOM_MOTION_TYPE:
            return Motion::Wandering;
        case WAYPOINT_MOTION_TYPE:
        case ESCORT_MOTION_TYPE:
        case FORMATION_MOTION_TYPE:
            return Motion::Path;
        case HOME_MOTION_TYPE:
            return Motion::Home;
        case CHASE_MOTION_TYPE:
            return Motion::Chasing;
        default:
            return Motion::Other;
    }
}

// AW50 (INTERFACE.md §3.2): a creature on a waypoint path counts along its route ahead. The engine's route (the
// path of its waypoint generator, read as known danger reads it, AW.17): the node it walks to now and the ones after
// it in order, up to PATH_AHEAD_SECONDS at the spline's speed, or its walk speed while it waits at a node. No route for
// a path the waypoint store does not hold or whose last reached node names another path (a script's own path)
void RouteAhead(Creature* creature, Movement::MoveSpline const* spline, AwarenessRules::Seen& seen)
{
    auto* generator = dynamic_cast<WaypointMovementGenerator<Creature>*>(creature->GetMotionMaster()->top());
    WaypointPath const* path = generator ? sWaypointMgr->GetPath(creature->GetWaypointPath()) : nullptr;
    if (!path || path->Nodes.empty() || generator->GetCurrentNode() >= path->Nodes.size())
        return;
    std::uint32_t const reachedPath = creature->GetCurrentWaypointInfo().second;
    if (reachedPath && reachedPath != path->Id)
        return;
    bool const moving = spline && spline->Initialized() && !spline->Finalized();
    float const speed = moving ? spline->Velocity() : creature->GetSpeed(MOVE_WALK);
    // One node more than the points kept: the node walked to may be the creature's place
    constexpr std::size_t NODES = AwarenessRules::PATH_AHEAD_POINTS + 1;
    float xs[NODES];
    float ys[NODES];
    float zs[NODES];
    std::size_t const count = std::min(NODES, path->Nodes.size());
    for (std::size_t i = 0; i < count; ++i)
    {
        WaypointNode const& node = path->Nodes[(generator->GetCurrentNode() + i) % path->Nodes.size()];
        xs[i] = node.X;
        ys[i] = node.Y;
        zs[i] = node.Z;
    }
    seen.aheadSpeed = speed;
    AwarenessRules::SetRouteAhead(seen, xs, ys, count, AwarenessRules::PATH_AHEAD_SECONDS * speed, zs);
}

namespace
{
// The unit is the bot, a member of its group or a unit one of them owns: the bot knows whom it is in PvP combat with
bool OfBotsSide(Player* bot, Unit const* unit)
{
    Player const* const owner = unit->GetCharmerOrOwnerPlayerOrPlayerItself();
    Group const* const group = bot->GetGroup();
    return owner && (owner == bot || (group && group->IsMember(owner->GetGUID())));
}

// A player or a player's unit within the bot's reach that lives and that the unit may attack
bool IsFoeOf(Player* bot, Unit* unit, Unit* other)
{
    return other && ReachRule::InReach(bot, other) && other->IsControlledByPlayer() && other->IsAlive() &&
           unit->IsValidAttackTarget(other);
}
}  // namespace

// The foe a player's harmful cast (or its wand or automatic shots) is aimed at, nullptr for none. The spell's own
// target, not the selection: the two differ when the caster selects somebody else during the cast
Unit* CastsAt(Player* bot, Unit* unit)
{
    if (!unit->IsPlayer())
        return nullptr;
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL, CURRENT_AUTOREPEAT_SPELL})
    {
        Spell const* const spell = unit->GetCurrentSpell(type);
        if (!spell || spell->IsTriggered() || !spell->GetSpellInfo() || spell->GetSpellInfo()->IsPositive())
            continue;
        ObjectGuid const guid = spell->m_targets.GetUnitTargetGUID();
        Unit* const target = guid ? ObjectAccessor::GetUnit(*unit, guid) : nullptr;
        if (IsFoeOf(bot, unit, target))
            return target;
    }
    return nullptr;
}

namespace
{
// Whether the bot can know that the two are in PvP combat: one of them is of its side. A fight with the bot's pet is
// one with the bot, and the other way round
bool KnownReference(Player* bot, Unit* unit, Unit* other)
{
    if (!OfBotsSide(bot, unit) && !OfBotsSide(bot, other))
        return false;
    if (unit->IsInCombatWith(other))
        return true;
    return other->GetCharmerOrOwnerPlayerOrPlayerItself() == bot &&
           (unit->IsInCombatWith(bot) || (bot->GetPet() && unit->IsInCombatWith(bot->GetPet())));
}
}  // namespace

// Whom the unit fights (FightLinkRules::FightsWhom), 0 for nobody
std::uint64_t FightsGuidOf(Player* bot, Unit* unit)
{
    Unit const* const victim = unit->GetVictim();
    FightLinkRules::LinkFacts facts;
    facts.victim = victim ? victim->GetGUID().GetRawValue() : 0;
    facts.player = unit->IsPlayer();
    if (!facts.player)
        return FightLinkRules::FightsWhom(facts);
    facts.inCombat = unit->IsInCombat();
    if (Unit const* const target = CastsAt(bot, unit))
        facts.castsAt = target->GetGUID().GetRawValue();
    ObjectGuid const selected = unit->GetTarget();
    if (!facts.castsAt && facts.inCombat && selected && selected.GetRawValue() != facts.victim)
    {
        Unit* const other = ObjectAccessor::GetUnit(*unit, selected);
        facts.selected = selected.GetRawValue();
        facts.selectedIsFoe = IsFoeOf(bot, unit, other);
        facts.reference = facts.selectedIsFoe && KnownReference(bot, unit, other);
    }
    return FightLinkRules::FightsWhom(facts);
}

// AS.59: the side's pet, the bot's living pet that stays (a hunter's pet, a warlock's demon, a lasting ghoul or water
// elemental); a timed summon, a guardian, a totem or a charmed unit is not. O(1)
Pet* SidePet(Player* bot)
{
    Pet* pet = bot->GetPet();
    return pet && pet->IsAlive() && !pet->isTemporarySummoned() ? pet : nullptr;
}

// Its maximum health over the side's (the bot's plus its own); 0 with no pet
float PetShareOf(Player* bot, Pet const* pet)
{
    if (!pet)
        return 0.0f;
    double const own = static_cast<double>(bot->GetMaxHealth());
    double const its = static_cast<double>(pet->GetMaxHealth());
    return own + its > 0.0 ? static_cast<float>(its / (own + its)) : 0.0f;
}

// The open fight's pet's health in percent; 0 when it died or went, or the fight opened with none
float FightPetPct(Player* bot, Store const& store)
{
    if (!store.fightPetGuid)
        return 0.0f;
    Pet* pet = bot->GetPet();
    return pet && pet->IsAlive() && pet->GetGUID().GetRawValue() == store.fightPetGuid ? pet->GetHealthPct() : 0.0f;
}

// The side's pet as Self and FightInput read it: the open fight's pet while a fight is open, else the living pet now
void FillSide(Player* bot, Store const* store, float& petShare, float& petPct)
{
    if (store && store->fightOpen)
    {
        petShare = store->fightPetShare;
        petPct = FightPetPct(bot, *store);
        return;
    }
    Pet const* pet = SidePet(bot);
    petShare = PetShareOf(bot, pet);
    petPct = pet ? pet->GetHealthPct() : 0.0f;
}

GearLevelRules::Worn WornBy(Player* bot)
{
    GearLevelRules::Worn worn;
    worn.titanGrip = bot->HasAura(49152);  // SPELL_TITAN_GRIP
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        if (!item)
            continue;
        GearLevelRules::Slot& out = worn.slots[slot];
        out.present = true;
        out.itemLevel = item->GetTemplate()->ItemLevel;
        out.broken = item->IsBroken();
        out.twoHand = item->GetTemplate()->InventoryType == INVTYPE_2HWEAPON;
    }
    return worn;
}

// AU23b, AX15: the gear's factor and the sickness's. A real player's (no worn set) is the sickness's alone
double ConditionFactorOf(Player* bot, GearLevelRules::Worn const& worn)
{
    std::uint8_t weaponSlot = GearLevelRules::SLOT_END;
    if (GearLevelRules::AnyBroken(worn))
    {
        Role const role = RoleOf(bot);
        weaponSlot = GearLevelRules::WeaponSlotOf(role == Role::Tank || role == Role::Melee, bot->getClass());
    }
    return GearLevelRules::ConditionFactor(worn, weaponSlot, bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS));
}

// AU23b (AU.25): the worth the bot fights with (Self::worth): the learned one, its start before the store exists, times
// its condition factor
double GearedWorth(Store const* store, double gear)
{
    return (store ? AwarenessRules::WorthOf(store->worth) : AwarenessRules::WORTH_START) * gear;
}

double WorthNow(PlayerbotAI* botAI)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    return bot ? GearedWorth(botAI->awareness.get(), ConditionFactorOf(bot, WornBy(bot))) : AwarenessRules::WORTH_START;
}

namespace
{
void FillSelf(PlayerbotAI const* botAI, Player* bot, AwarenessRules::Self& self)
{
    self.guid = bot->GetGUID().GetRawValue();
    self.x = bot->GetPositionX();
    self.y = bot->GetPositionY();
    self.z = bot->GetPositionZ();
    LiquidData const& liquid = bot->GetLiquidData();
    self.deepWater =
        liquid.Status != LIQUID_MAP_NO_WATER && AwarenessRules::DeepWater(liquid.Level, liquid.DepthLevel, self.z);
    self.level = bot->GetLevel();
    self.playerClass = bot->getClass();
    self.role = RoleOf(bot);
    self.healthPct = bot->GetHealthPct();
    self.powerPct = bot->GetPowerPct(bot->getPowerType());
    // A player (botAI null, the scene's AT3b) keeps the item level and worth defaults
    GearLevelRules::Worn const worn = botAI ? WornBy(bot) : GearLevelRules::Worn{};
    self.avgItemLevel = static_cast<float>(GearLevelRules::AverageItemLevel(worn));
    self.speed = bot->GetSpeed(MOVE_RUN);  // AT1b: a bot runs to its target, mounted or not
    self.fightsGuid = FightsGuidOf(bot, bot);
    Store const* const own = botAI ? botAI->awareness.get() : nullptr;
    self.worth = GearedWorth(own, ConditionFactorOf(bot, worn));
    FillSide(bot, own, self.petShare, self.petPct);
}

// Where the two sides come to fight each other, and town guards are its fighters: an instance (a battleground among
// them) and a battlefield's zone while its battle is on
bool SidesMeet(Player* bot)
{
    if (bot->GetMap()->Instanceable())
        return true;
    Battlefield* const battlefield = sBattlefieldMgr->GetBattlefieldToZoneId(bot->GetZoneId());
    return battlefield && battlefield->IsWarTime();
}

// Whether a quest of the bot or of its party asks for this creature: named by its entry or by the credit its kill gives
bool QuestsAskFor(Player* bot, Creature const* creature, std::optional<std::vector<std::uint32_t>>& asked)
{
    if (!asked)
    {
        asked.emplace();
        Group const* const group = bot->GetGroup();
        // A raid's quests are not read: forty logs at every look
        if (group && !group->isRaidGroup())
            for (Player* const member : ReachRule::MembersInReach(bot))
                NewRpgHelpers::AddLogCreatures(member, *asked);
        else
            NewRpgHelpers::AddLogCreatures(bot, *asked);
    }
    auto const& credits = creature->GetCreatureTemplate()->KillCredit;
    return std::ranges::any_of(
        *asked, [&](std::uint32_t entry)
        { return entry == creature->GetEntry() || std::ranges::find(credits, entry) != std::ranges::end(credits); });
}

// The picture itself, what Fill and the scene's Snapshot share: the self, the one grid visit, the links and the line
// of sight of the kept units. The bot's AI is const: a scene leaves the bot's memory (HiddenMemory) as it is
void Build(PlayerbotAI const* botAI, Player* bot, Store& store, std::uint32_t nowMs, std::vector<std::uint32_t>* dead)
{
    Picture& picture = store.picture;
    picture = Picture{};
    store.deadSkipped = 0;
    FillSelf(botAI, bot, picture.self);
    Worker worker{bot, bot->GetGroup(), store, dead};
    Cell::VisitObjects(bot, worker, SIGHT_YARDS);
    AwarenessRules::LinkUp(picture);
    // Line of sight only for the kept units: a crowded town pays at most PICTURE_SIZE tests
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Unit* unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(picture.units[i].guid));
        picture.units[i].inSight = unit && bot->IsWithinLOSInMap(unit);
    }
    picture.builtMs = nowMs;
    store.built = true;
}
}  // namespace

bool EnemyFolkOf(Player* bot, Creature const* creature, bool hostile, std::optional<std::vector<std::uint32_t>>& asked)
{
    FactionTemplateEntry const* const faction = creature->GetFactionTemplateEntry();
    if (!hostile || !faction)
        return false;
    std::uint32_t const otherSide = bot->GetTeamId() == TEAM_ALLIANCE ? FACTION_MASK_HORDE : FACTION_MASK_ALLIANCE;
    return AwarenessRules::EnemyFolk(hostile, faction->ourMask, otherSide, SidesMeet(bot),
                                     [&] { return QuestsAskFor(bot, creature, asked); });
}

void Fill(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs, std::vector<std::uint32_t>* dead)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "surroundings", nullptr) : nullptr;
    // Logic cost LH11: the rebuild by who asked, in Asker's order
    static constexpr std::array<char const*, 3> ASKER_ROWS{"awareness picture: engine", "awareness picture: walk",
                                                           "awareness picture: marking"};
    PerfMonitorScope const byAsker(
        PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, ASKER_ROWS[static_cast<std::size_t>(asker)])
                                 : nullptr);
    auto const started = std::chrono::steady_clock::now();

    Build(botAI, bot, store, nowMs, dead);
    for (std::size_t i = 0; botAI && i < store.picture.count; ++i)
        if (store.picture.units[i].type == UnitType::Player)
            if (Unit* const unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(store.picture.units[i].guid)))
                HiddenMemory::Meet(botAI, unit);
    WorldPvp::MarkThreats(botAI, bot, store.picture, nowMs);
    Picture const& picture = store.picture;

    bool full = false;
    for (std::uint16_t const left : picture.leftOut)
        full = full || left > 0;
    if (full)
    {
        fillsFull.fetch_add(1, std::memory_order_relaxed);
        // Whether a unit that fights the bot was left out: only asked when the array was full
        bool attackerOut = false;
        if (bot->IsInCombat())
            for (Unit* attacker : bot->getAttackers())
                attackerOut = attackerOut || AwarenessRules::SlotOf(picture, attacker->GetGUID().GetRawValue()) ==
                                                 AwarenessRules::NOT_IN_PICTURE;
        if (attackerOut)
            fillsAttackerLeftOut.fetch_add(1, std::memory_order_relaxed);
    }

    store.fillUs = static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count());
    fills.fetch_add(1, std::memory_order_relaxed);
    fillMicros.fetch_add(store.fillUs, std::memory_order_relaxed);
    if (pmo)
        pmo->finish();
}

// ghost) and for every `strict` read (the point judgement and the search, AW7), FRESH_OUTSIDE_MS otherwise
Picture const& Read(PlayerbotAI* botAI, bool strict)
{
    std::unique_ptr<Store>& own = botAI->awareness;
    if (!own)
        own = std::make_unique<Store>();
    Store& store = *own;
    reads.fetch_add(1, std::memory_order_relaxed);
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
        return store.picture;
    std::uint32_t const nowMs = getMSTime();
    bool const inFight = strict || bot->IsInCombat() || !bot->IsAlive();
    if (!store.built || !AwarenessRules::IsFresh(getMSTimeDiff(store.picture.builtMs, nowMs), inFight))
        Fill(botAI, bot, store, nowMs);
    return store.picture;
}

std::uint64_t FightsWhom(Player* bot, Unit* unit) { return FightsGuidOf(bot, unit); }

Picture const* OpenWorldPicture(PlayerbotAI* botAI)
{
    Player* const fighter = botAI->GetBot();
    if (fighter && fighter->IsInWorld() && !fighter->GetMap()->Instanceable() &&
        fighter->GetCombatManager().HasPvPCombat())
        return &Read(botAI, false);

    Store const* const store = botAI->awareness.get();
    Player const* const bot = botAI->GetBot();
    if (!store || !store->built || !bot || !bot->IsInWorld() || bot->GetMap()->Instanceable() ||
        !AwarenessRules::IsFresh(getMSTimeDiff(store->picture.builtMs, getMSTime()),
                                 bot->IsInCombat() || !bot->IsAlive()))
        return nullptr;
    return &store->picture;
}

Picture const& Look(PlayerbotAI* botAI) { return Read(botAI, false); }

void Teleported(PlayerbotAI* botAI)
{
    if (!botAI->awareness)
        return;
    Store& store = *botAI->awareness;
    store.built = false;
    // Before the ack: the bot still stands where it was
    Player* const bot = botAI->GetBot();
    bool const elsewhere = bot->IsBeingTeleportedFar();
    float const yards = elsewhere ? 0.0f : bot->GetExactDist(&bot->GetTeleportDest());
    AwarenessRules::TrailAtTeleport(store.trail, elsewhere, yards);
    AwarenessRules::TrailAtTeleport(store.flightTrail, elsewhere, yards);
}

Picture const& LookNow(PlayerbotAI* botAI)
{
    if (botAI->awareness)
        botAI->awareness->built = false;
    return Read(botAI, true);
}

bool OnPath(Creature const* creature)
{
    return MotionOf(creature, true, creature->GetMotionMaster()->GetCurrentMovementGeneratorType()) == Motion::Path;
}

bool Answers(Player const* bot, Creature const* caller, Creature const* callee)
{
    return caller && callee && !caller->IsPet() && !caller->IsCharmed() &&
           AnswersUnsighted(caller, callee, bot, Hidden(bot));
}

void Snapshot(PlayerbotAI const* botAI, Player* subject, Store& into)
{
    if (!subject || !subject->IsInWorld())
    {
        into.picture = Picture{};
        into.built = false;
        return;
    }
    Build(botAI, subject, into, getMSTime(), nullptr);
}

float MealPace(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !bot->GetMaxHealth())
        return 0.0f;
    // Player::RegenerateHealth, once every 2 s; a bonus of its worn items it keeps to itself is left out
    constexpr float TICK_SECONDS = 2.0f;
    constexpr float SITTING = 1.33f;
    float rate = sWorld->getRate(RATE_HEALTH);
    if (sWorld->getBoolConfig(CONFIG_LOW_LEVEL_REGEN_BOOST) && bot->GetLevel() < 15)
        rate *= 2.066f - bot->GetLevel() * 0.066f;
    float const own = bot->OCTRegenHPPerSpirit() * rate * SITTING *
                          bot->GetTotalAuraMultiplier(SPELL_AURA_MOD_HEALTH_REGEN_PERCENT) / TICK_SECONDS +
                      bot->GetTotalAuraModifier(SPELL_AURA_MOD_REGEN) / 5.0f +
                      bot->GetTotalAuraModifier(SPELL_AURA_MOD_HEALTH_REGEN_IN_COMBAT) / TICK_SECONDS;
    float const health = static_cast<float>(bot->GetMaxHealth());
    float best = 0.0f;
    for (ItemUse::UsableEntry const& entry : ItemUse::UsableOf(bot))
    {
        if (entry.kind != ItemUse::Kind::FoodDrink || (entry.sub != static_cast<std::uint8_t>(ItemUse::Sub::Food) &&
                                                       entry.sub != static_cast<std::uint8_t>(ItemUse::Sub::FoodDrink)))
            continue;
        if (ItemUse::Record const* const record = ItemUseIndex::Get().At(entry.record))
            best = std::max(best, ItemUse::HealthPace(*record, health));
    }
    return std::max(0.0f, own / health + best);
}

Rank RankOf(CreatureTemplate const* creatureTemplate)
{
    return creatureTemplate->HasFlagsExtra(CREATURE_FLAG_EXTRA_DUNGEON_BOSS)
               ? Rank::Boss
               : RankOfTemplateRank(creatureTemplate->rank);
}

std::string MeterLine(bool reset)
{
    std::uint64_t const nowReads = reads.load(std::memory_order_relaxed);
    std::uint64_t const nowFills = fills.load(std::memory_order_relaxed);
    std::uint64_t const nowMicros = fillMicros.load(std::memory_order_relaxed);
    std::string line = Acore::StringFormat("AW meter: reads {} rebuilds {} fill_us {}", nowReads - meterReads,
                                           nowFills - meterFills, nowMicros - meterMicros);
    if (reset)
    {
        meterReads = nowReads;
        meterFills = nowFills;
        meterMicros = nowMicros;
    }
    return line;
}
}  // namespace Awareness
