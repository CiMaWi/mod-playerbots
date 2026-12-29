/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The server side of the upkeep index (upkeep plan WU2): the world-thread gather of the core's trainers, vendor lists
// and class reagents, the worker build, the published index, its status lines and the snapshot's upkeep fields

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "AiObjectContext.h"
#include "AuctionBuyList.h"
#include "AuctionIndex.h"
#include "AuctionReference.h"
#include "AuctionRules.h"
#include "Bag.h"
#include "BankMailService.h"
#include "BotProfessionMgr.h"
#include "BotTraitMgr.h"
#include "Chat.h"
#include "ClassReagentReader.h"
#include "ContentLocks.h"
#include "DBCStores.h"
#include "GlyphRules.h"
#include "GoalInterface.h"
#include "GuildOrderAsk.h"
#include "GuildOrderBoard.h"
#include "GuildOrderWish.h"
#include "InventorySlots.h"
#include "ItemBotFacts.h"
#include "ItemDemand.h"
#include "ItemMarketRules.h"
#include "ItemUsageValue.h"
#include "ItemUse.h"
#include "ItemUseIndex.h"
#include "ItemWorthRules.h"
#include "LabCopies.h"
#include "LoadoutBuy.h"
#include "Log.h"
#include "MapMgr.h"
#include "MaterialRules.h"
#include "MotionMaster.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "ObjectiveTokens.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "PlannerBotState.h"
#include "PlannerCommands.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerPool.h"
#include "PlannerQuestTrade.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "PlannerSubmitKept.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotMgr.h"
#include "PlayerbotSpellRepository.h"
#include "ProfessionConfig.h"
#include "RecipeTerms.h"
#include "ReputationMgr.h"
#include "SkillDiscovery.h"
#include "SkillPathLive.h"
#include "SmartScriptMgr.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Trainer.h"
#include "Upkeep.h"
#include "UpkeepConfig.h"
#include "UpkeepIndex.h"
#include "UpkeepNeedRules.h"
#include "WorldTravelConfig.h"

