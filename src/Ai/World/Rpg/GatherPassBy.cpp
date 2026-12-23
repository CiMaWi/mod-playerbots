/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GatherPassBy.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "AttackersValue.h"
#include "Awareness.h"
#include "AwarenessRules.h"
#include "BankMailState.h"
#include "Creature.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "GatherLive.h"
#include "GatherNodeMgr.h"
#include "GatherRules.h"
#include "GoalInterface.h"
#include "InventorySlots.h"
#include "Log.h"
#include "LootObjectStack.h"
#include "MoveSpline.h"
#include "NewRpgDoGather.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgSoughtTarget.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "PlannerBotState.h"
#include "PlannerRecipes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "RecipeIndex.h"
#include "SearchBound.h"
#include "SkillPathLive.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "UpkeepRules.h"
#include "WayKillRules.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

namespace GatherPassBy
{
namespace
{
constexpr float RISK_YARDS = 40.0f;  // the hostile creatures this near a target make its place's danger (as WR13b's)
constexpr float THERE_AND_BACK = 2.0f;

using Planner::GoalApply::BotGoals;

// The goals of a persistent bot whose newest plan brought gather rates; null: the bot is not gated
BotGoals* RatedGoals(PlayerbotAI* botAI)
{
    if (!botAI->KeepsPossessions())
        return nullptr;
    BotGoals* goals = botAI->planner.goals.get();
    return goals && goals->gatherRates ? goals : nullptr;
}

Gather::Gatherer GathererOf(Player* bot, Materials::Rates const& rates)
{
    Gather::Gatherer gatherer;
    for (uint16 const skill : {SKILL_HERBALISM, SKILL_MINING, SKILL_SKINNING})
        gatherer.skills.push_back({skill, bot->GetSkillValue(skill), bot->GetMaxSkillValue(skill)});
    gatherer.rates = rates;
    gatherer.rates.runSpeed = bot->GetSpeed(MOVE_RUN);
    gatherer.server = sGatherNodeMgr.Rates();
    return gatherer;
}

// The yields at the bot's prices: what its skill path pays, a vendor's price and a listing's proceeds (WA7a)
std::vector<Gather::Yield> YieldsOf(std::vector<GatherYield> const* yields, SkillPath::Path const* path)
{
    std::vector<Gather::Yield> priced;
    if (!yields)
        return priced;
    Market::View const market = Planner::MarketView();
    priced.reserve(yields->size());
    for (GatherYield const& yield : *yields)
    {
        SkillPath::Material const* material = path ? SkillPath::MaterialOf(*path, yield.item) : nullptr;
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(yield.item);
        priced.push_back({yield.item, yield.perCast, material ? material->copperEach : 0u,
                          proto ? proto->SellPrice : 0u, Planner::MarketProceeds(market, yield.item)});
    }
    return priced;
}

// The live danger at a target: the hostile creatures within RISK_YARDS of it, the strongest one's level above the
// bot's (a mean let a few low creatures around hide a strong one beside the node) and their elite share (the bot's
// nearest hostile npcs, no search of its own: a value computed at each read, so the list is never older than the look;
// it holds the creatures within sight distance of the bot and in its line of sight, PW17); hostilesSeen: their number
Materials::PlaceRisk LiveRisk(PlayerbotAI* botAI, Player* bot, WorldObject const* at, uint16& hostilesSeen)
{
    Materials::PlaceRisk risk;
    uint32 hostiles = 0;
    uint32 elites = 0;
    uint32 strongest = 0;
    GuidVector const npcs = botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest hostile npcs")->Get();
    for (ObjectGuid const guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit || unit == at || !unit->IsAlive() || !unit->IsHostileTo(bot) || at->GetExactDist(unit) > RISK_YARDS)
            continue;
        ++hostiles;
        strongest = std::max<uint32>(strongest, unit->GetLevel());
        if (Creature* creature = unit->ToCreature(); creature && creature->isElite())
            ++elites;
    }
    hostilesSeen = static_cast<uint16>(std::min<uint32>(hostiles, std::numeric_limits<uint16>::max()));
    if (!hostiles)
        return risk;
    risk.levelsAbove = std::max(static_cast<float>(strongest) - static_cast<float>(bot->GetLevel()), 0.0f);
    risk.eliteShare = static_cast<float>(elites) / static_cast<float>(hostiles);
    return risk;
}

// The yards a target adds to the bot's way: to it and on to where the bot moves, less the way it goes; a bot that
// stands goes there and back. wayExtra: the yards the way on foot to it has over the straight distance (PY21b)
float DetourYards(Player* bot, WorldObject const* target, float wayExtra = 0.0f)
{
    float const there = bot->GetExactDist(target) + wayExtra;
    if (bot->movespline && !bot->movespline->Finalized())
    {
        G3D::Vector3 const end = bot->movespline->FinalDestination();
        float const direct = bot->GetExactDist(end.x, end.y, end.z);
        float const after = target->GetExactDist(end.x, end.y, end.z);
        return std::max(there + after - direct, 0.0f);
    }
    return there * THERE_AND_BACK;
}

// The walked yards to a node, searched within the travel walk's bound; none where there is no such way (PY21b)
std::optional<float> WalkYards(Player* bot, GameObject const* go, float straight)
{
    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Gather::Way") : nullptr);
    return NewRpgInternal::BoundedWalk(bot, {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
                                       {go->GetPositionX(), go->GetPositionY(), go->GetPositionZ()},
                                       Acore::CornerPath::CostBound(straight));
}

// The yield of the most units, the take's main material; null without yields
GatherYield const* MainYield(std::vector<GatherYield> const* yields)
{
    GatherYield const* main = nullptr;
    if (yields)
        for (GatherYield const& yield : *yields)
            if (!main || yield.perCast > main->perCast)
                main = &yield;
    return main;
}

// The bags for a single take of these yields (economy EC5, DECISIONS EC.11): the free general slots; without one,
// whether the main yield stores anyway (onto a held stack, or into a bag of its own kind); without either, what full
// bags may push out (the loot's make-room rule, read at most every PUSH_OUT_MEMO_MS; none without goals)
Gather::Room RoomOf(PlayerbotAI* botAI, BotGoals* goals, std::vector<GatherYield> const* yields)
{
    Player* bot = botAI->GetBot();
    Gather::Room room;
    room.freeSlots = WorldTravel::FreeGeneralSlots(bot);
    if (room.freeSlots)
        return room;
    if (GatherYield const* main = MainYield(yields))
    {
        ItemPosCountVec dest;
        room.stacks = bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, main->item, 1) == EQUIP_ERR_OK;
    }
    if (room.stacks || !goals)
        return room;
    Gather::PushOutMemo& memo = goals->passes.pushOut;
    uint32 const now = getMSTime();
    if (!memo.known || getMSTimeDiff(memo.atMs, now) >= Gather::PUSH_OUT_MEMO_MS)
    {
        LootRoom::PushOutOf(botAI, memo.value);
        memo.atMs = now;
        memo.known = true;
    }
    room.pushOut = memo.value;
    return room;
}

// hostiles: the hostile creatures seen near the corpse (LiveRisk, PW17)
Gather::Hide HideOf(PlayerbotAI* botAI, Player* bot, BotGoals const& goals, Creature* creature, uint16& hostiles)
{
    Gather::Hide hide;
    hide.creatureLevel = creature->GetLevel();
    hide.yields = YieldsOf(sGatherNodeMgr.HideYields(creature->GetCreatureTemplate()->SkinLootId), goals.path.get());
    hide.risk = LiveRisk(botAI, bot, creature, hostiles);
    return hide;
}

Gather::Verdict JudgeCorpse(PlayerbotAI* botAI, Player* bot, BotGoals& goals, Creature* creature, bool inCombat,
                            uint16& hostiles)
{
    Gather::Room const room =
        RoomOf(botAI, &goals, sGatherNodeMgr.HideYields(creature->GetCreatureTemplate()->SkinLootId));
    Gather::Hide const hide = HideOf(botAI, bot, goals, creature, hostiles);
    return Gather::JudgeHide(hide, GathererOf(bot, *goals.gatherRates), inCombat, room);
}

// A corpse of the current creature stop's kind (WR20c) is the circuit's: taken without a judgement, written by the
// stop's row, not as a take on the way
bool CircuitCorpse(PlayerbotAI* botAI, Creature const* creature)
{
    auto const* gather = std::get_if<NewRpgInfo::DoGather>(&botAI->rpgInfo.data);
    return gather && gather->creatureEntry && creature->GetEntry() == gather->creatureEntry &&
           (gather->targetGuid.IsEmpty() || gather->targetGuid == creature->GetGUID());
}
// The gathering skill a node's lock asks and the skill it needs, {0, 0} without herbalism or mining. LootObject sets
// its skill only as IsLootPossible finds a requirement the bot meets (QT41), so a node above the bot's skill or with
// no room has none there
std::pair<uint32, uint32> GatherLock(GameObject const* go)
{
    LockEntry const* lock = sLockStore.LookupEntry(go->GetGOInfo()->GetLockId());
    if (!lock)
        return {0, 0};
    for (uint8 i = 0; i < MAX_LOCK_CASE; ++i)
        if (lock->Type[i] == LOCK_KEY_SKILL && lock->Index[i])
        {
            uint32 const skill = SkillByLockType(LockType(lock->Index[i]));
            if (skill == SKILL_HERBALISM || skill == SKILL_MINING)
                return {skill, std::max(1u, lock->Skill[i])};
        }
    return {0, 0};
}

// A take's worth to the bot (EC.11): the node's or the hide's material and the skill point it can give; 0 for a
// target of no herb, ore or hide yields
double TakeWorth(PlayerbotAI* botAI, Player* bot, BotGoals const& goals, ObjectGuid guid)
{
    Gather::Gatherer const gatherer = GathererOf(bot, *goals.gatherRates);
    if (guid.IsGameObject())
    {
        GameObject* go = botAI->GetGameObject(guid);
        auto const [skill, required] = go ? GatherLock(go) : std::pair<uint32, uint32>{0, 0};
        if (!skill)
            return 0.0;
        Gather::Node node;
        node.skill = static_cast<uint16>(skill);
        node.required = required;
        node.yields = YieldsOf(sGatherNodeMgr.NodeYields(go->GetEntry()), goals.path.get());
        return Gather::NodeWorth(node, gatherer);
    }
    Creature* creature = botAI->GetCreature(guid);
    if (!creature)
        return 0.0;
    uint16 hostiles = 0;
    return Gather::HideWorth(HideOf(botAI, bot, goals, creature, hostiles), gatherer);
}
}  // namespace

