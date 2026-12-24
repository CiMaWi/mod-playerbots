/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "UseItemAction.h"

#include <optional>
#include <set>
#include <string>

#include "AcceptQuestAction.h"
#include "BotTravel.h"
#include "ChatHelper.h"
#include "CheckMountStateAction.h"
#include "Event.h"
#include "FoodActions.h"
#include "ItemUsageValue.h"
#include "ItemUse.h"
#include "ItemUseIndex.h"
#include "ItemUseRules.h"
#include "LootObjectStack.h"
#include "MountRules.h"
#include "NaturalTurn.h"
#include "NewRpgHelpers.h"
#include "NewRpgOutdoorPvP.h"
#include "ObjectUse.h"
#include "PlannerRecipes.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "Steering.h"
#include "TestConstraints.h"

static constexpr uint32 SPELL_LEARNING_1 = 483;
static constexpr uint32 SPELL_LEARNING_2 = 55884;

bool UseItemAction::Execute(Event event)
{
    std::string name = event.getParam();
    if (name.empty())
        name = itemName;

    std::vector<Item*> items = AI_VALUE2(std::vector<Item*>, "inventory items", name);
    GuidVector gos = chat->parseGameobjects(name);

    if (gos.empty())
    {
        if (!items.empty())
        {
            return UseItemAuto(*items.begin());
        }
    }
    else
    {
        if (items.empty())
            return UseGameObject(*gos.begin());
        else
            return UseItemOnGameObject(*items.begin(), *gos.begin());
    }

    botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault("use_item_none_available",
                                                                      "No items (or game objects) available", {}));
    return false;
}