namespace Planner
{
static_assert(UpkeepItem::CLASS_CONSUMABLE == ITEM_CLASS_CONSUMABLE &&
                  UpkeepItem::CLASS_PROJECTILE == ITEM_CLASS_PROJECTILE && UpkeepItem::CLASS_MISC == ITEM_CLASS_MISC &&
                  UpkeepItem::SUBCLASS_CONSUMABLE == ITEM_SUBCLASS_CONSUMABLE &&
                  UpkeepItem::SUBCLASS_FOOD == ITEM_SUBCLASS_FOOD &&
                  UpkeepItem::SUBCLASS_CONSUMABLE_OTHER == ITEM_SUBCLASS_CONSUMABLE_OTHER &&
                  UpkeepItem::SUBCLASS_ARROW == ITEM_SUBCLASS_ARROW &&
                  UpkeepItem::SUBCLASS_BULLET == ITEM_SUBCLASS_BULLET &&
                  UpkeepItem::SUBCLASS_MOUNT == ITEM_SUBCLASS_JUNK_MOUNT &&
                  UpkeepItem::SUBCLASS_WEAPON_BOW == ITEM_SUBCLASS_WEAPON_BOW &&
                  UpkeepItem::SUBCLASS_WEAPON_GUN == ITEM_SUBCLASS_WEAPON_GUN &&
                  UpkeepItem::SUBCLASS_WEAPON_CROSSBOW == ITEM_SUBCLASS_WEAPON_CROSSBOW,
              "the upkeep index's item classes are the core's");
static_assert(UpkeepItem::CLASS_MASK_PLAYABLE == CLASSMASK_ALL_PLAYABLE &&
                  UpkeepItem::CLASS_MASK_ROGUE == 1u << (CLASS_ROGUE - 1) && UPKEEP_CLASS_SLOTS == MAX_CLASSES &&
                  UPKEEP_RACE_SLOTS == RACE_DRAENEI + 1,
              "the upkeep index's class masks and race ids are the core's");
static_assert(static_cast<uint32>(TrainerKind::Class) == static_cast<uint32>(Trainer::Type::Class) &&
                  static_cast<uint32>(TrainerKind::Mount) == static_cast<uint32>(Trainer::Type::Mount) &&
                  static_cast<uint32>(TrainerKind::Tradeskill) == static_cast<uint32>(Trainer::Type::Tradeskill) &&
                  static_cast<uint32>(TrainerKind::Pet) == static_cast<uint32>(Trainer::Type::Pet),
              "the upkeep index's trainer kinds are the core's Trainer::Type");
static_assert(std::tuple_size_v<decltype(TrainerSpell::reqAbility)> ==
                  std::tuple_size_v<decltype(Trainer::Spell::ReqAbility)>,
              "one required ability per core slot");
static_assert(std::tuple_size_v<decltype(TrainerSpell::teaches)> == MAX_SPELL_EFFECTS, "one taught spell per effect");
static_assert(UpkeepNeeds::EFFECT_INTERRUPT_CAST == SPELL_EFFECT_INTERRUPT_CAST &&
                  UpkeepNeeds::EFFECT_KNOCK_BACK == SPELL_EFFECT_KNOCK_BACK &&
                  UpkeepNeeds::EFFECT_KNOCK_BACK_DEST == SPELL_EFFECT_KNOCK_BACK_DEST &&
                  UpkeepNeeds::AURA_MOD_CONFUSE == SPELL_AURA_MOD_CONFUSE &&
                  UpkeepNeeds::AURA_MOD_FEAR == SPELL_AURA_MOD_FEAR &&
                  UpkeepNeeds::AURA_MOD_STUN == SPELL_AURA_MOD_STUN &&
                  UpkeepNeeds::AURA_MOD_SILENCE == SPELL_AURA_MOD_SILENCE,
              "the tame channel's breaking effects and auras are the core's");

bool BreaksTameChannel(CreatureTemplate const& beast)
{
    auto const breaks = [](uint32 spellId)
    {
        SpellInfo const* info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
        if (!info)
            return false;
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (UpkeepNeeds::BreaksTameChannel(effect.Effect, static_cast<uint32>(effect.ApplyAuraName)))
                return true;
        return false;
    };
    for (uint32 spellId : beast.spells)
        if (breaks(spellId))
            return true;
    if (beast.AIName != "SmartAI")
        return false;  // its smart_scripts rows do not run
    for (SmartScriptHolder const& row :
         sSmartScriptMgr->GetScript(static_cast<int32>(beast.Entry), SMART_SCRIPT_TYPE_CREATURE))
    {
        switch (row.GetActionType())
        {
            case SMART_ACTION_CAST:
            case SMART_ACTION_SELF_CAST:
            case SMART_ACTION_INVOKER_CAST:
                if (breaks(row.action.cast.spell))
                    return true;
                break;
            case SMART_ACTION_CROSS_CAST:
                if (breaks(row.action.crossCast.spell))
                    return true;
                break;
            default:
                break;
        }
    }
    return false;
}

namespace
{
enum class UpkeepIndexState : uint8
{
    NotStarted,
    Building,
    Ready,
    Failed
};

constexpr double BYTES_PER_MB = 1024.0 * 1024.0;
// Winged Steed of the Ebon Blade, a flyer that scales from a ground speed (CheckMountStateAction's CollectMountData)
constexpr uint32 SPELL_WINGED_STEED = 54729;
constexpr uint32 PUBLISHED_VERSION = 1;  // built once; a later rebuild would publish the next version
constexpr std::array<char const*, UPKEEP_CLASS_SLOTS> CLASS_NAMES = {
    "", "warrior", "paladin", "hunter", "rogue", "priest", "death knight", "shaman", "mage", "warlock", "", "druid"};

std::atomic<UpkeepIndexState> upkeepState{UpkeepIndexState::NotStarted};
SharedSlot<UpkeepIndex> upkeepBook;

uint32 MsSince(std::chrono::steady_clock::time_point start)
{
    return static_cast<uint32>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

UpkeepItemFacts FactsOf(ItemTemplate const* proto)
{
    UpkeepItemFacts facts;
    facts.item = proto->ItemId;
    facts.itemClass = proto->Class;
    facts.subClass = proto->SubClass;
    facts.spellCategory = proto->Spells[0].SpellCategory;
    // Food and water restore something (NE8a): the classifier's one predicate over the item's use records (the item
    // use index is built before this gather)
    facts.restores =
        (facts.spellCategory != UpkeepItem::CATEGORY_FOOD && facts.spellCategory != UpkeepItem::CATEGORY_DRINK) ||
        ItemUse::Restores(ItemUseIndex::Get().OfItem(proto->ItemId));
    facts.foodType = proto->FoodType;
    facts.allowableClass = proto->AllowableClass;
    facts.allowableRace = proto->AllowableRace;
    facts.buyPrice = static_cast<uint32>(std::max<int32>(proto->BuyPrice, 0));
    facts.buyCount = proto->BuyCount;
    facts.requiredLevel = proto->RequiredLevel;
    facts.itemLevel = proto->ItemLevel;
    facts.requiredSkill = proto->RequiredSkill;
    facts.requiredSkillRank = proto->RequiredSkillRank;
    facts.requiredFaction = proto->RequiredReputationFaction;
    facts.requiredFactionRank = proto->RequiredReputationRank;
    facts.ammoDamage = proto->Class == ITEM_CLASS_PROJECTILE
                           ? AmmoDamageOf(proto->Damage[0].DamageMin, proto->Damage[0].DamageMax)
                           : 0;
    // A vendor's profession recipe item is bought as a tool is (WR14b: the skill path's recipes a vendor sells)
    facts.recipe = proto->Class == ITEM_CLASS_RECIPE && proto->SubClass != ITEM_SUBCLASS_BOOK;
    facts.tool =
        std::any_of(std::begin(ProfessionRules::TOOLS), std::end(ProfessionRules::TOOLS),
                    [proto](ProfessionRules::ToolRow const& row) { return row.Vendor && row.Item == proto->ItemId; }) ||
        facts.recipe;
    return facts;
}

// A carried item of the stock kinds as the stock rule counts it (UpkeepNeeds::KeepOf)
StockItem StockEntryOf(UpkeepItemFacts const& facts, StockMask kinds, uint32 count)
{
    StockItem entry;
    entry.item = facts.item;
    entry.count = count;
    entry.kinds = kinds;
    entry.diet = DietBit(facts.foodType);
    entry.subClass = static_cast<uint8>(facts.subClass);
    entry.damage = facts.ammoDamage;
    entry.lot = std::max<uint32>(facts.buyCount, 1);
    return entry;
}

// The reagents of every class spell a player can learn (it has a skill line ability), by the class of its spell
// family: not only the trainers' spells, a quest rewards some
void GatherReagents(std::vector<ReagentUse>& reagents)
{
    std::array<uint32, UPKEEP_CLASS_SLOTS> families{};
    for (uint8 cls = 1; cls < UPKEEP_CLASS_SLOTS; ++cls)
        if (ChrClassesEntry const* entry = sChrClassesStore.LookupEntry(cls))
            families[cls] = entry->spellfamily;
    for (uint32 spellId = 1; spellId < sSpellMgr->GetSpellInfoStoreSize(); ++spellId)
    {
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info || info->SpellFamilyName == SPELLFAMILY_GENERIC)
            continue;
        SkillLineAbilityMapBounds const bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
        if (bounds.first == bounds.second)
            continue;  // no player learns it (a creature's spell)
        for (uint8 cls = 1; cls < UPKEEP_CLASS_SLOTS; ++cls)
        {
            if (families[cls] != info->SpellFamilyName)
                continue;
            for (int32 const reagent : info->Reagent)
                if (reagent > 0)
                    reagents.push_back({static_cast<uint32>(reagent), cls});
        }
    }
    // Raise Dead names no reagent of its own, and its cost spell may have no skill line ability
    reagents.push_back({ClassReagents::CORPSE_DUST, CLASS_DEATH_KNIGHT});
}

// Player::IsSpellFitByClassAndRace (Player.cpp) for a player whose race and original race are this race
bool SpellFits(uint32 spellId, uint8 cls, uint8 race)
{
    SkillLineAbilityMapBounds const bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
    uint32 const classMask = 1u << (cls - 1);
    uint32 const raceMask = 1u << (race - 1);
    bool fits = bounds.first == bounds.second;
    for (auto ability = bounds.first; !fits && ability != bounds.second; ++ability)
    {
        SkillLineAbilityEntry const* entry = ability->second;
        fits = (!entry->RaceMask || (entry->RaceMask & raceMask)) &&
               (!entry->ClassMask || (entry->ClassMask & classMask)) &&
               GetSkillRaceClassInfo(entry->SkillLine, race, cls) != nullptr;
    }
    return fits;
}

// The races that may learn the trainer spell as this class
uint32 FitRaces(TrainerSpell const& spell, uint8 cls)
{
    uint32 races = 0;
    for (uint8 race = 1; race < UPKEEP_RACE_SLOTS; ++race)
        if (FitsTrainerSpell(spell, [cls, race](uint32 spellId) { return SpellFits(spellId, cls, race); }))
            races |= 1u << (race - 1);
    return races;
}

// The weapon skill line a trainer spell teaches (WU15a): its learn-skill effect (the skill Player::_addSpell sets),
// else its skill line ability, when that line is of the weapon category; 0 = none (a profession or riding spell)
uint32 WeaponSkillOf(uint32 spellId)
{
    uint32 skill = 0;
    if (SpellLearnSkillNode const* learn = sSpellMgr->GetSpellLearnSkill(spellId))
        skill = learn->skill;
    else
    {
        SkillLineAbilityMapBounds const bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
        if (bounds.first != bounds.second)
            skill = bounds.first->second->SkillLine;
    }
    SkillLineEntry const* line = skill ? sSkillLineStore.LookupEntry(skill) : nullptr;
    return line && line->categoryId == SKILL_CATEGORY_WEAPON ? skill : 0;
}

// A weapon skill spell's facts: the races per class the trainer's own test lets learn it (FitRaces) whose class and
// race have the skill line at all (SkillRaceClassInfo: a mage never learns maces)
WeaponSkillFacts WeaponFacts(TrainerSpell const& spell, uint32 skill)
{
    WeaponSkillFacts facts{skill, spell.spellId, {}};
    for (uint8 cls = 1; cls < UPKEEP_CLASS_SLOTS; ++cls)
    {
        uint32 skillRaces = 0;
        for (uint8 race = 1; race < UPKEEP_RACE_SLOTS; ++race)
            if (GetSkillRaceClassInfo(skill, race, cls))
                skillRaces |= 1u << (race - 1);
        facts.races[cls] = skillRaces ? FitRaces(spell, cls) & skillRaces : 0;
    }
    return facts;
}

// World thread, at startup: plain copies only, so the worker never reads the core's stores (`.reload` changes them)
UpkeepGather GatherUpkeep()
{
    PLAYERBOT_CHECK_WORLD_THREAD("Planner::GatherUpkeep");
    UpkeepGather input;
    CreatureTemplateContainer const* templates = sObjectMgr->GetCreatureTemplates();
    std::vector<std::pair<uint32, CreatureTemplate const*>> creatures;
    creatures.reserve(templates->size());
    for (auto const& [entry, creature] : *templates)
        creatures.emplace_back(entry, &creature);
    std::sort(creatures.begin(), creatures.end(),
              [](auto const& a, auto const& b) { return a.first < b.first; });  // the trainer keys are deterministic

    // The vendor entries with a spawn the bots can visit: on a random-bot map, in the normal phase, outside a game
    // event (the arena seasons' too). The needs price their stock at the best offer of any listed vendor, and the
    // funded share is capped at that price, so an event-only vendor (Brewfest's Barleybrew Dark at 50c a unit) left
    // every inn's 5-lot unpaid
    std::unordered_set<uint32> const botMaps(sPlayerbotAIConfig.RandomBotMaps.begin(),
                                             sPlayerbotAIConfig.RandomBotMaps.end());
    std::unordered_set<ObjectGuid::LowType> const creatureEvents = EventCreatureSpawns();
    std::unordered_set<uint32> placedVendors;
    // The same spawns give the tameable beasts (WU21b): templates the core lets a hunter tame, of normal rank (an
    // elite or rare beast outlasts the channel's fight), whose own spells do not break the channel (WU.4), with
    // several standing spawns (UpkeepNeeds::TameTargetSpawns, TameSpawnStands: no patrol, WU.23)
    static_assert(UpkeepNeeds::MOVEMENT_WAYPOINT == WAYPOINT_MOTION_TYPE, "the core's waypoint movement type");
    std::unordered_map<uint32, bool> tameTargets;   // by entry: a tame target, read once per template
    std::unordered_map<uint32, uint32> tameSpawns;  // by entry: the spawns of a tame target
    ContentLocks::LockSet const& locks = ContentLocks::Current();
    uint32 closedTameSpawns = 0;
    for (auto const& [guid, data] : sObjectMgr->GetAllCreatureData())
    {
        // A spawn out of the normal phase is none the bots can visit or tame
        if (!botMaps.count(data.mapid) || creatureEvents.count(guid) || !(data.phaseMask & PHASEMASK_NORMAL))
            continue;
        placedVendors.insert(data.id);
        CreatureTemplate const* beast = sObjectMgr->GetCreatureTemplate(data.id);
        if (!beast || !beast->IsTameable(true) || beast->rank != CREATURE_ELITE_NORMAL)
            continue;
        auto const [target, added] = tameTargets.try_emplace(data.id, false);
        if (added)
            target->second = !BreaksTameChannel(*beast);
        if (!target->second || !UpkeepNeeds::TameSpawnStands(data.movementType))
            continue;
        TameableSpawn const spawn{data.mapid,      data.posX,        data.posY,
                                  data.posZ,       data.id,          static_cast<uint8>(beast->family),
                                  beast->maxlevel, beast->IsExotic()};
        if (!UpkeepNeeds::TameSpawnOpen(
                spawn, locks, [&data](TameableSpawn const&)
                { return sMapMgr->GetZoneId(PHASEMASK_NORMAL, data.mapid, data.posX, data.posY, data.posZ); }))
        {
            ++closedTameSpawns;
            continue;
        }
        ++tameSpawns[data.id];
        input.tameable.push_back(spawn);
    }
    if (!locks.Empty())
        LOG_INFO("server.loading", "Upkeep index: tier {}: left out {} tame target spawns in closed places", locks.tier,
                 closedTameSpawns);
    std::erase_if(input.tameable,
                  [&tameSpawns](auto const& spawn) { return !UpkeepNeeds::TameTargetSpawns(tameSpawns[spawn.entry]); });
    LOG_INFO("playerbots",
             "Upkeep index: {} of {} tameable beast templates break the tame's channel, {} have a single spawn (no "
             "target)",
             std::count_if(tameTargets.begin(), tameTargets.end(), [](auto const& each) { return !each.second; }),
             tameTargets.size(),
             std::count_if(tameSpawns.begin(), tameSpawns.end(),
                           [](auto const& each) { return !UpkeepNeeds::TameTargetSpawns(each.second); }));

    GatherReagents(input.reagents);

    std::unordered_map<Trainer::Trainer const*, uint32> trainerKeys;  // the core keeps one object per trainer id
    std::unordered_set<uint32> itemsSeen;
    for (auto const& [entry, creature] : creatures)
    {
        if (Trainer::Trainer const* trainer = sObjectMgr->GetTrainer(entry))
        {
            auto const [known, added] = trainerKeys.try_emplace(trainer, entry);
            if (added)
            {
                TrainerFacts facts;
                facts.key = entry;
                facts.kind = static_cast<TrainerKind>(trainer->GetTrainerType());
                facts.requirement = trainer->GetTrainerRequirement();
                facts.spells.reserve(trainer->GetSpells().size());
                bool const classTrainer =
                    facts.kind == TrainerKind::Class && facts.requirement && facts.requirement < UPKEEP_CLASS_SLOTS;
                for (Trainer::Spell const& spell : trainer->GetSpells())
                {
                    TrainerSpell copy;
                    copy.spellId = spell.SpellId;
                    copy.moneyCost = spell.MoneyCost;
                    copy.reqSkillLine = spell.ReqSkillLine;
                    copy.reqSkillRank = spell.ReqSkillRank;
                    std::copy(spell.ReqAbility.begin(), spell.ReqAbility.end(), copy.reqAbility.begin());
                    copy.reqLevel = spell.ReqLevel;
                    if (SpellInfo const* info = sSpellMgr->GetSpellInfo(spell.SpellId))
                    {
                        std::size_t taught = 0;
                        for (SpellEffectInfo const& effect : info->GetEffects())
                            if (effect.Effect == SPELL_EFFECT_LEARN_SPELL && effect.TriggerSpell)
                                copy.teaches[taught++] = effect.TriggerSpell;
                    }
                    std::size_t required = 0;
                    for (auto const& [spellId, needed] : sSpellMgr->GetSpellsRequiredForSpellBounds(spell.SpellId))
                    {
                        if (required == copy.reqSpells.size())
                        {
                            LOG_ERROR("playerbots", "Upkeep index: spell {} has more than {} spell_required rows",
                                      spellId, copy.reqSpells.size());
                            break;
                        }
                        copy.reqSpells[required++] = needed;
                    }
                    facts.spells.push_back(copy);
                    // Weapon masters are tradeskill trainers; their weapon skill spells (WU15a)
                    if (facts.kind == TrainerKind::Tradeskill)
                        if (uint32 const skill = WeaponSkillOf(spell.SpellId))
                            input.weaponSkills.push_back(WeaponFacts(copy, skill));
                    // Class trainers teach their class; riding trainers any class
                    if (classTrainer || facts.kind == TrainerKind::Mount)
                    {
                        SpellFit fit{facts.kind, facts.requirement, spell.SpellId, {}};
                        for (uint8 cls = 1; cls < UPKEEP_CLASS_SLOTS; ++cls)
                            if (facts.kind == TrainerKind::Mount || cls == facts.requirement)
                                fit.races[cls] = FitRaces(copy, cls);
                        input.fits.push_back(fit);
                    }
                }
                input.trainers.push_back(std::move(facts));
            }
            input.trainerEntries.emplace_back(entry, known->second);
        }

        if (!(creature->npcflag & UNIT_NPC_FLAG_VENDOR) || !placedVendors.count(entry))
            continue;
        VendorItemData const* items = sObjectMgr->GetNpcVendorItemList(entry);
        if (!items)
            continue;
        if (items->Empty())
        {
            ++input.emptyVendors;
            continue;
        }
        for (VendorItem const* sold : items->m_items)
        {
            if (!sold)
                continue;
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(sold->item);
            if (!proto)
            {
                ++input.missingItems;
                continue;
            }
            input.vendorItems.push_back(
                {entry, sold->item, sold->maxcount, sold->incrtime, sold->ExtendedCost, sold->IsGoldRequired(proto)});
            if (itemsSeen.insert(sold->item).second)
                input.items.push_back(FactsOf(proto));
        }
    }
    return input;
}

std::string TrainerCounts(UpkeepStats const& s)
{
    std::string text;
    for (std::size_t kind = 0; kind < TRAINER_KIND_COUNT; ++kind)
        text += Acore::StringFormat("{}{} {} ({} spells)", text.empty() ? "" : ", ", s.trainers[kind],
                                    TRAINER_KIND_NAMES[kind], s.trainerSpells[kind]);
    return text;
}

std::string ClassCounts(UpkeepStats const& s)
{
    std::string text;
    for (std::size_t cls = 1; cls < UPKEEP_CLASS_SLOTS; ++cls)
        if (*CLASS_NAMES[cls])
            text += Acore::StringFormat("{}{} {}", text.empty() ? "" : ", ", CLASS_NAMES[cls], s.classSpells[cls]);
    return text;
}

// Each weapon skill line with the classes that may learn it (a bit per class id - 1, any race)
std::string WeaponCounts(UpkeepIndex const& index)
{
    std::string text;
    for (WeaponSkill const& weapon : index.weaponSkills)
    {
        uint32 classes = 0;
        for (std::size_t cls = 1; cls < UPKEEP_CLASS_SLOTS; ++cls)
            if (weapon.races[cls])
                classes |= 1u << (cls - 1);
        text += Acore::StringFormat("{}{}:{:#x}", text.empty() ? "" : " ", weapon.skill, classes);
    }
    return text;
}

std::string KindCounts(UpkeepStats const& s)
{
    std::string text;
    for (std::size_t kind = 0; kind < UPKEEP_STOCK_COUNT; ++kind)
        text += Acore::StringFormat("{}{} {} vendors / {} items", text.empty() ? "" : ", ", UPKEEP_STOCK_NAMES[kind],
                                    s.vendors[kind], s.items[kind]);
    return text;
}

// A weapon it wields or carries, by the skill line it needs, once each (WU15a); one its class can never use is none
void AddWeapon(Snapshot& snapshot, Player* bot, Item const* item)
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || proto->Class != ITEM_CLASS_WEAPON || !(proto->AllowableClass & bot->getClassMask()))
        return;
    uint32 const skill = proto->GetSkill();
    if (!skill || skill > std::numeric_limits<uint16>::max())
        return;
    for (OwnedWeapon const& owned : snapshot.ownedWeaponSkills)
        if (owned.skill == skill)
            return;
    snapshot.ownedWeaponSkills.push_back({static_cast<uint16>(skill), bot->GetSkillValue(skill) > 0});
}