bool StacksStop(Player* bot, uint32 stop)
{
    if (Gather::IsCreatureStop(stop))
        return false;
    GameObjectData const* spawn = sObjectMgr->GetGameObjectData(stop);
    GatherYield const* main = spawn ? MainYield(sGatherNodeMgr.NodeYields(spawn->id)) : nullptr;
    ItemPosCountVec dest;
    return main && bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, main->item, 1) == EQUIP_ERR_OK;
}

bool HasRoom(PlayerbotAI* botAI, ObjectGuid guid)
{
    if (!botAI->KeepsPossessions())
        return !Gather::NoSlotFree(botAI->GetAiObjectContext()->GetValue<uint8>("bag space")->Get());
    BotGoals* goals = RatedGoals(botAI);
    std::vector<GatherYield> const* yields = nullptr;
    if (guid.IsGameObject())
    {
        if (GameObject* go = botAI->GetGameObject(guid))
            yields = sGatherNodeMgr.NodeYields(go->GetEntry());
    }
    else if (Creature* creature = botAI->GetCreature(guid))
        yields = sGatherNodeMgr.HideYields(creature->GetCreatureTemplate()->SkinLootId);
    Gather::Room const room = RoomOf(botAI, goals, yields);
    // the worth only where it decides: full bags that may push out
    double const worth = room.pushOut.may ? TakeWorth(botAI, botAI->GetBot(), *goals, guid) : 0.0;
    return Gather::TakeRoom(room, worth) != Gather::RoomFor::None;
}

