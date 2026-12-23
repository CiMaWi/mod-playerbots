/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "SkillStrategy.h"

#include <algorithm>
#include <string>
#include <unordered_set>

#include "ArenaFocusTarget.h"
#include "ArenaInterrupt.h"
#include "BotTactics.h"
#include "CastPayNow.h"
#include "GameTime.h"
#include "GenericSpellActions.h"
#include "InterruptReserve.h"
#include "PerfMonitor.h"
#include "Playerbots.h"
#include "ReactionKeys.h"
#include "SkillConfig.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TacticHooks.h"
#include "Timer.h"

namespace
{
// The busy path's stop for a kick (G0h3-b) belongs to a kick query within this long
constexpr uint32 KickStopWindowMs = 500;

static_assert(static_cast<size_t>(SkillNoticeCategory::TargetSwitch) == SkillNoticeCounters::Categories,
              "SkillNoticeCounters needs one slot per notice category");

// Built once, read only afterwards (C++11 guarantees a thread-safe initialisation). The table also lists the
// alternatives of its actions (ActionNode /*A*/), so a blocked action does not fall through to a twin under another
// name: kick -> kidney shot, hibernate -> entangling roots, survival instincts -> barkskin, last stand -> intimidating
// shout, divine shield -> divine protection, repentance -> hammer of justice, the cure/purify fallbacks
// of the dispels.
std::unordered_map<std::string, SkillNoticeCategory> const& CategoryTable()
{
    using C = SkillNoticeCategory;
    static std::unordered_map<std::string, SkillNoticeCategory> const table = {
        // Interrupts (bash and kidney shot are the druid's and the combat rogue's interrupt stand-ins)
        {"kick", C::Interrupt},
        {"kick on enemy healer", C::Interrupt},
        {"kidney shot", C::Interrupt},
        {"pummel", C::Interrupt},
        {"pummel on enemy healer", C::Interrupt},
        {"pummel swap", C::Interrupt},
        {"pummel swap on enemy healer", C::Interrupt},
        {"shield bash", C::Interrupt},
        {"shield bash on enemy healer", C::Interrupt},
        {"wind shear", C::Interrupt},
        {"wind shear on enemy healer", C::Interrupt},
        {"mind freeze", C::Interrupt},
        {"mind freeze on enemy healer", C::Interrupt},
        {"strangulate", C::Interrupt},
        {"strangulate on enemy healer", C::Interrupt},
        {"spell lock", C::Interrupt},
        {"silence", C::Interrupt},
        {"silence on enemy healer", C::Interrupt},
        {"silencing shot", C::Interrupt},
        {"counterspell", C::Interrupt},
        {"counterspell on enemy healer", C::Interrupt},
        {"bash", C::Interrupt},
        {"bash on enemy healer", C::Interrupt},
        // Defensive cooldowns
        {"ice block", C::Defensive},
        {"divine shield", C::Defensive},
        {"divine protection", C::Defensive},
        {"divine protection on party", C::Defensive},
        {"evasion", C::Defensive},
        {"cloak of shadows", C::Defensive},
        {"vanish", C::Defensive},
        // the threat drops beside vanish (CF.256): a bot under full skill notices its threat late
        {"cower", C::Defensive},
        {"feint", C::Defensive},
        {"dismantle", C::Defensive},
        {"feign death", C::Defensive},
        {"fade", C::Defensive},
        {"invisibility", C::Defensive},
        {"soulshatter", C::Defensive},
        {"barkskin", C::Defensive},
        {"survival instincts", C::Defensive},
        {"shield wall", C::Defensive},
        {"last stand", C::Defensive},
        {"intimidating shout", C::Defensive},
        {"spell reflection", C::Defensive},
        {"icebound fortitude", C::Defensive},
        {"deterrence", C::Defensive},
        {"pain suppression", C::Defensive},
        {"pain suppression on party", C::Defensive},
        {"guardian spirit on party", C::Defensive},
        {"hand of freedom on party", C::Defensive},
        {"dispersion", C::Defensive},
        {"blink back", C::Defensive},
        {"stoneform", C::Defensive},
        {"set grounding totem", C::Defensive},
        {"set tremor totem", C::Defensive},
        {"tremor totem", C::Defensive},
        // Dispels
        {"dispel magic", C::Dispel},
        {"dispel magic on party", C::Dispel},
        {"dispel magic on target", C::Dispel},
        {"mass dispel", C::Dispel},
        {"purge", C::Dispel},
        {"devour magic purge", C::Dispel},
        {"devour magic on party", C::Dispel},
        {"tranquilizing shot", C::Dispel},
        {"cleanse magic", C::Dispel},
        {"cleanse magic on party", C::Dispel},
        {"cleanse poison", C::Dispel},
        {"cleanse poison on party", C::Dispel},
        {"cleanse disease", C::Dispel},
        {"cleanse disease on party", C::Dispel},
        {"purify poison", C::Dispel},
        {"purify poison on party", C::Dispel},
        {"purify disease", C::Dispel},
        {"purify disease on party", C::Dispel},
        {"cleanse spirit", C::Dispel},
        {"cleanse spirit curse on party", C::Dispel},
        {"cleanse spirit poison on party", C::Dispel},
        {"cleanse spirit disease on party", C::Dispel},
        {"cure toxins", C::Dispel},
        {"cure toxins poison on party", C::Dispel},
        {"cure toxins disease on party", C::Dispel},
        {"cleansing totem", C::Dispel},
        {"set cleansing totem", C::Dispel},
        {"remove curse", C::Dispel},
        {"remove curse on party", C::Dispel},
        {"cure disease", C::Dispel},
        {"cure disease on party", C::Dispel},
        {"cure poison", C::Dispel},
        {"cure poison on party", C::Dispel},
        {"abolish disease", C::Dispel},
        {"abolish disease on party", C::Dispel},
        {"abolish poison", C::Dispel},
        {"abolish poison on party", C::Dispel},
        // Crowd control (every name ending " on cc" too, see LookupCategory)
        {"polymorph", C::CrowdControl},
        {"hex", C::CrowdControl},
        {"sap", C::CrowdControl},
        {"shackle undead", C::CrowdControl},
        {"blind", C::CrowdControl},
        {"kidney shot on snare target", C::CrowdControl},
        {"gouge", C::CrowdControl},
        {"fear", C::CrowdControl},
        {"cyclone", C::CrowdControl},
        {"hibernate", C::CrowdControl},
        {"entangling roots", C::CrowdControl},
        {"wyvern sting", C::CrowdControl},
        {"repentance", C::CrowdControl},
        {"repentance on enemy healer", C::CrowdControl},
        {"repentance on snare target", C::CrowdControl},
        {"hammer of justice", C::CrowdControl},
        {"hammer of justice on enemy healer", C::CrowdControl},
        {"hammer of justice on snare target", C::CrowdControl},
        {"shockwave on snare target", C::CrowdControl},
        {"team cc", C::CrowdControl},  // the Cc tactic's (G4b)
        // Breaking crowd control (G5a: the PvP trinket's "pvp trinket" and the racials; "use item fight" never
        // takes the PvP trinket)
        {"pvp trinket", C::CrowdControlBreak},
        {"every man for himself", C::CrowdControlBreak},
        {"will of the forsaken", C::CrowdControlBreak},
        {"escape artist", C::CrowdControlBreak},
        // CF.199: the class freeing tools, noticed as the racials are (a hold on the bot is their event)
        {"berserker rage", C::CrowdControlBreak},
        {"heroic fury", C::CrowdControlBreak},
        {"lichborne", C::CrowdControlBreak},
        {"hand of freedom", C::CrowdControlBreak},
        // Freeing a party member from crowd control (G5a's Dispel tactic)
        {"dispel cc on party", C::Dispel},
        // Target switches ("attack my target" is a command from the master and is not delayed)
        {"dps assist", C::TargetSwitch},
        {"tank assist", C::TargetSwitch},
        {"attack enemy player", C::TargetSwitch},
        {"cc retarget", C::TargetSwitch},  // OwnCc drops a target its team holds in CC (G4b)
        {"attack enemy flag carrier", C::TargetSwitch},
        // Out of a ground effect (G0h3-b; a reaction only)
        {"avoid aoe", C::Movement},
        // Cover and line of sight (G2e, G2f; reactions only, Playerbots.Natural.Reaction.Positioning.Enable)
        {"regain los", C::Positioning},
        {"break los", C::Positioning},
        {"pillar step", C::Positioning},
        // A kite episode's first step is a reaction to the melee (G3a)
        {"kite step", C::Positioning},
    };
    return table;
}

SkillNoticeCategory LookupCategory(std::string const& name)
{
    std::unordered_map<std::string, SkillNoticeCategory> const& table = CategoryTable();
    auto const it = table.find(name);
    if (it != table.end())
        return it->second;

    static std::string const ccSuffix = " on cc";
    if (name.size() > ccSuffix.size() && name.compare(name.size() - ccSuffix.size(), ccSuffix.size(), ccSuffix) == 0)
        return SkillNoticeCategory::CrowdControl;

    return SkillNoticeCategory::None;
}

// The ease of an action's button (G0h3): by its category (defensive cooldowns and crowd-control breaks are rare
// buttons, a target switch acts on a new target), with the long-cooldown exceptions by name
ReactionEase LookupEase(std::string const& name, SkillNoticeCategory category)
{
    static std::unordered_map<std::string, ReactionEase> const overrides = {
        {"strangulate", ReactionEase::Rare},
        {"strangulate on enemy healer", ReactionEase::Rare},
        {"mass dispel", ReactionEase::Rare},
    };
    auto const it = overrides.find(name);
    if (it != overrides.end())
        return it->second;

    switch (category)
    {
        case SkillNoticeCategory::Defensive:
        case SkillNoticeCategory::CrowdControlBreak:
            return ReactionEase::Rare;
        case SkillNoticeCategory::TargetSwitch:
            return ReactionEase::NewTarget;
        default:
            return ReactionEase::Common;
    }
}

ReactionAnswer LookupAnswer(std::string const& name, SkillNoticeCategory category)
{
    // What only helps the feet
    static std::unordered_set<std::string> const movement = {"hand of freedom", "hand of freedom on party",
                                                             "escape artist", "heroic fury"};
    if (movement.count(name))
        return ReactionAnswer::BreakMovement;

    switch (category)
    {
        case SkillNoticeCategory::Interrupt:
            return ReactionAnswer::Interrupt;
        case SkillNoticeCategory::Defensive:
            return ReactionAnswer::Defend;
        case SkillNoticeCategory::Dispel:
            return ReactionAnswer::Dispel;
        case SkillNoticeCategory::CrowdControl:
            return ReactionAnswer::Control;
        case SkillNoticeCategory::CrowdControlBreak:
            return ReactionAnswer::Break;
        case SkillNoticeCategory::TargetSwitch:
            return ReactionAnswer::SwitchTarget;
        case SkillNoticeCategory::Movement:
            return ReactionAnswer::LeaveGround;
        case SkillNoticeCategory::Positioning:
            return ReactionAnswer::TakePosition;
        default:
            return ReactionAnswer::None;
    }
}

// The types of aura a spell removes, 0 for one that does not say (a totem, a tactic's own action)
uint32 RemovedTypes(uint32 spellId)
{
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    uint32 mask = 0;
    if (info)
        for (SpellEffectInfo const& effect : info->GetEffects())
            if (effect.Effect == SPELL_EFFECT_DISPEL)
                mask |= SpellInfo::GetDispelMask(DispelType(effect.MiscValue));

    return mask;
}

// One friend's or enemy's auras are what it is for
bool RemovesFromOne(uint32 spellId)
{
    return RemovedTypes(spellId) && !sSpellMgr->GetSpellInfo(spellId)->IsTargetingArea();
}

// The types; every type the bot can remove for one that does not say
uint32 DispelMaskOf(uint32 spellId)
{
    constexpr uint32 AnyType = (1u << DISPEL_MAGIC) | (1u << DISPEL_CURSE) | (1u << DISPEL_DISEASE) |
                               (1u << DISPEL_POISON) | (1u << DISPEL_ENRAGE);
    uint32 const mask = RemovedTypes(spellId);
    return mask ? mask : AnyType;
}

// What matters most when events pile up (the load's top event): interrupt, defensive, out of a ground effect or heal,
// crowd-control break, dispel, crowd control, target switch
uint8 ReactionImportance(SkillNoticeCategory category)
{
    switch (category)
    {
        case SkillNoticeCategory::Interrupt:
            return 7;
        case SkillNoticeCategory::Defensive:
            return 6;
        case SkillNoticeCategory::Movement:
        case SkillNoticeCategory::Positioning:
        case SkillNoticeCategory::Heal:
            return 5;
        case SkillNoticeCategory::CrowdControlBreak:
            return 4;
        case SkillNoticeCategory::Dispel:
            return 3;
        case SkillNoticeCategory::CrowdControl:
            return 2;
        case SkillNoticeCategory::TargetSwitch:
            return 1;
        default:
            return 0;
    }
}
}  // namespace

