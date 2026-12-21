/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ItemFightActions.h"

#include "AiObjectContext.h"
#include "GameObject.h"
#include "Group.h"
#include "GroupProvisions.h"
#include "ItemBotFacts.h"
#include "ItemUsable.h"
#include "ItemUse.h"
#include "ItemUseFacts.h"
#include "Log.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "WorldLog.h"

bool UseItemFightAction::Execute(Event /*event*/)
{
    // the test's nouse: no request of the bot's own
    if (!ItemUse::Allowed(bot, ItemUse::Caller::Fight) || ItemUse::Pending(bot) || bot->IsNonMeleeSpellCast(true))
        return false;

    ItemUse::Offer const offer = ItemUse::FightOffer(botAI);
    ItemUse::UsableEntry const* entry = ItemUse::OfferedEntry(botAI, offer);
    if (!entry)
        return false;

    ItemUse::Request const request = ItemUse::FightRequest(bot, offer, *entry);
    ItemUse::Cause const cause = ItemUse::Check(bot, request);
    if (cause != ItemUse::Cause::None)
    {
        // no row (the old trinket action's rule); a refusal that holds lets the next answer have its turn
        if (cause != ItemUse::Cause::Busy)
            ItemUse::BlockOffered(botAI, *entry, cause);
        return false;
    }

    LOG_TRACE("playerbots", "Use item fight: {} uses {} spell {} for {} (target kind {})", bot->GetName(),
              entry->item.entry, request.spellId, ItemUse::NeedWord(offer.need), static_cast<int>(offer.target.kind));
    // the entry's keys before the use: the list is not touched by it, but nothing after it reads the list
    ItemUse::UsableEntry const used = *entry;
    // WI21b: a group item's reach before its use (an instant one covers the members at once), for its reached row
    ItemUse::GroupReach const asked =
        used.partyArea ? ItemUse::GroupGain(ItemUse::SampleSituation(botAI), used) : ItemUse::GroupReach{};
    ItemUse::UseResult const result = ItemUse::Use(bot, request);
    if (used.partyArea && result.outcome != ItemUse::Outcome::Refused)
        ItemUse::FollowGroupUse(bot, used, result.spellId, asked);
    // a refusal after Check said yes (the game's handler: Cause::Handler) blocks the entry as Check's would, so the
    // offer does not name it again at the next tick with a rebuild and a refused row each time
    if (result.outcome == ItemUse::Outcome::Refused && result.cause != ItemUse::Cause::None &&
        result.cause != ItemUse::Cause::Busy)
        ItemUse::BlockOffered(botAI, used, result.cause);
    // the count, the cooldown and the offer change with the use: the list and the offer are made again
    ItemUse::MarkUsableDirty(botAI);
    return result.outcome != ItemUse::Outcome::Refused;
}

bool UseItemFightAction::Boosts()
{
    ItemUse::Offer const& offer = ItemUse::FightOffer(botAI);
    return offer.any && offer.need == ItemUse::Need::Boost;
}

namespace
{
constexpr std::size_t SEEN_OBJECTS = 8;

// Under a buff of the Well Fed group (spell_group 1001: every feast's and buff food's), the buff picker's reading
bool WellFed(Player* bot)
{
    for (auto const& [spellId, application] : bot->GetAppliedAuras())
    {
        if (!application)
            continue;
        SpellInfo const* info = application->GetBase()->GetSpellInfo();
        SpellInfo const* first = info->GetFirstRankSpell();
        SpellSpellGroupMapBounds const bounds = sSpellMgr->GetSpellSpellGroupMapBounds(first ? first->Id : info->Id);
        for (auto group = bounds.first; group != bounds.second; ++group)
            if (static_cast<std::uint32_t>(group->second) == ItemUse::Game::GROUP_WELL_FED)
                return true;
    }
    return false;
}

// A stone any of the soulwell's spells creates, in the bags
bool HoldsStone(Player* bot)
{
    for (std::uint32_t const spellId : ItemUse::SOULWELL_STONE_SPELLS)
        if (SpellInfo const* info = SpellMgr::instance()->GetSpellInfo(spellId))
            for (std::uint8_t i = 0; i < MAX_SPELL_EFFECTS; ++i)
                if (info->Effects[i].Effect == SPELL_EFFECT_CREATE_ITEM && info->Effects[i].ItemType &&
                    bot->HasItemCount(info->Effects[i].ItemType, 1))
                    return true;
    return false;
}

ItemUse::ObjectFacts FactsOf(Player* bot, GameObject* object, ItemUse::GroupObjectKind kind, bool clicked)
{
    ItemUse::ObjectFacts facts;
    facts.kind = kind;
    facts.inFight = bot->IsInCombat();
    facts.busy = bot->IsNonMeleeSpellCast(false);
    facts.clicked = clicked;
    ObjectGuid const ownerGuid = object->GetOwnerGUID();
    facts.owner = ownerGuid && ownerGuid == bot->GetGUID();
    GameObjectTemplate const* info = object->GetGOInfo();
    if (kind == ItemUse::GroupObjectKind::Ritual)
    {
        // The core takes a click only from the owner's party or raid while the owner channels (GameObject::Use)
        Unit* owner = ownerGuid ? object->GetOwner() : nullptr;
        Player* ownerPlayer = owner ? owner->ToPlayer() : nullptr;
        facts.grouped = !ownerGuid || facts.owner || !info->summoningRitual.castersGrouped ||
                        (ownerPlayer && bot->IsInSameRaidWith(ownerPlayer));
        facts.ownerChannels = owner && owner->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        facts.users = object->GetUniqueUseCount();
        facts.needed = info->summoningRitual.reqParticipants;
        return facts;
    }
    // The party-only flag: the owner's group (GameObject::Use, GAMEOBJECT_TYPE_SPELLCASTER)
    Group* group = bot->GetGroup();
    facts.grouped = !ownerGuid || facts.owner || !info->spellcaster.partyOnly || (group && group->IsMember(ownerGuid));
    facts.fed = kind == ItemUse::GroupObjectKind::Feast && WellFed(bot);
    facts.holdsStone = kind == ItemUse::GroupObjectKind::Soulwell && HoldsStone(bot);
    facts.provisioned = kind == ItemUse::GroupObjectKind::Table && Provisions::Provisioned(bot);
    return facts;
}
}  // namespace