namespace
{
// What the bot does about the target now, before this look's own add to the stack (EC57)
Gather::PassStep StepOf(PlayerbotAI* botAI, ObjectGuid guid)
{
    if (botAI->GetBot()->IsInCombat())
        return Gather::PassStep::Fight;
    AiObjectContext* const context = botAI->GetAiObjectContext();
    LootObjectStack const* const stack = context->GetValue<LootObjectStack*>("available loot")->Get();
    if (stack->IsDeferred(guid))
        return Gather::PassStep::GivenUp;
    if (context->GetValue<LootObject>("loot target")->Get().guid == guid)
        return Gather::PassStep::Fetched;
    return stack->Holds(guid) ? Gather::PassStep::Queued : Gather::PassStep::New;
}

// What became of a target let through; a node on another map than the bot's is taken to stand. A corpse stands unless
// its skin was noted: one that decayed was left
Gather::PassFate FateOf(PlayerbotAI* botAI, Gather::PassEntry const& entry)
{
    ObjectGuid const guid(entry.target);
    bool const node = guid.IsGameObject();
    Player* const bot = botAI->GetBot();
    uint32 const spawnId = entry.last.spawnId;
    uint32 takenAgoMs = 0;
    uint32 const taker = spawnId ? NewRpgDoGatherAction::LastHarvester(
                                       node ? spawnId : spawnId | Gather::CREATURE_STOP,
                                       GetMSTimeDiffToNow(entry.firstLet.ms) + Gather::HARVEST_RUNS_MS, takenAgoMs)
                                 : 0;
    uint32 const lookAgoMs = GetMSTimeDiffToNow(entry.last.ms);
    if (!node)
        return Gather::FateOf(taker, bot->GetGUID().GetCounter(), true, takenAgoMs, lookAgoMs);
    GameObject const* const go = botAI->GetGameObject(guid);
    GameObjectData const* const spawn = spawnId ? sObjectMgr->GetGameObjectData(spawnId) : nullptr;
    bool const stands = go ? go->isSpawned() : spawn && spawn->mapid != bot->GetMapId();
    return Gather::FateOf(taker, bot->GetGUID().GetCounter(), stands, takenAgoMs, lookAgoMs);
}

std::string_view StepWord(Gather::PassStep step)
{
    switch (step)
    {
        case Gather::PassStep::Queued:
            return "queued";
        case Gather::PassStep::Fetched:
            return "fetched";
        case Gather::PassStep::GivenUp:
            return "given_up";
        case Gather::PassStep::Fight:
            return "fight";
        case Gather::PassStep::New:
            break;
    }
    return "one_look";
}

std::string_view LineWord(std::uint16_t skill)
{
    return skill == Gather::HERBALISM ? "herb" : skill == Gather::MINING ? "ore" : "skin";
}

// Economy EC57: a target let through and not taken as it is counted (the status's end, or pushed out of the ring). A
// target that went counts as gone (PassEntry::Settle). One row names the cause: taken_other or gone, never the bot's to
// take; else, untaken, what the bot did about it at its last look
void SettleUntaken(PlayerbotAI* botAI, Gather::PassEntry& entry)
{
    if (!entry.Untaken())
        return;
    Gather::PassFate const fate = FateOf(botAI, entry);
    entry.Settle(fate);
    if (fate == Gather::PassFate::OwnTake || !WorldLog::Active())
        return;
    Player* const bot = botAI->GetBot();
    ObjectGuid const guid(entry.target);
    WorldObject const* const at = botAI->GetWorldObject(guid);
    std::string_view const word = fate == Gather::PassFate::TakenOther ? "taken_other"
                                  : fate == Gather::PassFate::Gone     ? "gone"
                                                                       : StepWord(entry.last.step);
    using namespace Professions;
    // Value the bot's yards to it now (-1: it is gone); the word with the seconds since the last look, its line with
    // its entry, the seconds since it was first let through, the yards then and the nearest at a look; ref the spawn
    // (0: none)
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession, ChoiceWord(Choice::Skip),
                       ReasonWord(Reason::Untaken), at ? bot->GetExactDist(at) : -1.0f,
                       {{word, static_cast<float>(GetMSTimeDiffToNow(entry.last.ms)) / IN_MILLISECONDS},
                        {LineWord(entry.skill), static_cast<float>(guid.GetEntry())},
                        {"let", static_cast<float>(GetMSTimeDiffToNow(entry.firstLet.ms)) / IN_MILLISECONDS},
                        {"first", entry.firstLet.yards},
                        {"nearest", entry.nearestYards}},
                       entry.last.spawnId);
}

// A judgement of a new target pushes the ring's oldest out: it is settled as it is counted then
void SettlePushedOut(PlayerbotAI* botAI, BotGoals& goals, ObjectGuid guid)
{
    if (Gather::PassEntry* const entry = goals.passes.PushedOut(guid.GetRawValue()))
        SettleUntaken(botAI, *entry);
}

// Passes::Judge with the look itself (EC57)
Gather::PassEntry const& JudgeSeen(PlayerbotAI* botAI, BotGoals& goals, ObjectGuid guid, Gather::Verdict const& verdict,
                                   float detourYards, std::uint16_t skill, std::uint32_t freeSlots = 0,
                                   std::uint16_t hostiles = 0)
{
    SettlePushedOut(botAI, goals, guid);
    GameObject* const go = guid.IsGameObject() ? botAI->GetGameObject(guid) : nullptr;
    Creature* const creature = guid.IsGameObject() ? nullptr : botAI->GetCreature(guid);
    WorldObject const* const at = go ? static_cast<WorldObject const*>(go) : creature;
    Gather::PassLook const look{std::max<uint32>(getMSTime(), 1), at ? botAI->GetBot()->GetExactDist(at) : 0.0f,
                                StepOf(botAI, guid),
                                go         ? go->GetSpawnId()
                                : creature ? creature->GetSpawnId()
                                           : 0};
    return goals.passes.Judge(guid.GetRawValue(), verdict, detourYards, skill, freeSlots, hostiles, look);
}

// WPC29d: a target of a held gathering skill the stack leaves is counted: above the skill, or no room for its single
// take (HasRoom: nothing could be pushed out, economy EC5); one left for another cause (no tool, height) counts
// nothing. True when it counted
bool CountRefused(PlayerbotAI* botAI, BotGoals& goals, ObjectGuid guid, uint16 skill, uint32 required)
{
    Player* bot = botAI->GetBot();
    uint16 const held = skill ? bot->GetSkillValue(skill) : 0;
    if (held && held < required)
    {
        JudgeSeen(botAI, goals, guid, {false, Gather::PassCause::AboveSkill, 0.0}, 0.0f, skill);
        return true;
    }
    if (!held || HasRoom(botAI, guid))
        return false;
    // the bag's free slots only for the line's first no-room judgement, the one the line keeps
    std::size_t const line = Gather::PassLine(skill);
    bool const first = line < Gather::PASS_LINES && goals.passes.counted.lines[line].noRoomFree < 0;
    JudgeSeen(botAI, goals, guid, {false, Gather::PassCause::NoRoom, 0.0}, 0.0f, skill,
              first ? bot->GetFreeInventorySpace() : 0);
    return true;
}

// A corpse another skinned first (the engine opens its skin loot, then removes the corpse): a race lost, not a hide the
// bot left, so its entry let through and not taken is judged again as not the bot's (no cause, not let through), which
// counts nothing (economy EC7)
void ForgetSkinnedByOther(PlayerbotAI* botAI, BotGoals& goals, Creature const* creature)
{
    if (creature->loot.loot_type != LOOT_SKINNING)
        return;
    std::uint64_t const target = creature->GetGUID().GetRawValue();
    for (Gather::PassEntry const& entry : goals.passes.ring)
        if (entry.target == target)
        {
            if (entry.admitted && !entry.taken)
                JudgeSeen(botAI, goals, creature->GetGUID(), Gather::Verdict{}, 0.0f, Gather::SKINNING);
            return;
        }
}