char const* SkillNoticeCategoryName(SkillNoticeCategory category)
{
    switch (category)
    {
        case SkillNoticeCategory::Interrupt:
            return "interrupt";
        case SkillNoticeCategory::Defensive:
            return "defensive";
        case SkillNoticeCategory::Dispel:
            return "dispel";
        case SkillNoticeCategory::CrowdControl:
            return "crowd control";
        case SkillNoticeCategory::CrowdControlBreak:
            return "cc break";
        case SkillNoticeCategory::TargetSwitch:
            return "target switch";
        case SkillNoticeCategory::Movement:
            return "movement";
        case SkillNoticeCategory::Positioning:
            return "positioning";
        case SkillNoticeCategory::Heal:
            return "heal";
        default:
            return "none";
    }
}

SkillNoticeCategory SkillNoticeCategoryOf(std::string const& actionName) { return LookupCategory(actionName); }

float SkillMultiplier::GetValue(Action* action)
{
    // Cheap exits first: most bots' actions end at the cached category lookup
    if (action == nullptr || botAI->GetPvpSkill() == 0)
        return 1.0f;

    ActionClass const& actionClass = GetClass(action);
    return Notice(actionClass, action) > 0.0f && !SpendsReserve(actionClass) ? 1.0f : 0.0f;
}