void UseGroupObjectAction::Remember(ObjectGuid guid, ItemUse::ObjectChoice choice)
{
    for (auto& [seenGuid, seenChoice] : seen)
        if (seenGuid == guid)
        {
            seenChoice = choice;
            return;
        }
    if (seen.size() >= SEEN_OBJECTS)
        seen.erase(seen.begin());
    seen.emplace_back(guid, choice);
}

GameObject* UseGroupObjectAction::Pick(bool note)
{
    GameObject* best = nullptr;
    float bestYards = ItemUse::GROUP_OBJECT_WALK_YARDS;
    GuidVector const objects = *context->GetValue<GuidVector>("nearest game objects");
    for (ObjectGuid const guid : objects)
    {
        GameObject* object = botAI->GetGameObject(guid);
        if (!object || !object->isSpawned())
            continue;
        ItemUse::GroupObjectKind const kind = ItemUse::GroupObjectKindOf(object->GetEntry());
        if (kind == ItemUse::GroupObjectKind::Count)
            continue;
        float const yards = bot->GetExactDist(object);
        if (yards > ItemUse::GROUP_OBJECT_WALK_YARDS)
            continue;
        ItemUse::ObjectChoice last = ItemUse::ObjectChoice::Count;
        for (auto const& [seenGuid, seenChoice] : seen)
            if (seenGuid == guid)
                last = seenChoice;
        ItemUse::ObjectChoice const choice =
            ItemUse::ObjectChoiceOf(FactsOf(bot, object, kind, last == ItemUse::ObjectChoice::Click));
        if (choice == ItemUse::ObjectChoice::Click)
        {
            if (yards <= bestYards)
            {
                best = object;
                bestYards = yards;
            }
            continue;
        }
        if (!note || !ItemUse::ObjectChoiceNoted(choice) || last == choice)
            continue;
        Remember(guid, choice);
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemGroup, ItemUse::ObjectChoiceWord(choice),
                           ItemUse::GroupObjectWord(kind), static_cast<float>(object->GetUniqueUseCount()), {},
                           object->GetEntry());
    }
    return best;
}

bool UseGroupObjectAction::isUseful() { return Pick(true) != nullptr; }

bool UseGroupObjectAction::Execute(Event /*event*/)
{
    GameObject* object = Pick(false);
    if (!object)
        return false;
    if (!object->IsWithinDistInMap(bot, INTERACTION_DISTANCE - 1.0f))
        return MoveNear(object, 2.0f);
    ItemUse::UseResult const result = ItemUse::UseObject(bot, object, ItemUse::Caller::Object);
    // One click per object and member: a written row (used, or refused out of reach) ends its attempts
    if (result.outcome == ItemUse::Outcome::Used || result.cause == ItemUse::Cause::Range)
        Remember(object->GetGUID(), ItemUse::ObjectChoice::Click);
    // A feast is a buff meal eaten sitting (its Well Fed comes after 10 s), held as the buff picker holds one: marked
    // (PlayerbotAI's meal rule, ItemUse::MealStandsUp, stands a member at full health at once otherwise) and the
    // action's duration, so no other action of the next ticks stands it before its buff
    if (result.outcome == ItemUse::Outcome::Used &&
        ItemUse::GroupObjectKindOf(object->GetEntry()) == ItemUse::GroupObjectKind::Feast)
    {
        ItemUse::ItemsOf(botAI).buffs.mealMs = getMSTime();
        SetDuration(ItemUse::BUFF_MEAL_MS);
    }
    return result.outcome == ItemUse::Outcome::Used;
}