// The skinning cast's tool by the engine's rule (a knife's tool category), the one the planner asks too (EC7)
bool HoldsSkinningTool(Player* bot)
{
    uint32 const tool = Planner::GatherToolCategory(SKILL_SKINNING);
    return !tool || bot->HasItemTotemCategory(tool);
}
}  // namespace

bool Admit(PlayerbotAI* botAI, ObjectGuid guid, float& reach, LootObject const* known)
{
    reach = 0.0f;
    BotGoals* goals = RatedGoals(botAI);
    if (!goals)
        return true;
    Player* bot = botAI->GetBot();
    if (guid.IsGameObject())
    {
        GameObject* go = botAI->GetGameObject(guid);
        if (!go)
            return true;
        // A node's skill comes with its lock requirement, which IsLootPossible sets (the stack's own check). The
        // caller's object without a roll is what a new one would read in the same state, possible as it found (LG8)
        bool const same = known && !known->Rolled();
        LootObject loot = same ? *known : LootObject(bot, guid);
        if (loot.IsEmpty())
            return true;
        if (!same && !loot.IsLootPossible(bot, true))
        {
            auto const [skill, required] = GatherLock(go);
            uint16 const held = skill ? bot->GetSkillValue(skill) : 0;
            // Within reach on the ground and out of reach above or below (a ledge): refused for the status, so the
            // stack drops it and no later look from farther off walks the bot back under it (PW17)
            if (!CountRefused(botAI, *goals, guid, static_cast<uint16>(skill), required) && held &&
                Gather::HeightRefuses(bot->GetExactDist2d(go), go->GetPositionZ() - bot->GetPositionZ(),
                                      INTERACTION_DISTANCE, false))
            {
                SettlePushedOut(botAI, *goals, guid);
                goals->passes.Unreachable(guid.GetRawValue(), skill);
                return false;
            }
            return true;
        }
        if (loot.skillId != SKILL_HERBALISM && loot.skillId != SKILL_MINING)
            return true;
        // A planned circuit's stop is the circuit's (WR13b)
        if (auto const* gather = std::get_if<NewRpgInfo::DoGather>(&botAI->rpgInfo.data);
            gather && gather->nodeSpawnId && go->GetSpawnId() == gather->nodeSpawnId)
            return true;
        Gather::Seen seen;
        seen.node.id = go->GetSpawnId();
        seen.node.skill = static_cast<uint16>(loot.skillId);
        seen.node.required = loot.reqSkillValue;
        seen.node.at = {go->GetPositionX(), go->GetPositionY(), go->GetPositionZ()};
        uint16 hostiles = 0;
        seen.node.risk = LiveRisk(botAI, bot, go, hostiles);
        seen.node.yields = YieldsOf(sGatherNodeMgr.NodeYields(go->GetEntry()), goals->path.get());
        seen.detourYards = DetourYards(bot, go);
        Gather::Gatherer const gatherer = GathererOf(bot, *goals->gatherRates);
        Gather::Verdict verdict = Gather::JudgeNode(seen, gatherer);
        // Worth it by the straight distance: judged again by the way on foot (PY21b), searched only then
        if (verdict.take)
        {
            float const straight = bot->GetExactDist(go);
            SettlePushedOut(botAI, *goals, guid);  // WayExtra enters a new target in the ring, as a judgement does
            float const extra = goals->passes.WayExtra(guid.GetRawValue(), seen.node.skill,
                                                       {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
                                                       straight, [&] { return WalkYards(bot, go, straight); });
            if (extra > 0.0f)
            {
                seen.detourYards = DetourYards(bot, go, extra);
                verdict = Gather::JudgeNode(seen, gatherer);
            }
        }
        Gather::PassEntry const& entry =
            JudgeSeen(botAI, *goals, guid, verdict, seen.detourYards, seen.node.skill, 0, hostiles);
        if (!verdict.take || !entry.admitted)  // a take of a node refused for height earlier in the status is none
            return false;
        reach = sPlayerbotAIConfig.SightDistance;
        return true;
    }
    // A corpse with loot is looted as before; a looted one that can be skinned is judged
    Creature* creature = botAI->GetCreature(guid);
    if (!creature || creature->IsAlive())
        return true;
    if (!creature->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_SKINNABLE))
    {
        ForgetSkinnedByOther(botAI, *goals, creature);
        return true;
    }
    if (creature->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE) ||
        creature->GetCreatureTemplate()->GetRequiredLootSkill() != SKILL_SKINNING || CircuitCorpse(botAI, creature))
        return true;
    // The take's own question (economy EC7). A corpse is judged first within the loot distance; one farther off is not
    // added (a hide the rules refuse would else sit on the stack, fetched without its judgement). A hide let through is
    // fetched from the sight distance as a node is, so a leg on or a fight between does not lose it (EC57).
    // LootObject::IsLootPossible asks the skill, the knife, room and height: a hide the stack would not fetch is not
    // let through, counted as a node is
    if (bot->GetDistance(creature) > sPlayerbotAIConfig.LootDistance && !goals->passes.LetIn(guid.GetRawValue()))
        return false;
    LootObject loot(bot, guid);
    if (loot.IsEmpty() || !loot.IsLootPossible(bot))
    {
        CountRefused(botAI, *goals, guid, Gather::SKINNING, loot.reqSkillValue);
        return false;
    }
    uint16 hostiles = 0;
    Gather::Verdict const verdict = JudgeCorpse(botAI, bot, *goals, creature, bot->IsInCombat(), hostiles);
    JudgeSeen(botAI, *goals, guid, verdict, 0.0f, Gather::SKINNING, 0, hostiles);  // no room: 0 free
    if (verdict.take)
        reach = sPlayerbotAIConfig.SightDistance;
    return verdict.take;
}

bool Settle(PlayerbotAI* botAI, ObjectGuid guid, LootObject const* known)
{
    LootObjectStack* const stack = botAI->GetAiObjectContext()->GetValue<LootObjectStack*>("available loot")->Get();
    float reach = 0.0f;
    if (Admit(botAI, guid, reach, known))
        return stack->Add(guid, reach);
    // Refused at this look: off the stack an earlier look put it on (a node ahead came nearer to strong creatures),
    // unless the bot has its loot window open (the stack's interaction, or the window itself) or left it for room (its
    // entry keeps the left worth from being counted again at a later open)
    if (stack->InteractionGuid() != guid && botAI->GetBot()->GetLootGUID() != guid && !stack->WasLeft(guid))
        stack->Remove(guid);
    return false;
}