// A profession tool it holds, once each (professions WR1, NR20): a TOOLS row by its item id (a jeweler's kit and
// grinder have no tool category); an item a cast asks for by its tool category (a knife, a rod, a pick, a hammer, a
// spanner, a stone), not a shaman's totem; or a fishing pole
void AddTool(Snapshot& snapshot, Item const* item)
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto)
        return;
    TotemCategoryEntry const* category =
        proto->TotemCategory ? sTotemCategoryStore.LookupEntry(proto->TotemCategory) : nullptr;
    bool const tool = category && category->categoryType != TOTEM_CATEGORY_TYPE_TOTEM;
    bool const pole = proto->Class == ITEM_CLASS_WEAPON && proto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE;
    if ((ProfessionRules::IsProfessionTool(proto->ItemId, tool) || pole) &&
        std::find(snapshot.toolsHeld.begin(), snapshot.toolsHeld.end(), proto->ItemId) == snapshot.toolsHeld.end())
        snapshot.toolsHeld.push_back(proto->ItemId);
}

// The spells of the bot's profession skill lines (professions WR1): one pass over its spell map with the skill line
// lookup of each spell, at the snapshot's cadence on the bot's map thread, never per tick. The rank spells that teach
// a profession (Apprentice Tailoring) are no recipes
std::vector<uint32> RecipesOf(Player* bot)
{
    std::vector<uint32> recipes;
    for (auto const& [spellId, spell] : bot->GetSpellMap())
    {
        if (!spell || spell->State == PLAYERSPELL_REMOVED)
            continue;
        SkillLineAbilityMapBounds const bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
        bool profession = false;
        for (auto ability = bounds.first; ability != bounds.second && !profession; ++ability)
            profession = IsProfessionSkill(ability->second->SkillLine);
        if (!profession)
            continue;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (info && !info->IsProfession())
            recipes.push_back(spellId);
    }
    std::sort(recipes.begin(), recipes.end());
    return recipes;
}

// WPC42: of its recipes, the ones whose wait runs. Only a spell with a craft's wait is asked for it (its shared
// category counts)
std::vector<uint32> CoolingOf(Player* bot, std::vector<uint32> const& recipes)
{
    std::vector<uint32> cooling;
    for (uint32 const spellId : recipes)
        if (SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
            info &&
            std::max(info->RecoveryTime, info->CategoryRecoveryTime) / IN_MILLISECONDS >= Recipes::LONG_WAIT_SECONDS &&
            bot->GetSpellHistory()->HasCooldown(info))
            cooling.push_back(spellId);
    return cooling;
}

// WPC41: the bot's rank with a faction, on its map thread or the world thread
int32 RankWith(Player const* bot, uint32 faction)
{
    FactionEntry const* entry = sFactionStore.LookupEntry(faction);
    return entry ? static_cast<int32>(bot->GetReputationMgr().GetRank(entry)) : Recipes::NO_STANDING;
}

// The professions' needs read these (WR4a): the person and the rank ladder of each of its professions from the recipe
// index (the rungs a trainer teaches), and its rank with the factions the index's recipe items name (WPC41); a tool's
// price and vendors are the upkeep index's Tool offers (WR5b). Memory reads at the snapshot's cadence
void FillProfessions(Player* bot, Snapshot& snapshot)
{
    snapshot.person = BotProfessionMgr::instance().Find(bot->GetGUID().GetCounter());
    if (!snapshot.person)
        return;
    // The ladders of every profession of the person, mains and secondary ones; the rung's skill requirement is its
    // reqRank (its reqSkill is the skill line)
    if (RecipeIndexReady())
        if (std::shared_ptr<Recipes::RecipeIndex const> const recipes = CurrentRecipeIndex())
        {
            for (ProfessionRules::ProfessionInfo const& info : ProfessionRules::PROFESSIONS)
                if (ProfessionRules::Has(*snapshot.person, info.Which))
                    for (Recipes::Rung const& rung : recipes->Ladder(static_cast<uint16>(info.Which)))
                        if (rung.trainers > 0)
                            snapshot.ladders.push_back(
                                {rung.skill, rung.spell, rung.cap, rung.copper, rung.reqRank, rung.reqLevel});
            for (uint32 const faction : recipes->StandingFactions())
                snapshot.standings.push_back({faction, RankWith(bot, faction)});
        }
}

void AddStock(Snapshot& snapshot, UpkeepIndex const* index, Item const* item, uint8 cls)
{
    ItemTemplate const* proto = item->GetTemplate();
    if (!proto)
        return;
    UpkeepItemFacts const facts = FactsOf(proto);
    StockMask const kinds = index ? index->KindsOf(facts, cls) : StockKinds(facts);
    if (!kinds)
        return;
    for (StockItem& entry : snapshot.stock)
        if (entry.item == facts.item)
        {
            entry.count += item->GetCount();
            return;
        }
    snapshot.stock.push_back(StockEntryOf(facts, kinds, item->GetCount()));
}

// The bag items the stock counts: every bag, quivers, ammo pouches and soul bags too
template <class Visit>
void VisitBagItems(Player* bot, Visit visit)
{
    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            visit(item);
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag const* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                if (Item const* item = bag->GetItemByPos(static_cast<uint8>(slot)))
                    visit(item);
}

// The bank's item slots and bank bags (the skill path's materials, WR11)
template <class Visit>
void VisitBankItems(Player* bot, Visit visit)
{
    for (uint8 slot = BANK_SLOT_ITEM_START; slot < BANK_SLOT_ITEM_END; ++slot)
        if (Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot))
            visit(item);
    for (uint8 bagSlot = BANK_SLOT_BAG_START; bagSlot < BANK_SLOT_BAG_END; ++bagSlot)
        if (Bag const* bag = bot->GetBagByPos(bagSlot))
            for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
                if (Item const* item = bag->GetItemByPos(static_cast<uint8>(slot)))
                    visit(item);
}

