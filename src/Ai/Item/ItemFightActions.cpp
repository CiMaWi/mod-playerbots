/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ItemFightActions.h"

#include "AiObjectContext.h"
#include "Bag.h"
#include "GameObject.h"
#include "Group.h"
#include "GroupProvisions.h"
#include "ItemBotFacts.h"
#include "ItemUsable.h"
#include "ItemUse.h"
#include "ItemUseFacts.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "ReachRule.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TemporarySummon.h"
#include "Timer.h"
#include "WorldLog.h"

namespace
{
// The use ends the bot's stealth or invisibility: a Vanish followed by a potion is a Vanish lost, with its next opening
bool Reveals(Player const* bot, std::uint32_t spellId)
{
    if (!bot->HasStealthAura() && !bot->HasInvisibilityAura())
        return false;
    SpellInfo const* info = sSpellMgr->GetSpellInfo(spellId);
    return info && info->IsBreakingStealth();
}

// The fight offer's request through the item use path, Check first (UseItemFightAction, UseCablesAction)
bool UseOffered(PlayerbotAI* botAI, Player* bot, ItemUse::Offer const& offer, ItemUse::UsableEntry const* entry)
{
    ItemUse::Request const request = ItemUse::FightRequest(bot, offer, *entry);
    if (Reveals(bot, request.spellId))
        return false;
    ItemUse::Cause const cause = ItemUse::Check(bot, request);
    if (cause != ItemUse::Cause::None)
    {
        // no row (the old trinket action's rule); a refusal that holds lets the next answer have its turn
        if (ItemUse::RestsAfter(cause))
            ItemUse::BlockOffered(botAI, *entry, cause);
        else if (cause == ItemUse::Cause::NoControl)
            ItemUse::DropOffer(botAI);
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
    if (result.outcome == ItemUse::Outcome::Refused && ItemUse::RestsAfter(result.cause))
        ItemUse::BlockOffered(botAI, used, result.cause);
    // the count, the cooldown and the offer change with the use: the list and the offer are made again. A use held
    // back as moving sent nothing, so nothing changed
    if (result.cause != ItemUse::Cause::Moving)
        ItemUse::MarkUsableDirty(botAI);
    return result.outcome != ItemUse::Outcome::Refused;
}

// WI21f: a cables walk not ticked for its whole time limit starts again; the engine runs the action again only once
// a move has ended (seconds), so a shorter pause restarted the walk on arrival (lab8 run 3: a 32 yd walk noted near)
constexpr std::uint32_t WALK_PAUSE_MS = ItemUse::CABLES_WALK_MS;

// the test's nouse: no request of the bot's own
bool MayUse(Player* bot)
{
    return ItemUse::Allowed(bot, ItemUse::Caller::Fight) && !ItemUse::Pending(bot) &&
           !bot->IsNonMeleeSpellCast(true, false, true);
}
}  // namespace

bool UseItemFightAction::Execute(Event /*event*/)
{
    if (!MayUse(bot))
        return false;
    ItemUse::Offer const offer = ItemUse::FightOffer(botAI);
    ItemUse::UsableEntry const* entry = ItemUse::OfferedEntry(botAI, offer);
    return entry && UseOffered(botAI, bot, offer, entry);
}

bool UseCablesAction::Execute(Event /*event*/)
{
    if (!MayUse(bot))
        return false;
    ItemUse::Offer const offer = ItemUse::FightOffer(botAI);
    ItemUse::UsableEntry const* entry = ItemUse::OfferedEntry(botAI, offer);
    if (!entry || offer.need != ItemUse::Need::Resurrect || offer.target.kind != ItemUse::TargetKind::Unit)
        return false;
    Player* body = ObjectAccessor::GetPlayer(*bot, ObjectGuid(offer.target.guid));
    if (!body || body->IsAlive())
        return false;

    std::uint32_t const nowMs = getMSTime();
    float const yards = bot->GetExactDist(body);
    // a walk to another body, or after a pause (a fight, a healer who went first), starts again
    if (walkBody != body->GetGUID() || getMSTimeDiff(walkSeenMs, nowMs) > WALK_PAUSE_MS)
    {
        walkBody = body->GetGUID();
        walkStartMs = nowMs;
        walkYards = yards;
    }
    walkSeenMs = nowMs;
    // the use's reach less a yard (the body's place against the bot's as the engine measures it)
    float const reach = ItemUse::OfferDetail::UnitReach(entry->rangeFriendYards) - 1.0f;
    switch (ItemUse::CablesStepOf(yards, reach, bot->IsInCombat(), getMSTimeDiff(walkStartMs, nowMs)))
    {
        case ItemUse::CablesStep::Walk:
            // to the body's own place on the path's mesh: MoveNear's points around it ask for a sight line from the
            // bot, which a hill on the way denies (lab8 run 1: a body 35 yd off was never walked to)
            return MoveTo(body->GetMapId(), body->GetPositionX(), body->GetPositionY(), body->GetPositionZ());
        case ItemUse::CablesStep::Stop:
            // the walk's time is up or the body is out of its yards: the entry rests as a refusal does
            ItemUse::BlockOffered(botAI, *entry, ItemUse::Cause::Range);
            return false;
        case ItemUse::CablesStep::Use:
            break;
    }
    bool const pending = body->isResurrectRequested();
    std::uint32_t const item = entry->item.entry;
    if (!UseOffered(botAI, bot, offer, entry))
        return false;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemGroup, "rez", walkYards > reach ? "walk" : "near",
                       walkYards, {{"pending", pending ? 1.0f : 0.0f}}, item);
    walkBody = ObjectGuid::Empty;
    return true;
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

// What the member lacks that the kind gives (the gain part of ObjectChoiceOf's facts); the click and the place read it
void GainFactsOf(Player* member, ItemUse::GroupObjectKind kind, ItemUse::ObjectFacts& facts)
{
    facts.fed = kind == ItemUse::GroupObjectKind::Feast && WellFed(member);
    facts.holdsStone = kind == ItemUse::GroupObjectKind::Soulwell && HoldsStone(member);
    facts.provisioned = kind == ItemUse::GroupObjectKind::Table && Provisions::Provisioned(member);
}

ItemUse::ObjectFacts FactsOf(Player* bot, GameObject* object, ItemUse::GroupObjectKind kind, bool clicked)
{
    ItemUse::ObjectFacts facts;
    facts.kind = kind;
    facts.inFight = bot->IsInCombat();
    facts.busy = bot->IsNonMeleeSpellCast(false, false, true);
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
    GainFactsOf(bot, kind, facts);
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

Creature* ItemUse::RepairBotNear(PlayerbotAI* botAI, Player* bot)
{
    Creature* best = nullptr;
    float bestYards = GROUP_OBJECT_WALK_YARDS;
    GuidVector const npcs = *botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest npcs");
    for (ObjectGuid const guid : npcs)
    {
        Creature* creature = botAI->GetCreature(guid);
        if (!creature || !creature->IsAlive() ||
            KindDetail::SummonSub(static_cast<std::int32_t>(creature->GetEntry())) != Sub::Repair ||
            bot->IsHostileTo(creature))
            continue;
        float const yards = bot->GetExactDist(creature);
        if (yards <= bestYards)
        {
            best = creature;
            bestYards = yards;
        }
    }
    return best;
}

bool RepairAtSummonedAction::isUseful()
{
    Creature* vendor = ItemUse::RepairBotNear(botAI, bot);
    return vendor && std::find(tried.begin(), tried.end(), vendor->GetGUID()) == tried.end();
}

bool RepairAtSummonedAction::Execute(Event /*event*/)
{
    Creature* vendor = ItemUse::RepairBotNear(botAI, bot);
    if (!vendor || std::find(tried.begin(), tried.end(), vendor->GetGUID()) != tried.end())
        return false;
    if (!vendor->IsWithinDistInMap(bot, INTERACTION_DISTANCE - 1.0f))
        return MoveNear(vendor, 2.0f);

    // One attempt per repair bot: a refusal (no money, the engine's interaction checks) is not asked again
    if (tried.size() >= 4)
        tried.erase(tried.begin());
    tried.push_back(vendor->GetGUID());
    std::uint32_t const money = bot->GetMoney();
    bool const repaired = botAI->DoSpecificAction("repair", Event("repair", vendor->GetGUID()), true);
    std::uint32_t const after = bot->GetMoney();
    TempSummon const* summon = vendor->ToTempSummon();
    ObjectGuid const summoner = summon ? summon->GetSummonerGUID() : vendor->GetCreatorGUID();
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemGroup, repaired ? "repair" : "skip:refused",
                       summoner == bot->GetGUID() ? "own" : "mate",
                       static_cast<float>(money > after ? money - after : 0), {}, vendor->GetEntry());
    return repaired;
}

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

namespace
{
// A feast's use spell summons one of the feast objects (a wild object or a door-like one)
bool FeastItem(ItemTemplate const* proto)
{
    for (auto const& itemSpell : proto->Spells)
        if (SpellInfo const* info = itemSpell.SpellId > 0 ? sSpellMgr->GetSpellInfo(itemSpell.SpellId) : nullptr)
            for (std::uint8_t i = 0; i < MAX_SPELL_EFFECTS; ++i)
                if ((info->Effects[i].Effect == SPELL_EFFECT_SUMMON_OBJECT_WILD ||
                     info->Effects[i].Effect == SPELL_EFFECT_TRANS_DOOR) &&
                    ItemUse::GroupObjectKindOf(static_cast<std::uint32_t>(info->Effects[i].MiscValue)) ==
                        ItemUse::GroupObjectKind::Feast)
                    return true;
    return false;
}

Item* UsableFeast(Player* bot, Item* item)
{
    return item && FeastItem(item->GetTemplate()) && bot->CanUseItem(item) == EQUIP_ERR_OK ? item : nullptr;
}

// A member who would click the kind placed now: the click's own rule (ObjectChoiceOf) on its gain facts
bool Gains(Player* member, ItemUse::GroupObjectKind kind)
{
    ItemUse::ObjectFacts facts;
    facts.kind = kind;
    GainFactsOf(member, kind, facts);
    return ItemUse::ObjectChoiceOf(facts) == ItemUse::ObjectChoice::Click;
}
}  // namespace

Item* ItemUse::FeastItemOf(Player* bot)
{
    for (std::uint8_t slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        if (Item* item = UsableFeast(bot, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot)))
            return item;
    for (std::uint8_t bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
        if (Bag* bag = bot->GetBagByPos(bagSlot))
            for (std::uint32_t slot = 0; slot < bag->GetBagSize(); ++slot)
                if (Item* item = UsableFeast(bot, bag->GetItemByPos(static_cast<std::uint8_t>(slot))))
                    return item;
    return nullptr;
}

std::uint32_t ItemUse::RitualSpellOf(Player* bot, GroupObjectKind kind)
{
    for (PlaceRitual const& ritual : PLACE_RITUALS)
        if (ritual.kind == kind && bot->HasItemCount(ritual.reagent, 1))
            for (std::uint32_t const spellId : ritual.spells)
                if (bot->HasSpell(spellId))
                    return spellId;
    return 0;
}

bool PlaceGroupObjectAction::isUseful()
{
    return bot->GetGroup() && !bot->IsInCombat() && !bot->IsNonMeleeSpellCast(true) &&
           ItemUse::AtGroupHold(botAI, static_cast<std::uint8_t>(kind));
}

bool PlaceGroupObjectAction::Execute(Event /*event*/)
{
    Group* group = bot->GetGroup();
    Item* feast = kind == ItemUse::GroupObjectKind::Feast ? ItemUse::FeastItemOf(bot) : nullptr;
    std::uint32_t const spellId = kind == ItemUse::GroupObjectKind::Feast ? 0 : ItemUse::RitualSpellOf(bot, kind);
    if (!group || (!feast && !spellId))
        return false;
    // The members near who gain (the placer too), on the bot's map: the same map thread
    ItemUse::PlaceFacts facts;
    facts.kind = kind;
    facts.groupSize = static_cast<std::uint8_t>(std::min<std::uint32_t>(group->GetMembersCount(), 255));
    facts.x = bot->GetPositionX();
    facts.y = bot->GetPositionY();
    facts.z = bot->GetPositionZ();
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (ReachRule::InReach(bot, member) && member->IsAlive() &&
            bot->IsWithinDistInMap(member, ItemUse::GROUP_OBJECT_YARDS) && Gains(member, kind) && facts.gainers < 255)
            ++facts.gainers;
    }
    std::vector<ItemUse::GroupObject> objects;
    GuidVector const nearObjects = *context->GetValue<GuidVector>("nearest game objects");
    for (ObjectGuid const guid : nearObjects)
    {
        GameObject* object = botAI->GetGameObject(guid);
        if (!object || !object->isSpawned())
            continue;
        ItemUse::GroupObjectKind const standing = ItemUse::PlacedKindOf(object->GetEntry());
        if (standing != ItemUse::GroupObjectKind::Count)
            objects.push_back({standing, object->GetPositionX(), object->GetPositionY(), object->GetPositionZ()});
    }
    std::uint8_t& noted = ItemUse::ItemsOf(botAI).holdNoted[static_cast<std::size_t>(kind)];
    ItemUse::PlaceChoice const choice = ItemUse::PlaceFor(facts, objects);
    std::uint32_t const entry = feast ? feast->GetEntry() : spellId;
    if (choice == ItemUse::PlaceChoice::Place)
    {
        bool placed = false;
        if (feast)
            placed =
                ItemUse::Use(bot, ItemUse::OnSelf(feast, ItemUse::Caller::Object)).outcome == ItemUse::Outcome::Used;
        else
            placed = botAI->CastSpell(spellId, bot);
        if (!placed)
            return false;
        noted = static_cast<std::uint8_t>(ItemUse::PlaceChoice::Placed);
    }
    else if (noted == static_cast<std::uint8_t>(choice))
        return false;
    else
        noted = static_cast<std::uint8_t>(choice);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::ItemGroup, ItemUse::PlaceChoiceWord(choice),
                       ItemUse::GroupObjectWord(kind), static_cast<float>(facts.gainers), {}, entry);
    return choice == ItemUse::PlaceChoice::Place;
}
