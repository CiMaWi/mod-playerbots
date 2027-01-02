/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BridgeAbilities.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <iterator>
#include <list>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "AcceptInvitationAction.h"
#include "AcceptQuestAction.h"
#include "AssemblyMgr.h"
#include "AttackAction.h"
#include "BotMotion.h"
#include "BridgeDungeonNames.h"
#include "BridgeGoals.h"
#include "BridgeItemRule.h"
#include "BridgeNames.h"
#include "BridgePerception.h"
#include "BridgeQuestRefusal.h"
#include "BridgeQuiet.h"
#include "BridgeSpellRule.h"
#include "BridgeTexts.h"
#include "ChatShortcutActions.h"
#include "CombatTarget.h"
#include "CompanyJoinRules.h"
#include "CompanyWishes.h"
#include "DungeonAsk.h"
#include "DungeonCatalog.h"
#include "EmoteAction.h"
#include "Event.h"
#include "EventLog.h"
#include "Formations.h"
#include "FriendMgr.h"
#include "GoalInterface.h"
#include "Group.h"
#include "GroupPurposeMgr.h"
#include "GuildBook.h"
#include "GuildOrderBoard.h"
#include "GuildOrderPerson.h"
#include "GuildPersonRules.h"
#include "InviteToGroupAction.h"
#include "ItemUse.h"
#include "Log.h"
#include "MovementActions.h"
#include "NewRpgHelpers.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "PlannerBotState.h"
#include "PlannerRecipes.h"
#include "PlannerService.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PositionAction.h"
#include "PositionValue.h"
#include "PullActions.h"
#include "PullStrategy.h"
#include "QuestDef.h"
#include "QuestGroupBoard.h"
#include "QuestGroupConfig.h"
#include "QuestPackets.h"
#include "RandomPlayerbotMgr.h"
#include "ReadyCheckAction.h"
#include "RecipeIndex.h"
#include "SetFocusHealTargetsAction.h"
#include "ShareQuestAction.h"
#include "SidePlan.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "TravelPlaces.h"
#include "WorldPacket.h"
#include "WorldSession.h"

namespace PlayerbotBridge
{
// Read once the order is admitted; Target is set only for a row that takes a unit, once the bot sees it. Place,
// QuestId, ItemId and SpellId are what the order's place, quest, item and spell mean (a name looked up), set only for
// a row that takes them. A row reads a choice and a count from Request.
struct ActFacts
{
    PostMapJoin const& Phase;
    Order const& Request;
    PlayerbotAI* Ai;
    Player* Bot;
    Player* Partner;
    Group* BotGroup;
    Unit* Target;
    std::string Place;
    uint32_t QuestId;
    uint32_t ItemId = 0;
    uint32_t SpellId = 0;
    uint32_t DungeonId = 0;
};

namespace
{
Result Refuse(Refusal& why, Refusal reason)
{
    why = reason;
    return Result::Rejected;
}

// The one admission test for a conversation partner: a person (a player's own client, or the headless test player
// standing in for one) for every act, a bot for speech only (LC29a). Any person of the bot's team may make any bot
// act: safe only because the user is the only player (DS.12); a server with several players needs a per-bot partner
// rule here.
Refusal PartnerCheck(AbilityRow const& row, Player* partner)
{
    return PartnerRefusal(row.Operation, IsPersonPlayer(partner));
}

using Planner::GoalApply::BridgeAnswer;
using Planner::GoalApply::BridgeOrder;

// The goal verbs in the planner's order (BridgeGoals.h), the same sequence
constexpr BridgeOrder GoalOrderOf(Intent operation)
{
    return static_cast<BridgeOrder>(static_cast<uint8_t>(operation) - static_cast<uint8_t>(Intent::GoTo));
}
static_assert(GoalOrderOf(Intent::GoTo) == BridgeOrder::GoTo && GoalOrderOf(Intent::Quest) == BridgeOrder::Quest &&
              GoalOrderOf(Intent::Errands) == BridgeOrder::Errands &&
              GoalOrderOf(Intent::SetHearth) == BridgeOrder::SetHearth &&
              GoalOrderOf(Intent::GrindHere) == BridgeOrder::GrindHere &&
              GoalOrderOf(Intent::GatherHere) == BridgeOrder::GatherHere &&
              GoalOrderOf(Intent::MeetAt) == BridgeOrder::MeetAt &&
              GoalOrderOf(Intent::PausePlan) == BridgeOrder::Pause &&
              GoalOrderOf(Intent::ResumePlan) == BridgeOrder::Resume);

// The planner's answer to a bridge goal as the act's result and refusal
Result GoalAnswer(BridgeAnswer answer, Refusal& why)
{
    switch (answer)
    {
        case BridgeAnswer::Done:
            return Result::Applied;
        case BridgeAnswer::NotPlanner:
            return Refuse(why, Refusal::NotPlanner);
        case BridgeAnswer::GoalHeld:
            return Refuse(why, Refusal::GoalHeld);
        case BridgeAnswer::UnknownPlace:
            return Refuse(why, Refusal::UnknownPlace);
        case BridgeAnswer::NoRoute:
            return Refuse(why, Refusal::NoRoute);
        case BridgeAnswer::NoSuchQuest:
            return Refuse(why, Refusal::NoSuchQuest);
        case BridgeAnswer::NothingHere:
            return Refuse(why, Refusal::NothingHere);
        case BridgeAnswer::AlreadyThere:
            return Refuse(why, Refusal::AlreadyThere);
        case BridgeAnswer::CannotNow:
            return Refuse(why, Refusal::CannotNow);
        default:
            return Result::Failed;
    }
}

// The planner checks the bot's scope, the slot's holder and the order's own rule before it changes anything
Result GoalOnce(ActFacts const& act, Refusal& why)
{
    // "Come to me" ends a wait and is then a trip to the partner's spot; in a dungeon, where no trip starts, the freed
    // bot walks after its party
    Intent const operation = act.Request.Operation;
    if ((operation == Intent::GoTo || operation == Intent::MeetAt) &&
        IsPartnerPlace(act.Request.PlaceName, act.Partner->GetName()) && CallWaiting(act.Ai, act.Partner) &&
        act.Bot->GetMap()->IsDungeon())
        return Result::Applied;

    return GoalAnswer(Planner::BridgeGoal(act.Ai, act.Bot, GoalOrderOf(act.Request.Operation), act.Place, act.QuestId),
                      why);
}

char const* FormationName(FormationShape shape)
{
    switch (shape)
    {
        case FormationShape::Close:
            return "near";
        case FormationShape::Spread:
            return "far";
        case FormationShape::Line:
            return "line";
        default:
            return nullptr;
    }
}

// Runs playerbots' own command action as the matching chat command does (LC.35), with the partner as the requester;
// its reply lines stay unsaid under RunRow's QuietScope, as the bridge reply speaks.
Result RunCommand(Action& action, char const* command, std::string const& param, Player* partner)
{
    return action.Execute(Event(command, param, partner)) ? Result::Applied : Result::Failed;
}

// The "follow" command after the row's group checks: PersonFollow below (the test player's follow stand-in calls it
// too). Execute admitted only a partner of the bot's group outside battlegrounds, so the bot is grouped.
Result FollowOnce(ActFacts const& act, Refusal& why) { return PersonFollow(act.Ai, act.Partner, why); }

// The "stay" command (StayChatShortcutAction); a masterless bot stays for its requester. The bot's plan pauses with
// it for as long as it stays (GC.23); a bot outside the planner's scope has none and only stands.
Result StayOnce(PlayerbotAI* ai, Player* partner)
{
    StayChatShortcutAction stay(ai);
    Result const result = RunCommand(stay, "stay", "", partner);
    if (result != Result::Applied)
        return result;

    Player* bot = ai->GetBot();
    Group* group = bot->GetGroup();
    ai->planner.stayOrder = {partner->GetGUID(), getMSTime(), group && group->IsMember(partner->GetGUID())};
    if (Planner::BridgeGoal(ai, bot, BridgeOrder::Pause, "", 0) == BridgeAnswer::Done && ai->planner.goals)
        ai->planner.goals->stayPause = true;

    return result;
}

// GC25: the bot stops waiting: "stay" leaves both engines ("follow", which it pushed out, comes back), the spots are
// forgotten and the stay's pause of the plan ends. No goal is touched.
void EndStay(PlayerbotAI* ai)
{
    ai->planner.stayOrder = {};
    if (ai->HasStrategy("stay", BOT_STATE_NON_COMBAT) || ai->HasStrategy("stay", BOT_STATE_COMBAT))
    {
        ai->ChangeStrategy("-stay,+follow", BOT_STATE_NON_COMBAT);
        ai->ChangeStrategy("-stay", BOT_STATE_COMBAT);
        PositionsResetAction positions(ai, "stay end");
        positions.ResetReturnPosition();
        positions.ResetStayPosition();
    }

    if (ai->planner.goals)
        Planner::GoalApply::EndStayPause(*ai->planner.goals);
}

// Moves away once from the bot's own opponent (its "current target" value, never wire data). Not the group-member
// Flee search, which picks a random spot and speaks.
Result FleeOnce(PlayerbotAI* ai, Player* bot, Refusal& why)
{
    if (bot->IsMounted())
        return Refuse(why, Refusal::CannotNow);

    // Without a live opponent MoveAway changes nothing: a refusal, not a failed attempt. IsInMap needs both in world.
    Unit* opponent = ai->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    if (!opponent || !opponent->IsAlive() || !bot->IsInMap(opponent))
        return Refuse(why, Refusal::CannotNow);

    FleeAction flee(ai);
    if (!flee.isUseful())
        return Refuse(why, Refusal::CannotNow);

    return flee.Execute(Event()) ? Result::Applied : Result::Failed;
}

// The "formation <name>" command (SetFormationAction).
Result FormationOnce(PlayerbotAI* ai, Player* partner, Order const& order)
{
    char const* name = FormationName(order.Shape);
    if (!name)
        return Result::Rejected;

    SetFormationAction formation(ai);
    return RunCommand(formation, "formation", name, partner);
}

// The "focus heal +<name>" command (SetFocusHealTargetsAction) for a player of the bot's group, by a healer or
// off-healer; another target is a refusal here, not the command's reply line.
Result FocusHealOnce(ActFacts const& act, Refusal& why)
{
    Unit* target = act.Target;
    if (!target->IsPlayer() || !act.BotGroup->IsMember(target->GetGUID()) ||
        (!PlayerbotAI::IsHeal(act.Bot) && !act.Ai->HasStrategy("offheal", BOT_STATE_COMBAT)))
        return Refuse(why, Refusal::CannotNow);

    SetFocusHealTargetsAction focus(act.Ai);
    // GC26: the new name replaces the old one (no act only ends focus healing)
    RunCommand(focus, "focus heal", "none", act.Partner);
    return RunCommand(focus, "focus heal", "+" + target->GetName(), act.Partner);
}

// Following needs the partner near: on the bot's map and in its instance.
Refusal FollowCheck(ActFacts const& act) { return act.Bot->IsInMap(act.Partner) ? Refusal::None : Refusal::TooFar; }

Result AttackOnce(ActFacts const& act, Refusal&)
{
    // The bot already fights the unit: the order is in effect (AttackAction would refuse an attack it already runs)
    if (act.Bot->GetVictim() == act.Target)
        return Result::Applied;

    // A bridge attack cannot defer the attack or update the wait strategy's combat-start timer.
    if (act.Ai->HasStrategy("wait for attack", BOT_STATE_COMBAT))
        return Result::Failed;

    AttackAction attack(act.Ai, "attack");
    // Attack can fail after changing selection/AI/movement. Failed is an attempted result, never a retry grant.
    return attack.ExecuteExactTarget(act.Target) ? Result::Applied : Result::Failed;
}

// LC.29: a unit the bot may fight on an order is a creature, never a player or a player's pet (also for an order
// that gives the unit by id, past the name filter), and one the core lets it attack.
bool MayAttack(ActFacts const& act)
{
    return !act.Target->GetCharmerOrOwnerPlayerOrPlayerItself() && act.Bot->IsValidAttackTarget(act.Target);
}

// An attack by name: any enemy creature the bot sees, not only its own target.
Refusal AttackByNameCheck(ActFacts const& act)
{
    return act.Bot->IsMounted() || !MayAttack(act) ? Refusal::CannotNow : Refusal::None;
}

// LC17a: a pull stays with the group: one creature within this many yards of the bot (a group member), in its sight.
constexpr float PullBound = 20.0f;

// A tank pulls with its pull strategy (playerbots' pull request: it draws the creature and comes back to where it
// stood); any other bot pulls with a ranged attack, its first strike.
PullStrategy* TankPull(ActFacts const& act)
{
    return PlayerbotAI::IsTank(act.Bot) ? PullStrategy::Get(act.Ai) : nullptr;
}

Refusal PullCheck(ActFacts const& act)
{
    if (act.Bot->IsMounted())
        return Refusal::CannotNow;

    if (!act.Bot->IsWithinDistInMap(act.Target, PullBound) || !act.Bot->IsWithinLOSInMap(act.Target))
        return Refusal::TooFar;

    PullStrategy* strategy = TankPull(act);
    bool const able = strategy ? strategy->CanDoPullAction(act.Target) : PlayerbotAI::IsRanged(act.Bot);
    return able && MayAttack(act) ? Refusal::None : Refusal::CannotNow;
}

Result PullOnce(ActFacts const& act, Refusal& why)
{
    if (PullStrategy* strategy = TankPull(act))
    {
        PullRequestAction::Request(act.Ai, strategy, act.Target);
        return Result::Applied;
    }

    return AttackOnce(act, why);
}

// LC17b: the spell rule reads the core's effect values by number (BridgeSpellRule.h).
static_assert(SpellEffectId::Instakill == SPELL_EFFECT_INSTAKILL &&
                  SpellEffectId::SchoolDamage == SPELL_EFFECT_SCHOOL_DAMAGE &&
                  SpellEffectId::PortalTeleport == SPELL_EFFECT_PORTAL_TELEPORT &&
                  SpellEffectId::TeleportUnits == SPELL_EFFECT_TELEPORT_UNITS &&
                  SpellEffectId::EnvironmentalDamage == SPELL_EFFECT_ENVIRONMENTAL_DAMAGE &&
                  SpellEffectId::PowerDrain == SPELL_EFFECT_POWER_DRAIN &&
                  SpellEffectId::HealthLeech == SPELL_EFFECT_HEALTH_LEECH &&
                  SpellEffectId::WeaponDamageNoSchool == SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL &&
                  SpellEffectId::Leap == SPELL_EFFECT_LEAP &&
                  SpellEffectId::WeaponPercentDamage == SPELL_EFFECT_WEAPON_PERCENT_DAMAGE &&
                  SpellEffectId::Jump == SPELL_EFFECT_JUMP && SpellEffectId::JumpDest == SPELL_EFFECT_JUMP_DEST &&
                  SpellEffectId::TeleportUnitsFaceCaster == SPELL_EFFECT_TELEPORT_UNITS_FACE_CASTER &&
                  SpellEffectId::TradeSkill == SPELL_EFFECT_TRADE_SKILL &&
                  SpellEffectId::WeaponDamage == SPELL_EFFECT_WEAPON_DAMAGE &&
                  SpellEffectId::PowerBurn == SPELL_EFFECT_POWER_BURN &&
                  SpellEffectId::InterruptCast == SPELL_EFFECT_INTERRUPT_CAST &&
                  SpellEffectId::Stuck == SPELL_EFFECT_STUCK && SpellEffectId::Charge == SPELL_EFFECT_CHARGE &&
                  SpellEffectId::KnockBack == SPELL_EFFECT_KNOCK_BACK &&
                  SpellEffectId::AttackMe == SPELL_EFFECT_ATTACK_ME &&
                  SpellEffectId::TeleportGraveyard == SPELL_EFFECT_TELEPORT_GRAVEYARD &&
                  SpellEffectId::NormalizedWeaponDamage == SPELL_EFFECT_NORMALIZED_WEAPON_DMG &&
                  SpellEffectId::PullTowards == SPELL_EFFECT_PULL_TOWARDS &&
                  SpellEffectId::LeapBack == SPELL_EFFECT_LEAP_BACK &&
                  SpellEffectId::KnockBackDest == SPELL_EFFECT_KNOCK_BACK_DEST &&
                  SpellEffectId::PullTowardsDest == SPELL_EFFECT_PULL_TOWARDS_DEST &&
                  SpellEffectId::ChargeDest == SPELL_EFFECT_CHARGE_DEST &&
                  TradeskillAttribute == SPELL_ATTR0_IS_TRADESKILL && MAX_SPELL_EFFECTS == 3,
              "the spell rule's effect values are SharedDefines.h's");

// A spell's facts for the spell rule: its SpellInfo, and whether a profession's skill line teaches it (the spell
// manager's lists, no database query).
SpellFacts FactsOf(SpellInfo const* spell)
{
    SpellFacts facts{spell->IsPassive(), spell->IsPositive(), false, spell->Attributes, {}};
    for (uint8 index = 0; index < MAX_SPELL_EFFECTS; ++index)
        facts.Effects[index] = static_cast<uint32_t>(spell->Effects[index].Effect);

    SkillLineAbilityMapBounds const skills = sSpellMgr->GetSkillLineAbilityMapBounds(spell->Id);
    for (auto skill = skills.first; skill != skills.second; ++skill)
        facts.Profession = facts.Profession || IsProfessionSkill(skill->second->SkillLine);

    return facts;
}

// Whom a spell lands on: the named friend for a spell cast on a unit (or a friend's body), else the bot (a conjure,
// a portal, an aura of its own): the effect falls where the bot stands whoever was named.
Unit* CastTarget(ActFacts const& act, SpellInfo const* spell)
{
    return spell->GetExplicitTargetMask() & (TARGET_FLAG_UNIT_MASK | TARGET_FLAG_CORPSE_MASK) ? act.Target : act.Bot;
}

// The power and reagents the cast costs: CanCastSpell checks the cast without them.
bool CanPay(Player* bot, SpellInfo const* spell)
{
    if (spell->PowerType < MAX_POWERS && static_cast<int64>(bot->GetPower(static_cast<Powers>(spell->PowerType))) <
                                             spell->CalcPowerCost(bot, spell->GetSchoolMask()))
        return false;

    if (bot->CanNoReagentCast(spell))
        return true;

    for (uint8 index = 0; index < MAX_SPELL_REAGENTS; ++index)
        if (spell->Reagent[index] > 0 && !bot->HasItemCount(spell->Reagent[index], spell->ReagentCount[index]))
            return false;

    return true;
}

// A helpful spell (BridgeSpellRule.h) on a friend or the bot itself (also for a unit given by id), within the spell's
// range, off cooldown, paid for.
Refusal CastCheck(ActFacts const& act)
{
    SpellInfo const* spell = sSpellMgr->GetSpellInfo(act.SpellId);
    if (!spell || !HelpfulSpell(FactsOf(spell)) || (act.Target != act.Bot && !act.Bot->IsFriendlyTo(act.Target)))
        return Refusal::CannotNow;

    Unit* target = CastTarget(act, spell);
    if (target != act.Bot && !act.Bot->IsWithinDistInMap(target, spell->GetMaxRange(true, act.Bot)))
        return Refusal::TooFar;

    return act.Bot->GetSpellHistory()->HasCooldown(spell->Id) || !CanPay(act.Bot, spell) ? Refusal::CannotNow
                                                                                         : Refusal::None;
}

// One cast through playerbots' own path: refused at once on the global cooldown or during a running cast (GC26: the
// bot keeps its mount, seat and walk), else dismounted first, standing up and still (as CastCustomSpellAction; a seated
// bot's CastSpell would only stand it up), then its CanCastSpell check (the core's cast check: a dead friend for a
// resurrection, a target it may cast on; an order that meets the bot's own cast is refused, the speaker may ask again)
// and CastSpell. A refusal or a failure there writes one debug line of why.
Result CastOnce(ActFacts const& act, Refusal& why)
{
    SpellInfo const* spell = sSpellMgr->GetSpellInfo(act.SpellId);
    Unit* target = CastTarget(act, spell);
    Player* bot = act.Bot;
    if (bot->GetSpellHistory()->HasGlobalCooldown(spell) || bot->IsNonMeleeSpellCast(false, false, true))
        return Refuse(why, Refusal::CannotNow);

    if (bot->IsMounted() && !bot->IsFlying() && !spell->HasAttribute(SPELL_ATTR0_ALLOW_WHILE_MOUNTED))
        bot->RemoveAurasByType(SPELL_AURA_MOUNTED);

    bool const seated = !bot->IsStandState();
    if (seated)
        bot->SetStandState(UNIT_STAND_STATE_STAND);

    if (bot->isMoving())
        BotMotion::Stop(act.Ai, *bot);

    bool const checked = act.Ai->CanCastSpell(spell->Id, target, true);
    // The ordered cast is no cast of the bot's own AI: a test's nocast bit is off for this call
    TestConstraints::Set const heldConstraints = act.Ai->testConstraints;
    act.Ai->testConstraints = heldConstraints & ~TestConstraints::NOCAST;
    bool const cast = checked && act.Ai->CastSpell(spell->Id, target);
    act.Ai->testConstraints = heldConstraints;
    if (cast)
        return Result::Applied;

    LOG_DEBUG("playerbots", "Bridge cast {} by {} on {}: {} (prepare {}, seated {}, casting {}, gcd {})", spell->Id,
              bot->GetName(), target->GetName(), checked ? "failed" : "refused", act.Ai->LastPrepareResult(), seated,
              bot->IsNonMeleeSpellCast(false), bot->GetSpellHistory()->HasGlobalCooldown(spell));
    return checked ? Result::Failed : Refuse(why, Refusal::CannotNow);
}

// Whether using the item would move its user (the hearthstone): travel is the planner's (LC.32), as for a cast.
bool UseMovesUser(ItemTemplate const* item)
{
    for (auto const& use : item->Spells)
    {
        if (use.SpellTrigger != ITEM_SPELLTRIGGER_ON_USE || use.SpellId <= 0)
            continue;

        SpellInfo const* spell = sSpellMgr->GetSpellInfo(use.SpellId);
        for (uint8 index = 0; spell && index < MAX_SPELL_EFFECTS; ++index)
            if (MovesUnit(spell->Effects[index].Effect))
                return true;
    }
    return false;
}

// WI10a: the item the player named, used on the bot itself or on the named unit through the item-use framework
// (ItemUse::Use, caller ability; C10: the game's own handler, never a hand-made effect). The bridge runs on the world
// thread after the map threads joined, so the call is synchronous and its cause is the refusal, as CastOnce asks the
// core's cast check directly. There is no separate Check: Use checks first and writes the ItemUse row with the exact
// cause (ability:refused:<cause>), which a read-only check would not. The wire's Refusal set is closed, so the cause
// collapses onto it (BridgeItemRule.h).
Result UseItemOnce(ActFacts const& act, Refusal& why)
{
    Player* bot = act.Bot;
    Item* item = bot->GetItemByEntry(act.ItemId);
    if (!item)
        return Refuse(why, Refusal::UnknownName);

    if (UseMovesUser(item->GetTemplate()))
        return Refuse(why, Refusal::CannotNow);

    ItemUse::Request const request = act.Target == bot ? ItemUse::OnSelf(item, ItemUse::Caller::Ability)
                                                       : ItemUse::OnUnit(item, act.Target, ItemUse::Caller::Ability);
    ItemUse::UseResult const result = ItemUse::Use(bot, request);
    if (result.outcome != ItemUse::Outcome::Refused)
        return Result::Applied;

    switch (RefusalOfCause(ItemUse::CauseWord(result.cause)))
    {
        case ItemRefusal::UnknownName:
            return Refuse(why, Refusal::UnknownName);
        case ItemRefusal::TooFar:
            return Refuse(why, Refusal::TooFar);
        case ItemRefusal::TargetNotVisible:
            return Refuse(why, Refusal::TargetNotVisible);
        case ItemRefusal::Dead:
            return Refuse(why, Refusal::Dead);
        default:
            return Refuse(why, Refusal::CannotNow);
    }
}

// The bot marks as itself (as RtiAction does): in a raid only as its leader or an assistant, and never a player who
// is not connected or is hostile to the bot.
Refusal MarkCheck(ActFacts const& act)
{
    Group* group = act.BotGroup;
    Player* bot = act.Bot;
    Unit* target = act.Target;
    if ((group->isRaidGroup() && !group->IsLeader(bot->GetGUID()) && !group->IsAssistant(bot->GetGUID())) ||
        (target->IsPlayer() &&
         (ObjectAccessor::FindConnectedPlayer(target->GetGUID()) != target || target->IsHostileTo(bot))))
        return Refusal::CannotNow;

    return Refusal::None;
}

Result MarkOnce(ActFacts const& act, Refusal&)
{
    uint8_t const icon = act.Request.Icon;
    act.BotGroup->SetTargetIcon(icon, act.Bot->GetGUID(), act.Target->GetGUID());
    return act.BotGroup->GetTargetIcon(icon) == act.Target->GetGUID() ? Result::Applied : Result::Failed;
}

// The gestures: the word on the wire (BridgeTexts::Acts::EMOTE_WORDS) and its text emote, in the same order.
constexpr TextEmotes EmoteIds[] = {TEXT_EMOTE_WAVE,  TEXT_EMOTE_BOW,     TEXT_EMOTE_CHEER,   TEXT_EMOTE_LAUGH,
                                   TEXT_EMOTE_DANCE, TEXT_EMOTE_SALUTE,  TEXT_EMOTE_KNEEL,   TEXT_EMOTE_POINT,
                                   TEXT_EMOTE_CRY,   TEXT_EMOTE_SHY,     TEXT_EMOTE_THANK,   TEXT_EMOTE_HELLO,
                                   TEXT_EMOTE_BYE,   TEXT_EMOTE_NOD,     TEXT_EMOTE_NO,      TEXT_EMOTE_YAWN,
                                   TEXT_EMOTE_SIGH,  TEXT_EMOTE_WHISTLE, TEXT_EMOTE_APPLAUD, TEXT_EMOTE_CONGRATULATE};
static_assert(std::size(BridgeTexts::Acts::EMOTE_WORDS) == std::size(EmoteIds), "one text emote per gesture word");

// The "emote" action's own text emote (EmoteActionBase::Emote): it faces its target and names it.
class Gesture : public EmoteActionBase
{
public:
    explicit Gesture(PlayerbotAI* ai) : EmoteActionBase(ai, "emote") {}