// A profession material it holds (WR11), by item, bags and bank apart: a trade good, reagent, gem or recipe item, and
// of any class what a recipe uses or makes or a quest that teaches asks for (Recipes::HeldAsMaterial)
void AddMaterial(Snapshot& snapshot, Item const* item, bool bank, Recipes::RecipeIndex const* recipes)
{
    ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
    if (!proto || !Recipes::HeldAsMaterial(proto->Class, proto->ItemId, recipes))
        return;
    auto found = std::find_if(snapshot.materials.begin(), snapshot.materials.end(),
                              [proto](MaterialHeld const& held) { return held.item == proto->ItemId; });
    if (found == snapshot.materials.end())
        found = snapshot.materials.insert(snapshot.materials.end(), MaterialHeld{proto->ItemId, 0, 0});
    (bank ? found->bank : found->bags) += item->GetCount();
}

// What the stock counts by (WU6): the pet's diet, the ammo the ranged weapon fires and the equipped ammo's damage (the
// item usage keeps only ammo at least as good; an empty quiver counts as none equipped)
void FillStockFacts(Player* bot, Snapshot& snapshot)
{
    if (Pet* pet = bot->GetPet())
        if (pet->getPetType() == HUNTER_PET)
            if (CreatureTemplate const* creature = pet->GetCreatureTemplate())
                if (CreatureFamilyEntry const* family = sCreatureFamilyStore.LookupEntry(creature->family))
                    snapshot.petDiet = static_cast<uint8>(family->petFoodMask);
    if (Item const* ranged = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_RANGED))
        if (ItemTemplate const* proto = ranged->GetTemplate())
            if (proto->Class == ITEM_CLASS_WEAPON)
                snapshot.ammoSubClass = AmmoFor(proto->SubClass);
    if (uint32 const ammo = Upkeep::EquippedAmmoId(bot))
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(ammo))
            snapshot.ammoDamage = AmmoDamageOf(proto->Damage[0].DamageMin, proto->Damage[0].DamageMax);
}

// FitsTrainerSpell asked of the core, one call per spell
bool FitsDirect(Player* bot, TrainerSpell const& spell)
{
    return FitsTrainerSpell(spell, [bot](uint32 spellId) { return bot->IsSpellFitByClassAndRace(spellId); });
}

// What a trainer counts as known: the spell or a higher rank of it, in the active spec
auto HasRankOf(Player* bot)
{
    return [bot](uint32 spellId)
    {
        return HasSpellOrHigherRank(
            spellId, [bot](uint32 id) { return bot->HasSpell(id); },
            [](uint32 id) { return sSpellMgr->GetNextSpellInChain(id); });
    };
}

// The known bits (the trainer's Known state: the spell, or every spell it teaches) and the can-learn bits
// (FitsTrainerSpell, precomputed per class and race in the index; a bot whose race differs from its original race asks
// the core): the class lists are the union over both factions' trainers
void FillKnown(Player* bot, TrainerList const* list, std::vector<std::uint64_t>& known,
               std::vector<std::uint64_t>& canLearn)
{
    if (!list)
        return;
    known = SpellBits(list->spells.size());
    canLearn = SpellBits(list->spells.size());
    auto const hasSpell = HasRankOf(bot);
    uint8 const cls = bot->getClass();
    uint8 const race = bot->getRace();
    bool const precomputed = race == bot->getRace(true);
    for (std::size_t position = 0; position < list->spells.size(); ++position)
    {
        TrainerSpell const& spell = list->spells[position];
        if (KnowsTrainerSpell(spell, hasSpell))
            SetSpellBit(known, position);
        if (precomputed ? list->Fits(position, cls, race) : FitsDirect(bot, spell))
            SetSpellBit(canLearn, position);
    }
}

// The direct forms of the can-learn and off-list bits (one core call per list spell), against which `planner needs`
// checks the snapshot's precomputed ones: the number of positions that differ
std::size_t FitDifferences(Player* bot, TrainerList const* list, std::vector<std::uint64_t> const& canLearn)
{
    std::size_t differ = 0;
    if (list)
        for (std::size_t position = 0; position < list->spells.size(); ++position)
            if (HasSpellBit(canLearn, position) != FitsDirect(bot, list->spells[position]))
                ++differ;
    return differ;
}

std::size_t OffListDifferences(Player* bot, TrainerList const* list, TrainerList const* riding,
                               std::vector<std::uint64_t> const& met)
{
    std::size_t differ = 0;
    if (!list)
        return differ;
    auto const hasSpell = HasRankOf(bot);
    for (std::size_t position = 0; position < list->spells.size(); ++position)
    {
        bool known = true;
        for (uint32 const ability : list->spells[position].Required())
            if (ability && list->Find(ability) == TrainerList::NOT_FOUND &&
                list->Teacher(ability) == TrainerList::NOT_FOUND &&
                (!riding || riding->Find(ability) == TrainerList::NOT_FOUND) && !hasSpell(ability))
                known = false;
        if (known != HasSpellBit(met, position))
            ++differ;
    }
    return differ;
}
}  // namespace

void StartUpkeepIndex()
{
    UpkeepIndexState expected = UpkeepIndexState::NotStarted;
    if (!upkeepState.compare_exchange_strong(expected, UpkeepIndexState::Building))
        return;  // once: trainers and vendor lists are static after startup

    auto const gatherStart = std::chrono::steady_clock::now();
    auto input = std::make_shared<UpkeepGather>(GatherUpkeep());
    uint32 const gatherMs = MsSince(gatherStart);
    LOG_INFO("server.loading",
             "Upkeep index: gathered {} trainers for {} creature entries, {} vendor rows of {} items, {} class reagent "
             "uses in {} ms ({} empty vendor lists, {} rows without an item template)",
             input->trainers.size(), input->trainerEntries.size(), input->vendorItems.size(), input->items.size(),
             input->reagents.size(), gatherMs, input->emptyVendors, input->missingItems);

    bool const posted = Pool().Post(
        [input, gatherMs]
        {
            auto const buildStart = std::chrono::steady_clock::now();
            try
            {
                auto index = std::make_shared<UpkeepIndex>(UpkeepIndex::Build(std::move(*input)));
                index->version = PUBLISHED_VERSION;
                index->stats.gatherMs = gatherMs;
                index->stats.buildMs = MsSince(buildStart);
                UpkeepStats const& s = index->stats;
                LOG_INFO("playerbots",
                         "Upkeep index built in {} ms on a worker: trainers {}; class spells: {}; vendors per kind: "
                         "{}; {} class reagent items, {} currency-only rows skipped, {} duplicate trainers, {} spell "
                         "conflicts; {} weapon skills at {} weapon masters (skill:classes {}); {} tameable beast "
                         "spawns of {} entries; about {:.2f} MB (estimate)",
                         s.buildMs, TrainerCounts(s), ClassCounts(s), KindCounts(s), s.reagentItems, s.currencyOnly,
                         s.duplicateTrainers, s.spellConflicts, s.weaponSkills, s.weaponMasters, WeaponCounts(*index),
                         s.tameableSpawns, s.tameableEntries, static_cast<double>(s.estimatedBytes) / BYTES_PER_MB);
                upkeepBook.Publish(std::move(index));
                upkeepState.store(UpkeepIndexState::Ready, std::memory_order_release);
            }
            catch (std::exception const& e)
            {
                upkeepState.store(UpkeepIndexState::Failed, std::memory_order_release);
                LOG_ERROR("playerbots", "Upkeep index: the build failed: {}", e.what());
            }
        });
    if (!posted)
    {
        upkeepState.store(UpkeepIndexState::Failed, std::memory_order_release);
        LOG_ERROR("server.loading", "Upkeep index: the planner pool is not running; no upkeep index");
    }
}

std::shared_ptr<UpkeepIndex const> CurrentUpkeepIndex() { return upkeepBook.Current(); }

bool UpkeepIndexReady() { return upkeepState.load(std::memory_order_acquire) == UpkeepIndexState::Ready; }

std::vector<std::string> UpkeepIndexStatus()
{
    UpkeepIndexState const state = upkeepState.load(std::memory_order_acquire);
    std::shared_ptr<UpkeepIndex const> const index = state == UpkeepIndexState::Ready ? CurrentUpkeepIndex() : nullptr;
    if (!index)
        return {Acore::StringFormat("PLANNER upkeep index: {}", state == UpkeepIndexState::Building ? "building"
                                                                : state == UpkeepIndexState::Failed ? "failed"
                                                                                                    : "not started")};
    UpkeepStats const& s = index->stats;
    return {Acore::StringFormat("PLANNER upkeep index: ready, trainers {}, {} creature entries ({} orphan); {} class "
                                "reagent items, {} currency-only rows skipped, gathered in {} ms, built in {} ms on a "
                                "worker, about {:.2f} MB (estimate)",
                                TrainerCounts(s), s.trainerEntries, s.orphanEntries, s.reagentItems, s.currencyOnly,
                                s.gatherMs, s.buildMs, static_cast<double>(s.estimatedBytes) / BYTES_PER_MB),
            Acore::StringFormat("PLANNER upkeep class spells: {}", ClassCounts(s)),
            Acore::StringFormat("PLANNER upkeep vendors per kind: {}", KindCounts(s))};
}

namespace
{
// The riding skill the best known mount of each kind needs (AddRiding: a rank is done with its mount): one pass over
// the spell map of a bot with riding skill, the mounts as CheckMountStateAction's CollectMountData tells them
void FillMounts(Player* bot, Snapshot& snapshot)
{
    if (!bot->GetPureSkillValue(SKILL_RIDING))
        return;
    for (auto const& [spellId, entry] : bot->GetSpellMap())
    {
        if (entry->State == PLAYERSPELL_REMOVED || !entry->Active)
            continue;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
        if (!info || info->Effects[0].ApplyAuraName != SPELL_AURA_MOUNTED || info->IsPassive())
            continue;
        // Winged Steed of the Ebon Blade scales from a ground speed: a flyer
        bool const flying = info->Effects[1].ApplyAuraName == SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED ||
                            info->Effects[2].ApplyAuraName == SPELL_AURA_MOD_INCREASE_MOUNTED_FLIGHT_SPEED ||
                            spellId == SPELL_WINGED_STEED;
        uint16 const skill = static_cast<uint16>(PlayerbotSpellRepository::Instance().GetRequiredRidingSkill(info));
        uint16& best = flying ? snapshot.flyingMountSkill : snapshot.groundMountSkill;
        best = std::max(best, skill);
    }
}

void FillReagents(Player* bot, Snapshot& snapshot)
{
    ClassReagents::Lists lists = ClassReagentReader::Read(bot);
    snapshot.knownReagents = std::move(lists.kept);
    snapshot.boughtReagents = std::move(lists.bought);
}

}  // namespace