void NoteTake(PlayerbotAI* botAI, ObjectGuid guid, bool skin)
{
    BotGoals* goals = RatedGoals(botAI);
    Gather::PassEntry const* entry = goals ? goals->passes.Take(guid.GetRawValue()) : nullptr;
    if (!entry)
        return;
    using namespace Professions;
    uint32 spawnId = 0;
    if (skin)
    {
        if (Creature* creature = botAI->GetCreature(guid))
            spawnId = creature->GetSpawnId();
    }
    else if (GameObject* go = botAI->GetGameObject(guid))
        spawnId = go->GetSpawnId();
    // The take (WR13c): its net, the target's entry (skin: the creature's), the detour and the hostile creatures seen
    // near it at its last look (PW17); ref the spawn (0: none)
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Profession, ChoiceWord(Choice::Gather),
                       ReasonWord(Reason::OnTheWay), static_cast<float>(entry->net),
                       {{skin ? "skin" : "entry", static_cast<float>(guid.GetEntry())},
                        {"detour", entry->detourYards},
                        {"hostiles", static_cast<float>(entry->hostiles)}},
                       spawnId);
}

void OfferHide(PlayerbotAI* botAI, ObjectGuid corpse)
{
    BotGoals* goals = corpse.IsCreatureOrVehicle() ? RatedGoals(botAI) : nullptr;
    if (!goals || !goals->passes.LetIn(corpse.GetRawValue()))
        return;
    Creature const* creature = botAI->GetCreature(corpse);
    if (creature && creature->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_SKINNABLE) &&
        !creature->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE))
        Settle(botAI, corpse);
}

bool LootsEmpty(PlayerbotAI* botAI, ObjectGuid corpse)
{
    BotGoals* goals = RatedGoals(botAI);
    Creature* creature = goals && corpse.IsCreatureOrVehicle() ? botAI->GetCreature(corpse) : nullptr;
    if (!creature || !creature->GetCreatureTemplate()->SkinLootId ||
        creature->GetCreatureTemplate()->GetRequiredLootSkill() != SKILL_SKINNING)
        return false;
    if (CircuitCorpse(botAI, creature))
        return botAI->HasSkill(SKILL_SKINNING);  // emptied, so the circuit's skinner can skin it
    // A skinner without the cast's tool never skins it (EC7): looted as a bot without skinning, no pass entry
    if (!HoldsSkinningTool(botAI->GetBot()))
        return false;
    // Judged as after the fight: a corpse looted in part can never be skinned, so a hide left here is passed
    uint16 hostiles = 0;
    Gather::Verdict const verdict = JudgeCorpse(botAI, botAI->GetBot(), *goals, creature, false, hostiles);
    JudgeSeen(botAI, *goals, corpse, verdict, 0.0f, Gather::SKINNING, 0, hostiles);
    return verdict.take;
}

bool Skins(PlayerbotAI* botAI, ObjectGuid corpse)
{
    BotGoals* goals = RatedGoals(botAI);
    Creature* creature = goals ? botAI->GetCreature(corpse) : nullptr;
    if (!creature || creature->GetCreatureTemplate()->GetRequiredLootSkill() != SKILL_SKINNING ||
        CircuitCorpse(botAI, creature))
        return true;
    // A corpse kept on the stack from its loot reaches the cast unjudged: the rules decide here too
    Player* bot = botAI->GetBot();
    uint16 hostiles = 0;
    Gather::Verdict const verdict = JudgeCorpse(botAI, bot, *goals, creature, bot->IsInCombat(), hostiles);
    JudgeSeen(botAI, *goals, corpse, verdict, 0.0f, Gather::SKINNING, 0, hostiles);
    return verdict.take;
}

void NoteStatusEnd(PlayerbotAI* botAI, std::uint32_t oldStatus)
{
    if (!botAI->KeepsPossessions() || !botAI->planner.goals)
        return;
    // A node that went is settled at once; one still there whose approach the end cut off goes on in the next status
    uint32 const now = std::max<uint32>(getMSTime(), 1);
    Gather::Passes& passes = botAI->planner.goals->passes;
    for (Gather::PassEntry& entry : passes.ring)
        if (!entry.Carries(now) || FateOf(botAI, entry) != Gather::PassFate::Stands)
            SettleUntaken(botAI, entry);
    Gather::PassTally const tally = passes.Flush(now);
    uint32 const reach = tally.WithinReach();
    if (!reach)
        return;
    using namespace Professions;
    auto const of = [&tally](Gather::PassCause cause) { return static_cast<float>(tally.Of(cause)); };
    // The status's passes (WR13c): their number, by cause, and the most hostile creatures a target within reach had at
    // its last look (PW17); ref the ended status
    if (uint32 const passed = tally.Passed())
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Profession, ChoiceWord(Choice::Skip),
                           ReasonWord(Reason::OnTheWay), static_cast<float>(passed),
                           {{ReasonWord(Reason::DetourTooLong), of(Gather::PassCause::DetourTooLong)},
                            {ReasonWord(Reason::TooDangerous), of(Gather::PassCause::TooDangerous)},
                            {ReasonWord(Reason::NotWorthIt), of(Gather::PassCause::NotWorthIt)},
                            {"hostiles", static_cast<float>(tally.hostiles)}},
                           oldStatus);
    // WPC29d (WPC.26's counts): the nodes and hides judged within reach in the status, taken or not, by cause; the
    // passes by the rule and the nodes that went (`untaken` rows taken_other, gone) are the rest; untaken: let through,
    // still there, never taken. Ref the ended status
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Profession, ChoiceWord(Choice::Skip),
                       ReasonWord(Reason::WithinReach), static_cast<float>(reach),
                       {{"taken", static_cast<float>(tally.taken)},
                        {"fight", of(Gather::PassCause::Fight)},
                        {"no_room", of(Gather::PassCause::NoRoom)},
                        {"above_skill", of(Gather::PassCause::AboveSkill)},
                        {"untaken", of(Gather::PassCause::None)}},
                       oldStatus);
    // Economy EC2b: the same status by gathering line, one row per line within reach: what was left and why (above
    // the skill, no room, let through and never taken), the line's skill and, where it passed for room, the bag's
    // free slots at its first no-room judgement. Ref the ended status
    for (std::size_t line = 0; line < Gather::PASS_LINES; ++line)
    {
        Gather::LinePasses const& counts = tally.lines[line];
        if (uint32 const lineReach = counts.WithinReach())
        {
            WorldLogFormat::Alternatives alternatives{
                {"above_skill", static_cast<float>(counts.Of(Gather::PassCause::AboveSkill))},
                {"no_room", static_cast<float>(counts.Of(Gather::PassCause::NoRoom))},
                {"untaken", static_cast<float>(counts.Of(Gather::PassCause::None))},
                {"skill", static_cast<float>(Gather::PASS_LINE_SKILLS[line])}};
            if (counts.Of(Gather::PassCause::NoRoom) && counts.noRoomFree >= 0)
                alternatives.Add({"free", static_cast<float>(counts.noRoomFree)});
            WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Profession, ChoiceWord(Choice::Skip),
                               ReasonWord(Reason::WithinReachByLine), static_cast<float>(lineReach), alternatives,
                               oldStatus);
        }
    }
}