bool UseItemAction::UseGameObject(ObjectGuid guid)
{
    auto fail = [this](char const* name, char const* defaultText)
    {
        botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault(name, defaultText, {}));
        return false;
    };

    GameObject* go = botAI->GetGameObject(guid);
    if (!go || !go->isSpawned())
        return fail("gameobject_unavailable_error", "Game object is no longer available");

    if (sPlayerbotAIConfig.DisallowedGameObjects.contains(go->GetEntry()))
        return fail("gameobject_disallowed_error", "Game object is disallowed by configuration");

    if (sPlayerbotAIConfig.LootDistance && bot->GetDistance(go) > sPlayerbotAIConfig.LootDistance)
        return fail("gameobject_outside_loot_distance_error", "Game object is outside the configured loot distance");

    if (go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_NOT_SELECTABLE) ||
        (go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_INTERACT_COND) && !go->ActivateToQuest(bot)))
        return fail("gameobject_not_eligible_error", "Game object is not currently eligible for interaction");

    if (!bot->IsAlive() || bot->IsInFlight() || bot->m_mover != bot || bot->IsNonMeleeSpellCast(false, false, true) ||
        bot->GetLootGUID())
        return fail("gameobject_cannot_interact_error",
                    "Cannot interact while dead, flying, remotely controlled, casting, or looting");

    if (go->GetGoType() == GAMEOBJECT_TYPE_CHEST || go->GetGOInfo()->GetLootId())
    {
        LootObject loot(bot, guid);
        if (!loot.IsLootPossible(bot))
            return fail("gameobject_cannot_loot_error",
                        "Cannot loot this object: check quest, skill, tools, key, and object state");

        bool inRange = go->IsAtInteractDistance(bot);
        if (botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT) && bot->GetDistance(go) > CONTACT_DISTANCE)
            return fail("gameobject_stay_out_of_range_error", "Game object is out of reach while staying");

        bool canContinue =
            botAI->HasStrategy("loot", BOT_STATE_NON_COMBAT) || botAI->HasStrategy("gather", BOT_STATE_NON_COMBAT);
        if (!inRange && !canContinue)
            return fail("gameobject_approach_unavailable_error",
                        "Move closer or enable the loot or gather strategy to approach this object");

        LootObjectStack* availableLoot = AI_VALUE(LootObjectStack*, "available loot");
        if (availableLoot->HasInteraction() && availableLoot->InteractionGuid() != guid)
            botAI->GetTravel().CancelLootInteraction("order");

        LootObject previous = AI_VALUE(LootObject, "loot target");
        bool added = availableLoot->Add(guid);
        context->GetValue<LootObject>("loot target")->Set(loot);

        std::string objectName = chat->FormatGameobject(go);
        bool const consumed = botAI->DoSpecificAction(inRange ? "open loot" : "move to loot", Event(), true);
        if (!consumed)
        {
            if (added && availableLoot->CanAttemptLoot(guid))
                availableLoot->Remove(guid);
            if (previous.guid != guid || availableLoot->CanAttemptLoot(previous.guid))
                context->GetValue<LootObject>("loot target")->Set(previous);
            else
                context->GetValue<LootObject>("loot target")->Set(LootObject());
            return fail("gameobject_open_failed_error", "Could not approach or open the game object");
        }

        bool const requested = inRange && availableLoot->IsLootPending() && availableLoot->InteractionGuid() == guid;
        botAI->TellMasterNoFacing(PlayerbotTextMgr::instance().GetBotTextOrDefault(
            requested ? "gameobject_open_requested" : "gameobject_loot_queued",
            requested ? "Opening requested: %gameobject" : "Queued for looting: %gameobject",
            {{"%gameobject", objectName}}));
        return true;
    }

    if (go->GetGOInfo()->GetLockId() && go->HasFlag(GAMEOBJECT_FLAGS, GO_FLAG_LOCKED))
        return fail("gameobject_nonloot_locked_error", "This non-loot object requires an opening spell or key");

    if (!go->IsWithinDistInMap(bot, go->GetInteractionDistance()))
        return fail("gameobject_interact_out_of_range_error", "Move closer to interact with this game object");

    if (bot->isMoving() && !Steering::Refuses(botAI))
        bot->StopMoving();
    botAI->Face(TurnGoal::At(go), TurnSnapSite::UseObject);

    // Planner-5 PY23: by its lock, as a client opens it
    ObjectUse::Result const used = ObjectUse::Use(bot, go, ItemUse::Caller::Chat);
    if (used.state == ObjectUse::State::Locked)
        return fail("gameobject_nonloot_locked_error", "This non-loot object requires an opening spell or key");
    if (used.state == ObjectUse::State::Refused)
        return fail("gameobject_open_failed_error", "Could not approach or open the game object");

    go = used.way == Planner::QuestExec::ObjectWay::Use ? botAI->GetGameObject(guid) : nullptr;
    if (go && go->isSpawned() && go->IsWithinDistInMap(bot, INTERACTION_DISTANCE))
    {
        WorldPacket report(CMSG_GAMEOBJ_REPORT_USE, 8);
        report << guid;
        bot->GetSession()->HandleGameobjectReportUse(report);
    }

    botAI->TellMasterNoFacing(PlayerbotTextMgr::instance().GetBotTextOrDefault(
        "gameobject_interaction_requested", "Game object interaction requested", {}));
    return true;
}

namespace
{
// PW21 (planner-4): a rest's meal stopped at an exit with no row of its own names it (RestToFullAction::NoteHold)
void NoteRestHold(PlayerbotAI* botAI, Player* bot, ItemUse::Caller caller, std::string_view cause,
                  std::string_view detail = {})
{
    if (caller == ItemUse::Caller::Rest)
        RestToFullAction::NoteHold(botAI, bot, cause, detail);
}
}  // namespace

bool UseItemAction::UseItemAuto(Item* item) { return UseItem(item, ObjectGuid::Empty); }

bool UseItemAction::UseItemOnGameObject(Item* item, ObjectGuid go) { return UseItem(item, go); }