StockDecision StockFor(Player* bot, PlayerbotAI* botAI, ItemTemplate const* proto)
{
    StockDecision decision;
    std::shared_ptr<UpkeepIndex const> const index = UpkeepIndexReady() ? CurrentUpkeepIndex() : nullptr;
    if (!index || !proto || !botAI->KeepsPossessions())
        return decision;
    uint8 const cls = bot->getClass();
    UpkeepItemFacts const facts = FactsOf(proto);
    // A kind the bot is granted keeps the generic rules; demand's verdict alone keeps food, water and poison (WU37b)
    StockMask kinds = index->KindsOf(facts, cls) &
                      static_cast<StockMask>(~(StockBit(UpkeepStock::Mount) | UpkeepNeeds::DEMAND_KINDS));
    for (std::size_t slot = 0; slot < UPKEEP_STOCK_COUNT; ++slot)
        if (UpkeepStock const kind = static_cast<UpkeepStock>(slot);
            (kinds & StockBit(kind)) && Upkeep::Granted(bot, UpkeepNeeds::KindOf(kind), true))
            kinds &= static_cast<StockMask>(~StockBit(kind));
    if (!kinds)
        return decision;
    Snapshot snapshot;
    snapshot.cls = cls;
    snapshot.race = bot->getRace(true);
    snapshot.level = static_cast<uint8>(bot->GetLevel());
    snapshot.traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
    FillStockFacts(bot, snapshot);
    if (kinds & StockBit(UpkeepStock::Reagent))
        FillReagents(bot, snapshot);
    VisitBagItems(bot, [&](Item const* item) { AddStock(snapshot, index.get(), item, cls); });
    StockItem entry = StockEntryOf(facts, kinds, 0);
    for (StockItem const& owned : snapshot.stock)
        if (owned.item == entry.item)
            entry.count = owned.count;
    UpkeepNeeds::NeedRates rates;
    UpkeepNeeds::FillUse(rates,
                         botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet());
    UpkeepNeeds::StockKeep const keep = UpkeepNeeds::KeepOf(index.get(), snapshot, rates, entry);
    decision.decided = keep.verdict != UpkeepNeeds::StockVerdict::None;
    decision.buy = keep.verdict == UpkeepNeeds::StockVerdict::Buy;
    decision.kept = keep.verdict >= UpkeepNeeds::StockVerdict::Keep;
    decision.keep = keep.keep;
    decision.lack = keep.lack;
    return decision;
}

bool WeaponToLearn(Player* bot, ItemTemplate const* proto)
{
    if (!proto || proto->Class != ITEM_CLASS_WEAPON || !(proto->AllowableClass & bot->getClassMask()))
        return false;
    uint32 const skill = proto->GetSkill();
    if (!skill || bot->GetSkillValue(skill) > 0)
        return false;
    std::shared_ptr<UpkeepIndex const> const index = UpkeepIndexReady() ? CurrentUpkeepIndex() : nullptr;
    WeaponSkill const* weapon = index ? index->Weapon(skill) : nullptr;
    return weapon && weapon->Fits(bot->getClass(), bot->getRace()) && weapon->reqLevel <= bot->GetLevel();
}

// The hunter's pet (WU21b): the summoned one, else the stable's current or unslotted pet (dismissed or dead), which
// the core's Tame Beast counts as a pet too (Unit::InitTamedPet)
PetStable::PetInfo const* StablePet(Player* bot)
{
    PetStable const* stable = bot->GetPetStable();
    if (!stable)
        return nullptr;
    return stable->CurrentPet ? &*stable->CurrentPet : stable->GetUnslottedHunterPet();
}

void FillPet(Player* bot, Snapshot& snapshot)
{
    snapshot.knowsTameBeast = bot->HasSpell(UpkeepNeeds::SPELL_TAME_BEAST);
    snapshot.tamesExotic = bot->CanTameExoticPets();
    uint32 entry = 0;
    if (Pet* pet = bot->GetPet(); pet && pet->getPetType() == HUNTER_PET)
    {
        entry = pet->GetEntry();
        snapshot.petLevel = static_cast<uint8>(pet->GetLevel());
        snapshot.hasPet = true;
    }
    else if (PetStable::PetInfo const* info = StablePet(bot))
    {
        entry = info->CreatureId;
        snapshot.petLevel = info->Level;
        snapshot.hasPet = true;
    }
    if (CreatureTemplate const* creature = entry ? sObjectMgr->GetCreatureTemplate(entry) : nullptr)
        snapshot.petFamily = static_cast<uint8>(creature->family);
    // The stable (WU21c): an empty bought slot, else the next slot's price as the core's HandleBuyStableSlot reads it
    PetStable const* stable = bot->GetPetStable();
    uint8 const slots = stable ? stable->MaxStabledPets : 0;
    for (uint8 slot = 0; slot < slots && slot < MAX_PET_STABLES; ++slot)
        snapshot.stableFree = snapshot.stableFree || !stable->StabledPets[slot];
    if (StableSlotPricesEntry const* price =
            slots < MAX_PET_STABLES ? sStableSlotPricesStore.LookupEntry(slots + 1) : nullptr)
        snapshot.stableSlotPrice = price->Price;
}

void FillUpkeep(Player* bot, Snapshot& snapshot)
{
    auto const started = std::chrono::steady_clock::now();
    std::shared_ptr<UpkeepIndex const> const index = UpkeepIndexReady() ? CurrentUpkeepIndex() : nullptr;
    uint8 const cls = bot->getClass();

    FillStockFacts(bot, snapshot);
    if (cls == CLASS_HUNTER)
        FillPet(bot, snapshot);
    // The bag walk also takes the weapons and the profession tools
    for (EquipmentSlots const slot : {EQUIPMENT_SLOT_MAINHAND, EQUIPMENT_SLOT_OFFHAND, EQUIPMENT_SLOT_RANGED})
    {
        Item const* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        AddWeapon(snapshot, bot, item);
        AddTool(snapshot, item);
    }
    std::shared_ptr<Recipes::RecipeIndex const> const recipes = RecipeIndexReady() ? CurrentRecipeIndex() : nullptr;
    VisitBagItems(bot,
                  [&](Item const* item)
                  {
                      AddStock(snapshot, index.get(), item, cls);
                      AddWeapon(snapshot, bot, item);
                      AddTool(snapshot, item);
                      AddMaterial(snapshot, item, false, recipes.get());
                  });
    VisitBankItems(bot, [&](Item const* item) { AddMaterial(snapshot, item, true, recipes.get()); });
    // What it holds for a guild order's craft is no material of its own (guilds WGU4c)
    std::shared_ptr<GuildOrderRules::BotOrders const> const orders = Guilds::OrdersOf(bot->GetGUID().GetCounter());
    for (MaterialHeld& held : snapshot.materials)
        if (uint32 const ordered = GuildOrderRules::HeldForCrafts(*orders, held.item))
        {
            uint32 const own = GuildOrderRules::OwnOf(held.bags + held.bank, ordered);
            held.bank = std::min(held.bank, own);
            held.bags = own - held.bank;
        }
    std::erase_if(snapshot.materials, [](MaterialHeld const& held) { return !held.bags && !held.bank; });
    std::sort(snapshot.materials.begin(), snapshot.materials.end(),
              [](MaterialHeld const& a, MaterialHeld const& b) { return a.item < b.item; });
    std::sort(snapshot.ownedWeaponSkills.begin(), snapshot.ownedWeaponSkills.end(),
              [](OwnedWeapon const& a, OwnedWeapon const& b) { return a.skill < b.skill; });
    std::sort(snapshot.toolsHeld.begin(), snapshot.toolsHeld.end());
    snapshot.knownRecipes = RecipesOf(bot);
    snapshot.coolingRecipes = CoolingOf(bot, snapshot.knownRecipes);
    FillProfessions(bot, snapshot);

    if (index)
    {
        snapshot.upkeepVersion = index->version;
        TrainerList const* classList = index->ClassList(cls);
        TrainerList const* riding = index->RidingList(bot->getRace(true));
        FillKnown(bot, classList, snapshot.knownClassSpells, snapshot.canLearnClassSpells);
        FillReagents(bot, snapshot);
        FillKnown(bot, riding, snapshot.knownRidingSpells, snapshot.canLearnRidingSpells);
        FillMounts(bot, snapshot);
        if (classList)
            snapshot.offListMetClassSpells = OffListMet(*classList, riding, HasRankOf(bot));
    }
    // Its own PerfMonitor row (map-thread microseconds; `planner needs` calls add world-thread samples)
    auto const us =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "planner snapshot upkeep"))
        row->Record(static_cast<uint64>(std::max<long long>(us, 0)));
}

UpkeepNeeds::NeedList ComputeErrandNeeds(PlayerbotAI* botAI, Snapshot const& snapshot, UpkeepIndex const& index,
                                         bool planned)
{
    auto const started = std::chrono::steady_clock::now();
    UpkeepNeeds::NeedList list = UpkeepNeeds::ComputeNeeds(snapshot, index, *NeedRatesOf(botAI, snapshot));
    // On an errand trip each need spends what is left of the trip's plan (PN32); before and after it, plain Fund
    auto const* errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    if (planned && errands && errands->funds)
        UpkeepNeeds::ApplyTripFunds(list, *errands->funds);
    auto const us =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "errand needs computed"))
        row->Record(static_cast<uint64>(std::max<long long>(us, 0)));
    return list;
}

