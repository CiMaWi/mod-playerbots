/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GatherPassBy.h"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>
#include <variant>
#include <vector>

#include "Creature.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "GatherLive.h"
#include "GatherNodeMgr.h"
#include "GatherRules.h"
#include "GoalInterface.h"
#include "InventorySlots.h"
#include "LootObjectStack.h"
#include "MoveSpline.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ProfessionConfig.h"
#include "SearchBound.h"
#include "SkillPathLive.h"
#include "Timer.h"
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

bool HasRoom(PlayerbotAI* botAI, ObjectGuid guid)
{
    if (!botAI->KeepsPossessions())
        return !Gather::BagsTooFull(botAI->GetAiObjectContext()->GetValue<uint8>("bag space")->Get());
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
// WPC29d: a target of a held gathering skill the stack leaves is counted: above the skill, or no room for its single
// take (HasRoom: nothing could be pushed out, economy EC5); one left for another cause (no tool, height) counts
// nothing. True when it counted
bool CountRefused(PlayerbotAI* botAI, BotGoals& goals, ObjectGuid guid, uint16 skill, uint32 required)
{
    Player* bot = botAI->GetBot();
    uint16 const held = skill ? bot->GetSkillValue(skill) : 0;
    if (held && held < required)
    {
        goals.passes.Judge(guid.GetRawValue(), {false, Gather::PassCause::AboveSkill, 0.0}, 0.0f, skill);
        return true;
    }
    if (!held || HasRoom(botAI, guid))
        return false;
    // the bag's free slots only for the line's first no-room judgement, the one the line keeps
    std::size_t const line = Gather::PassLine(skill);
    bool const first = line < Gather::PASS_LINES && goals.passes.counted.lines[line].noRoomFree < 0;
    goals.passes.Judge(guid.GetRawValue(), {false, Gather::PassCause::NoRoom, 0.0}, 0.0f, skill,
                       first ? bot->GetFreeInventorySpace() : 0);
    return true;
}

// A corpse another skinned first (the engine opens its skin loot, then removes the corpse): a race lost, not a hide the
// bot left, so its entry let through and not taken is judged again as not the bot's (no cause, not let through), which
// counts nothing (economy EC7)
void ForgetSkinnedByOther(BotGoals& goals, Creature const* creature)
{
    if (creature->loot.loot_type != LOOT_SKINNING)
        return;
    std::uint64_t const target = creature->GetGUID().GetRawValue();
    for (Gather::PassEntry const& entry : goals.passes.ring)
        if (entry.target == target)
        {
            if (entry.admitted && !entry.taken)
                goals.passes.Judge(target, Gather::Verdict{}, 0.0f, Gather::SKINNING);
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
            goals->passes.Judge(guid.GetRawValue(), verdict, seen.detourYards, seen.node.skill, 0, hostiles);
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
        ForgetSkinnedByOther(*goals, creature);
        return true;
    }
    if (creature->HasFlag(UNIT_DYNAMIC_FLAGS, UNIT_DYNFLAG_LOOTABLE) ||
        creature->GetCreatureTemplate()->GetRequiredLootSkill() != SKILL_SKINNING || CircuitCorpse(botAI, creature))
        return true;
    // The take's own question (economy EC7). A corpse has no reach of its own (a node's is the sight distance): the
    // stack fetches it from the loot distance, so one farther off is judged when the bot comes that near (not added
    // before: a hide the rules refuse there would else sit on the stack, fetched without its judgement).
    // LootObject::IsLootPossible asks the skill, the knife, room and height: a hide the stack would not fetch is not
    // let through, counted as a node is
    if (bot->GetDistance(creature) > sPlayerbotAIConfig.LootDistance)
        return false;
    LootObject loot(bot, guid);
    if (loot.IsEmpty() || !loot.IsLootPossible(bot))
    {
        CountRefused(botAI, *goals, guid, Gather::SKINNING, loot.reqSkillValue);
        return false;
    }
    uint16 hostiles = 0;
    Gather::Verdict const verdict = JudgeCorpse(botAI, bot, *goals, creature, bot->IsInCombat(), hostiles);
    goals->passes.Judge(guid.GetRawValue(), verdict, 0.0f, Gather::SKINNING, 0, hostiles);  // no room: 0 free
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
    goals->passes.Judge(corpse.GetRawValue(), verdict, 0.0f, Gather::SKINNING, 0, hostiles);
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
    goals->passes.Judge(corpse.GetRawValue(), verdict, 0.0f, Gather::SKINNING, 0, hostiles);
    return verdict.take;
}

void NoteStatusEnd(PlayerbotAI* botAI, std::uint32_t oldStatus)
{
    if (!botAI->KeepsPossessions() || !botAI->planner.goals)
        return;
    Gather::PassTally const tally = botAI->planner.goals->passes.Flush();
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
    // passes by the rule are the rest (the row above); untaken: let through, never taken. Ref the ended status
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
}  // namespace GatherPassBy
