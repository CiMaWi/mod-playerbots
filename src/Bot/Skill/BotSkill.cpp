/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotSkill.h"

#include <algorithm>

#include "Action.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Tune.h"
#include "WorldLog.h"

BotSkill::BotSkill(PlayerbotAI* botAI, Player* bot) : botAI(botAI), bot(bot) {}

namespace
{
constexpr Tune::Key PART_KEYS[] = {Tune::Key::SkillReact, Tune::Key::SkillMiss, Tune::Key::SkillPace,
                                   Tune::Key::SkillOverlook};

// Whether a test gives a part of the bot's skill
bool HasParts(PlayerbotAI const* botAI)
{
    return std::ranges::any_of(PART_KEYS, [botAI](Tune::Key key) { return Tune::Value(botAI, key, 0) != 0; });
}
}  // namespace

void BotSkill::SetSkill(uint8 newSkill, uint8 newFirstRoll)
{
    // Called before the bot's first update (login) or on the world thread (GM commands, the harness, lab pins and
    // reapply): MapMgr::Update waits for the map threads before the commands and world scripts run, so no map thread
    // reads these values while they change.
    skill = newSkill;
    firstRoll = newFirstRoll;
    Derive();
}

void BotSkill::Derive()
{
    PlayerbotAIConfig const& config = sPlayerbotAIConfig;
    // The hashes' guid: the bot's own, or a lab copy's template (G0j-b); they never see the percentile
    uint64 const guid = attributeTemplate ? attributeTemplate : (bot ? bot->GetGUID().GetCounter() : 0);
    auto const profileOf = [&](uint8 of, uint8 rolled)
    {
        return ComputeBotSkillProfile(config.Skill, config.SkillAttributes, config.SkillGate, config.Tactics.Settings,
                                      config.NaturalReaction, of, rolled, guid);
    };
    profile = profileOf(skill, firstRoll);
    // A bot of full ability has no parts. The learned skill and the first roll are one here
    auto const part = [&](Tune::Key key)
    {
        uint8 const of = skill == 0 ? skill : Tune::Value(botAI, key, skill);
        return of == skill ? profile : profileOf(of, of);
    };
    BotSkillProfile const react = part(Tune::Key::SkillReact);
    BotSkillProfile const miss = part(Tune::Key::SkillMiss);
    BotSkillProfile const paced = part(Tune::Key::SkillPace);
    BotSkillProfile const overlooks = part(Tune::Key::SkillOverlook);
    partsSet = HasParts(botAI);
    profile.reactionState = react.reactionState;
    profile.reactionTypes = react.reactionTypes;
    profile.reactionTypes.LoadMissPercentPerEvent = miss.reactionTypes.LoadMissPercentPerEvent;
    profile.reactionTypes.LoadTopProtect = miss.reactionTypes.LoadTopProtect;
    profile.noticeMissPercent = miss.noticeMissPercent;

    // Its answers are the bot's own draws: copies of one template must not press in the same tick
    uint64 const own = bot ? bot->GetGUID().GetCounter() : 0;
    reactions.SetSkill(profile, react.attributes.Get(BotAttribute::Speed), own);
    uint8 const speed = skill == 0 ? 0 : paced.attributes.Get(BotAttribute::Speed);
    hesitation = Pace::ComputeHesitation(own, speed, config.SkillGate.CurveExponent);
    pace = Pace::State();
    Pace::BeginFight(pace, getMSTime());
    // The lines stay: they are the role's and the test's (ReadOverlooks)
    Overlook::SetMind(overlook,
                      Overlook::ComputeMind(own, skill == 0 ? 0 : overlooks.attributes.Get(BotAttribute::Wisdom),
                                            config.SkillGate.CurveExponent));
}

void BotSkill::ReadTest()
{
    if (partsSet || HasParts(botAI))
        Derive();

    ReadOverlooks();
}

bool BotSkill::Full() const
{
    if (botAI->GetPvpSkill() == 0)
        return true;

    if (PveFullAbility())
        return true;

    return botAI->IsSkillExempt();
}