bool UseItemAction::UseItem(Item* item, ObjectGuid goGuid, Unit* unitTarget)
{
    // the test's nouse: a bot that makes no request of its own reaches none of the side effects below either
    if (!ItemUse::Allowed(bot, caller))
    {
        NoteRestHold(botAI, bot, caller, "use_gate:nouse");
        return false;
    }

    if (bot->CanUseItem(item) != EQUIP_ERR_OK)
    {
        NoteRestHold(botAI, bot, caller, "use_gate:cantuse");
        return false;
    }

    if (bot->IsNonMeleeSpellCast(false, false, true))
    {
        NoteRestHold(botAI, bot, caller, "use_gate:casting");
        return false;
    }

    // nothing is used on a flight path: the stop below would end the taxi's spline and leave the bot hanging in the air
    if (bot->IsInFlight())
        return false;

    GameObject* goTarget = goGuid ? botAI->GetGameObject(goGuid) : nullptr;
    if (goGuid && (!goTarget || !goTarget->isSpawned()))
        return false;

    ItemTemplate const* itemProto = item->GetTemplate();
    bool const isGenericLearnItem =
        itemProto->Spells[0].SpellId == SPELL_LEARNING_1 || itemProto->Spells[0].SpellId == SPELL_LEARNING_2;

    if (isGenericLearnItem)
    {
        if (bot->HasSpell(itemProto->Spells[1].SpellId))
            return false;
    }
    else if (itemProto->Spells[0].SpellId)
    {
        // Older/direct layout: Spells[0] itself teaches the spell(s), via one or
        // more SPELL_EFFECT_LEARN_SPELL effects (not necessarily in effect slot 0).
        if (SpellInfo const* learnSpellInfo = sSpellMgr->GetSpellInfo(itemProto->Spells[0].SpellId))
        {
            bool foundLearnEffect = false;
            bool allKnown = true;
            for (auto const& effect : learnSpellInfo->Effects)
            {
                if (effect.Effect != SPELL_EFFECT_LEARN_SPELL || !effect.TriggerSpell)
                    continue;

                foundLearnEffect = true;
                if (!bot->HasSpell(effect.TriggerSpell))
                {
                    allKnown = false;
                    break;
                }
            }

            if (foundLearnEffect && allKnown)
                return false;
        }
    }

    std::string itemText = chat->FormatItem(itemProto);
    std::string targetText;

    if (itemProto->Stackable > 1)
    {
        uint32 count = item->GetCount();
        if (count > 1)
            itemText += " (" + std::to_string(count) + " available)";
        else
            itemText += " (the last one!)";
    }

    // The use is a request to the item use path (item-use WI5). Its target is the one the old packet named first,
    // which the game's handler read, in the old order: the object, the master's unit, the unit
    ItemUse::Request request = ItemUse::OnSelf(item, caller);
    bool targetSelected = false;

    if (goTarget)
    {
        request = ItemUse::OnObject(item, goTarget, caller);
        targetText = chat->FormatGameobject(goTarget);
        targetSelected = true;
    }

    Player* master = GetMaster();
    if (!targetSelected && itemProto->Class != ITEM_CLASS_CONSUMABLE && master && IsRealPlayer(botAI->GetMaster()) &&
        !selfOnly)
    {
        if (ObjectGuid masterSelection = master->GetTarget())
        {
            // The master's unit only for a spell that takes one: any other ignores it, as the core does
            // (Spell::InitExplicitTargets), and one that takes a spot goes where the unit stands
            ItemUse::Record const* const record =
                ItemUse::SelectRecord(ItemUseIndex::Get().OfItem(item->GetEntry()), 0);
            bool const atSpot = record && record->shape == ItemUse::Shape::Ground;
            bool const onUnit = record && ItemUse::Detail::IsUnitShape(record->shape);
            if (Unit* unit = atSpot || onUnit ? botAI->GetUnit(masterSelection) : nullptr)
            {
                request = atSpot ? ItemUse::AtSpot(item, *unit, caller) : ItemUse::OnUnit(item, unit, caller);
                targetText = unit->GetName();
                targetSelected = true;
            }
        }
    }

    if (!targetSelected && itemProto->Class != ITEM_CLASS_CONSUMABLE && unitTarget)
    {
        request = ItemUse::OnUnit(item, unitTarget, caller);
        targetText = unitTarget->GetName();
        targetSelected = true;
    }

    // A quest-start item has no use spell: the bot accepts its quest directly, outside the item use path (WI5)
    if (uint32 questId = itemProto->StartQuest)
    {
        if (Quest const* qInfo = sObjectMgr->GetQuestTemplate(questId))
        {
            // The master-driven "use <item>" path accepts what the player could; the automatic
            // path filters with QuestAction::CanAcceptQuest before calling UseItem.
            AcceptQuestAction acceptQuestAction(botAI);
            return acceptQuestAction.AcceptQuest(qInfo, item->GetGUID());
        }
    }

    bot->ClearUnitState(UNIT_STATE_CHASE);
    bot->ClearUnitState(UNIT_STATE_FOLLOW);

    // A use spell that takes an item: the bot's own item for it, or the trade window's slot while trading
    std::optional<uint32> itemCastTime;
    for (uint8 i = 0; i < MAX_ITEM_PROTO_SPELLS; i++)
    {
        uint32 spellId = itemProto->Spells[i].SpellId;
        if (!spellId || itemProto->Spells[i].SpellTrigger != ITEM_SPELLTRIGGER_ON_USE)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            continue;

        if (spellInfo->Targets & TARGET_FLAG_ITEM)
        {
            Item* itemForSpell = AI_VALUE2(Item*, "item for spell", spellId);
            if (!itemForSpell)
                continue;

            if (itemForSpell->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT))
                continue;

            if (bot->GetTrader())
            {
                if (selfOnly)
                    return false;

                if (!targetSelected)
                {
                    request = ItemUse::OnTradeSlot(item, caller);
                    targetText = "traded item";
                    targetSelected = true;
                }
            }
            else if (!targetSelected)
            {
                request = ItemUse::OnItem(item, itemForSpell, caller);
                targetText = chat->FormatItem(itemForSpell->GetTemplate());
                targetSelected = true;
            }
            itemCastTime = spellInfo->CalcCastTime();
        }

        break;
    }

    if (!targetSelected)
    {
        // a consumable on a unit (a soulstone on a friend): the unit is the request's target
        if (unitTarget)
        {
            request = ItemUse::OnUnit(item, unitTarget, caller);
            if (unitTarget == bot || !unitTarget->IsInWorld() || unitTarget->IsDuringRemoveFromWorld())
                targetText = "self";
            else if (unitTarget->IsHostileTo(bot))
                targetText = "self";
            else
                targetText = unitTarget->GetName();
        }
        else
            targetText = "self";
        targetSelected = true;
    }

    // Check first: a caller that polls (its trigger holds while a cast runs) writes no row per update, and a use the
    // core would refuse never stops a walk, nor asks the steering layer for the stop (ItemUse::OnTheWalk)
    uint32 engine = 0;
    ItemUse::Cause const cause = ItemUse::Check(bot, request, &engine);
    // The engine refuses food and drink to a walking bot, which the stop below mends; it answers before it looks at a
    // mount, so a mounted bot's answer stands
    bool const movingOnly = !bot->IsMounted() && cause == ItemUse::Cause::Engine && engine == SPELL_FAILED_MOVING;
    // An item without a cast (a mana gem) is used on the walk: a bot that has to keep moving in a fight never stood
    // still long enough for it
    bool const walksOn = cause == ItemUse::Cause::None || Steering::StepsBetweenCasts(botAI);
    ItemUse::WalkAnswer const answer =
        ItemUse::OnTheWalk(bot->isMoving(), cause, movingOnly, walksOn, [this]() { return !Steering::Refuses(botAI); });
    if (answer == ItemUse::WalkAnswer::Refuse)
    {
        NoteRestHold(botAI, bot, caller, "check:", ItemUse::CauseWord(cause));
        return false;
    }

    if (answer == ItemUse::WalkAnswer::Stop)
    {
        bot->StopMoving();
        botAI->SetNextCheckDelay(sPlayerbotAIConfig.GlobalCoolDown);
        return false;
    }

    if (itemCastTime)
        botAI->SetNextCheckDelay(*itemCastTime + sPlayerbotAIConfig.ReactDelay);

    bool isDrink = itemProto->Spells[0].SpellCategory == 59;
    bool isFood = itemProto->Spells[0].SpellCategory == 11;
    if (itemProto->Class == ITEM_CLASS_CONSUMABLE &&
        (itemProto->SubClass == ITEM_SUBCLASS_FOOD || itemProto->SubClass == ITEM_SUBCLASS_CONSUMABLE) &&
        (isFood || isDrink))
    {
        if (bot->IsInCombat())
        {
            NoteRestHold(botAI, bot, caller, "use_gate:combat");
            return false;
        }

        // bot->SetStandState(UNIT_STAND_STATE_SIT);
        bot->CastStop();
        float hp = bot->GetHealthPct();
        float mp = bot->GetPower(POWER_MANA) * 100.0f / bot->GetMaxPower(POWER_MANA);
        float const p = isDrink && !isFood ? mp : std::min(hp, mp);
        // the line is made first: the use can consume the last one
        std::string const consumableLine =
            ConsumableLine(item, isDrink && isFood ? "Feasting" : (isDrink ? "Drinking" : "Eating"), p);
        if (ItemUse::Use(bot, request).outcome == ItemUse::Outcome::Refused)
            return false;

        if (!consumableLine.empty())
            botAI->TellMasterNoFacing(consumableLine);

        if (!bot->IsInCombat() && !bot->InBattleground())
            SetDuration((uint32)std::max(10.0f * IN_MILLISECONDS, 27.0f * IN_MILLISECONDS * (100 - p) / 100.0f));

        if (!bot->IsInCombat() && bot->InBattleground())
            SetDuration((uint32)std::max(10.0f * IN_MILLISECONDS, 20.0f * IN_MILLISECONDS * (100 - p) / 100.0f));

        return true;
    }

    std::string useText =
        targetSelected
            ? PlayerbotTextMgr::instance().GetBotTextOrDefault("use_item_on_target", "Using %item on %target",
                                                               {{"%item", itemText}, {"%target", targetText}})
            : PlayerbotTextMgr::instance().GetBotTextOrDefault("use_item", "Using %item", {{"%item", itemText}});
    botAI->TellMasterNoFacing(useText);
    return ItemUse::Use(bot, request).outcome != ItemUse::Outcome::Refused;
}