namespace
{
// The bot may take a creature on the way now: GoalApply::WayPickAllowed's inputs. A bot that follows a master leaves
// the fights to it
bool MayTakeKill(PlayerbotAI* botAI, Player* bot, BotGoals const* goals)
{
    Player const* master = botAI->GetMaster();
    return Planner::GoalApply::WayPickAllowed(goals && (!master || master == bot), !bot->GetMap()->Instanceable(),
                                              TestConstraints::StartsFights(botAI->testConstraints),
                                              bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS));
}

// The status leaves room for a kill on the way: no flight, battle, shore or joined work, no visit, no target of its
// own (a quest's, a creature stop's). A trip only while it walks: a stop may be the wait for a ship
bool StatusTakesKill(PlayerbotAI* botAI, Player* bot)
{
    if (!bot->IsAlive() || bot->IsInFlight() || bot->GetTransport() || bot->GetVehicle() || bot->IsInWater() ||
        BankMail::VisitRuns(botAI->bankMail) || !SoughtTarget::Held(botAI->rpgInfo).IsEmpty())
        return false;
    if (auto const* gather = std::get_if<NewRpgInfo::DoGather>(&botAI->rpgInfo.data); gather && gather->creatureEntry)
        return false;
    switch (botAI->rpgInfo.GetStatus())
    {
        case RPG_TRAVEL_FLIGHT:
        case RPG_OUTDOOR_PVP:
        case RPG_DO_FISH:
        case RPG_DO_JOIN:
            return false;
        case RPG_TRAVEL:
            return bot->isMoving();
        default:
            return true;
    }
}

// The path's lacks and the zone's drop rows that give one, made once per plan, zone and skinning state
void RefreshLacks(Gather::WayKills& kills, Player* bot, BotGoals const& goals, Recipes::RecipeIndex const& index)
{
    uint32 const zone = bot->GetZoneId();
    bool const skins = bot->GetSkillValue(SKILL_SKINNING) > 0 && HoldsSkinningTool(bot);
    if (kills.path == goals.path && kills.zone == zone && kills.skins == skins)
        return;
    if (kills.path != goals.path)
        kills.lacks =
            Gather::LackedBy(goals.path->materials, [bot](uint32 item) { return bot->GetItemCount(item, false); });
    kills.path = goals.path;
    kills.zone = zone;
    kills.skins = skins;
    kills.rows.clear();
    kills.entries.clear();
    for (Gather::WayLack const& lack : kills.lacks)
        for (std::size_t const at : index.DropsOf(lack.item))
        {
            Recipes::DropRow const& row = index.Drops()[at];
            if (row.zone != zone || (row.kind == Recipes::DropKind::Skin && (!skins || row.skill != Gather::SKINNING)))
                continue;
            kills.rows.push_back(static_cast<uint32>(at));
            kills.entries.push_back(row.entry);
        }
    std::sort(kills.entries.begin(), kills.entries.end());
    kills.entries.erase(std::unique(kills.entries.begin(), kills.entries.end()), kills.entries.end());
}

// Awareness takes the fight with this one creature now (the joiners, the bot's health and care): no wait
bool FightTaken(PlayerbotAI* botAI, Creature const* creature)
{
    Awareness::TargetOffer const offer{creature->GetGUID().GetRawValue(), 0};
    return Awareness::PickTarget(botAI, &offer, 1, false).answer.act == AwarenessRules::PickAct::Take;
}

bool OthersFight(Player* bot, Creature const* creature)
{
    return creature->hasLootRecipient() ? !creature->isTappedBy(bot)
                                        : creature->IsInCombat() && creature->GetVictim() != bot;
}

// The rows of a pick (`kill`, ref the creature's entry), alternatives item and skill (the material's line) first
void WayRow(Player* bot, Gather::WayHold const& hold, Professions::Reason reason, float value,
            std::initializer_list<std::pair<std::string_view, float>> more)
{
    WorldLogFormat::Alternatives alternatives{{"item", static_cast<float>(hold.item)},
                                              {"skill", static_cast<float>(hold.skill)}};
    for (auto const& [word, amount] : more)
        alternatives.Add({word, amount});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Profession,
                       Professions::ChoiceWord(Professions::Choice::Kill), Professions::ReasonWord(reason), value,
                       alternatives, hold.entry);
}

float MinutesSince(uint32 thenMs)
{
    return static_cast<float>(GetMSTimeDiffToNow(thenMs)) / (MINUTE * IN_MILLISECONDS);
}

// The bot fights something else than the pick, or its pet fights at all (a held pet starts no fight)
bool FightsElsewhere(Player* bot, Gather::WayHold const& hold)
{
    auto const other = [target = ObjectGuid(hold.target)](Unit const* unit) { return unit->GetGUID() != target; };
    if (Unit const* victim = bot->GetVictim(); victim && other(victim))
        return true;
    if (std::any_of(bot->getAttackers().begin(), bot->getAttackers().end(), other))
        return true;
    Guardian const* pet = bot->GetGuardianPet();
    return pet && (pet->GetVictim() || std::any_of(pet->getAttackers().begin(), pet->getAttackers().end(), other));
}

// The pet by Gather::PetOrder: its react state and the one its bar shows. A pet that is ordered passive has no victim
// (FightsElsewhere), so nothing is stopped here
void OrderWayPet(PlayerbotAI* botAI, Gather::WayKills& kills, bool held)
{
    static_assert(static_cast<uint8>(REACT_PASSIVE) == Gather::PET_PASSIVE);
    if (!held && kills.petReact == Gather::NO_PET_REACT)
        return;
    Guardian* pet = botAI->GetBot()->GetGuardianPet();
    uint8 const react = Gather::PetOrder(held, pet, pet ? static_cast<uint8>(pet->GetReactState()) : 0, kills.petReact);
    if (react == Gather::NO_PET_REACT)
        return;
    pet->SetReactState(static_cast<ReactStates>(react));
    if (CharmInfo* charmInfo = pet->GetCharmInfo())
        charmInfo->SetPlayerReactState(static_cast<ReactStates>(react));
    if (botAI->testConstraints)
        LOG_INFO("playerbots", "[Probe] {} way pet {}: react {}, own hit {}, in combat {}, since the pick {} ms",
                 botAI->GetBot()->GetName(), held ? "held" : "free", react, kills.hold.hit,
                 botAI->GetBot()->IsInCombat(), kills.hold.target ? getMSTimeDiff(kills.hold.sinceMs, getMSTime()) : 0);
}
}  // namespace