// Demand's buys (item use WI9b): the slots it would buy for, from its cached answer (on the bot's map thread, or on
// the world thread while the map threads wait); a bot granted consumables buys none (WI.9)
void FillUseWants(UpkeepNeeds::NeedRates& rates, PlayerbotAI* botAI)
{
    if (!ItemUse::DemandAnswers(botAI) || Upkeep::Granted(botAI->GetBot(), UpkeepKind::Consumable))
        return;
    ItemUse::DemandAnswer const& answer = ItemUse::DemandOf(botAI);
    for (ItemUse::DemandLine const& line : answer.lines)
    {
        if (!line.buyUnits || ItemUse::UpkeepStockSlot(line.slot))
            continue;  // food, drink and coatings are upkeep's stock needs (FillStockWants)
        UpkeepNeeds::UseWant want;
        want.units = line.buyUnits;
        want.target = line.wantedStock;
        want.slot = static_cast<uint8>(line.slot);
        for (ItemUse::DemandBuy const& buy : answer.buys)
            if (buy.slot == line.slot)
                want.items.push_back(buy.entry);
        rates.useWants.push_back(std::move(want));
    }
}

namespace
{
// The bag lines' candidates (WA4b): the generic bags any class and race may carry that a player can trade, of every
// quality (economy EC55b: a bot asks for the best bag a tailor can make), read once from the item templates (immutable
// after the load), so a buy list looks up a few dozen entries, never the index
std::vector<ItemTemplate const*> const& BagCandidates()
{
    static std::vector<ItemTemplate const*> const bags = []
    {
        std::vector<ItemTemplate const*> found;
        for (auto const& [entry, proto] : *sObjectMgr->GetItemTemplateStore())
            if (proto.Class == ITEM_CLASS_CONTAINER && proto.SubClass == ITEM_SUBCLASS_CONTAINER &&
                proto.ContainerSlots > 0 && proto.BuyPrice > 0 && proto.AllowableClass == -1 &&
                proto.AllowableRace == -1 && proto.Bonding != BIND_WHEN_PICKED_UP)
                found.push_back(&proto);
        return found;
    }();
    return bags;
}
}  // namespace

AuctionRules::CopperWeight CopperWeightOf(PlayerbotAI* botAI)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    GoalApply::BotGoals const* goals = bot ? botAI->planner.goals.get() : nullptr;
    if (!goals || !goals->plan)
        return {};
    Planner::Goals::Need const need = Planner::Goals::NeedAt(goals->plan->ranked.need, bot->GetMoney());
    return {need.exchange, need.factor};
}

std::function<uint32(ItemTemplate const*)> BagWorthOf(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    WorldTravel::SlotBand const& band =
        sPlayerbotAIConfig.WorldTravel.SlotBands[WorldTravel::LevelBand(bot->GetLevel())];
    WorldTravel::SlotRates const rates = WorldTravel::CurrentRates(
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet(), band);
    uint32 const freeSlots = WorldTravel::FreeGeneralSlots(bot);
    uint32 const smallest = ItemUsageValue::SmallestBagSize(bot);
    return [botAI, rates, freeSlots, smallest, horizon = band.BagHorizonHours](ItemTemplate const* proto) -> uint32
    {
        if (proto->ContainerSlots <= smallest || BankMail::UnitsOf(botAI->bankMail.mail.units, proto->ItemId))
            return 0;
        return WorldTravel::BagWorth(rates, freeSlots, proto->ContainerSlots, smallest, horizon);
    };
}

namespace
{
// The submit's market answer still is what a new one would be: the same share and published values, and demand's cache
// not built again since. That cache is asked first, as a new answer asks it: it is refreshed when it is due
bool MarketHolds(PlayerbotAI* botAI, SubmitKept::Market const& market, float share,
                 std::shared_ptr<AuctionIndex::Snapshot const> const& index,
                 std::shared_ptr<AuctionRules::Table const> const& reference)
{
    if (!market.known || market.share != share || market.index != index || market.reference != reference)
        return false;
    ItemUse::DemandOf(botAI);
    return market.demandMs == ItemUse::DemandBuiltMs(botAI);
}
}  // namespace

std::vector<AuctionRules::BuyLine> BuyListOf(PlayerbotAI* botAI, std::function<uint32(uint32)> const& houseCopper,
                                             std::function<uint32(uint32)> const& runUnits)
{
    std::vector<AuctionRules::BuyLine> lines;
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->KeepsPossessions())
        return lines;

    // What waits in the bot's mail counts as had in every line (needs and errands NR.7). Read here too: a lot won since
    // the last mail visit is paid for. Every caller is on the bot's map thread or the world thread (BankMailService.h)
    BankMail::MailKnowledge& mail = botAI->bankMail.mail;
    BankMail::ReadMailUnits(bot, mail);

    // Every line at one copper weight, the need factor at the money held now (AH.5, AH.19). A vendor's price caps a
    // use or bag line only where a spawned vendor stocks the item; until the reference table is built every template
    // price still caps, so no ceiling rises by accident
    AuctionRules::CopperWeight const weight = CopperWeightOf(botAI);
    std::shared_ptr<AuctionRules::Table const> const reference = AuctionReference::Current();
    auto const stockedCopper = [&reference](uint32 item, uint32 copper)
    {
        if (!reference)
            return copper;
        AuctionRules::ItemInput const* input = reference->Input(item);
        return input && input->vendorStocked ? copper : 0u;
    };

    // Item use's lines (WA.6: no gear; economy EC59b, EC.26): per slot under its stock the use item, a vendor's or a
    // player's make, that saves the bot most over its price; food, drink, buff food and poisons stay upkeep's
    // (FillUseWants, FillStockWants). The buffs and coatings are the Buff owner's, last in the list and paid after the
    // gear. The price is the house's at the auctioneer, the index's typical one anywhere else
    std::shared_ptr<AuctionIndex::Snapshot const> const index = AuctionIndex::Current();
    if (!Upkeep::Granted(bot, UpkeepKind::Consumable))
    {
        auto const typical = [&index](uint32 item)
        {
            AuctionIndex::ItemEntry const* entry = index ? index->Find(item) : nullptr;
            return entry ? entry->typical.unitPrice : 0u;
        };
        std::function<uint32(uint32)> const house = houseCopper ? houseCopper : typical;
        // At the typical prices a goals submit asks once and keeps the answer (PlannerSubmitKept.h)
        SubmitKept* const submit = houseCopper ? nullptr : botAI->planner.submit;
        SubmitKept::Market own;
        SubmitKept::Market& market = submit ? submit->market : own;
        float const share = AuctionRules::WorthShare(weight);
        if (!submit || !MarketHolds(botAI, market, share, index, reference))
        {
            // Logic cost LH25: why this answer is computed, one count row each. In a submit that has an answer,
            // demand's cache was built again since, or a value it was computed from changed
            bool const sameValues = market.share == share && market.index == index && market.reference == reference;
            char const* const cause = houseCopper     ? "auction use wants: house prices"
                                      : !submit       ? "auction use wants: outside submit"
                                      : !market.known ? "auction use wants: submit first"
                                      : sameValues    ? "auction use wants: submit again, demand"
                                                      : "auction use wants: submit again, values";
            PerfMonitor::CountCall(sPerfMonitor.acquire(PERF_MON_TOTAL, cause));
            market = {};
            market.wants = ItemUse::MarketWantsOf(botAI, share, house, stockedCopper, market.glyphs);
            market.known = true;
            market.share = share;
            market.demandMs = ItemUse::DemandBuiltMs(botAI);
            market.index = index;
            market.reference = reference;
        }
        for (ItemUse::MarketWant const& want : market.wants)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(want.entry);
            uint32 const vendorEach = proto->BuyPrice / std::max<uint32>(proto->BuyCount, 1);
            AuctionRules::BuyLine line =
                AuctionRules::UseLine(want.entry, want.units, want.worthCopperEach,
                                      stockedCopper(want.entry, vendorEach), proto->SellPrice, weight);
            if (ItemUse::PaidLate(want.slot))
                line.owner = AuctionRules::LineOwner::Buff;
            line.useSlot = static_cast<uint8>(want.slot);
            lines.push_back(line);
        }
        // The glyphs a talent group lacks (economy EC62c, EC.27), one unit each, paid before the buffs
        for (GlyphRules::Want const& want : market.glyphs)
            if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(want.item))
                lines.push_back(GlyphRules::LineOf(want, proto->SellPrice, weight));
    }

    // The bags the index knows that add slots: each by its worth, its ceiling at most a stocking vendor's price
    if (index)
    {
        std::function<uint32(ItemTemplate const*)> const worthOf = BagWorthOf(botAI);
        for (ItemTemplate const* proto : BagCandidates())
            if (uint32 const worth = index->Find(proto->ItemId) ? worthOf(proto) : 0)
                lines.push_back(
                    AuctionRules::BagLine(proto->ItemId, worth, stockedCopper(proto->ItemId, proto->BuyPrice), weight));
    }

    // The items of its quests that only other players have (questing-coverage), at what the quest is worth to the bot
    for (QuestTrade::Want const& want : QuestTradeWants(botAI))
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(want.item))
            lines.push_back(AuctionRules::LineOf(AuctionRules::LineOwner::Quest, want.item, want.units,
                                                 static_cast<double>(want.worthEach), -1.0,
                                                 AuctionRules::WorthShare(weight), proto->SellPrice));

    // The skill path's materials (auction house WA7b and AH8, profession coverage WPC15, PLAN 3.7): the kept path's
    // wants whatever their planned source, each at most what getting it otherwise costs this bot, its time included,
    // or what the path counted at the auction where it is the only source, and at most a stocking vendor's price
    // (AH.19, WPC.27), at the copper weight above (none without a plan); funded as the market's claim, after the
    // profession reserve (UpkeepNeeds::Fund), and paid at the visit from the gold above what the bot keeps. The path
    // was computed earlier: the units held now (bags and bank, as the path's snapshot counts them, and the mail) come
    // off its want
    auto const heldInAll = [bot, &mail](uint32 item)
    { return bot->GetItemCount(item, true) + BankMail::UnitsOf(mail.units, item); };
    auto const vendor = [&stockedCopper](uint32 item)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
        return proto ? stockedCopper(item, proto->BuyPrice / std::max<uint32>(proto->BuyCount, 1)) : 0u;
    };
    GoalApply::BotGoals const* goals = botAI->planner.goals.get();
    if (SkillPath::Path const* path = KeptPath(botAI); path && goals && goals->plan)
    {
        // but for what it holds for the crafts of guild orders (guilds WGU4c)
        auto const held = [bot, &heldInAll](uint32 item)
        { return GuildOrderRules::OwnOf(heldInAll(item), Guilds::HeldForCrafts(bot->GetGUID().GetCounter(), item)); };
        auto const payout = [](uint32 item)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
            return proto ? proto->SellPrice : 0u;
        };
        auto const run = [&runUnits](uint32 item) { return runUnits ? runUnits(item) : 0u; };
        for (AuctionRules::BuyLine const& line : AuctionRules::PathLines(
                 path->materials, static_cast<uint8>(Materials::Kind::Auction), weight, held, payout, vendor, run))
            lines.push_back(line);
        // Economy EC20: a recipe the path learns from an item only the house lists, at the fee the path counted
        // WPC46: a book's spell is "known" once its pool holds nothing the bot can learn
        std::shared_ptr<Recipes::RecipeIndex const> const recipes = CurrentRecipeIndex();
        auto const known = [bot, &recipes](uint32 spell)
        {
            if (recipes)
                for (Recipes::Book const& book : recipes->Books())
                    if (book.spell == spell)
                        return HasDiscoveredAllSpells(spell, bot);
            return bot->HasSpell(spell);
        };
        // WPC41: the standing the item asks, whoever sells it. Its vendor's answer is the materials': stocked for gold
        // alone, so one that takes tokens stops no line
        auto const usable = [bot](uint32 item)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item);
            return proto && Recipes::HoldsStanding(proto->RequiredReputationFaction, proto->RequiredReputationRank,
                                                   [bot](uint32 faction) { return RankWith(bot, faction); });
        };
        // WPC49: a recipe item only the other side's vendors sell is the house's to sell
        uint8 const side = Materials::SideBit(bot->GetTeamId());
        auto const recipeVendor = [&recipes, &vendor, side](uint32 item)
        { return recipes && !recipes->ShopsToSide(item, side) ? 0u : vendor(item); };
        for (AuctionRules::BuyLine const& line : AuctionRules::RecipeLines(
                 path->needs, SkillPath::StepKind::Learn, weight, known, held, usable, payout, recipeVendor))
            lines.push_back(line);
    }
    Guilds::AddOrderLines(botAI, lines, heldInAll, vendor);
    return AuctionRules::BuyList(std::move(lines));
}