float SkillMultiplier::Notice(ActionClass const& actionClass, Action* action)
{
    SkillNoticeCategory const category = actionClass.Category;
    if (category == SkillNoticeCategory::None)
        return 1.0f;

    // Reactions only, without a counter: the heals, avoid aoe (G0h3-b), and with their Positioning part regain los,
    // break los and pillar step (G2e, G2f), else at once
    bool const positioning = category == SkillNoticeCategory::Positioning;
    bool const uncounted =
        positioning || category == SkillNoticeCategory::Movement || category == SkillNoticeCategory::Heal;
    if (positioning && !sPlayerbotAIConfig.NaturalReaction.PositioningEnable)
        return 1.0f;

    if (botAI->GetBotSkill().Full())
        return 1.0f;

    if (!bot->IsInCombat() && !AnswersFight(actionClass, action))
        return 1.0f;

    // Delay switching, never engaging: without a live target the assist actions are how a bot starts to fight
    Unit* switchTarget = nullptr;
    if (category == SkillNoticeCategory::TargetSwitch && !IsTargetSwitch(action, switchTarget))
        return 1.0f;

    if (uncounted)
        return HasReacted(actionClass, action, nullptr) ? 1.0f : 0.0f;

    SkillNoticeCounters& counters = botAI->GetSkillNoticeCounters();
    size_t const index = static_cast<size_t>(category) - 1;
    bool const noticed = HasReacted(actionClass, action, switchTarget);
    if (noticed)
    {
        ++counters.allowed[index];
        return 1.0f;
    }

    ++counters.blocked[index];
    return 0.0f;
}