    bool At(Unit* target, TextEmotes emote) { return Emote(target, emote, true); }
};

// How long an ordered dance lasts (GC.24): the game's dance state goes on until something clears it
constexpr Seconds DanceTime = 10s;

void EndDanceLater(Player* bot)
{
    ObjectGuid const guid = bot->GetGUID();
    bot->m_Events.AddEventAtOffset(
        [guid]()
        {
            Player* dancer = ObjectAccessor::FindPlayer(guid);
            if (dancer && dancer->IsInWorld() && dancer->GetUInt32Value(UNIT_NPC_EMOTESTATE) == EMOTE_STATE_DANCE)
                dancer->SetUInt32Value(UNIT_NPC_EMOTESTATE, EMOTE_ONESHOT_NONE);
        },
        DanceTime);
}

// The gesture at the partner when the bot sees it; out of sight it names nobody.
Result EmoteOnce(ActFacts const& act)
{
    uint8_t const choice = act.Request.Choice;
    if (choice >= std::size(EmoteIds))
        return Result::Failed;

    Gesture gesture(act.Ai);
    Unit* target = Perceives(act.Bot, act.Partner) ? act.Partner : nullptr;
    if (!gesture.At(target, EmoteIds[choice]))
        return Result::Failed;

    if (EmoteIds[choice] == TEXT_EMOTE_DANCE)
        EndDanceLater(act.Bot);
    return Result::Applied;
}

constexpr uint32 RollMinimum = 1;
constexpr uint32 RollMaximum = 100;

// The "roll" command without an item (RollAction) is this roll, but answers false. The group sees it, else the bot.
Result RollOnce(ActFacts const& act)
{
    act.Bot->DoRandomRoll(RollMinimum, RollMaximum);
    return Result::Applied;
}

// A ready check is a group's: an ungrouped bot has none to answer. The core keeps no open check, so a grouped bot
// answers as the "ready" command does, open check or not.
Refusal ReadyRowCheck(ActFacts const& act) { return act.BotGroup ? Refusal::None : Refusal::CannotNow; }

// The "ready" command (ReadyCheckAction without a request packet): the answer "ready" at once, the one path that also
// answers a master's check.
Result ReadyOnce(ActFacts const& act)
{
    ReadyCheckAction ready(act.Ai);
    return RunCommand(ready, "ready", "", act.Partner);
}

// As LeaveGroupAction::Leave without its "Goodbye!" line, but at once, as AssemblyMgr::LeaveForOffer (GC26; world
// thread, after the maps), so a later step of the order can join: a queued CMSG_GROUP_DISBAND would come after it. A
// client's leave (a leader's group passes on). The act's captured group is gone afterwards (a pair disbands).
Result LeaveOnce(ActFacts const& act)
{
    Player* bot = act.Bot;
    Group* group = bot->GetGroup();
    if (!group || IsSelfBot(bot))
        return Result::Failed;

    EventLog::Emit(bot, EventLog::EventType::GroupLeave, "bridge", group->GetGUID().GetCounter());
    group->RemoveMember(bot->GetGUID(), GROUP_REMOVEMETHOD_LEAVE);
    return bot->GetGroup() == group ? Result::Failed : Result::Applied;
}

// The group a player may invite into: its leader or a raid assistant does.
bool MayInvite(Group* group, Player* inviter)
{
    return group->IsLeader(inviter->GetGUID()) || group->IsAssistant(inviter->GetGUID());
}

// The partner's group, or the one it is forming: an invitation it sent before it had a group leaves it the leader of
// a group not yet created (WorldSession::HandleGroupInviteOpcode).
Group* PartnerGroup(Player* partner)
{
    if (Group* group = partner->GetGroup())
        return group;

    Group* forming = partner->GetGroupInvite();
    return forming && forming->GetLeaderGUID() == partner->GetGUID() ? forming : nullptr;
}

// The bot's own security admits the group's leader, as AcceptInvitationAction checks the inviter it accepts; silent
// here, where the action would decline aloud.
bool AcceptsLeaderOf(ActFacts const& act, Group* group)
{
    Player* leader = ObjectAccessor::FindPlayer(group->GetLeaderGUID());
    return leader && act.Ai->GetSecurity()->CheckLevelFor(PLAYERBOT_SECURITY_INVITE, true, leader);
}

// Groups-2 GR18 (plan 3.6, GR.10): a person asks into a random bot's group of bots: the group's join rule with the
// person as the newcomer (CompanyRules::PersonJoins: each bot's figures from its group's published plan, its
// acquaintance with the person), its refusing term as the refusal. None for any other partner, bot or group
Refusal PersonJoinRefusal(Player* bot, Player* person, Group* own)
{
    if (!sRandomPlayerbotMgr.IsRandomBot(bot) || !IsPersonPlayer(person))
        return Refusal::None;

    CompanyRules::Asked asked;
    asked.roster = GroupPurposeMgr::RosterOf(own);
    asked.personLevel = static_cast<uint8>(person->GetLevel());
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    if ((purpose && purpose->kind != GroupPurposeRules::Kind::Questing &&
         purpose->kind != GroupPurposeRules::Kind::Meet) ||
        own->isRaidGroup())
        asked.standing = CompanyRules::Standing::Seated;
    // GC21 (GC.15): only a questing group makes plans, so only there can a mate be unpriced
    bool const plans = purpose && purpose->kind == GroupPurposeRules::Kind::Questing;
    bool unpriced = false;
    for (GroupReference* ref = own->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (!member || IsPersonPlayer(member))
            continue;

        CompanyRules::Mate mate;
        mate.member.level = static_cast<uint8>(member->GetLevel());
        mate.member.seat = DungeonAsk::SeatOf(member);
        if (!QuestGroupBoard::Instance().MateOf(member->GetGUID().GetRawValue(), mate.member))
        {
            mate.weighed = plans ? CompanyRules::Weighed::NotYet : CompanyRules::Weighed::NoPlan;
            unpriced = unpriced || plans;
        }
        mate.score = FriendMgr::Knows(member->GetGUID().GetCounter(), person->GetGUID().GetCounter());
        asked.mates.push_back(mate);
    }
    CompanyRules::Reply const reply =
        CompanyRules::PersonJoins(asked, QuestGroupConfigStorage(), CompanyConfigStorage().KnowingOf());
    if (unpriced && reply == CompanyRules::Reply::Busy)
        QuestGroupBoard::Instance().AskPrice(own->GetGUID().GetCounter());
    switch (reply)
    {
        case CompanyRules::Reply::Full:
            return Refusal::GroupFull;
        case CompanyRules::Reply::Busy:
            return Refusal::Busy;
        case CompanyRules::Reply::Level:
            return Refusal::LevelApart;
        case CompanyRules::Reply::Gain:
            return Refusal::NoGain;
        case CompanyRules::Reply::Stranger:
            return Refusal::Stranger;
        default:
            return Refusal::None;
    }
}

// join_group: in the partner's group already; the partner's invitation it holds; the partner's group, when the
// partner may invite and it has room, and the bot has none; else the bot invites the partner, from no group or one it
// may invite into with room. Another group or invitation, a battleground queue, a full group or a leader the bot's
// security does not admit: cannot_now. A person into a random bot's group of bots: its join rule's word (GR18)
Refusal JoinCheck(ActFacts const& act)
{
    Player* bot = act.Bot;
    Player* partner = act.Partner;
    Group* own = act.BotGroup;
    Group* theirs = PartnerGroup(partner);
    if (own && own == theirs)
        return Refusal::None;

    if (bot->InBattlegroundQueue())
        return Refusal::CannotNow;

    if (Group* invite = bot->GetGroupInvite())
        return invite == theirs && AcceptsLeaderOf(act, invite) ? Refusal::None : Refusal::CannotNow;

    if (theirs)
        return !own && MayInvite(theirs, partner) && !theirs->IsFull() && AcceptsLeaderOf(act, theirs)
                   ? Refusal::None
                   : Refusal::CannotNow;

    if (partner->GetGroupInvite())
        return Refusal::CannotNow;

    if (!own)
        return Refusal::None;

    return MayInvite(own, bot) && !own->IsFull() ? PersonJoinRefusal(bot, partner, own) : Refusal::CannotNow;
}

// The accept of an invitation (AcceptInvitationAction: the leader as a random bot's master, the group strategies),
// without its summon: a conversation's join never teleports (LC.8). Applied when the partner's group took the bot.
Result AcceptInvite(ActFacts const& act)
{
    // The conversation's join is the bot's own answer (groups-2 GR18: not held for its plan)
    AcceptInvitationAction accept(act.Ai, false, true);
    RunCommand(accept, "accept invitation", "", act.Partner);
    Group* group = act.Bot->GetGroup();
    return group && group->IsMember(act.Partner->GetGUID()) ? Result::Applied : Result::Failed;
}

// The partner's group takes the bot at once: the partner's invitation (the "join" command, JoinGroupAction), then the
// bot's accept. The bot's own invitation of the partner (the "invite" command, InviteToGroupAction) is applied when
// sent: the partner answers.
Result JoinOnce(ActFacts const& act)
{
    Player* bot = act.Bot;
    Player* partner = act.Partner;
    Group* theirs = PartnerGroup(partner);
    if (act.BotGroup && act.BotGroup == theirs)
        return Result::Applied;

    if (bot->GetGroupInvite())
        return AcceptInvite(act);

    if (theirs)
    {
        JoinGroupAction join(act.Ai);
        RunCommand(join, "join", "", partner);
        return bot->GetGroupInvite() ? AcceptInvite(act) : Result::Failed;
    }

    InviteToGroupAction invite(act.Ai);
    RunCommand(invite, "invite", "", partner);
    return partner->GetGroupInvite() ? Result::Applied : Result::Failed;
}

// A quest of the bot's log (a title was looked up there; an id may name any quest) that the core lets it share.
Refusal ShareCheck(ActFacts const& act)
{
    if (act.Bot->FindQuestSlot(act.QuestId) >= act.Bot->GetQuestLogSize())
        return Refusal::UnknownName;

    return act.Bot->CanShareQuest(act.QuestId) ? Refusal::None : Refusal::CannotNow;
}

// The "share <quest>" command (ShareQuestAction, its quest by id): the core offers the quest to each member on the
// bot's map and tells the bot each answer.
Result ShareOnce(ActFacts const& act)
{
    ShareQuestAction share(act.Ai);
    return RunCommand(share, "share", std::to_string(act.QuestId), act.Partner);
}

// A quest the bot may take now: not had or done, its level and class, room in its log, and the log's one accept (LC33).
Refusal AcceptCheck(ActFacts const& act)
{
    // GC26: a shared quest the bot already holds (one that accepts itself) is taken
    if (act.Bot->HasQuest(act.QuestId))
        return Refusal::None;

    Quest const* quest = sObjectMgr->GetQuestTemplate(act.QuestId);
    bool const gameTakes = quest && act.Bot->CanTakeQuest(quest, false) && act.Bot->CanAddQuest(quest, false);
    Refusal const answer = AcceptAnswer(gameTakes, NewRpgHelpers::KeepsLogRule(act.Ai),
                                        quest && NewRpgHelpers::SpecialisesUnchosen(act.Bot, quest),
                                        [&]() { return NewRpgHelpers::LogAccept(act.Bot).Refuses(quest); });
    // The rule's no closes the share, as AcceptQuestShareAction does: a bot that keeps its sharer (the divider) is busy
    // for every later share
    if (gameTakes && answer != Refusal::None)
        act.Bot->SetDivider(ObjectGuid::Empty);

    return answer;
}

// The accept of a shared quest (AcceptQuestShareAction, as the bot takes its master's share): the quest offered to the
// bot, which tells its sharer and adds the quest. Applied when the quest is in the bot's log.
Result AcceptOnce(ActFacts const& act)
{
    // GC26: held already, nothing changes. An open share is this quest only if the quest accepts itself and the sharer
    // has it (the core notes a sharer for no other held quest): only that one is closed.
    if (act.Bot->HasQuest(act.QuestId))
    {
        Quest const* quest = sObjectMgr->GetQuestTemplate(act.QuestId);
        Player* sharer = ObjectAccessor::FindConnectedPlayer(act.Bot->GetDivider());
        if (quest && quest->IsAutoAccept() && sharer && sharer->HasQuest(act.QuestId))
            act.Bot->SetDivider(ObjectGuid::Empty);
        return Result::Applied;
    }

    WorldPacket offer(CMSG_PUSHQUESTTOPARTY);
    offer << act.QuestId;
    AcceptQuestShareAction accept(act.Ai);
    accept.Execute(Event("accept quest share", offer, act.Partner));
    return act.Bot->FindQuestSlot(act.QuestId) < act.Bot->GetQuestLogSize() ? Result::Applied : Result::Failed;
}

// Groups-2 GR16 (GR.9), groups-3 GC13: wish_hold and wish_go (PersonWishWord, PersonWish below; the test player's wish
// stand-in calls them too), and lead_way
Refusal WishHoldCheck(ActFacts const& act) { return PersonWishWord(act.Bot, CompanyRules::Word::Hold); }
Refusal WishGoCheck(ActFacts const& act) { return PersonWishWord(act.Bot, CompanyRules::Word::Go); }

// The index of `me` in LEAD_WAY_WORDS
constexpr uint8_t LEAD_ME = 0;
Refusal LeadCheck(ActFacts const& act) { return PersonLeadWord(act.Bot, act.Request.Choice == LEAD_ME); }

Result LeadOnce(ActFacts const& act, Refusal& why) { return PersonLead(act.Bot, act.Request.Choice == LEAD_ME, why); }

// join_guild (guilds WGU6c): PersonGuildWord and PersonGuild below (the test player's stand-in calls them too)
Refusal GuildCheck(ActFacts const& act) { return PersonGuildWord(act.Bot, act.Partner); }

// guild_order (guilds WGU6g): the index of `cancel` in ORDER_WORDS, and PersonOrderAct below
constexpr uint8_t ORDER_CANCEL = 1;
static_assert(std::size(BridgeTexts::Acts::ORDER_WORDS) == ORDER_CANCEL + 1);

Result GuildOrderOnce(ActFacts const& act, Refusal& why)
{
    Refusal const reason =
        PersonOrderAct(act.Bot, act.Partner, act.ItemId, act.Request.Count, act.Request.Choice == ORDER_CANCEL);
    return reason == Refusal::None ? Result::Applied : Refuse(why, reason);
}

// take_seat's own rule (groups-2 GR20, U3 review): a person in another group cannot be seated (the join would fail
// after the seat was taken, and the seat would be lost, AssemblyMgr::TakeSeat); a second take finds its offer gone
// (no_offer, AssemblyRules::TakeSeat erases it) and a full request answers full, so nothing seats twice
Refusal SeatCheck(ActFacts const& act)
{
    Group* theirs = act.Partner->GetGroup();
    return theirs && theirs != act.BotGroup ? Refusal::CannotNow : Refusal::None;
}

// group_aim (groups-2 GR20): PersonAimWord below (the test player's aim stand-in calls it too)
Refusal AimCheck(ActFacts const& act) { return PersonAimWord(act.Bot, act.Partner, act.QuestId, act.DungeonId); }

// The company's aim, at once
Result AimOnce(ActFacts const& act, Refusal&) { return PersonAim(act.Bot, act.QuestId, act.DungeonId); }

// side_order (battlegrounds VB20a): the words of SIDE_ORDER_WORDS as the side plan's kinds, by position
constexpr BgSide::OrderKind SideOrderKinds[] = {BgSide::OrderKind::Guard, BgSide::OrderKind::Take,
                                                BgSide::OrderKind::Help, BgSide::OrderKind::WithMe,
                                                BgSide::OrderKind::Free};
static_assert(std::size(SideOrderKinds) == std::size(BridgeTexts::Acts::SIDE_ORDER_WORDS));

// The person's side alone hears it: an arena has no plan, and a person of the other side none here
Result SideOrderOnce(ActFacts const& act, Refusal& why)
{
    constexpr uint32 most = 15;
    std::shared_ptr<SidePlan> const plan = SidePlans::Of(act.Bot);
    if (!plan || !plan->Has(act.Partner) || act.Bot->GetBgTeamId() != act.Partner->GetBgTeamId())
        return Refuse(why, Refusal::NotWithYou);

    std::string const place = act.Place == BridgeTexts::Acts::SIDE_ORDER_HERE ? "" : act.Place;
    switch (plan->Ask(act.Partner, SideOrderKinds[act.Request.Choice], place, std::min(act.Request.Count, most)))
    {
        case SidePlan::Asked::Taken:
            return Result::Applied;
        case SidePlan::Asked::NoPlace:
            return Refuse(why, Refusal::UnknownPlace);
        default:
            return Refuse(why, Refusal::CannotNow);
    }
}

// take_seat (groups-2 GR19b): the person takes the seat the bot's request offered it, on the world thread: seated in
// the bot's group at once, else full, over or no_offer
Result TakeSeatOnce(ActFacts const& act, Refusal& why)
{
    switch (AssemblyMgr::Instance().TakeSeat(act.Bot, act.Partner))
    {
        case AssemblyRules::SeatTake::Seated:
            return Result::Applied;
        case AssemblyRules::SeatTake::Full:
            why = Refusal::GroupFull;
            break;
        case AssemblyRules::SeatTake::Over:
            why = Refusal::Over;
            break;
        case AssemblyRules::SeatTake::NoOffer:
            why = Refusal::NoOffer;
            break;
    }
    return Result::Rejected;
}

bool InGroup(GroupRule rule, ActFacts const& act)
{
    Group* group = act.BotGroup;
    Player* partner = act.Partner;
    switch (rule)
    {
        case GroupRule::BotGroup:
            return group != nullptr;
        case GroupRule::PartnerInGroup:
            return group && partner->GetGroup() == group && group->IsMember(partner->GetGUID());
        default:
            return true;
    }
}

// Choice parameters: the raid icons by index and the formation shapes by FormationShape value minus one (their words
// are in BridgeTexts.h).

// LC.29: an attack by name means an enemy creature, never a player.
constexpr ParamRow AttackByNameParams[] = {
    {"target", ParamKind::Unit, OrderField::Target, BridgeTexts::Acts::ATTACK_BY_NAME_TARGET, {}, UnitFilter::Enemy}};
constexpr ParamRow PullParams[] = {
    {"target", ParamKind::Unit, OrderField::Target, BridgeTexts::Acts::PULL_TARGET, {}, UnitFilter::Enemy}};
constexpr ParamRow CastParams[] = {
    {"spell", ParamKind::Spell, OrderField::SpellName, BridgeTexts::Acts::CAST_SPELL, {}},
    {"target", ParamKind::Unit, OrderField::Target, BridgeTexts::Acts::CAST_TARGET, {}, UnitFilter::Friend}};
constexpr ParamRow UseItemParams[] = {
    {"item", ParamKind::Item, OrderField::ItemName, BridgeTexts::Acts::USE_ITEM_ITEM, {}},
    {"target", ParamKind::Unit, OrderField::Target, BridgeTexts::Acts::USE_ITEM_TARGET, {}, UnitFilter::Anyone}};
constexpr ParamRow MarkParams[] = {
    {"target", ParamKind::Unit, OrderField::Target, BridgeTexts::Acts::MARK_TARGET, {}, UnitFilter::Anyone},
    {"icon", ParamKind::Choice, OrderField::Icon, BridgeTexts::Acts::MARK_ICON, BridgeTexts::Acts::RAID_ICONS}};
constexpr ParamRow FocusHealParams[] = {
    {"target", ParamKind::Unit, OrderField::Target, BridgeTexts::Acts::FOCUS_HEAL_TARGET, {}, UnitFilter::GroupMember}};
constexpr ParamRow FormationParams[] = {{"shape", ParamKind::Choice, OrderField::Shape,
                                         BridgeTexts::Acts::FORMATION_SHAPE, BridgeTexts::Acts::FORMATION_SHAPES}};
constexpr ParamRow TripParams[] = {
    {"place", ParamKind::Place, OrderField::PlaceName, BridgeTexts::Acts::TRIP_PLACE, {}}};
constexpr ParamRow QuestParams[] = {
    {"quest", ParamKind::Quest, OrderField::QuestId, BridgeTexts::Acts::QUEST_QUEST, {}}};
constexpr ParamRow EmoteParams[] = {
    {"emote", ParamKind::Choice, OrderField::Choice, BridgeTexts::Acts::EMOTE_EMOTE, BridgeTexts::Acts::EMOTE_WORDS}};
constexpr ParamRow GuildOrderParams[] = {
    {"item", ParamKind::Item, OrderField::ItemName, BridgeTexts::Acts::ORDER_ITEM, {}},
    {"units", ParamKind::Count, OrderField::Count, BridgeTexts::Acts::ORDER_UNITS, {}},
    {"what", ParamKind::Choice, OrderField::Choice, BridgeTexts::Acts::ORDER_WHAT, BridgeTexts::Acts::ORDER_WORDS}};
constexpr ParamRow ShareQuestParams[] = {
    {"quest", ParamKind::Quest, OrderField::QuestId, BridgeTexts::Acts::QUEST_QUEST, {}}};
constexpr ParamRow AimParams[] = {{"quest",
                                   ParamKind::Quest,
                                   OrderField::QuestId,
                                   BridgeTexts::Acts::GROUP_AIM_QUEST,
                                   {},
                                   UnitFilter::Anyone,
                                   QuestFrom::Aim}};
constexpr ParamRow SideOrderParams[] = {
    {"order", ParamKind::Choice, OrderField::Choice, BridgeTexts::Acts::SIDE_ORDER_ORDER,
     BridgeTexts::Acts::SIDE_ORDER_WORDS},
    {"place", ParamKind::Place, OrderField::PlaceName, BridgeTexts::Acts::SIDE_ORDER_PLACE, {}},
    {"number", ParamKind::Count, OrderField::Count, BridgeTexts::Acts::SIDE_ORDER_NUMBER, {}}};
constexpr ParamRow LeadWayParams[] = {
    {"who", ParamKind::Choice, OrderField::Choice, BridgeTexts::Acts::LEAD_WAY_WHO, BridgeTexts::Acts::LEAD_WAY_WORDS}};
constexpr ParamRow AcceptQuestParams[] = {{"quest",
                                           ParamKind::Quest,
                                           OrderField::QuestId,
                                           BridgeTexts::Acts::ACCEPT_QUEST_QUEST,
                                           {},
                                           UnitFilter::Anyone,
                                           QuestFrom::Shared}};

// Each row's refusals besides the common ones, in check order.
constexpr Refusal FollowRefusals[] = {Refusal::NotWithYou,   Refusal::TooFar,      Refusal::NotPlanner,
                                      Refusal::GoalHeld,     Refusal::NoRoute,     Refusal::CannotNow,
                                      Refusal::AlreadyThere, Refusal::UnknownPlace};
constexpr Refusal FleeRefusals[] = {Refusal::CannotNow};
constexpr Refusal AttackByNameRefusals[] = {Refusal::UnknownName, Refusal::TargetNotVisible, Refusal::CannotNow};
constexpr Refusal PullRefusals[] = {Refusal::NotInGroup, Refusal::UnknownName, Refusal::TargetNotVisible,
                                    Refusal::TooFar, Refusal::CannotNow};
constexpr Refusal CastRefusals[] = {Refusal::UnknownName, Refusal::TargetNotVisible, Refusal::TooFar,
                                    Refusal::CannotNow};
constexpr Refusal UseItemRefusals[] = {Refusal::UnknownName, Refusal::TargetNotVisible, Refusal::TooFar,
                                       Refusal::CannotNow};
constexpr Refusal GroupTargetRefusals[] = {Refusal::NotInGroup, Refusal::UnknownName, Refusal::TargetNotVisible,
                                           Refusal::CannotNow};
constexpr Refusal GroupSettingRefusals[] = {Refusal::NotInGroup};
constexpr Refusal TripRefusals[] = {Refusal::NotPlanner,   Refusal::GoalHeld,  Refusal::UnknownPlace,
                                    Refusal::AlreadyThere, Refusal::CannotNow, Refusal::NoRoute};
constexpr Refusal QuestRefusals[] = {Refusal::UnknownName, Refusal::NotPlanner, Refusal::GoalHeld,
                                     Refusal::NoSuchQuest};
constexpr Refusal ErrandRefusals[] = {Refusal::NotPlanner, Refusal::GoalHeld, Refusal::NothingHere};
constexpr Refusal HereRefusals[] = {Refusal::NotPlanner, Refusal::GoalHeld, Refusal::CannotNow, Refusal::NothingHere};
constexpr Refusal PlanRefusals[] = {Refusal::NotPlanner, Refusal::GoalHeld};
constexpr Refusal ReadyRefusals[] = {Refusal::CannotNow};
constexpr Refusal JoinRefusals[] = {Refusal::CannotNow,  Refusal::GroupFull, Refusal::Busy,
                                    Refusal::LevelApart, Refusal::NoGain,    Refusal::Stranger};
constexpr Refusal GuildRefusals[] = {Refusal::NoGuild,  Refusal::CannotNow, Refusal::NoRight,    Refusal::GuildStays,
                                     Refusal::Stranger, Refusal::NotClose,  Refusal::GuildLoyal, Refusal::GuildFriends,
                                     Refusal::NotTaken, Refusal::AskOfficer};
constexpr Refusal OrderRefusals[] = {Refusal::NoGuildmate,  Refusal::CannotMake,    Refusal::ItemBound,
                                     Refusal::CrafterBusy,  Refusal::TooManyOrders, Refusal::AlreadyOrdered,
                                     Refusal::TooSoonAgain, Refusal::NoOrder};
constexpr Refusal QuestShareRefusals[] = {Refusal::NotInGroup, Refusal::UnknownName, Refusal::CannotNow};
constexpr Refusal AcceptRefusals[] = {Refusal::NotInGroup,   Refusal::UnknownName,     Refusal::CannotNow,
                                      Refusal::QuestGrey,    Refusal::QuestRepeats,    Refusal::QuestHolidayOver,
                                      Refusal::QuestGivenUp, Refusal::QuestImpossible, Refusal::QuestOutranked,
                                      Refusal::QuestAbroad,  Refusal::QuestCraftChoice};

constexpr Refusal WishRefusals[] = {Refusal::NotWithYou, Refusal::NoWish};
constexpr Refusal LeadRefusals[] = {Refusal::NotWithYou, Refusal::NoDungeon, Refusal::NoTank};
constexpr Refusal SeatRefusals[] = {Refusal::GroupFull, Refusal::Over, Refusal::NoOffer, Refusal::CannotNow};
constexpr Refusal AimRefusals[] = {Refusal::NotWithYou,           Refusal::NoCompany,       Refusal::UnknownName,
                                   Refusal::WingsMonastery,       Refusal::WingsStratholme, Refusal::WingsMaraudon,
                                   Refusal::WingsBlackrockDepths, Refusal::WingsDireMaul,   Refusal::CannotNow,
                                   Refusal::DungeonLevel,         Refusal::NoWay,           Refusal::NotThere};

constexpr Refusal SideOrderRefusals[] = {Refusal::NotWithYou, Refusal::UnknownPlace, Refusal::CannotNow};

constexpr Refusal Common[] = {Refusal::Battleground, Refusal::Travelling, Refusal::Dead};

// Indexed by Refusal; the words and sentences the bridge wire already uses.
constexpr RefusalText RefusalTexts[] = {
    {Refusal::None, "none", ""},
    {Refusal::Dead, "dead", BridgeTexts::Refusals::DEAD},
    {Refusal::Battleground, "battleground", BridgeTexts::Refusals::BATTLEGROUND},
    {Refusal::Travelling, "travelling", BridgeTexts::Refusals::TRAVELLING},
    {Refusal::NotWithYou, "not_with_you", BridgeTexts::Refusals::NOT_WITH_YOU},
    {Refusal::TooFar, "too_far", BridgeTexts::Refusals::TOO_FAR},
    {Refusal::NotInGroup, "not_in_group", BridgeTexts::Refusals::NOT_IN_GROUP},
    {Refusal::Unreachable, "unreachable", BridgeTexts::Refusals::UNREACHABLE},
    {Refusal::TargetNotVisible, "target_not_visible", BridgeTexts::Refusals::TARGET_NOT_VISIBLE},
    {Refusal::NoTarget, "no_target", BridgeTexts::Refusals::NO_TARGET},
    {Refusal::CannotNow, "cannot_now", BridgeTexts::Refusals::CANNOT_NOW},
    {Refusal::NotPlanner, "not_planner", BridgeTexts::Refusals::NOT_PLANNER},
    {Refusal::GoalHeld, "goal_held", BridgeTexts::Refusals::GOAL_HELD},
    {Refusal::UnknownPlace, "unknown_place", BridgeTexts::Refusals::UNKNOWN_PLACE},
    {Refusal::NoRoute, "no_route", BridgeTexts::Refusals::NO_ROUTE},
    {Refusal::NoSuchQuest, "no_such_quest", BridgeTexts::Refusals::NO_SUCH_QUEST},
    {Refusal::NothingHere, "nothing_here", BridgeTexts::Refusals::NOTHING_HERE},
    {Refusal::AlreadyThere, "already_there", BridgeTexts::Refusals::ALREADY_THERE},
    {Refusal::UnknownName, "unknown_name", BridgeTexts::Refusals::UNKNOWN_NAME},
    {Refusal::NoWish, "no_wish", BridgeTexts::Refusals::NO_WISH},
    {Refusal::GroupFull, "full", BridgeTexts::Refusals::GROUP_FULL},
    {Refusal::Busy, "busy", BridgeTexts::Refusals::BUSY},
    {Refusal::LevelApart, "level", BridgeTexts::Refusals::LEVEL_APART},
    {Refusal::NoGain, "gain", BridgeTexts::Refusals::NO_GAIN},
    {Refusal::Stranger, "stranger", BridgeTexts::Refusals::STRANGER},
    {Refusal::Over, "over", BridgeTexts::Refusals::SEAT_OVER},
    {Refusal::NoOffer, "no_offer", BridgeTexts::Refusals::NO_OFFER},
    {Refusal::NoCompany, "no_company", BridgeTexts::Refusals::NO_COMPANY},
    {Refusal::QuestGrey, "quest_declined", BridgeTexts::Refusals::QUEST_GREY},
    {Refusal::QuestRepeats, "quest_declined", BridgeTexts::Refusals::QUEST_REPEATS},
    {Refusal::QuestHolidayOver, "quest_declined", BridgeTexts::Refusals::QUEST_HOLIDAY_OVER},
    {Refusal::QuestGivenUp, "quest_declined", BridgeTexts::Refusals::QUEST_GIVEN_UP},
    {Refusal::QuestImpossible, "quest_declined", BridgeTexts::Refusals::QUEST_IMPOSSIBLE},
    {Refusal::QuestOutranked, "quest_declined", BridgeTexts::Refusals::QUEST_OUTRANKED},
    {Refusal::QuestAbroad, "quest_declined", BridgeTexts::Refusals::QUEST_ABROAD},
    {Refusal::OnlyTalk, "only_talk", BridgeTexts::Refusals::ONLY_TALK},
    {Refusal::QuestCraftChoice, "quest_declined", BridgeTexts::Refusals::QUEST_CRAFT_CHOICE},
    {Refusal::DungeonLevel, "level", BridgeTexts::Refusals::DUNGEON_LEVEL},
    {Refusal::NoWay, "no_way", BridgeTexts::Refusals::NO_WAY},
    {Refusal::NotThere, "not_there", BridgeTexts::Refusals::NOT_THERE},
    {Refusal::WingsMonastery, "which_wing", BridgeTexts::Refusals::WINGS_MONASTERY},
    {Refusal::WingsBlackrockDepths, "which_wing", BridgeTexts::Refusals::WINGS_BLACKROCK_DEPTHS},
    {Refusal::WingsStratholme, "which_wing", BridgeTexts::Refusals::WINGS_STRATHOLME},
    {Refusal::WingsMaraudon, "which_wing", BridgeTexts::Refusals::WINGS_MARAUDON},
    {Refusal::WingsDireMaul, "which_wing", BridgeTexts::Refusals::WINGS_DIRE_MAUL},
    {Refusal::NoDungeon, "no_dungeon", BridgeTexts::Refusals::NO_DUNGEON},
    {Refusal::NoTank, "no_tank", BridgeTexts::Refusals::NO_TANK},
    {Refusal::NoGuild, "no_guild", BridgeTexts::Refusals::NO_GUILD},
    {Refusal::NoRight, "no_right", BridgeTexts::Refusals::NO_RIGHT},
    {Refusal::GuildStays, "stays", BridgeTexts::Refusals::GUILD_STAYS},
    {Refusal::NotClose, "not_close", BridgeTexts::Refusals::NOT_CLOSE},
    {Refusal::GuildLoyal, "loyal", BridgeTexts::Refusals::GUILD_LOYAL},
    {Refusal::GuildFriends, "friends", BridgeTexts::Refusals::GUILD_FRIENDS},
    {Refusal::NotTaken, "not_taken", BridgeTexts::Refusals::NOT_TAKEN},
    {Refusal::AskOfficer, "ask_officer", BridgeTexts::Refusals::ASK_OFFICER},
    {Refusal::NoGuildmate, "no_guildmate", BridgeTexts::Refusals::NO_GUILDMATE},
    {Refusal::CannotMake, "cannot_make", BridgeTexts::Refusals::CANNOT_MAKE},
    {Refusal::ItemBound, "bound", BridgeTexts::Refusals::ITEM_BOUND},
    {Refusal::CrafterBusy, "crafter_busy", BridgeTexts::Refusals::CRAFTER_BUSY},
    {Refusal::TooManyOrders, "too_many", BridgeTexts::Refusals::TOO_MANY_ORDERS},
    {Refusal::AlreadyOrdered, "already_open", BridgeTexts::Refusals::ALREADY_ORDERED},
    {Refusal::TooSoonAgain, "too_soon", BridgeTexts::Refusals::TOO_SOON_AGAIN},
    {Refusal::NoOrder, "no_order", BridgeTexts::Refusals::NO_ORDER},
    {Refusal::NoMail, "no_mail", BridgeTexts::Refusals::NO_MAIL}};

constexpr bool RefusalTextsInOrder()
{
    for (std::size_t index = 0; index < std::size(RefusalTexts); ++index)
        if (static_cast<std::size_t>(RefusalTexts[index].Code) != index)
            return false;

    return static_cast<std::size_t>(Refusal::NoMail) + 1 == std::size(RefusalTexts);
}
static_assert(RefusalTextsInOrder(), "one text per Refusal, in the enum's order");

constexpr Refusal GuildRefusalOf(GuildRules::PersonGuild end)
{
    switch (end)
    {
        case GuildRules::PersonGuild::Together:
        case GuildRules::PersonGuild::BotJoins:
        case GuildRules::PersonGuild::PersonJoins:
            return Refusal::None;
        case GuildRules::PersonGuild::NoGuild:
            return Refusal::NoGuild;
        case GuildRules::PersonGuild::NoRight:
            return Refusal::NoRight;
        case GuildRules::PersonGuild::Stays:
            return Refusal::GuildStays;
        case GuildRules::PersonGuild::Stranger:
            return Refusal::Stranger;
        case GuildRules::PersonGuild::NotClose:
            return Refusal::NotClose;
        case GuildRules::PersonGuild::Loyal:
            return Refusal::GuildLoyal;
        case GuildRules::PersonGuild::Friends:
            return Refusal::GuildFriends;
        case GuildRules::PersonGuild::NotTaken:
            return Refusal::NotTaken;
        case GuildRules::PersonGuild::AskOfficer:
            return Refusal::AskOfficer;
        default:
            return Refusal::CannotNow;
    }
}

// The guild book writes its own word into the decision row, the bridge into the answer
constexpr bool GuildWordsMatch()
{
    for (std::size_t index = 0; index < GuildRules::PERSON_GUILD_WORDS.size(); ++index)
    {
        GuildRules::PersonGuild const end = static_cast<GuildRules::PersonGuild>(index);
        Refusal const reason = GuildRefusalOf(end);
        if (GuildRules::Refuses(end) != (reason != Refusal::None) ||
            (GuildRules::Refuses(end) &&
             std::string_view(RefusalTexts[static_cast<std::size_t>(reason)].Word) != GuildRules::PersonGuildWord(end)))
            return false;
    }

    return true;
}
static_assert(GuildWordsMatch(), "join_guild's refusals read alike in the decision row and on the wire");

// The accept's sentences are the ones tests/quest-log-selftest.cpp checks (BridgeQuestRefusal.h).
constexpr bool QuestTextsMatch()
{
    for (QuestRefusalRow const& row : QuestRefusalRows)
        if (std::string_view(RefusalTexts[static_cast<std::size_t>(row.Code)].Sentence) != row.Sentence)
            return false;

    return true;
}
static_assert(QuestTextsMatch(), "one sentence per reason of the quest log's accept");

// The rows in the wire's order. A lambda only hands the row's facts to its effect function.
constexpr AbilityRow Rows[] = {
    {.Operation = Intent::Follow,
     .Name = "follow",
     .Sentence = BridgeTexts::Acts::FOLLOW_SENTENCE,
     .Params = {},
     .Group = GroupRule::PartnerInGroup,
     .GroupRefusal = Refusal::NotWithYou,
     .Check = FollowCheck,
     .Refusals = FollowRefusals,
     .Effect = FollowOnce,
     .Done = Completion::Holds,
     .StatePhrase = BridgeTexts::Acts::FOLLOW_STATE},
    {.Operation = Intent::Stay,
     .Name = "stay",
     .Sentence = BridgeTexts::Acts::STAY_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = {},
     .Effect = [](ActFacts const& act, Refusal&) { return StayOnce(act.Ai, act.Partner); },
     .Done = Completion::Holds,
     .StatePhrase = BridgeTexts::Acts::STAY_STATE},
    {.Operation = Intent::Flee,
     .Name = "flee",
     .Sentence = BridgeTexts::Acts::FLEE_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = FleeRefusals,
     .Effect = [](ActFacts const& act, Refusal& why) { return FleeOnce(act.Ai, act.Bot, why); },
     .Done = Completion::Arrived,
     .StatePhrase = BridgeTexts::Acts::FLEE_STATE},
    {.Operation = Intent::Attack,
     .Name = "attack",
     .Sentence = BridgeTexts::Acts::ATTACK_SENTENCE,
     .Params = AttackByNameParams,
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = AttackByNameCheck,
     .Refusals = AttackByNameRefusals,
     .Effect = AttackOnce,
     .Done = Completion::TargetGone,
     .StatePhrase = BridgeTexts::Acts::ATTACK_STATE},
    {.Operation = Intent::Mark,
     .Name = "mark",
     .Sentence = BridgeTexts::Acts::MARK_SENTENCE,
     .Params = MarkParams,
     .Group = GroupRule::BotGroup,
     .GroupRefusal = Refusal::NotInGroup,
     .Check = MarkCheck,
     .Refusals = GroupTargetRefusals,
     .Effect = MarkOnce,
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::MARK_STATE},
    {.Operation = Intent::FocusHealing,
     .Name = "focus_healing",
     .Sentence = BridgeTexts::Acts::FOCUS_HEALING_SENTENCE,
     .Params = FocusHealParams,
     .Group = GroupRule::BotGroup,
     .GroupRefusal = Refusal::NotInGroup,
     .Check = nullptr,
     .Refusals = GroupTargetRefusals,
     .Effect = FocusHealOnce,
     .Done = Completion::Holds,
     .StatePhrase = BridgeTexts::Acts::FOCUS_HEALING_STATE},
    {.Operation = Intent::Formation,
     .Name = "formation",
     .Sentence = BridgeTexts::Acts::FORMATION_SENTENCE,
     .Params = FormationParams,
     .Group = GroupRule::PartnerInGroup,
     .GroupRefusal = Refusal::NotInGroup,
     .Check = nullptr,
     .Refusals = GroupSettingRefusals,
     .Effect = [](ActFacts const& act, Refusal&) { return FormationOnce(act.Ai, act.Partner, act.Request); },
     .Done = Completion::Holds,
     .StatePhrase = BridgeTexts::Acts::FORMATION_STATE},
    {.Operation = Intent::GoTo,
     .Name = "go_to",
     .Sentence = BridgeTexts::Acts::GO_TO_SENTENCE,
     .Params = TripParams,
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = TripRefusals,
     .Effect = GoalOnce,
     .Done = Completion::GoalEnds,
     .StatePhrase = BridgeTexts::Acts::GO_TO_STATE},
    {.Operation = Intent::Quest,
     .Name = "quest",
     .Sentence = BridgeTexts::Acts::QUEST_SENTENCE,
     .Params = QuestParams,
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = QuestRefusals,
     .Effect = GoalOnce,
     .Done = Completion::GoalEnds,
     .StatePhrase = BridgeTexts::Acts::QUEST_STATE},
    {.Operation = Intent::Errands,
     .Name = "errands",
     .Sentence = BridgeTexts::Acts::ERRANDS_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = ErrandRefusals,
     .Effect = GoalOnce,
     .Done = Completion::GoalEnds,
     .StatePhrase = BridgeTexts::Acts::ERRANDS_STATE},
    {.Operation = Intent::SetHearth,
     .Name = "set_hearth",
     .Sentence = BridgeTexts::Acts::SET_HEARTH_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = ErrandRefusals,
     .Effect = GoalOnce,
     .Done = Completion::GoalEnds,
     .StatePhrase = BridgeTexts::Acts::SET_HEARTH_STATE},
    {.Operation = Intent::GrindHere,
     .Name = "grind_here",
     .Sentence = BridgeTexts::Acts::GRIND_HERE_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = HereRefusals,
     .Effect = GoalOnce,
     .Done = Completion::GoalEnds,
     .StatePhrase = BridgeTexts::Acts::GRIND_HERE_STATE},
    {.Operation = Intent::GatherHere,
     .Name = "gather_here",
     .Sentence = BridgeTexts::Acts::GATHER_HERE_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = HereRefusals,
     .Effect = GoalOnce,
     .Done = Completion::GoalEnds,
     .StatePhrase = BridgeTexts::Acts::GATHER_HERE_STATE},
    {.Operation = Intent::MeetAt,
     .Name = "meet_at",
     .Sentence = BridgeTexts::Acts::MEET_AT_SENTENCE,
     .Params = TripParams,
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = TripRefusals,
     .Effect = GoalOnce,
     .Done = Completion::GoalEnds,
     .StatePhrase = BridgeTexts::Acts::MEET_AT_STATE},
    {.Operation = Intent::PausePlan,
     .Name = "pause_plan",
     .Sentence = BridgeTexts::Acts::PAUSE_PLAN_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = PlanRefusals,
     .Effect = GoalOnce,
     .Done = Completion::Holds,
     .StatePhrase = BridgeTexts::Acts::PAUSE_PLAN_STATE},
    {.Operation = Intent::ResumePlan,
     .Name = "resume_plan",
     .Sentence = BridgeTexts::Acts::RESUME_PLAN_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = PlanRefusals,
     .Effect = GoalOnce,
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::RESUME_PLAN_STATE},
    {.Operation = Intent::Emote,
     .Name = "emote",
     .Sentence = BridgeTexts::Acts::EMOTE_SENTENCE,
     .Params = EmoteParams,
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = {},
     .Effect = [](ActFacts const& act, Refusal&) { return EmoteOnce(act); },
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::EMOTE_STATE},
    {.Operation = Intent::Roll,
     .Name = "roll",
     .Sentence = BridgeTexts::Acts::ROLL_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = {},
     .Effect = [](ActFacts const& act, Refusal&) { return RollOnce(act); },
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::ROLL_STATE},
    // No group rule: an ungrouped bot has no check to answer, cannot_now (ReadyRowCheck).
    {.Operation = Intent::Ready,
     .Name = "ready",
     .Sentence = BridgeTexts::Acts::READY_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = ReadyRowCheck,
     .Refusals = ReadyRefusals,
     .Effect = [](ActFacts const& act, Refusal&) { return ReadyOnce(act); },
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::READY_STATE},
    {.Operation = Intent::LeaveGroup,
     .Name = "leave_group",
     .Sentence = BridgeTexts::Acts::LEAVE_GROUP_SENTENCE,
     .Params = {},
     .Group = GroupRule::BotGroup,
     .GroupRefusal = Refusal::NotInGroup,
     .Check = nullptr,
     .Refusals = GroupSettingRefusals,
     .Effect = [](ActFacts const& act, Refusal&) { return LeaveOnce(act); },
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::LEAVE_GROUP_STATE},
    // No group rule: it makes the group.
    {.Operation = Intent::JoinGroup,
     .Name = "join_group",
     .Sentence = BridgeTexts::Acts::JOIN_GROUP_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = JoinCheck,
     .Refusals = JoinRefusals,
     .Effect = [](ActFacts const& act, Refusal&) { return JoinOnce(act); },
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::JOIN_GROUP_STATE},
    {.Operation = Intent::ShareQuest,
     .Name = "share_quest",
     .Sentence = BridgeTexts::Acts::SHARE_QUEST_SENTENCE,
     .Params = ShareQuestParams,
     .Group = GroupRule::BotGroup,
     .GroupRefusal = Refusal::NotInGroup,
     .Check = ShareCheck,
     .Refusals = QuestShareRefusals,
     .Effect = [](ActFacts const& act, Refusal&) { return ShareOnce(act); },
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::SHARE_QUEST_STATE},
    {.Operation = Intent::AcceptQuest,
     .Name = "accept_quest",
     .Sentence = BridgeTexts::Acts::ACCEPT_QUEST_SENTENCE,
     .Params = AcceptQuestParams,
     .Group = GroupRule::BotGroup,
     .GroupRefusal = Refusal::NotInGroup,
     .Check = AcceptCheck,
     .Refusals = AcceptRefusals,
     .Effect = [](ActFacts const& act, Refusal&) { return AcceptOnce(act); },
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::ACCEPT_QUEST_STATE},
    {.Operation = Intent::Pull,
     .Name = "pull",
     .Sentence = BridgeTexts::Acts::PULL_SENTENCE,
     .Params = PullParams,
     .Group = GroupRule::BotGroup,
     .GroupRefusal = Refusal::NotInGroup,
     .Check = PullCheck,
     .Refusals = PullRefusals,
     .Effect = PullOnce,
     .Done = Completion::TargetGone,
     .StatePhrase = BridgeTexts::Acts::PULL_STATE},
    {.Operation = Intent::Cast,
     .Name = "cast",
     .Sentence = BridgeTexts::Acts::CAST_SENTENCE,
     .Params = CastParams,
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = CastCheck,
     .Refusals = CastRefusals,
     .Effect = CastOnce,
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::CAST_STATE},
    {.Operation = Intent::UseItem,
     .Name = "use_item",
     .Sentence = BridgeTexts::Acts::USE_ITEM_SENTENCE,
     .Params = UseItemParams,
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = UseItemRefusals,
     .Effect = UseItemOnce,
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::USE_ITEM_STATE},
    {.Operation = Intent::WishHold,
     .Name = "wish_hold",
     .Sentence = BridgeTexts::Acts::WISH_HOLD_SENTENCE,
     .Params = {},
     .Group = GroupRule::PartnerInGroup,
     .GroupRefusal = Refusal::NotWithYou,
     .Check = WishHoldCheck,
     .Refusals = WishRefusals,
     .Effect = [](ActFacts const& act, Refusal& why) { return PersonWish(act.Bot, CompanyRules::Word::Hold, why); },
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::WISH_HOLD_STATE},
    {.Operation = Intent::WishGo,
     .Name = "wish_go",
     .Sentence = BridgeTexts::Acts::WISH_GO_SENTENCE,
     .Params = {},
     .Group = GroupRule::PartnerInGroup,
     .GroupRefusal = Refusal::NotWithYou,
     .Check = WishGoCheck,
     .Refusals = WishRefusals,
     .Effect = [](ActFacts const& act, Refusal& why) { return PersonWish(act.Bot, CompanyRules::Word::Go, why); },
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::WISH_GO_STATE},
    // No group rule: it seats the person in the bot's group (or makes the group)
    {.Operation = Intent::TakeSeat,
     .Name = "take_seat",
     .Sentence = BridgeTexts::Acts::TAKE_SEAT_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = SeatCheck,
     .Refusals = SeatRefusals,
     .Effect = TakeSeatOnce,
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::TAKE_SEAT_STATE},
    // Groups-2 GR20: the person's company's aim; the person must be in the bot's group
    {.Operation = Intent::GroupAim,
     .Name = "group_aim",
     .Sentence = BridgeTexts::Acts::GROUP_AIM_SENTENCE,
     .Params = AimParams,
     .Group = GroupRule::PartnerInGroup,
     .GroupRefusal = Refusal::NotWithYou,
     .Check = AimCheck,
     .Refusals = AimRefusals,
     .Effect = AimOnce,
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::GROUP_AIM_STATE},
    // Battlegrounds VB20a: the side's bots, not this one alone
    {.Operation = Intent::SideOrder,
     .Name = "side_order",
     .Sentence = BridgeTexts::Acts::SIDE_ORDER_SENTENCE,
     .Params = SideOrderParams,
     .Group = GroupRule::PartnerInGroup,
     .GroupRefusal = Refusal::NotWithYou,
     .Check = nullptr,
     .Refusals = SideOrderRefusals,
     .Effect = SideOrderOnce,
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::SIDE_ORDER_STATE,
     .InBattleground = true},
    // Groups-3 GC13: who goes first in the dungeon party's run
    {.Operation = Intent::LeadWay,
     .Name = "lead_way",
     .Sentence = BridgeTexts::Acts::LEAD_WAY_SENTENCE,
     .Params = LeadWayParams,
     .Group = GroupRule::PartnerInGroup,
     .GroupRefusal = Refusal::NotWithYou,
     .Check = LeadCheck,
     .Refusals = LeadRefusals,
     .Effect = LeadOnce,
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::LEAD_WAY_STATE},
    // Guilds WGU6c: one guild for the person and the bot, whichever of them has it
    {.Operation = Intent::JoinGuild,
     .Name = "join_guild",
     .Sentence = BridgeTexts::Acts::JOIN_GUILD_SENTENCE,
     .Params = {},
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = GuildCheck,
     .Refusals = GuildRefusals,
     .Effect = [](ActFacts const& act, Refusal&) { return PersonGuild(act.Bot, act.Partner); },
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::JOIN_GUILD_STATE},
    // Guilds WGU6g: a guildmate's order, free, its materials and the item by mail
    {.Operation = Intent::GuildOrder,
     .Name = "guild_order",
     .Sentence = BridgeTexts::Acts::GUILD_ORDER_SENTENCE,
     .Params = GuildOrderParams,
     .Group = GroupRule::None,
     .GroupRefusal = Refusal::None,
     .Check = nullptr,
     .Refusals = OrderRefusals,
     .Effect = GuildOrderOnce,
     .Done = Completion::AtOnce,
     .StatePhrase = BridgeTexts::Acts::GUILD_ORDER_STATE}};

static_assert(std::size(Rows) == IntentCount, "every Intent has a row");

// Below, with the other name lookups
uint32_t IdNamed(std::vector<NameCandidate> const& candidates, std::string const& name);

// Execute's body below it: one outcome per step that ran after the admission.
Result ExecuteSteps(PostMapJoin const& phase, std::span<Order const> steps, std::function<bool()> const& authorize,
                    std::vector<StepOutcome>& outcomes);
}  // namespace

Refusal PersonJoinWord(Player* bot, Player* person)
{
    Group* own = bot->GetGroup();
    return own && !own->IsMember(person->GetGUID()) ? PersonJoinRefusal(bot, person, own) : Refusal::None;
}

Refusal PersonGuildWord(Player* bot, Player* person)
{
    return GuildRefusalOf(GuildBook::Instance().JudgePersonAsk(bot, person));
}

uint32_t PersonOrderItem(Player* bot, Player* person, std::string const& name)
{
    std::set<uint32> items;
    if (std::shared_ptr<Recipes::RecipeIndex const> const index = Planner::CurrentRecipeIndex())
    {
        for (Recipes::Recipe const& recipe : index->Recipes())
            if (recipe.product && !recipe.reagents.empty() && !Recipes::IsScrollKey(recipe.spell) &&
                bot->HasSpell(recipe.spell))
                items.insert(recipe.product);
        for (Recipes::NodeRow const& node : index->Nodes())
            if ((node.skill == SKILL_HERBALISM || node.skill == SKILL_MINING) &&
                bot->GetSkillValue(node.skill) >= std::max<uint32>(node.reqSkill, 1))
                items.insert(node.item);
    }
    std::shared_ptr<GuildOrderRules::BotOrders const> const orders = Guilds::OrdersOf(bot->GetGUID().GetCounter());
    for (GuildOrderRules::Order const& order : orders->toMake)
        if (order.byPerson && order.asker == person->GetGUID().GetCounter())
            items.insert(order.item);

    std::vector<NameCandidate> candidates;
    for (uint32 const item : items)
        if (ItemTemplate const* proto = sObjectMgr->GetItemTemplate(item))
            candidates.push_back({proto->Name1, item});
    return static_cast<uint32_t>(IdNamed(candidates, name));
}

Refusal PersonOrderAct(Player* bot, Player* person, uint32_t item, uint32_t units, bool cancel)
{
    namespace Rules = GuildOrderRules;
    if (!bot->GetGuildId() || bot->GetGuildId() != person->GetGuildId())
        return Refusal::NoGuildmate;

    uint32 const asker = person->GetGUID().GetCounter();
    std::shared_ptr<Rules::BotOrders const> const orders = Guilds::OrdersOf(bot->GetGUID().GetCounter());
    if (cancel)
    {
        bool cancelled = false;
        for (Rules::Order const& order : orders->toMake)
            if (order.byPerson && order.asker == asker && order.item == item)
                cancelled = GuildBook::Instance().CancelOrder(order.id, asker) || cancelled;
        return cancelled ? Refusal::None : Refusal::NoOrder;
    }

    auto const worked = std::count_if(orders->toMake.begin(), orders->toMake.end(),
                                      [](Rules::Order const& order) { return order.kind != Rules::Kind::Gift; });
    if (worked >= static_cast<std::ptrdiff_t>(Rules::CRAFTER_MOST_OPEN))
        return Refusal::CrafterBusy;

    switch (Guilds::AskForPerson(bot, asker, item, units).answer)
    {
        case Rules::Ask::Ask:
            return Refusal::None;
        case Rules::Ask::NotMailable:
            return Refusal::ItemBound;
        case Rules::Ask::AlreadyOpen:
            return Refusal::AlreadyOrdered;
        case Rules::Ask::TooMany:
            return Refusal::TooManyOrders;
        case Rules::Ask::TooSoon:
            return Refusal::TooSoonAgain;
        case Rules::Ask::NoMaterials:
            return Refusal::NoMail;
        default:
            return Refusal::CannotMake;
    }
}

Result PersonGuild(Player* bot, Player* person)
{
    return GuildBook::Instance().ActOnPersonAsk(bot, person) ? Result::Applied : Result::Failed;
}

// group_aim (groups-2 GR20): the person names what its company is for (CompanyRules::AimAsked): a company in the
// bot's group, owned by the person, and questing or an elite quest of the bot's log (one that asks a group: elite, or
// suggested for more than one player), or a dungeon one of its bots goes to (groups-3 GC10)
Refusal PersonAimWord(Player* bot, Player* person, uint32 questId, uint32 dungeonId)
{
    if (questId && bot->FindQuestSlot(questId) >= bot->GetQuestLogSize())
        return Refusal::UnknownName;

    Group* group = bot->GetGroup();
    uint32 const groupId = group ? group->GetGUID().GetCounter() : 0;
    GroupPurposeRules::Purpose const* company = groupId ? GroupPurposeMgr::Instance().ByGroupNow(groupId) : nullptr;
    CompanyRules::AimAsk ask;
    // Groups-3 GC10: a dungeon the company goes to but nobody entered yet may be named again; its asker is a bot then
    bool const again = dungeonId && company && GroupPurposeMgr::Instance().NamesAgain(*company);
    ask.company = company && (again || company->kind == GroupPurposeRules::Kind::Company);
    ask.owner = company && person->GetGUID().GetCounter() ==
                               (again ? CompanyRules::FirstPerson(GroupPurposeMgr::RosterOf(group)) : company->asker);
    ask.quest = questId;
    Quest const* quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
    ask.groupQuest = quest && (quest->GetType() == QUEST_TYPE_ELITE || quest->GetSuggestedPlayers() > 1);
    // Only a company the person owns asks its bots
    if (dungeonId && ask.company && ask.owner)
    {
        ask.dungeon = dungeonId;
        ask.room = !group->isRaidGroup() && group->GetMembersCount() <= MAXGROUPSIZE;
        ask.reply = GroupPurposeMgr::DungeonReply(group, dungeonId, bot->GetGUID().GetCounter());
    }
    switch (CompanyRules::AimAsked(ask))
    {
        case CompanyRules::AimReply::NotCompany:
            return Refusal::NoCompany;
        case CompanyRules::AimReply::NotOwner:
            return Refusal::NotWithYou;
        case CompanyRules::AimReply::NotGroup:
        case CompanyRules::AimReply::NoRoom:
            return Refusal::CannotNow;
        case CompanyRules::AimReply::Level:
            return Refusal::DungeonLevel;
        case CompanyRules::AimReply::NoWay:
            return Refusal::NoWay;
        case CompanyRules::AimReply::NotThere:
            return Refusal::NotThere;
        case CompanyRules::AimReply::Set:
            break;
    }
    return Refusal::None;
}

namespace
{
uint32 GroupIdOf(Player* bot) { return bot->GetGroup() ? bot->GetGroup()->GetGUID().GetCounter() : 0; }

DungeonCompanyRules::Heard RunWordOf(CompanyRules::Word word)
{
    return word == CompanyRules::Word::Hold ? DungeonCompanyRules::Heard::Hold : DungeonCompanyRules::Heard::Go;
}

DungeonCompanyRules::Heard LeadOf(bool person)
{
    return person ? DungeonCompanyRules::Heard::IllLead : DungeonCompanyRules::Heard::YouLead;
}

Refusal RunRefusal(DungeonCompanyRules::Refused refused)
{
    switch (refused)
    {
        case DungeonCompanyRules::Refused::None:
            break;
        case DungeonCompanyRules::Refused::NoDungeon:
            return Refusal::NoDungeon;
        case DungeonCompanyRules::Refused::NoTank:
            return Refusal::NoTank;
        case DungeonCompanyRules::Refused::NoWish:
            return Refusal::NoWish;
    }
    return Refusal::None;
}

Result RunResult(uint32 group, DungeonCompanyRules::Heard heard, Refusal& why)
{
    why = RunRefusal(GroupPurposeMgr::Instance().HearPerson(group, heard));
    return why == Refusal::None ? Result::Applied : Result::Rejected;
}
}  // namespace

// Groups-2 GR16 (GR.9): the person's word on a company member's wish (CompanyWishes::Board, its step reads it at the
// member's next planner tick). A member with no open wish refuses no_wish. Groups-3 GC13: said to any bot of a dungeon
// party with a person, it is the word on the run, which the party's owner hears; a pause has no wish on the board
Refusal PersonWishWord(Player* bot, CompanyRules::Word word)
{
    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    if (uint32 const group = GroupIdOf(bot); group && purposes.HearsRunWords(group))
        return RunRefusal(purposes.HearAnswer(group, RunWordOf(word)));

    return CompanyWishes::Board::Instance().Open(bot->GetGUID().GetRawValue()) ? Refusal::None : Refusal::NoWish;
}

Result PersonWish(Player* bot, CompanyRules::Word word, Refusal& why)
{
    if (uint32 const group = GroupIdOf(bot); group && GroupPurposeMgr::Instance().HearsRunWords(group))
        return RunResult(group, RunWordOf(word), why);
    if (CompanyWishes::Board::Instance().Answer(bot->GetGUID().GetRawValue(), word))
        return Result::Applied;

    why = Refusal::NoWish;
    return Result::Rejected;
}

Refusal PersonLeadWord(Player* bot, bool person)
{
    return RunRefusal(GroupPurposeMgr::Instance().HearAnswer(GroupIdOf(bot), LeadOf(person)));
}

Result PersonLead(Player* bot, bool person, Refusal& why) { return RunResult(GroupIdOf(bot), LeadOf(person), why); }

Result PersonAim(Player* bot, uint32 questId, uint32 dungeonId)
{
    Group const* group = bot->GetGroup();
    if (!group)
        return Result::Failed;

    GroupPurposeMgr& purposes = GroupPurposeMgr::Instance();
    uint32 const groupId = group->GetGUID().GetCounter();
    bool const set =
        dungeonId ? purposes.NameDungeon(groupId, dungeonId) : purposes.SetAim(groupId, CompanyRules::AimFor(questId));
    return set ? Result::Applied : Result::Failed;
}

namespace
{
std::vector<DungeonName> CatalogueNames()
{
    std::vector<DungeonName> names;
    if (std::shared_ptr<DungeonCatalog::Catalogue const> const catalogue = DungeonCatalog::Current())
        for (DungeonCatalog::Entry const& entry : catalogue->entries)
            names.push_back({entry.row.id, entry.mapId, entry.name});
    return names;
}
}  // namespace

Refusal DungeonNamed(std::string const& name, uint32& dungeonId)
{
    DungeonMeant const meant = DungeonOf(name, CatalogueNames());
    dungeonId = meant.Id;
    return meant.Id ? Refusal::None : WingsRefusal(meant.WingsOf);
}

// The "follow" command (FollowChatShortcutAction) for a person of the bot's group. A random bot takes no master
// (groups-2 GR.6, CompanyRules::TakesMaster; GR20): in a company its plan keeps it beside the person, the board's pin
// within CompanyRules::FOLLOW_REACH_YARDS (QuestGroupBoard::FollowReach: the keeping-up of plan 3.3 with a shorter
// reach); in any other group the bridge's goal brings it to the partner's spot (BridgeOrder::GoTo, gated by
// not_planner and goal_held). A masterless account alt or self bot takes the partner as master, as
// PlayerbotAI::FindNewMaster picks a player of its group. A random bot that waits is freed first (CallWaiting); outside
// a company that is all. A bot with a master keeps it and follows that master, so
// Applied means "follows the partner" only while the user is the only player (DS.12).
Result PersonFollow(PlayerbotAI* ai, Player* partner, Refusal& why)
{
    Player* bot = ai->GetBot();
    if (!ai->GetMaster() && !CompanyRules::TakesMaster(GroupPurposeMgr::WhoIs(bot)))
    {
        Group* group = bot->GetGroup();
        uint32 const groupId = group ? group->GetGUID().GetCounter() : 0;
        GroupPurposeRules::Purpose const* company = groupId ? GroupPurposeMgr::Instance().ByGroupNow(groupId) : nullptr;
        // The reach goes first: the plan the freed bot waits for (CallWaiting) has to read it
        bool const reached = company && company->kind == GroupPurposeRules::Kind::Company &&
                             QuestGroupBoard::Instance().FollowReach(groupId, CompanyRules::FOLLOW_REACH_YARDS);
        bool const freed = CallWaiting(ai, partner);
        if (reached)
            return Result::Applied;

        if (freed)
            return Result::Applied;

        std::string const spot =
            Acore::StringFormat("{:.1f},{:.1f},{:.1f},{}", partner->GetPositionX(), partner->GetPositionY(),
                                partner->GetPositionZ(), partner->GetMapId());
        return GoalAnswer(Planner::BridgeGoal(ai, bot, BridgeOrder::GoTo, spot, 0), why);
    }

    if (!ai->GetMaster())
    {
        ai->SetMaster(partner);
        ai->ResetStrategies();
    }

    FollowChatShortcutAction follow(ai);
    return RunCommand(follow, "follow", "", partner);
}

bool CallWaiting(PlayerbotAI* ai, Player* person)
{
    Player* bot = ai->GetBot();
    Group const* group = bot->GetGroup();
    bool const with = group && group->IsMember(person->GetGUID()) && bot->IsInMap(person);
    if (!Planner::GoalApply::CallEndsStay(ai->HasStrategy("stay", BOT_STATE_NON_COMBAT), with))
        return false;

    EndStay(ai);
    std::optional<GroupPurposeMgr::ViewEntry> const purpose = GroupPurposeMgr::Instance().PurposeOf(bot);
    if (purpose && purpose->kind == GroupPurposeRules::Kind::Company)
        Planner::AwaitShare(ai, QuestGroupBoard::Instance().NewPlan(group->GetGUID().GetCounter()));
    return true;
}

bool TakesLeave(PlayerbotAI* ai, Player* person)
{
    Player* bot = ai->GetBot();
    Group const* group = bot->GetGroup();
    return !ai->GetMaster() && group && !bot->InBattleground() && IsPersonPlayer(person) &&
           group->IsMember(person->GetGUID());
}

void EndStayIfOver(PlayerbotAI* ai)
{
    Planner::StayOrder const& order = ai->planner.stayOrder;
    Player* bot = ai->GetBot();
    Player* asker = ObjectAccessor::FindConnectedPlayer(order.asker);
    Group* group = bot->GetGroup();
    bool const byCommand = !order.asker;
    bool const askerWith = byCommand || (asker && group && group->IsMember(order.asker));
    bool const leaves = group && GroupPurposeMgr::Instance().RunFactsOf(group->GetGUID().GetCounter()).ends;
    if (!ai->HasStrategy("stay", BOT_STATE_NON_COMBAT) ||
        Planner::GoalApply::StayOver(byCommand || order.shared, askerWith, order.sinceMs, getMSTime(), leaves))
        EndStay(ai);
}

Result Execute(PostMapJoin const& phase, std::span<Order const> steps, std::function<bool()> const& authorize,
               std::vector<StepOutcome>* outcomes)
{
    std::vector<StepOutcome> ran;
    Result const result = ExecuteSteps(phase, steps, authorize, ran);
    if (outcomes)
        *outcomes = std::move(ran);

    return result;
}

constexpr bool RowsTakeOneParamPerField()
{
    for (AbilityRow const& row : Rows)
        if (!OneParamPerField(row.Params))
            return false;

    return true;
}
static_assert(RowsTakeOneParamPerField(), "a row has at most one parameter per Order field");

AbilityRow const* FindRow(Intent operation)
{
    for (AbilityRow const& row : Rows)
        if (row.Operation == operation)
            return &row;

    return nullptr;
}

AbilityRow const* FindRow(std::string_view name)
{
    for (AbilityRow const& row : Rows)
        if (name == row.Name)
            return &row;

    return nullptr;
}

std::span<AbilityRow const> AbilityRows() { return Rows; }

std::span<Refusal const> CommonRefusals() { return Common; }

RefusalText const& RefusalWords(Refusal reason)
{
    std::size_t const index = static_cast<std::size_t>(reason);
    return index < std::size(RefusalTexts) ? RefusalTexts[index] : RefusalTexts[0];
}

ParamRow const* ParamOf(AbilityRow const& row, OrderField field)
{
    for (ParamRow const& param : row.Params)
        if (param.Field == field)
            return &param;

    return nullptr;
}

bool Takes(AbilityRow const& row, OrderField field) { return ParamOf(row, field) != nullptr; }

namespace
{
constexpr uint64_t FnvOffset = 14695981039346656037ull;
constexpr uint64_t FnvPrime = 1099511628211ull;

constexpr char const* const AbilityKindWords[] = {"act", "topic"};
constexpr char const* const ParamKindWords[] = {"unit", "place", "item", "spell", "quest", "choice", "count"};
constexpr char const* const CompletionWords[] = {"at_once", "holds", "arrived", "target_gone", "goal_ends"};
static_assert(std::size(AbilityKindWords) == static_cast<std::size_t>(AbilityKind::Topic) + 1);
static_assert(std::size(ParamKindWords) == static_cast<std::size_t>(ParamKind::Count) + 1);
static_assert(std::size(CompletionWords) == static_cast<std::size_t>(Completion::GoalEnds) + 1);

template <std::size_t Size, typename Enum>
char const* WordOf(char const* const (&words)[Size], Enum value)
{
    std::size_t const index = static_cast<std::size_t>(value);
    return index < Size ? words[index] : "";
}

std::vector<ParamData> ParamsOf(std::span<ParamRow const> params)
{
    std::vector<ParamData> data;
    for (ParamRow const& param : params)
        data.push_back({param.Name, param.Kind, param.Sentence, {param.Choices.begin(), param.Choices.end()}});

    return data;
}

RefusalData RefusalOf(Refusal reason)
{
    RefusalText const& text = RefusalWords(reason);
    return {text.Code, text.Word, text.Sentence};
}

void Line(std::string& text, std::initializer_list<std::string_view> fields)
{
    char const* separator = "";
    for (std::string_view field : fields)
    {
        text.append(separator).append(field);
        separator = "\t";
    }
    text.push_back('\n');
}
}  // namespace

std::vector<AbilityData> Catalogue()
{
    std::vector<AbilityData> catalogue;
    std::span<AbilityRow const> const rows = AbilityRows();
    catalogue.reserve(rows.size() + std::size(TopicTable));
    for (AbilityRow const& row : rows)
    {
        AbilityData& entry = catalogue.emplace_back();
        entry.Kind = AbilityKind::Act;
        entry.Name = row.Name;
        entry.Sentence = row.Sentence;
        entry.Params = ParamsOf(row.Params);
        for (Refusal reason : Common)
            entry.Refusals.push_back(RefusalOf(reason));
        if (Refusal const bot = PartnerRefusal(row.Operation, false); bot != Refusal::None)
            entry.Refusals.push_back(RefusalOf(bot));
        for (Refusal reason : row.Refusals)
            entry.Refusals.push_back(RefusalOf(reason));
        entry.Done = row.Done;
        entry.StatePhrase = row.StatePhrase;
        entry.Event = std::string(EventLog::Word(EventLog::EventType::BridgeAct));
    }
    for (TopicRow const& row : TopicTable)
    {
        AbilityData& entry = catalogue.emplace_back();
        entry.Kind = AbilityKind::Topic;
        entry.Name = row.Name;
        entry.Sentence = row.Sentence;
        entry.Params = ParamsOf(row.Params);
        entry.Limit = row.Limit;
    }
    return catalogue;
}

std::string CatalogueText(std::vector<AbilityData> const& catalogue)
{
    std::string text;
    Line(text, {"catalogue", std::to_string(CatalogueVersion)});
    Line(text, {"steps", std::to_string(MaxSteps)});
    for (AbilityData const& entry : catalogue)
    {
        Line(text, {KindWord(entry.Kind), entry.Name, entry.Sentence});
        for (ParamData const& param : entry.Params)
        {
            std::string choices;
            for (std::string const& choice : param.Choices)
                choices.append(choices.empty() ? "" : ",").append(choice);
            Line(text, {"param", param.Name, KindWord(param.Kind), param.Sentence, choices});
        }
        for (RefusalData const& refusal : entry.Refusals)
            Line(text, {"refusal", refusal.Word, refusal.Sentence});
        Line(text, {"effect", EffectWord});
        Line(text, {"done", CompletionWord(entry.Done)});
        Line(text, {"state", entry.StatePhrase});
        Line(text, {"event", entry.Event});
        Line(text, {"limit", std::to_string(entry.Limit)});
    }
    return text;
}

uint64_t CatalogueHash(std::vector<AbilityData> const& catalogue) { return TextHash(CatalogueText(catalogue)); }

uint64_t TextHash(std::string_view text)
{
    uint64_t hash = FnvOffset;
    for (char c : text)
    {
        hash ^= static_cast<uint8_t>(c);
        hash *= FnvPrime;
    }
    return hash;
}

char const* KindWord(AbilityKind kind) { return WordOf(AbilityKindWords, kind); }
char const* KindWord(ParamKind kind) { return WordOf(ParamKindWords, kind); }
char const* CompletionWord(Completion done) { return WordOf(CompletionWords, done); }

namespace
{
// Where a candidate on another map, or a group member the bot has no unit of, stands for the nearest-name rule.
constexpr float Elsewhere = 1.0e9f;

float DistanceTo(Player* bot, float x, float y, float z)
{
    float const dx = x - bot->GetPositionX();
    float const dy = y - bot->GetPositionY();
    float const dz = z - bot->GetPositionZ();
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// A unit the bot perceives that the filter lets a name mean (UnitFilter); group members come from the group's slots.
bool Admits(UnitFilter filter, Player* bot, Unit* unit)
{
    switch (filter)
    {
        case UnitFilter::Enemy:
            return !unit->GetCharmerOrOwnerPlayerOrPlayerItself() && !bot->IsFriendlyTo(unit);
        case UnitFilter::Friend:
            return bot->IsFriendlyTo(unit);
        case UnitFilter::GroupMember:
            return false;
        default:
            return true;
    }
}

// The units the bot perceives (the nearest NPCs, possible targets and nearest friendly players it keeps as values)
// and its group's members, those the filter admits. A unit in two lists is the same id twice. The bot's own living
// target (the unit it fights, then its selection, never the bot) counts as the nearest unit of its name; an exact
// name still beats a part of one. The bot itself is among its friends. Of an enemy's name one the bot may attack is
// meant before one it may not (claimed by another player, out of its sight): the attack door's own test.
uint64_t UnitNamed(ActFacts const& act, UnitFilter filter, std::string const& name)
{
    std::vector<NameCandidate> candidates;
    auto const refused = [&](Unit* unit)
    { return filter == UnitFilter::Enemy && static_cast<bool>(CombatTarget::InvalidCause(act.Ai, unit)); };
    // The first of equal distance wins, so the unit fought beats the selection.
    for (Unit* own : {act.Bot->GetVictim(), ObjectAccessor::GetUnit(*act.Bot, act.Bot->GetTarget())})
        if (own && Admits(filter, act.Bot, own) && own != act.Bot && own->IsAlive())
            candidates.push_back({own->GetName(), own->GetGUID().GetRawValue(), 0.0f, refused(own)});

    // LC20a: every filter that admits the bot (a friend, anyone: use_item on itself) has it as a candidate
    if (Admits(filter, act.Bot, act.Bot))
        candidates.push_back({act.Bot->GetName(), act.Bot->GetGUID().GetRawValue(), 0.0f});

    // A friend's name means a dead friend in sight too (a resurrection's target), not only a living one or a group
    // member; an enemy's never means the dead.
    char const* const dead = filter == UnitFilter::Friend ? "nearest corpses" : nullptr;
    for (char const* list : {"nearest npcs", "possible targets", "nearest friendly players", dead})
        if (Value<GuidVector>* units = list ? act.Ai->GetAiObjectContext()->GetValue<GuidVector>(list) : nullptr)
            for (ObjectGuid const& guid : units->Get())
                if (Unit* unit = ObjectAccessor::GetUnit(*act.Bot, guid); unit && Admits(filter, act.Bot, unit))
                    candidates.push_back(
                        {unit->GetName(), guid.GetRawValue(),
                         DistanceTo(act.Bot, unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ()),
                         refused(unit)});

    if (act.BotGroup && filter != UnitFilter::Enemy)
        for (auto const& slot : act.BotGroup->GetMemberSlots())
        {
            Unit* member = ObjectAccessor::GetUnit(*act.Bot, slot.guid);
            float const distance =
                member ? DistanceTo(act.Bot, member->GetPositionX(), member->GetPositionY(), member->GetPositionZ())
                       : Elsewhere;
            candidates.push_back({slot.name, slot.guid.GetRawValue(), distance});
        }

    NameResult const match = ResolveName(name, candidates);
    return match.Kind == NameMatch::None ? 0 : candidates[match.Index].Id;
}

// The id of the candidate a name means; 0 for none.
uint32_t IdNamed(std::vector<NameCandidate> const& candidates, std::string const& name)
{
    NameResult const match = ResolveName(name, candidates);
    return match.Kind == NameMatch::None ? 0 : static_cast<uint32_t>(candidates[match.Index].Id);
}

// The quests in a player's log, by title, as ReadQuests walks them.
std::vector<NameCandidate> LogQuests(Player* player)
{
    std::vector<NameCandidate> candidates;
    for (uint16 slot = 0; slot < player->GetQuestLogSize(); ++slot)
    {
        uint32 const questId = player->GetQuestSlotQuestId(slot);
        if (Quest const* quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr)
            candidates.push_back({quest->GetTitle(), questId, 0.0f});
    }
    return candidates;
}

// The quests in the bot's log, by title; the planner still refuses a failed one.
uint32_t QuestNamed(Player* bot, std::string const& name) { return IdNamed(LogQuests(bot), name); }

// A shared quest, by id or title: one of the sharer's log that the sharer can share (the sharer the core noted, the
// divider, still in the bot's group), so a wrong name never closes a real share. Else one the bot holds already (GC26).
// 0 for neither.
uint32_t SharedQuestNamed(Player* bot, Group* group, uint32_t id, std::string const& name)
{
    ObjectGuid const divider = bot->GetDivider();
    Player* sharer =
        divider && group && group->IsMember(divider) ? ObjectAccessor::FindConnectedPlayer(divider) : nullptr;
    if (sharer)
    {
        std::vector<NameCandidate> candidates = LogQuests(sharer);
        std::erase_if(candidates, [sharer](NameCandidate const& candidate)
                      { return !sharer->CanShareQuest(static_cast<uint32>(candidate.Id)); });
        auto const meant = [id](NameCandidate const& candidate) { return candidate.Id == id; };
        bool const held = id && std::any_of(candidates.begin(), candidates.end(), meant);
        uint32_t const shared = !id ? IdNamed(candidates, name) : held ? id : 0;
        if (shared)
            return shared;
    }

    if (!id)
        return QuestNamed(bot, name);

    return bot->HasQuest(id) ? id : 0;
}

// The partner's spot as a literal "x,y,z,map", for the planner's place lookup.
std::string PartnerSpot(Player* partner)
{
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "%.1f,%.1f,%.1f,%u", partner->GetPositionX(), partner->GetPositionY(),
                  partner->GetPositionZ(), partner->GetMapId());
    return buffer;
}

// The place the name means, as what the planner's place lookup takes (ResolvePlace). No match: the text as given, so
// the planner refuses it after its own rules.
std::string PlaceNamed(Player* bot, Player* partner, std::string const& text)
{
    // The one the bot is talking with, as a place: resolved now, from the partner's position at this act (never a
    // stored one), the word or the partner's own name. The planner then decides whether a route exists.
    if (IsPartnerPlace(text, partner->GetName()))
        return PartnerSpot(partner);

    std::optional<NamedPlace> const place = ResolvePlace(bot, text);
    return place ? place->order : text;
}

// The common rule, then the row's: its group rule, the names it takes looked up, a unit seen by the bot, its check,
// its effect.
Result RunRow(AbilityRow const& row, ActFacts& act, Refusal& why)
{
    Player* bot = act.Bot;
    Refusal const partner = PartnerCheck(row, act.Partner);
    if (partner != Refusal::None)
        return Refuse(why, partner);

    // Battlegrounds and arenas stay playerbots' own (DP.1), but for an order to the side; a flight path or death leaves
    // the bot nothing to do.
    if (bot->InBattleground() != row.InBattleground)
        return Refuse(why, row.InBattleground ? Refusal::CannotNow : Refusal::Battleground);

    if (bot->IsInFlight())
        return Refuse(why, Refusal::Travelling);

    // An order to the side is for others too
    if (!bot->IsAlive() && !row.InBattleground)
        return Refuse(why, Refusal::Dead);

    // Following and the group settings are group play: the partner shares the bot's group. Stay, flee,
    // an attack and a goal need no group; a mark, a pull and focus healing need the bot's own group.
    if (!InGroup(row.Group, act))
        return Refuse(why, row.GroupRefusal);

    // The bot acts on what it sees itself; whether the partner sees the target plays no part. A unit given by name
    // then passes the same test as one given by id.
    if (Takes(row, OrderField::Target))
    {
        uint64_t const target = act.Request.TargetName.empty()
                                    ? act.Request.Target
                                    : UnitNamed(act, ParamOf(row, OrderField::Target)->Filter, act.Request.TargetName);
        if (!target)
            return Refuse(why, Refusal::UnknownName);

        act.Target = ObjectAccessor::GetUnit(*bot, ObjectGuid(target));
        if (!Perceives(bot, act.Target))
            return Refuse(why, Refusal::TargetNotVisible);
    }

    if (ParamRow const* quest = ParamOf(row, OrderField::QuestId))
    {
        // GR20: an aim's quest may be the word questing, or none (0); GC10: or a dungeon
        bool questing = quest->Quests == QuestFrom::Aim && act.Request.QuestName.empty() && !act.Request.QuestId;
        if (quest->Quests == QuestFrom::Aim && !act.Request.QuestName.empty())
        {
            AimMeant const meant = AimOfName(act.Request.QuestName, LogQuests(bot), CatalogueNames());
            if (meant.Dungeon.WingsOf)
                return Refuse(why, WingsRefusal(meant.Dungeon.WingsOf));
            questing = meant.Questing;
            act.QuestId = meant.Quest;
            act.DungeonId = meant.Dungeon.Id;
        }
        else if (questing)
            act.QuestId = 0;
        else if (quest->Quests == QuestFrom::Shared)
            act.QuestId = SharedQuestNamed(bot, act.BotGroup, act.Request.QuestId, act.Request.QuestName);
        else
            act.QuestId = act.Request.QuestName.empty() ? act.Request.QuestId : QuestNamed(bot, act.Request.QuestName);

        if (!act.QuestId && !act.DungeonId && !questing)
            return Refuse(why, Refusal::UnknownName);
    }

    if (Takes(row, OrderField::PlaceName))
        act.Place = row.InBattleground ? act.Request.PlaceName : PlaceNamed(bot, act.Partner, act.Request.PlaceName);

    // An item among what the bot wears and carries, a spell among what it knows: two lists, one per kind.
    if (Takes(row, OrderField::ItemName))
    {
        act.ItemId = row.Operation == Intent::GuildOrder ? PersonOrderItem(bot, act.Partner, act.Request.ItemName)
                                                         : IdNamed(CarriedItemNames(bot), act.Request.ItemName);
        if (!act.ItemId)
            return Refuse(why, row.Operation == Intent::GuildOrder ? Refusal::CannotMake : Refusal::UnknownName);
    }

    if (Takes(row, OrderField::SpellName))
    {
        act.SpellId = IdNamed(KnownSpellNames(bot), act.Request.SpellName);
        if (!act.SpellId)
            return Refuse(why, Refusal::UnknownName);
    }

    Refusal const reason = row.Check ? row.Check(act) : Refusal::None;
    if (reason != Refusal::None)
        return Refuse(why, reason);

    QuietScope const quiet;
    // GC25: a waiting bot's own stay refuses a pull and holds an attack, so those two end it before their effect; any
    // other act that moves the bot ends it once it applied. A refused order leaves the bot waiting.
    Intent const operation = row.Operation;
    bool const fights = operation == Intent::Attack || operation == Intent::Pull;
    if (fights)
        EndStay(act.Ai);

    Result const result = row.Effect(act, why);
    if (!fights && EndsStay(operation) && (result == Result::Applied || why == Refusal::AlreadyThere))
        EndStay(act.Ai);

    return result;
}

// How many of a parameter's two forms, id and name, an order fills: one for a row that takes it, else none.
int Forms(bool id, std::string const& name) { return (id ? 1 : 0) + (name.empty() ? 0 : 1); }

// The item, spell, choice and count fields: each present exactly when the row takes it, a name within MaxName and a
// choice among the parameter's Choices.
bool KindsMalformed(AbilityRow const& row, Order const& order)
{
    ParamRow const* choice = ParamOf(row, OrderField::Choice);
    return Takes(row, OrderField::ItemName) == order.ItemName.empty() || order.ItemName.size() > MaxName ||
           Takes(row, OrderField::SpellName) == order.SpellName.empty() || order.SpellName.size() > MaxName ||
           (choice ? order.Choice >= choice->Choices.size() : order.Choice != 0) ||
           Takes(row, OrderField::Count) == (order.Count == 0);
}

// A stray target, shape, enable flag, place, quest, item, spell, choice or count on another verb is a mapping error,
// never an ignored field; a unit or quest comes as an id or a name, never both.
bool Malformed(AbilityRow const* row, Order const& order)
{
    if (KindsMalformed(*row, order))
        return true;

    return !order.Bot || !order.Controller || order.Bot == order.Controller ||
           Forms(order.Target != 0, order.TargetName) != (Takes(*row, OrderField::Target) ? 1 : 0) ||
           order.TargetName.size() > MaxName || Takes(*row, OrderField::PlaceName) != !order.PlaceName.empty() ||
           order.PlaceName.size() > MaxPlaceName ||
           Forms(order.QuestId != 0, order.QuestName) != (Takes(*row, OrderField::QuestId) ? 1 : 0) ||
           order.QuestName.size() > MaxName ||
           Takes(*row, OrderField::Shape) != (FormationName(order.Shape) != nullptr) ||
           (Takes(*row, OrderField::Icon) &&
            static_cast<std::size_t>(order.Icon) >= std::size(BridgeTexts::Acts::RAID_ICONS));
}

// One admitted step: its facts, its row, its event.
Result RunStep(PostMapJoin const& phase, AbilityRow const& row, Order const& order, uint64_t scope, Refusal& why)
{
    if (!phase.Current())
        return Result::Rejected;

    // Facts are read only now, after the caller's last check, and again for every step. A changed group means a stale
    // scope: no reason to give.
    Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(order.Bot));
    Player* partner = ObjectAccessor::FindConnectedPlayer(ObjectGuid(order.Controller));
    PlayerbotAI* ai = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    Group* group = bot ? bot->GetGroup() : nullptr;
    ObjectGuid const groupGuid = group ? group->GetGUID() : ObjectGuid();
    if (!bot || !bot->IsInWorld() || !ai || !ai->IsBotAI() || !partner || bot->GetTeamId() != partner->GetTeamId() ||
        groupGuid != ObjectGuid(scope))
        return Result::Rejected;