// The buy list's lines the market prices under their ceilings (WA4b, AuctionBuyList.h TypicalCopper): upkeep's
// market needs (AddMarketNeeds), funded last
void FillMarketWants(UpkeepNeeds::NeedRates& rates, PlayerbotAI* botAI)
{
    std::shared_ptr<AuctionIndex::Snapshot const> const index = AuctionIndex::Current();
    if (!index)
        return;
    for (AuctionRules::BuyLine const& line : BuyListOf(botAI))
    {
        AuctionIndex::ItemEntry const* entry = index->Find(line.item);
        std::uint64_t const copper = entry ? AuctionRules::TypicalCopper(line, entry->typical.unitPrice) : 0;
        if (copper)
            rates.marketWants.push_back({line.item, line.units, copper});
    }
}

// The PvP items the bot buys next (loadouts WLO6a, AddPvpGearNeeds): the picks the last world-thread refresh kept
// (Loadout::RefreshBuyPick), never scored here; WLO6b: each names its vendor, which makes the line due
void FillPvpWants(UpkeepNeeds::NeedRates& rates, PlayerbotAI* botAI)
{
    for (LoadoutRules::BuyChoice const& choice : Loadout::BuyPickOf(botAI->GetBot()->GetGUID().GetCounter()))
    {
        uint32 marks = 0;
        for (auto const& mark : choice.cost.marks)
            marks += mark.second;
        rates.pvpWants.push_back({choice.entry, choice.cost.gold, choice.cost.honor, choice.cost.arenaPoints, marks,
                                  choice.vendor, choice.slot, choice.gain});
    }
    // Outdoor PvP WOP26b: a piece its tokens pay, a trip of the same kind (ObjectiveTokens::BuyAt buys it)
    if (std::optional<Objectives::TokenWant> const want = ObjectiveTokens::ToBuy(botAI))
        rates.pvpWants.push_back({want->item, want->copper, want->price.honor, 0, want->price.parts[0].count,
                                  want->vendor, 0, want->worthMinutes});
}

void FillStockWants(UpkeepNeeds::NeedRates& rates, PlayerbotAI* botAI, bool fresh)
{
    if (!ItemUse::DemandAnswers(botAI))
        return;
    Player* bot = botAI->GetBot();
    std::optional<ItemUse::DemandBuilt> built;
    if (fresh)
        built = ItemUse::BuildDemand(botAI, bot);
    ItemUse::DemandAnswer const& answer = built ? built->answer : ItemUse::DemandOf(botAI);
    for (UpkeepStock const kind : {UpkeepStock::Food, UpkeepStock::Water, UpkeepStock::Poison})
        if (!Upkeep::Granted(bot, UpkeepNeeds::KindOf(kind), true))
            rates.stockWants[static_cast<std::size_t>(kind)] = ItemUse::StockWantOf(answer, kind);
}

uint16 NonUseKindsOf(PlayerbotAI* botAI, ItemTemplate const* proto)
{
    static_assert(std::is_same_v<StockMask, uint16>);
    WorldTravel::SlotMeasure const& measure =
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    if (!measure.UseNoted || !proto)
        return 0;
    // StockLevelsOf's count: the index's kinds (LevelsOf), food, water and poison by demand's slot where demand
    // answers the kind (DemandLevels)
    std::shared_ptr<UpkeepIndex const> const index = UpkeepIndexReady() ? CurrentUpkeepIndex() : nullptr;
    UpkeepItemFacts const facts = FactsOf(proto);
    StockMask kinds = index ? index->KindsOf(facts, botAI->GetBot()->getClass()) : StockKinds(facts);
    UpkeepNeeds::NeedRates demand;
    FillStockWants(demand, botAI);
    StockMask answered = 0;
    for (std::size_t slot = 0; slot < UPKEEP_STOCK_COUNT; ++slot)
        if (demand.stockWants[slot].answered)
            answered |= StockBit(static_cast<UpkeepStock>(slot));
    kinds &= static_cast<StockMask>(~answered);
    if (!answered)
        return kinds;
    for (ItemUse::DemandKeep const& keep : ItemUse::DemandOf(botAI, proto->ItemId).keeps)
        if (keep.entry == proto->ItemId && keep.verdict != ItemUse::DemandVerdict::Unusable &&
            keep.verdict != ItemUse::DemandVerdict::None)
            kinds |= static_cast<StockMask>(StockBit(ItemUse::StockKindOf(keep.slot)) & answered);
    return kinds;
}

void NoteNonUse(PlayerbotAI* botAI, uint16 kinds, uint32 units)
{
    if (!kinds || !units)
        return;
    WorldTravel::SlotMeasure& measure =
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    for (std::size_t slot = 0; slot < UPKEEP_STOCK_COUNT; ++slot)
        if (kinds & StockBit(static_cast<UpkeepStock>(slot)))
            UpkeepNeeds::NoteNonUse(measure, static_cast<UpkeepStock>(slot), units);
}

UpkeepNeeds::NeedRates BotNeedRates(PlayerbotAI* botAI, Snapshot const& snapshot)
{
    UpkeepNeeds::NeedRates rates;
    // The bot's own rates over its rolling measure, as a bag's offer reads them (ErrandRules.h)
    WorldTravel::SlotMeasure const& measure =
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    WorldTravel::SlotRates const slotRates = WorldTravel::CurrentRates(
        measure, sPlayerbotAIConfig.WorldTravel.SlotBands[WorldTravel::LevelBand(snapshot.level)]);
    rates.earnCopperPerMinute = slotRates.EarnCopperPerMinute;
    UpkeepNeeds::FillTravel(rates, measure);
    rates.trainingReserveLevels = sPlayerbotAIConfig.Upkeep.TrainingReserveLevels;
    rates.gathererLevel = sPlayerbotAIConfig.Professions.GathererLevel;
    UpkeepNeeds::FillUse(rates, measure);
    FillUseWants(rates, botAI);
    FillStockWants(rates, botAI);
    FillMarketWants(rates, botAI);
    FillPvpWants(rates, botAI);
    AddKeptPath(botAI, rates);
    return rates;
}

std::shared_ptr<UpkeepNeeds::NeedRates const> NeedRatesOf(PlayerbotAI* botAI, Snapshot const& snapshot)
{
    SubmitKept* const submit = botAI->planner.submit;
    if (submit && submit->rates)
        return submit->rates;
    PerfMonitorScope const timer(submit ? sPerfMonitor.acquire(PERF_MON_TOTAL, "planner need rates") : nullptr);
    auto const rates = std::make_shared<UpkeepNeeds::NeedRates const>(BotNeedRates(botAI, snapshot));
    if (submit)
        submit->rates = rates;
    return rates;
}

bool BotNeedsNow(Player* bot, PlayerbotAI* botAI, Snapshot& snapshot, UpkeepNeeds::NeedRates& rates,
                 UpkeepNeeds::NeedList& list)
{
    std::shared_ptr<UpkeepIndex const> const index = UpkeepIndexReady() ? CurrentUpkeepIndex() : nullptr;
    if (!index)
        return false;

    // Commands and the bridge's topic reads run on the world thread inside World::Update, outside MapMgr::Update (which
    // waits for its map threads), so no map thread touches the bot while the snapshot reads it, as for every GM
    // command on a player
    PLAYERBOT_CHECK_WORLD_THREAD("planner needs");
    Loadout::RefreshBuyPick(bot);
    snapshot = FillSnapshot(bot, 0);
    rates = BotNeedRates(botAI, snapshot);
    list = UpkeepNeeds::ComputeNeeds(snapshot, *index, rates);
    return true;
}