SkillMultiplier::ActionClass const& SkillMultiplier::GetClass(Action* action)
{
    auto const it = categories.find(action);
    if (it != categories.end())
        return it->second;

    // getName() builds a string; resolved once per action and bot
    std::string const name = action->getName();
    ActionClass actionClass;
    actionClass.Category = LookupCategory(name);
    actionClass.Answer = LookupAnswer(name, actionClass.Category);
    if (actionClass.Category == SkillNoticeCategory::None && dynamic_cast<CastHealingSpellAction*>(action))
    {
        actionClass.Category = SkillNoticeCategory::Heal;
        actionClass.Answer = ReactionAnswer::Heal;
    }

    actionClass.Ease = LookupEase(name, actionClass.Category);
    if (CastSpellAction* const spellAction = dynamic_cast<CastSpellAction*>(action))
        actionClass.SpellId = context->GetValue<uint32>("spell id", spellAction->getSpell());

    return categories.emplace(action, actionClass).first->second;
}

bool SkillMultiplier::AnswersFight(ActionClass const& actionClass, Action* action)
{
    if (botAI->GetState() == BOT_STATE_COMBAT)
        return true;

    if (actionClass.Answer != ReactionAnswer::Heal && actionClass.Answer != ReactionAnswer::Dispel &&
        actionClass.Answer != ReactionAnswer::Defend)
        return false;

    Unit const* const target = action->GetTarget();
    return target && target->IsInCombat();
}

bool SkillMultiplier::IsTargetSwitch(Action* action, Unit*& target)
{
    Unit* const current = AI_VALUE(Unit*, "current target");
    if (!current || !current->IsAlive() || !current->IsInWorld())
        return false;

    target = action->GetTarget();
    return target && target != current;
}