bool BotSkill::Uses(Choice const& choice, uint64 occasion) const
{
    // The scope first: it costs less than Full, and full ability does not open it
    TacticContext const context = botAI->GetTacticContext();
    if (!ScopeAllows(choice.scope, context))
        return false;

    ChoiceBot asker;
    asker.skill = botAI->GetPvpSkill();
    asker.knowledge = profile.attributes.Get(BotAttribute::Knowledge);
    asker.discipline = profile.attributes.Get(BotAttribute::Discipline);
    asker.botGuid = bot->GetGUID().GetCounter();
    asker.drawGuid = attributeTemplate ? attributeTemplate : asker.botGuid;
    asker.knowledgeSpread = sPlayerbotAIConfig.SkillGate.KnowledgeSpread;
    asker.curveExponent = sPlayerbotAIConfig.SkillGate.CurveExponent;
    return ChoiceAnswer(choice, asker, context, Full(), occasion);
}

void BotSkill::BeginFight(uint32 nowMs)
{
    Pace::BeginFight(pace, nowMs);
    Overlook::BeginFight(overlook, nowMs);
    ReadOverlooks();
}

SkillReaction::Load BotSkill::ReadLoad() const
{
    uint32 players = 0;
    uint32 creatures = 0;
    for (Unit const* const attacker : bot->getAttackers())
    {
        if (attacker->IsPlayer())
            ++players;
        else if (!attacker->IsControlledByPlayer())
            ++creatures;  // an enemy player's pet comes with him
    }

    SkillReaction::Load load;
    load.Enemies = static_cast<uint8>(
        std::min(Overlook::EnemiesThatWeigh(players, creatures, PlayerbotAI::IsTank(bot, true)), 255u));
    load.HealthPct = static_cast<uint8>(std::min(bot->GetHealthPct(), 100.0f));
    load.LostControl = bot->HasUnitState(UNIT_STATE_LOST_CONTROL);
    load.OpenEvents = static_cast<uint8>(SkillReaction::OpenEvents(reactions.GetRing(), getMSTime()));
    return load;
}

void BotSkill::ReadOverlooks()
{
    Overlook::Read(overlook, botAI, PlayerbotAI::IsHeal(bot, true), PlayerbotAI::IsTank(bot, true));
}

bool BotSkill::Overlooks(Overlook::Kind kind, Overlook::Occasion& occasion, bool up, std::string_view what, uint32 ref)
{
    if (CanOverlook(kind))
    {
        uint32 const nowMs = getMSTime();
        if (occasion.Begins(up, overlook.Fight, nowMs) && !Full())
        {
            uint32 burdens = 0;
            auto const read = [&] { return burdens = Pace::BurdensOf(ReadLoad()); };
            if (uint32 const lastsMs = Overlook::ComesUp(overlook, kind, read, nowMs))
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Overlook,
                                   Overlook::KIND_WORDS[static_cast<std::size_t>(kind)], what, lastsMs / 1000.0f,
                                   {{"wisdom", static_cast<float>(GetAttribute(BotAttribute::Wisdom))},
                                    {"load", static_cast<float>(burdens)}},
                                   ref);
        }
    }

    return Overlooks(kind);
}

void BotSkill::NoticeUnseen()
{
    for (auto const& [kind, action] : unseen)
    {
        // What a test forces is never noticed
        if (!CanOverlook(kind) || !action->isPossible() || !action->isUseful())
            continue;

        Overlook::Notice(overlook, kind, getMSTime());
        noticed = true;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Overlook, "noticed", action->getName(), 0.0f);
        return;
    }
}

bool BotSkill::PveFullAbility() const { return sPlayerbotAIConfig.Skill.FullAbilityInPvE && !botAI->IsPvpFight(); }

uint32 BotSkill::GetCheckStaggerMs() const { return CheckStaggerMs(bot->GetGUID().GetCounter()); }