bool HandleNeedsCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string name;
    in >> name;
    if (name.empty() || !normalizePlayerName(name))
    {
        handler->SendErrorMessage("Usage: playerbots planner needs <bot name> (an online bot)");
        return false;
    }
    Player* bot = ObjectAccessor::FindPlayerByName(name);
    PlayerbotAI* botAI = bot ? PlayerbotsMgr::instance().GetPlayerbotAI(bot) : nullptr;
    if (!botAI)
    {
        handler->SendErrorMessage("PLANNER: {} is not an online bot", name);
        return false;
    }
    Snapshot snapshot;
    UpkeepNeeds::NeedRates rates;
    UpkeepNeeds::NeedList list;
    if (!BotNeedsNow(bot, botAI, snapshot, rates, list))
    {
        handler->SendErrorMessage("PLANNER: the upkeep index is not ready");
        return false;
    }
    std::shared_ptr<UpkeepIndex const> const index = CurrentUpkeepIndex();
    bool const measured =
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet().HasTravel;
    handler->PSendSysMessage(
        "PLANNER needs of {}: level {}, class {}, e {} c/min, travel {}: walk {} min/h, flight {} min/h, northrend "
        "{} min/h, mounts ground {} flying {}, durability {}% (lowest {}%, {} broken), {} stock entries",
        bot->GetName(), snapshot.level, snapshot.cls, rates.earnCopperPerMinute, measured ? "measured" : "default",
        rates.walkMinutesPerHour, rates.flightMinutesPerHour, rates.northrendFlightMinutesPerHour,
        snapshot.groundMountSkill, snapshot.flyingMountSkill, snapshot.durabilityPercent,
        snapshot.lowestDurabilityPercent, snapshot.brokenItems, snapshot.stock.size());
    // The use per hour the stock targets read: measured from stock falls between vendor visits, else the default
    std::string use;
    for (std::size_t kind = 0; kind < UPKEEP_STOCK_COUNT; ++kind)
    {
        UpkeepStock const stock = static_cast<UpkeepStock>(kind);
        if (stock == UpkeepStock::Mount || stock == UpkeepStock::Use || stock == UpkeepStock::Tool ||
            stock == UpkeepStock::Reagent)
            continue;
        bool const measured = rates.usePerHour[kind] > 0.0f;
        use += Acore::StringFormat(
            "{}{} {:.1f} ({})", use.empty() ? "" : ", ", UPKEEP_STOCK_NAMES[kind],
            measured ? rates.usePerHour[kind] : UpkeepNeeds::DefaultUsePerHour(snapshot.cls, snapshot.level, stock),
            measured ? "measured" : "default");
    }
    handler->PSendSysMessage("PLANNER   use per hour: {}; ranged ammo subclass {}, equipped ammo damage {:.1f}", use,
                             snapshot.ammoSubClass, snapshot.ammoDamage / 1000.0f);
    for (ClassReagents::Purchase const& purchase : snapshot.boughtReagents)
    {
        ItemTemplate const* proto = sObjectMgr->GetItemTemplate(purchase.item);
        handler->PSendSysMessage("PLANNER   reagent {} {}: held {}, target {} ({} a cast{})", purchase.item,
                                 proto ? proto->Name1 : "?", UpkeepNeeds::ReagentHeld(snapshot, purchase.item),
                                 UpkeepNeeds::ReagentTarget(snapshot, purchase), purchase.units,
                                 purchase.spare ? ", spare" : "");
    }
    for (std::string const& line : UpkeepNeeds::DescribeAll(list))
        handler->PSendSysMessage("PLANNER   {}", line);
    // Demand's buys (item use WI9b): last in the order, from the gold above the reserve only, never due
    for (UpkeepNeeds::Need const& need : list.needs)
        if (need.stock == UpkeepStock::Use)
        {
            ItemTemplate const* proto = sObjectMgr->GetItemTemplate(need.item);
            handler->PSendSysMessage(
                "PLANNER   use {}: {} {} x{} to {} ({} items sold to it), funded {}, gold above the reserve {}",
                ItemUse::DemandSlotWord(static_cast<ItemUse::DemandSlot>(need.useSlot)), need.item,
                proto ? proto->Name1 : "?", need.units, need.target, need.useItems.size(),
                UpkeepNeeds::Money(need.funded),
                UpkeepNeeds::Money(list.money > list.reserve ? list.money - list.reserve : 0));
        }

    // The snapshot's precomputed can-learn and off-list bits against the core's direct answers
    TrainerList const* classList = index->ClassList(snapshot.cls);
    TrainerList const* riding = index->RidingList(bot->getRace(true));
    std::size_t const differ = FitDifferences(bot, classList, snapshot.canLearnClassSpells) +
                               FitDifferences(bot, riding, snapshot.canLearnRidingSpells) +
                               OffListDifferences(bot, classList, riding, snapshot.offListMetClassSpells);
    std::string const check = Acore::StringFormat(
        "PLANNER check of {}: precomputed can-learn and off-list bits {} the direct ones ({} class, {} riding spells, "
        "{} differ)",
        bot->GetName(), differ ? "DIFFER from" : "equal", classList ? classList->spells.size() : 0,
        riding ? riding->spells.size() : 0, differ);
    handler->PSendSysMessage("{}", check);
    if (differ)
        LOG_ERROR("playerbots", "{}", check);
    return true;
}

bool HandlePetCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string name;
    std::string what;
    uint32 entry = 0;
    in >> name >> what >> entry;
    Player* bot = !name.empty() && normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
    bool const known = what.empty() || what == "has" || what == "none" || what == "unpet" || what == "give" ||
                       what == "slots" || what == "stabled" || what == "fund";
    if (!bot || !known)
    {
        handler->SendErrorMessage(
            "Usage: playerbots planner pet <online player> [has|none|unpet|give <entry>|slots "
            "<n>|stabled <n>|fund <copper above the reserve>]");
        return false;
    }

    // The changing verbs are test fixtures (unpet deletes every pet row): on a lab server and for a bot only
    bool const changes = what == "unpet" || what == "give" || what == "slots" || what == "fund";
    if (changes && (!LabCopyMgr::IsLabServer() || IsRealPlayer(bot)))
    {
        handler->PSendSysMessage("PLANNER pet {}: error, {} only on a lab server and for a bot", bot->GetName(), what);
        return false;
    }

    // A console command: the world thread inside World::Update, outside the map threads (as planner needs)
    PLAYERBOT_CHECK_WORLD_THREAD("planner pet");
    std::string done;
    if (what == "unpet")
    {
        // The summoned pet, then every pet the stable keeps (current, unslotted, stabled): rows deleted, slots kept
        uint32 removed = 0;
        if (Pet* pet = bot->GetPet())
        {
            bot->RemovePet(pet, PET_SAVE_AS_DELETED);
            ++removed;
        }
        if (PetStable* stable = bot->GetPetStable())
        {
            if (stable->CurrentPet)
            {
                Pet::DeleteFromDB(stable->CurrentPet->PetNumber);
                stable->CurrentPet.reset();
                ++removed;
            }
            for (PetStable::PetInfo const& info : stable->UnslottedPets)
                Pet::DeleteFromDB(info.PetNumber);
            removed += static_cast<uint32>(stable->UnslottedPets.size());
            stable->UnslottedPets.clear();
            for (Optional<PetStable::PetInfo>& slot : stable->StabledPets)
                if (slot)
                {
                    Pet::DeleteFromDB(slot->PetNumber);
                    slot.reset();
                    ++removed;
                }
        }
        done = Acore::StringFormat(", removed {}", removed);
    }
    else if (what == "give")
    {
        CreatureTemplate const* creature = entry ? sObjectMgr->GetCreatureTemplate(entry) : nullptr;
        if (!creature || !creature->IsTameable(true))
        {
            handler->PSendSysMessage("PLANNER pet {}: error, {} is no tameable creature", bot->GetName(), entry);
            return false;
        }
        Pet* pet = bot->CreatePet(entry);
        if (!pet)
        {
            handler->PSendSysMessage("PLANNER pet {}: error, the core made no pet (one exists?)", bot->GetName());
            return false;
        }
        done = Acore::StringFormat(", gave {}", entry);
    }
    else if (what == "slots")
    {
        // The bought slots (WU21c fixture: 0 = a new character's stable); the stabled pets beyond them stay rows
        bot->GetOrInitPetStable().MaxStabledPets = static_cast<uint8>(std::min<uint32>(entry, MAX_PET_STABLES));
        done = Acore::StringFormat(", slots {}", bot->GetPetStable()->MaxStabledPets);
    }
    else if (what == "fund")
    {
        // The gold set to the bot's own reserve (UpkeepNeeds::ComputeNeeds) plus the copper given (WU21c fixture)
        std::shared_ptr<UpkeepIndex const> const index = UpkeepIndexReady() ? CurrentUpkeepIndex() : nullptr;
        PlayerbotAI* botAI = PlayerbotsMgr::instance().GetPlayerbotAI(bot);
        if (!index || !botAI)
        {
            handler->PSendSysMessage("PLANNER pet {}: error, no upkeep index or not a bot", bot->GetName());
            return false;
        }
        Snapshot const snapshot = FillSnapshot(bot, 0);
        uint64 const reserve = UpkeepNeeds::ComputeNeeds(snapshot, *index, BotNeedRates(botAI, snapshot)).reserve;
        uint64 const money = std::min<uint64>(reserve + entry, MAX_MONEY_AMOUNT);
        bot->SetMoney(static_cast<uint32>(money));
        done = Acore::StringFormat(", reserve {}, gold set to {}", reserve, money);
    }

    Snapshot probe;
    FillPet(bot, probe);
    PetStable const* stable = bot->GetPetStable();
    uint32 stabled = 0;
    if (stable)
        for (Optional<PetStable::PetInfo> const& slot : stable->StabledPets)
            stabled += slot ? 1 : 0;
    Pet* summoned = bot->GetPet();
    PetStable::PetInfo const* info = StablePet(bot);
    uint32 const petEntry = summoned ? summoned->GetEntry() : (info ? info->CreatureId : 0);
    bool const failed =
        (what == "has" && !probe.hasPet) || (what == "none" && probe.hasPet) || (what == "stabled" && stabled != entry);
    std::string const error = what == "stabled" ? Acore::StringFormat("error, {} stabled, not {}", stabled, entry)
                              : probe.hasPet    ? "error, has a pet"
                                                : "error, no pet";
    handler->PSendSysMessage(
        "PLANNER pet {}: {}{}, pet={} family={} level={} summoned={} stabled={} of max {} "
        "price={} gold={} tame={} exotic={}",
        bot->GetName(), failed ? error : "ok", done, petEntry, probe.petFamily, probe.petLevel, summoned ? 1 : 0,
        stabled, stable ? stable->MaxStabledPets : 0, probe.stableSlotPrice, bot->GetMoney(),
        probe.knowsTameBeast ? 1 : 0, probe.tamesExotic ? 1 : 0);
    return !failed;
}

std::vector<uint32> KnownRecipes(Player* bot) { return RecipesOf(bot); }
}  // namespace Planner