SkillReaction::Event* SkillMultiplier::OpenEvent(ActionClass const& actionClass, Unit* target, uint32 nowMs)
{
    using SkillReaction::Kind;

    BotReactions& reactions = botAI->GetBotSkill().Reactions();
    uint64 const unit = target ? target->GetGUID().GetRawValue() : 0;
    uint32 const dangerId = static_cast<uint32>(actionClass.Answer);
    uint32 const firstLookMs = reactions.FirstLook(nowMs);
    auto const open = [&](SkillReaction::Key const& key) { return &reactions.Open(key, nowMs); };
    switch (actionClass.Answer)
    {
        case ReactionAnswer::Interrupt:
        {
            std::optional<SkillReaction::Key> cast = ReactionKeys::OnCast(target, nowMs);
            // The Interrupt tactic's press on a bar that is gone (TacticHooks::InterruptDue; both go with VS9) answers
            // that cast: a new event would add a second reaction to it
            if (!cast && target)
                if (InterruptCastSlot const* const slot = TacticHooks::DecidedCast(botAI, target);
                    slot && slot->SeeLagMs != 0 && slot->ActiveAtMs != 0 &&
                    nowMs - slot->ActiveAtMs <= ArenaInterrupt::SEE_COMMITTED_PRESS_MS)
                    cast = SkillReaction::Key{Kind::Cast, unit, slot->SpellId, slot->StartMs};

            if (!cast)
                return open({Kind::Control, unit, 0, firstLookMs});

            SkillReaction::Event* const event = open(*cast);
            SkillReaction::Pick(*event);
            return event;
        }
        case ReactionAnswer::Control:
            return open({Kind::Control, unit, 0, firstLookMs});
        case ReactionAnswer::Dispel:
        {
            uint32 const spellId = actionClass.SpellId ? actionClass.SpellId->Get() : 0;
            if (std::optional<SkillReaction::Key> const aura =
                    ReactionKeys::OnDispel(botAI, target, DispelMaskOf(spellId), nowMs))
                return open(*aura);

            // Nothing (more) that counts: the bot's own dispel, or another's, has just taken it and the action is asked
            // once more
            if (target && RemovesFromOne(spellId))
                return nullptr;

            return open({Kind::Danger, unit, dangerId, firstLookMs});
        }
        case ReactionAnswer::Break:
        case ReactionAnswer::BreakMovement:
        {
            bool const movementOnly = actionClass.Answer == ReactionAnswer::BreakMovement;
            Unit* const held = target && bot->IsFriendlyTo(target) ? target : bot;
            if (std::optional<SkillReaction::Key> const hold = ReactionKeys::OnHold(held, movementOnly, nowMs))
                return open(*hold);

            return open({Kind::Danger, 0, dangerId, firstLookMs});
        }
        case ReactionAnswer::LeaveGround:
        {
            // One trouble, seen lying there or felt: the first damage, or the last step out of it, is no news
            if (SkillReaction::Event* const seen = reactions.Underway(Kind::Danger, dangerId, nowMs))
            {
                SkillReaction::Look(*seen, nowMs);
                return seen;
            }

            if (std::optional<SkillReaction::Key> const ground = ReactionKeys::OnGround(bot, nowMs))
                return open(*ground);

            if (SkillReaction::Event* const felt = reactions.Underway(Kind::Ground, 0, nowMs))
            {
                SkillReaction::Look(*felt, nowMs);
                return felt;
            }

            return open({Kind::Danger, 0, dangerId, firstLookMs});
        }
        case ReactionAnswer::Defend:
            if (!target || target == bot || bot->IsHostileTo(target))
                return open({Kind::Danger, target == bot ? 0 : unit, dangerId, firstLookMs});

            [[fallthrough]];
        case ReactionAnswer::Heal:
            // A spell put on a healthy friend in advance answers nothing
            if (!target || target->IsFullHealth())
                return nullptr;

            return open(ReactionKeys::OnHealth(target, firstLookMs));
        case ReactionAnswer::TakePosition:
            return open({Kind::Danger, 0, dangerId, firstLookMs});
        case ReactionAnswer::SwitchTarget:
            return open({Kind::BetterTarget, unit, 0, firstLookMs});
        default:
            return nullptr;
    }
}