    ActFacts act{phase, order, ai, bot, partner, group, nullptr, {}, 0};
    ActScope const open;
    Result const result = RunRow(row, act, why);
    // One event for each step the facts admit: applied, failed or refused (id: the refusal, else 0).
    EventLog::Emit(bot, EventLog::EventType::BridgeAct, row.Name,
                   static_cast<uint32>(result == Result::Rejected ? why : Refusal::None), static_cast<int64>(result));
    return result;
}

Result ExecuteSteps(PostMapJoin const& phase, std::span<Order const> steps, std::function<bool()> const& authorize,
                    std::vector<StepOutcome>& outcomes)
{
    outcomes.clear();
    if (!phase.Current() || steps.empty() || steps.size() > MaxSteps)
        return Result::Rejected;

    // Every step's shape before the one admission, so a malformed later step stops the order before the first acts;
    // all steps are one bot's, for one partner, in one scope.
    std::array<AbilityRow const*, MaxSteps> rows{};
    Order const& first = steps.front();
    for (std::size_t index = 0; index < steps.size(); ++index)
    {
        Order const& order = steps[index];
        AbilityRow const* row = FindRow(order.Operation);
        if (!row)
            return Result::Rejected;

        if (order.Bot != first.Bot || order.Controller != first.Controller || order.Group != first.Group ||
            Malformed(row, order))
            return Result::Rejected;

        rows[index] = row;
    }

    if (!authorize || !authorize() || !phase.Current())
        return Result::Rejected;

    // In order; a step that is not applied ends the order, and the later ones never run. The group a step checks is
    // the captured one until a join applies (StepScope).
    uint64_t scope = first.Group;
    for (std::size_t index = 0; index < steps.size(); ++index)
    {
        Refusal why = Refusal::None;
        Result const result = RunStep(phase, *rows[index], steps[index], scope, why);
        outcomes.push_back({result, result == Result::Rejected ? why : Refusal::None});
        if (result != Result::Applied)
            return result;

        Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid(first.Bot));
        Group* group = bot ? bot->GetGroup() : nullptr;
        scope = StepScope(steps[index].Operation, result, scope, group ? group->GetGUID().GetRawValue() : 0);
    }
    return Result::Applied;
}
}  // namespace

bool HoldsTell(Player* bot)
{
    TellFate const fate = FateOfTell(ActState());
    if (fate == TellFate::SpeakCounted && bot)
        EventLog::Emit(bot, EventLog::EventType::BridgeOwnLine, "tell");

    return fate == TellFate::Hold;
}

void NoteCannedTell(Player* bot)
{
    if (bot && FateOfTell(ActState()) == TellFate::Speak)
        EventLog::Emit(bot, EventLog::EventType::CannedLine, "tell");
}
}  // namespace PlayerbotBridge