std::string UseItemAction::ConsumableLine(Item* item, std::string const action, float percent)
{
    if (!sPlayerbotAIConfig.AnnounceConsumableUse)
        return "";

    std::ostringstream out;
    out << action << " " << chat->FormatItem(item->GetTemplate());

    if (item->GetTemplate()->Stackable > 1)
        out << "/x" << item->GetCount();

    out << " (" << round(percent) << "%)";
    return out.str();
}

bool UseItemAction::isPossible() { return getName() == "use" || AI_VALUE2(uint32, "item count", itemName) > 0; }

bool UseSpellItemAction::isUseful() { return AI_VALUE2(bool, "spell cast useful", getName()); }

bool UseHealingPotion::isUseful() { return AI_VALUE2(bool, "combat", "self target"); }

bool UseManaPotion::isUseful() { return AI_VALUE2(bool, "combat", "self target"); }

bool UseHearthStone::Execute(Event event)
{
    // The core refuses the stone mounted or in a form, where a player's client leaves both first (every caller's one
    // rule, pathing PA183); on the ground only, in the air that would be a fall
    if (!bot->IsFlying() && !bot->IsInFlight())
    {
        if (bot->IsMounted())
            CheckMountStateAction::Dismount(bot, MountRules::How::Hearth);
        if (NewRpgHelpers::RealShapeshift(bot))
            bot->RemoveAurasByType(SPELL_AURA_MOD_SHAPESHIFT);
    }

    if (bot->isMoving())
    {
        MotionMaster& mm = *bot->GetMotionMaster();
        if (!Steering::Refuses(botAI))
        {
            bot->StopMoving();
            mm.Clear();
        }
    }

    bool used = UseItemAction::Execute(event);
    if (used)
    {
        RESET_AI_VALUE(bool, "combat::self target");
        RESET_AI_VALUE(WorldPosition, "current position");
        botAI->SetNextCheckDelay(10 * IN_MILLISECONDS);
    }

    return used;
}