SkillReaction::Additions SkillMultiplier::PriceOf(ActionClass const& actionClass, SkillReaction::Event const& event,
                                                  Unit* target, uint32 nowMs)
{
    ReactionParams const& params = sPlayerbotAIConfig.NaturalReaction;
    SkillNoticeCategory const category = actionClass.Category;
    SkillReaction::Additions price;
    // A healer watches its friends' health all the time: healing turns its focus from nothing, nor other things from it
    price.Category = category == SkillNoticeCategory::Heal ? 0 : static_cast<uint8>(category);
    // Choice: a switch and crowd control weigh the attackers the bot has already listed (no new scan); casts worth a
    // kick and party members to dispel have no count without one, so they are one option
    if (category == SkillNoticeCategory::TargetSwitch || category == SkillNoticeCategory::CrowdControl)
        price.Options = std::max<uint32>(1, static_cast<uint32>(AI_VALUE_LAZY(GuidVector, "attackers").size()));

    uint8 const rank = ReactionImportance(category);
    price.LoadTop = true;
    for (SkillReaction::Event const& other : botAI->GetBotSkill().Reactions().GetRing().Events)
        if (&other != &event && SkillReaction::IsOpen(other, nowMs) &&
            ReactionImportance(static_cast<SkillNoticeCategory>(other.Category)) >= rank)
            price.LoadTop = false;

    price.Behind = target && target != bot && bot->IsHostileTo(target) &&
                   !bot->HasInArc(params.ConeDegrees * static_cast<float>(M_PI) / 180.0f, target);
    price.Ease = actionClass.Ease;
    // An action on an enemy that is not the bot's target acts on a new target, on its focus target (G4e) at the focus
    // ease; on a friend the button's ease stays
    if (price.Ease != ReactionEase::NewTarget && target && target != bot && bot->IsHostileTo(target) &&
        AI_VALUE(Unit*, "current target") != target)
        price.Ease = FocusActionEase(price.Ease, true, TacticHooks::OnFocus(botAI->GetTactics(), target));

    if (category != SkillNoticeCategory::Interrupt)
        return price;

    // Without the Interrupt tactic a kick goes at the first cast the bot sees, without judging the spell: the shortcut.
    // With it (G5b) a bot that judged the cast pays the deep check and, with several enemies casting, the choice.
    price.Thinks = true;
    price.Depth = ReactionThinkDepth::Shortcut;
    InterruptCastSlot const* const decided = target ? TacticHooks::DecidedCast(botAI, target) : nullptr;
    if (decided && decided->Deep)
    {
        price.Depth = ReactionThinkDepth::Deep;
        price.Options = std::max<uint32>(1, decided->Casting);
    }

    if (target)
    {
        Spell* spell = target->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!spell)
            spell = target->GetCurrentSpell(CURRENT_CHANNELED_SPELL);

        if (spell && spell->GetSpellInfo())
        {
            // The bar the memory has in view (a pushback moves its end) or the one seen now
            OpponentMemory const& memory = botAI->GetTactics().GetOpponentMemory();
            uint32 const guid = target->GetGUID().GetCounter();
            uint32 const spellId = spell->GetSpellInfo()->Id;
            OpponentMemorySlot const* slot = memory.Find(guid);
            uint32 const endMs = slot && slot->ViewEndMs != 0 && slot->SpellId == spellId
                                     ? slot->ViewEndMs
                                     : nowMs + static_cast<uint32>(std::max(0, spell->GetCastTimeRemaining()));
            price.Predicted = memory.Predicts(guid, spellId, endMs, params.Memory.EndToleranceMs);
        }
    }

    return price;
}

