/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotSkill.h"

#include <algorithm>
#include <array>
#include <optional>

#include "Action.h"
#include "Awareness.h"
#include "BotTraitMgr.h"
#include "ControlAuras.h"
#include "GameTime.h"
#include "Map.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "ReactionParams.h"
#include "TestConstraints.h"
#include "Tune.h"
#include "WorldLog.h"

namespace
{
// The fighting style is the bot's one personality; none before its first login rolled it
std::optional<BotStyle> StyleOf(uint32 guid)
{
    std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(guid);
    if (!traits)
        return std::nullopt;

    auto const style = [&traits](TraitRules::Trait trait)
    { return StyleFromTrait(traits->Values[TraitRules::Index(trait)]); };
    return BotStyle{style(TraitRules::Trait::Aggression), style(TraitRules::Trait::Caution),
                    style(TraitRules::Trait::Patience)};
}

// Whoever is farther away does not count among the players the bot could follow
constexpr float FOLLOW_REACH_YARDS = 60.0f;
// The most of them that are weighed: both sides of the largest battle are never this near all at once
constexpr std::size_t MOST_AROUND = 40;

// The same number for all that happens in one update of the server, never 0
uint32 ServerUpdate() { return std::max(1u, static_cast<uint32>(GameTime::GetGameTimeMS().count())); }
}  // namespace

BotSkill::BotSkill(PlayerbotAI* botAI, Player* bot) : botAI(botAI), bot(bot) {}

void BotSkill::SetSkill(uint8 skill, uint8 firstRoll)
{
    PlayerbotAIConfig const& config = sPlayerbotAIConfig;
    // Called before the bot's first update (login) or on the world thread (GM commands, the harness, lab pins and
    // reapply): MapMgr::Update waits for the map threads before the commands and world scripts run, so no map thread
    // reads these values while they change.
    // The hashes' guid: the bot's own, or a lab copy's template (G0j-b); they never see the percentile
    uint64 const guid = attributeTemplate ? attributeTemplate : (bot ? bot->GetGUID().GetCounter() : 0);
    profile = ComputeBotSkillProfile(config.Skill, config.SkillAttributes, config.SkillGate, config.Tactics.Settings,
                                     REACTION_PARAMS, skill, firstRoll, guid, StyleOf(static_cast<uint32>(guid)));
    // Its answers are the bot's own draws: copies of one template must not press in the same tick
    uint64 const own = bot ? bot->GetGUID().GetCounter() : 0;
    reactions.SetSkill(profile, own);
    uint8 const speed = skill == 0 ? 0 : profile.attributes.Get(BotAttribute::Speed);
    hesitation = Pace::ComputeHesitation(own, speed, config.SkillGate.CurveExponent);
    pace = Pace::State();
    Pace::BeginFight(pace, getMSTime());
    attention =
        Attention::Begin(own, Attention::ComputeMind(skill == 0 ? 0 : profile.attributes.Get(BotAttribute::Focus),
                                                     config.SkillGate.CurveExponent));
    // The lines stay: they are the role's and the test's (ReadOverlooks)
    Overlook::SetMind(overlook,
                      Overlook::ComputeMind(own, skill == 0 ? 0 : profile.attributes.Get(BotAttribute::Wisdom),
                                            config.SkillGate.CurveExponent));
}

bool BotSkill::Full() const
{
    if (botAI->GetPvpSkill() == 0)
        return true;

    if (PveFullAbility())
        return true;

    if (TestConstraints::FullAbility(botAI->testConstraints))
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

void BotSkill::NoteAuraEnd(Aura const* aura, bool expired)
{
    if (!bot->InArena() || !Tune::Value(botAI, Tune::Key::HoldReady, true))
        return;

    SpellInfo const* const info = aura->GetSpellInfo();
    CcKind kind = CcKind::Root;
    if (info->IsPositive() || !CcKindOfAura(info->GetAllEffectsMechanicMask(), CcAuraBits(info), kind))
        return;

    // A banish holds a warlock in demon form; a silence only who casts
    auto const casts = [this] { return PlayerbotAI::IsCaster(bot) || PlayerbotAI::IsHeal(bot); };
    HoldEnd::Facts facts;
    facts.Arena = true;
    facts.Held = CcKindLosesControl(kind) || kind == CcKind::Banish || (kind == CcKind::Silence && casts());
    if (!facts.Held)
        return;

    facts.StillHeld =
        bot->HasUnitState(UNIT_STATE_CONTROLLED) || bot->HasAuraType(SPELL_AURA_MOD_CHARM) ||
        ((bot->HasAuraType(SPELL_AURA_MOD_SILENCE) || bot->HasAuraType(SPELL_AURA_MOD_PACIFY_SILENCE)) && casts());
    facts.Expired = expired;
    HoldEnd::Kind const end = HoldEnd::KindOf(facts);
    uint32 const nowMs = getMSTime();
    SkillReaction::Key const key{SkillReaction::Kind::Aura, bot->GetGUID().GetRawValue(), info->Id, nowMs};
    HoldEnd::Ended(pace, end, reactions.HandsMs(key, end), nowMs, ServerUpdate());
}

void BotSkill::NoteOwnCast() { HoldEnd::OwnCast(pace, ServerUpdate()); }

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

uint32 BotSkill::NoticedMs(Unit const* unit, uint32 startMs, uint32 nowMs)
{
    // Always followed: the bot itself, whom it has as its target, and an enemy who has the bot as his
    if (!unit || !unit->IsPlayer() || unit == bot || bot->GetTarget() == unit->GetGUID() ||
        (unit->GetTarget() == bot->GetGUID() && bot->IsHostileTo(unit)))
        return 0;

    if (!Tune::Value(botAI, Tune::Key::Attention, true) || Full())
        return 0;

    if (Attention::HasToChoose(attention, nowMs))
        ChooseFollowed(nowMs);

    return Attention::NoticedMs(attention, unit->GetGUID().GetRawValue(), startMs);
}

// Once per look: a match's own list of its players (at most both teams), else the bot's picture of the open world
void BotSkill::ChooseFollowed(uint32 nowMs)
{
    std::array<Attention::Candidate, MOST_AROUND> around;
    std::size_t count = 0;
    auto const add = [&](uint64 unit, float yards, bool isFriend)
    {
        if (count < around.size() && yards <= FOLLOW_REACH_YARDS)
            around[count++] = {unit, yards, isFriend};
    };

    Map const* const map = bot->FindMap();
    if (map && map->IsBattlegroundOrArena())
    {
        for (auto const& ref : map->GetPlayers())
        {
            Player const* const player = ref.GetSource();
            if (player && player != bot && player->IsAlive() && bot->CanSeeOrDetect(player))
                add(player->GetGUID().GetRawValue(), bot->GetDistance(player), !bot->IsHostileTo(player));
        }
    }
    else if (AwarenessRules::Picture const* const picture = Awareness::OpenWorldPicture(botAI))
    {
        for (std::size_t i = 0; i < picture->count; ++i)
        {
            AwarenessRules::Seen const& seen = picture->units[i];
            if (seen.type == AwarenessRules::UnitType::Player && seen.busy != AwarenessRules::Busy::Dead)
                add(seen.guid, bot->GetExactDist(seen.x, seen.y, seen.z), seen.side == AwarenessRules::Side::Ally);
        }
    }

    Attention::Choose(attention, std::span(around.data(), count), PlayerbotAI::IsHeal(bot, true), nowMs);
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