void LookForKill(PlayerbotAI* botAI)
{
    BotGoals* goals = RatedGoals(botAI);
    if (!goals || !goals->path || goals->path->materials.empty())
        return;
    Player* bot = botAI->GetBot();
    if (!goals->wayKills)
        goals->wayKills = std::make_shared<Gather::WayKills>();
    Gather::WayKills& kills = *goals->wayKills;
    uint32 const now = getMSTime();
    if (kills.hold.target || getMSTimeDiff(kills.lookMs, now) < Gather::WAY_LOOK_MS || bot->IsInCombat())
        return;
    kills.lookMs = now;
    // A test bot's trace of a look that holds nothing, a held one's too (TestProbe::On leaves those out); a line only
    // when the answer changes
    auto const traces = [botAI, &kills](std::string_view why, uint32 kind)
    {
        if (!botAI->testConstraints || (kills.traced == why && kills.tracedKind == kind))
            return false;
        kills.traced = why;
        kills.tracedKind = kind;
        return true;
    };
    auto const probe = [bot, &kills, &traces](std::string_view why)
    {
        if (traces(why, 0))
            LOG_INFO("playerbots", "[Probe] {} way kill none: {}, zone {}, lacks {}, kinds {}", bot->GetName(), why,
                     kills.zone, kills.lacks.size(), kills.entries.size());
    };
    std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex();
    if (!index)
        return;
    if (!MayTakeKill(botAI, bot, goals) || !StatusTakesKill(botAI, bot))
        return probe("held");
    RefreshLacks(kills, bot, *goals, *index);
    if (kills.entries.empty())
        return probe("no kind here");
    // What it still lacks now, with the units taken since the plan
    std::vector<Gather::WayLack> lacks;
    for (Gather::WayLack const& lack : kills.lacks)
        if (Gather::StillLacking(lack, bot->GetItemCount(lack.item, false)))
            lacks.push_back(lack);
    if (lacks.empty())
        return probe("lacks nothing now");

    std::vector<Creature*> creatures;
    std::size_t candidates = 0;
    SoughtTarget::Nearest(
        bot, kills.entries, sPlayerbotAIConfig.SightDistance,
        [bot, &kills, now](Creature* creature)
        {
            return SoughtTarget::Open(bot, creature) && !creature->IsCritter() && bot->IsValidAttackTarget(creature) &&
                   !kills.passed.Has(creature->GetGUID().GetRawValue(), now);
        },
        [&creatures](Creature* creature)
        {
            creatures.push_back(creature);
            return creatures.size() >= Gather::WAY_CANDIDATES;
        },
        candidates);
    if (creatures.empty())
        return probe("no creature in sight");

    Gather::Gatherer gatherer = GathererOf(bot, *goals->gatherRates);
    gatherer.level = bot->GetLevel();
    gatherer.side = Materials::SideBit(bot->GetTeamId());
    std::vector<Gather::WayCreature> seen;
    std::vector<GatherYield> materials;
    for (Creature* creature : creatures)
    {
        Gather::WayCreature way;
        way.othersFight = OthersFight(bot, creature);
        Gather::Node& node = way.seen.node;
        node.kind = Gather::StopKind::Creature;
        node.id = creature->GetSpawnId();
        node.creature.minLevel = node.creature.maxLevel = creature->GetLevel();
        node.creature.eliteShare = creature->isElite() ? 1.0f : 0.0f;
        uint16 hostiles = 0;
        node.risk = LiveRisk(botAI, bot, creature, hostiles);
        for (uint32 const at : kills.rows)
        {
            Recipes::DropRow const& row = index->Drops()[at];
            if (row.entry != creature->GetEntry())
                continue;
            Gather::Yield const yield = Gather::LackingYield(row.item, row.perKill, lacks);
            if (!yield.pathCopper)
                continue;
            (row.kind == Recipes::DropKind::Skin ? node.creature.hide : node.yields).push_back(yield);
            materials.push_back({row.item, row.perKill});
        }
        way.seen.detourYards = DetourYards(bot, creature);
        seen.push_back(std::move(way));
    }
    Gather::KillGate gate;
    gate.room = RoomOf(botAI, goals, &materials);
    std::size_t const pick = Gather::KillOnTheWay(seen, gate, gatherer);
    if (pick == Gather::NO_PICK)
    {
        if (!botAI->testConstraints)
            return;
        // The creature nearest to an offer: the best net of those judged by their worth, else the nearest
        std::size_t best = 0;
        Gather::WayKill shown = Gather::JudgeWayKill(seen[0], gate, gatherer);
        for (std::size_t at = 1; at < seen.size(); ++at)
        {
            Gather::WayKill const kill = Gather::JudgeWayKill(seen[at], gate, gatherer);
            if (kill.cause == Gather::WayKillCause::NotWorthIt &&
                (shown.cause != Gather::WayKillCause::NotWorthIt || kill.net > shown.net))
            {
                best = at;
                shown = kill;
            }
        }
        if (traces("refused", creatures[best]->GetEntry() * 16 + static_cast<uint32>(shown.cause)))
            LOG_INFO("playerbots",
                     "[Probe] {} way kill refused {} level {}: cause {}, net {:.2f}, minutes {:.2f}, detour {:.0f}",
                     bot->GetName(), creatures[best]->GetEntry(), creatures[best]->GetLevel(),
                     static_cast<uint32>(shown.cause), shown.net, Gather::WayKillMinutes(seen[best].seen, gatherer),
                     seen[best].seen.detourYards);
        return;
    }
    if (!bot->IsWithinLOSInMap(creatures[pick]))
        return probe("no line of sight");
    if (!FightTaken(botAI, creatures[pick]))
        return probe("awareness refuses");

    // The material of the pick: the one its kill is worth the most for
    Gather::Node const& node = seen[pick].seen.node;
    std::vector<Gather::Yield> given = node.yields;
    if (Gather::SkinsAtSkill(node, gatherer))
        given.insert(given.end(), node.creature.hide.begin(), node.creature.hide.end());
    auto const main = std::max_element(given.begin(), given.end(), [](Gather::Yield const& a, Gather::Yield const& b)
                                       { return a.perNode * a.pathCopper < b.perNode * b.pathCopper; });
    if (main == given.end())
        return;
    auto const lack = std::find_if(lacks.begin(), lacks.end(),
                                   [main](Gather::WayLack const& candidate) { return candidate.item == main->item; });
    kills.hold = Gather::WayHold{};
    kills.hold.target = creatures[pick]->GetGUID().GetRawValue();
    kills.hold.entry = creatures[pick]->GetEntry();
    kills.hold.item = main->item;
    kills.hold.skill = lack->skill;
    kills.hold.sinceMs = now;
    WayRow(bot, kills.hold, Professions::Reason::OnTheWay,
           static_cast<float>(Gather::JudgeWayKill(seen[pick], gate, gatherer).net),
           {{"lacking", static_cast<float>(Gather::StillLacking(*lack, bot->GetItemCount(lack->item, false)))},
            {"detour", seen[pick].seen.detourYards}});
}