namespace
{
// cast and gcd: when the bot's last own cast and, in a match, its last global cooldown ended or will: a pass later than
// its due time waited for them
void TraceEvent(char const* stage, PlayerbotAI* botAI, SkillNoticeCategory category, SkillReaction::Event const& event,
                ReactionBusyAnswer busy, uint32 ownMs, uint32 nowMs)
{
    ReactionBusyState const& own = botAI->GetTactics().GetReactionBusy();
    LOG_TRACE("playerbots.reaction",
              "reaction {} bot {} cat {} skill {} kind {} unit {} id {} at {} due {} draw {} missed {} type {} "
              "options {} load {} ease {} think {} cost {} behind {} switch {} busy {} own {} cast {} gcd {} now {}",
              stage, botAI->GetBot()->GetGUID().GetCounter(), static_cast<uint32>(category), botAI->GetPvpSkill(),
              static_cast<uint32>(event.What.Type), event.What.Unit, event.What.Id, event.AtMs, event.DueMs,
              event.DrawMs, event.Missed ? 1 : 0, static_cast<uint32>(event.Type), static_cast<uint32>(event.Options),
              static_cast<uint32>(event.Load), static_cast<uint32>(event.Ease), event.ThinkMs, event.CostMs,
              event.Behind ? 1 : 0, event.Switched ? 1 : 0, static_cast<uint32>(busy), ownMs, own.CastEndMs,
              own.GcdEndMs, nowMs);
}

// The enemy's bar a kick must come in time for, its time left; 0 without one (a channel is worth cutting late)
uint32 BarLeftMs(Unit* target)
{
    Spell* const cast = target ? target->GetCurrentSpell(CURRENT_GENERIC_SPELL) : nullptr;
    if (!cast || cast->getState() != SPELL_STATE_PREPARING || cast->GetCastTime() <= 0)
        return 0;

    return static_cast<uint32>(std::clamp(cast->GetCastTimeRemaining(), 0, cast->GetCastTime()));
}
}  // namespace