// A carried load of an objective is lost at a teleport (outdoor-pvp-objectives WOP17)
bool UseHearthStone::isUseful() { return !bot->InBattleground() && !NewRpgOutdoorPvpAction::Carries(bot); }

bool UseRandomRecipe::Execute(Event /*event*/)
{
    std::vector<Item*> recipes = AI_VALUE2(std::vector<Item*>, "inventory items", "recipe");

    // Every recipe the bot can learn now, each once by name (professions WR12; it took only the last one)
    std::set<std::string> names;
    for (Item* recipe : recipes)
    {
        ItemTemplate const* proto = recipe->GetTemplate();
        // The taught spell is the recipe's second spell (the first is the learning cast, 483). A book has none
        // (profession coverage WPC46): it is opened while its pool holds a recipe the bot can learn
        if (!Planner::RecipeItemKnown(bot, proto->ItemId, proto->Spells[1].SpellId) &&
            bot->CanUseItem(proto) == EQUIP_ERR_OK)
        {
            names.insert(proto->Name1);
            // The core casts no item mounted: a bot that stands on its ground mount leaves it, as for a buff (WPC36b);
            // one that rides learns at a later plan
            std::uint32_t engine = 0;
            if (bot->IsMounted() && !bot->isMoving() && !bot->IsFlying() && !bot->IsInFlight() &&
                ItemUse::Check(bot, ItemUse::OnSelf(recipe, UsedBy()), &engine) == ItemUse::Cause::Engine &&
                engine == SPELL_FAILED_NOT_MOUNTED)
                CheckMountStateAction::Dismount(bot, MountRules::How::Item);
        }
    }

    bool used = false;
    for (std::string const& recipeName : names)
        used = UseItemAction::Execute(Event(name, recipeName)) || used;

    if (used)
        botAI->SetNextCheckDelay(3.0 * IN_MILLISECONDS);

    return used;
}