bool HoldsKill(PlayerbotAI* botAI)
{
    BotGoals const* goals = botAI->planner.goals.get();
    return goals && goals->wayKills && goals->wayKills->hold.target;
}

Gather::WayStep NextWayStep(PlayerbotAI* botAI, Creature*& creature)
{
    creature = nullptr;
    if (!HoldsKill(botAI))
        return Gather::WayStep::None;
    Player* bot = botAI->GetBot();
    BotGoals* goals = botAI->planner.goals.get();
    Gather::WayKills& kills = *goals->wayKills;
    creature = botAI->GetCreature(ObjectGuid(kills.hold.target));
    Gather::WayFacts facts;
    facts.mayFight = bot->IsAlive() && MayTakeKill(botAI, bot, RatedGoals(botAI));
    facts.inCombat = bot->IsInCombat();
    facts.exists = creature && creature->IsInWorld();
    if (facts.exists)
    {
        facts.alive = creature->IsAlive();
        facts.mine = creature->isTappedBy(bot);
        facts.others = OthersFight(bot, creature);
        facts.lootable = creature->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE);
        facts.skinnable = kills.skins && creature->HasFlag(UNIT_FIELD_FLAGS, UNIT_FLAG_SKINNABLE);
        facts.yards = bot->GetDistance(creature);
        facts.inSight = facts.yards <= Gather::WAY_ENGAGE_YARDS && bot->IsWithinLOSInMap(creature);
    }
    uint32 const now = getMSTime();
    Gather::WayAnswer answer = Gather::Next(kills.hold, facts, now);
    // The fight is asked once more as it begins: others may have come near since the pick
    if (answer.step == Gather::WayStep::Attack &&
        (!AttackersValue::IsPossibleTarget(creature, bot) || !FightTaken(botAI, creature)))
        answer = {Gather::WayStep::End, Gather::WayEnd::Crowded, false};
    if (botAI->testConstraints && facts.exists && !facts.alive &&
        (answer.killed || answer.end == Gather::WayEnd::Taken))
        LOG_INFO("playerbots", "[Probe] {} way kill dead {}: mine {}, own hit {}, loot right {}, fight {} ms",
                 bot->GetName(), kills.hold.entry, facts.mine, kills.hold.hit,
                 creature->IsDamageEnoughForLootingAndReward(),
                 kills.hold.fightMs ? getMSTimeDiff(kills.hold.fightMs, now) : 0);
    if (answer.killed)
    {
        WayRow(bot, kills.hold, Professions::Reason::Killed, MinutesSince(kills.hold.sinceMs), {});
        // A ranged bot stands farther off than the loot distance: the corpse gets the look's reach
        botAI->GetAiObjectContext()
            ->GetValue<LootObjectStack*>("available loot")
            ->Get()
            ->Add(creature->GetGUID(), sPlayerbotAIConfig.SightDistance);
    }
    if (answer.step == Gather::WayStep::End)
    {
        if (answer.end != Gather::WayEnd::Done)
        {
            WayRow(bot, kills.hold, Professions::Reason::Lost, MinutesSince(kills.hold.sinceMs),
                   {{Gather::WAY_END_WORDS[static_cast<std::size_t>(answer.end)], 1.0f}});
            kills.passed.Note(kills.hold.target, now);
        }
        kills.hold = Gather::WayHold{};
    }
    return answer.step;
}

void NoteWayRefusal(PlayerbotAI* botAI)
{
    if (HoldsKill(botAI))
        ++botAI->planner.goals->wayKills->hold.refusals;
}

bool AttackWayTarget(PlayerbotAI* botAI)
{
    if (!HoldsKill(botAI))
        return false;
    // The attack can run other actions: keep the state alive over the call
    std::shared_ptr<Gather::WayKills> const kills = botAI->planner.goals->wayKills;
    kills->hold.attacking = true;
    bool const attacked = botAI->DoSpecificAction("new rpg attack quest target", Event(), true);
    kills->hold.attacking = false;
    if (attacked)
        kills->hold.fightMs = std::max<uint32>(getMSTime(), 1);
    return attacked;
}

ObjectGuid WayTarget(PlayerbotAI* botAI)
{
    if (!HoldsKill(botAI) || !botAI->planner.goals->wayKills->hold.attacking)
        return ObjectGuid::Empty;
    return ObjectGuid(botAI->planner.goals->wayKills->hold.target);
}

void NoteWayHit(PlayerbotAI* botAI, ObjectGuid victim)
{
    if (!HoldsKill(botAI))
        return;
    Gather::WayKills& kills = *botAI->planner.goals->wayKills;
    if (kills.hold.hit || kills.hold.target != victim.GetRawValue())
        return;
    kills.hold.hit = true;
    OrderWayPet(botAI, kills, false);
}

void KeepWayPet(PlayerbotAI* botAI)
{
    BotGoals const* goals = botAI->planner.goals.get();
    if (!goals || !goals->wayKills)
        return;
    Gather::WayKills& kills = *goals->wayKills;
    if (!kills.hold.target && kills.petReact == Gather::NO_PET_REACT)
        return;
    Player* bot = botAI->GetBot();
    uint32 const now = getMSTime();
    // A creature that attacks first starts the fight without an order of the bot's
    if (kills.hold.target && !kills.hold.fightMs && bot->IsInCombat())
        kills.hold.fightMs = std::max<uint32>(now, 1);
    OrderWayPet(botAI, kills, bot->IsAlive() && Gather::HoldsPet(kills.hold, FightsElsewhere(bot, kills.hold), now));
}

void FreeWayPet(PlayerbotAI* botAI)
{
    if (BotGoals const* goals = botAI->planner.goals.get(); goals && goals->wayKills)
        OrderWayPet(botAI, *goals->wayKills, false);
}
}  // namespace GatherPassBy