bool SkillMultiplier::HasReacted(ActionClass const& actionClass, Action* action, Unit* target)
{
    PerfMonitorScope scope(sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalReaction::HasReacted"));
    BotReactions& reactions = botAI->GetBotSkill().Reactions();
    ReactionBusyState const& busy = botAI->GetTactics().GetReactionBusy();
    uint32 const now = getMSTime();
    bool const interrupt = actionClass.Answer == ReactionAnswer::Interrupt;
    if (!target && actionClass.Answer != ReactionAnswer::LeaveGround &&
        actionClass.Answer != ReactionAnswer::TakePosition)
        target = action->GetTarget();

    // A press the bot could no longer hold back when the bar it picked went
    if (interrupt && target)
        if (SkillReaction::Event* const late = reactions.LatePick(now);
            late && late->What.Unit == target->GetGUID().GetRawValue())
            return reactions.Passes(*late, now);

    SkillReaction::Event* const event = OpenEvent(actionClass, target, now);
    // Nothing seen, so no event: one would occupy the bot (its load) and wake it for nothing. A dispel waits for
    // something to remove; whatever else has no event goes at once
    if (!event)
        return actionClass.Answer != ReactionAnswer::Dispel;

    ReactionBusyAnswer busyAnswer = ReactionBusyAnswer::None;
    uint32 ownMs = 0;
    bool const starting = !event->Added;
    if (starting)
    {
        PerfMonitorScope startScope(sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalReaction::EventStart"));
        reactions.Add(*event, PriceOf(actionClass, *event, target, now), now);
        // The bot's own cast between the event and this look: the time it did not look
        uint32 const from = SkillReaction::Later(busy.CastStartMs, event->AtMs);
        uint32 const to = SkillReaction::Before(busy.CastEndMs, now) ? busy.CastEndMs : now;
        if (busy.CastEndMs != 0 && SkillReaction::Before(from, to))
            ownMs = to - from;
    }

    bool tooLate = false;
    if (interrupt && !event->Answered)
    {
        if (MeetKickStop(*event, target, now))
            busyAnswer = ReactionBusyAnswer::StoppedOwnCast;
        else if (starting && MeetOwnCast(*event, target, ownMs, now))
            busyAnswer = ReactionBusyAnswer::Skipped;
        else if (ButtonTooLate(actionClass, *event, target, now))
        {
            tooLate = true;
            busyAnswer = ReactionBusyAnswer::Skipped;
        }

        if (starting && busyAnswer == ReactionBusyAnswer::Skipped)
            ++botAI->GetTactics().GetReactionBusy().SkippedBusy;
    }

    if (starting)
        TraceEvent("open", botAI, actionClass.Category, *event, busyAnswer, ownMs, now);

    // No heal leaves during the global cooldown. The event stays unanswered until it ends, so a patient that falls
    // further meanwhile is the same trouble and not a new one with a reaction of its own
    if (actionClass.Answer == ReactionAnswer::Heal && !event->Answered && SkillReaction::Ready(*event, now) &&
        OnGlobalCooldown(actionClass))
        return true;

    bool const wasAnswered = event->Answered;
    if (tooLate || !reactions.Passes(*event, now))
    {
        if (interrupt && !tooLate && event->What.Type == SkillReaction::Kind::Cast &&
            SkillReaction::IsOpen(*event, now))
            Reserve(actionClass, action);
        return false;
    }

    if (!wasAnswered)
        TraceEvent("pass", botAI, actionClass.Category, *event, busyAnswer, ownMs, now);

    return true;
}

void SkillMultiplier::Reserve(ActionClass const& actionClass, Action* action)
{
    Milliseconds const pass = GameTime::GetGameTimeMS();
    if (reserveSpellId != 0 && reservePass == pass)
        return;

    // A pet's interrupt costs the bot nothing
    uint32 const spellId = actionClass.SpellId ? actionClass.SpellId->Get() : 0;
    if (!spellId || !bot->HasSpell(spellId) || !action->isPossible())
        return;

    reserveSpellId = spellId;
    reservePass = pass;
}

bool SkillMultiplier::SpendsReserve(ActionClass const& actionClass)
{
    if (reserveSpellId == 0 || actionClass.Answer == ReactionAnswer::Interrupt || !actionClass.SpellId)
        return false;

    if (reservePass != GameTime::GetGameTimeMS())
    {
        reserveSpellId = 0;
        return false;
    }

    SpellInfo const* const interrupt = sSpellMgr->GetSpellInfo(reserveSpellId);
    uint32 const spellId = actionClass.SpellId->Get();
    SpellInfo const* const cast = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    return interrupt && cast && InterruptReserve::Holds(true, CastCostOf(bot, interrupt), CastCostOf(bot, cast));
}

bool SkillMultiplier::MeetKickStop(SkillReaction::Event& event, Unit* target, uint32 nowMs)
{
    // User note 1: the busy path stopped the own cast for this kick; that was the reaction, so the pass is due now
    ReactionBusyState& busy = botAI->GetTactics().GetReactionBusy();
    if (busy.KickStopMs == 0)
        return false;

    bool const recent = nowMs - busy.KickStopMs <= KickStopWindowMs;
    bool const forThis = recent && target && target->GetGUID().GetCounter() == busy.KickTargetGuid;
    if (forThis || !recent)
        busy.KickStopMs = 0;

    if (forThis)
        SkillReaction::MakeDue(event, nowMs);

    return forThis;
}

// User note 2: no kick that a busy bot reaches only at the cast's end or after it, when being busy is what makes it
// late; one late from its reaction alone is tried. The own cast is over for every button, so the event is
bool SkillMultiplier::MeetOwnCast(SkillReaction::Event& event, Unit* target, uint32 ownMs, uint32 nowMs)
{
    uint32 const enemyLeft = BarLeftMs(target);
    int32 const dueInMs = static_cast<int32>(event.DueMs - nowMs);
    if (enemyLeft == 0 ||
        !InterruptOutOfReach(sPlayerbotAIConfig.NaturalReaction.Reeval, static_cast<uint32>(std::max(0, dueInMs)),
                             BusyFreeDueMs(dueInMs, ownMs), enemyLeft))
        return false;

    SkillReaction::Skip(event);
    return true;
}

bool SkillMultiplier::OnGlobalCooldown(ActionClass const& actionClass) const
{
    uint32 const spellId = actionClass.SpellId ? actionClass.SpellId->Get() : 0;
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    return info && info->StartRecoveryCategory != 0 && bot->GetSpellHistory()->HasGlobalCooldown(info);
}

// The same for the cooldown of this button and the GCD: another button may still come in time, so the event stays open
bool SkillMultiplier::ButtonTooLate(ActionClass const& actionClass, SkillReaction::Event const& event, Unit* target,
                                    uint32 nowMs)
{
    uint32 const spellId = actionClass.SpellId ? actionClass.SpellId->Get() : 0;
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    uint32 const enemyLeft = BarLeftMs(target);
    if (!info || enemyLeft == 0)
        return false;

    ReactionBusyState const& busy = botAI->GetTactics().GetReactionBusy();
    uint32 waitMs = bot->GetSpellHistory()->GetRemainingCooldown(spellId);
    if (info->StartRecoveryCategory != 0 && static_cast<int32>(busy.GcdEndMs - nowMs) > 0 &&
        bot->GetSpellHistory()->HasGlobalCooldown(info))
        waitMs = std::max(waitMs, busy.GcdEndMs - nowMs);

    int32 const dueInMs = static_cast<int32>(event.DueMs - nowMs);
    return waitMs != 0 &&
           InterruptOutOfReach(sPlayerbotAIConfig.NaturalReaction.Reeval,
                               std::max(static_cast<uint32>(std::max(0, dueInMs)), waitMs), dueInMs, enemyLeft);
}

void SkillStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new SkillMultiplier(botAI));
}