bool UseRandomRecipe::isUseful()
{
    return !bot->IsInCombat() && !IsRealPlayer(botAI->GetMaster()) && !bot->InBattleground();
}

bool UseRandomRecipe::isPossible() { return AI_VALUE2(uint32, "item count", "recipe") > 0; }

bool UseStartQuestItem::Execute(Event /*event*/)
{
    for (Item* questItem : AI_VALUE2(std::vector<Item*>, "inventory items", "start quest"))
    {
        Quest const* qInfo = sObjectMgr->GetQuestTemplate(questItem->GetTemplate()->StartQuest);
        if (!TestConstraints::StartItemQuestTaken(QuestAction::CanAcceptQuest(bot, qInfo), botAI->testConstraints))
            continue;

        // UseItem can fail before the start-quest accept (e.g. a transient cast state), so keep
        // looking at the other eligible items instead of stopping at the first one.
        if (UseItem(questItem, ObjectGuid::Empty, nullptr))
        {
            botAI->SetNextCheckDelay(sPlayerbotAIConfig.GlobalCoolDown);
            return true;
        }
    }

    return false;
}

bool UseStartQuestItem::isUseful()
{
    return !bot->IsInCombat() && !IsRealPlayer(botAI->GetMaster()) && !bot->InBattleground() &&
           !bot->HasUnitState(UNIT_STATE_IN_FLIGHT);
}

bool UseStartQuestItem::isPossible()
{
    if (!TestConstraints::QuestChoicesAllowed(botAI->testConstraints))
        return false;
    for (Item* questItem : AI_VALUE2(std::vector<Item*>, "inventory items", "start quest"))
        if (QuestAction::CanAcceptQuest(bot, sObjectMgr->GetQuestTemplate(questItem->GetTemplate()->StartQuest)))
            return true;

    return false;
}
