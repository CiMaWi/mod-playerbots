/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BOTREACTIONS_H
#define PLAYERBOTS_BOTREACTIONS_H

#include "Define.h"
#include "Reaction.h"

struct BotSkillProfile;

// What the bot has seen and not yet answered: its ring of events (Reaction.h) with its own curves and prices. BotSkill
// keeps one (BotSkill::Reactions), so it outlives the engines' multipliers.
//
// Only who asks whether an answer may go now opens an event: Open, Add, Passes in one go. Everyone else reads or
// closes. A bot at full ability (BotSkill::Full) reacts at once: the asker tests that first and opens nothing.
// The bot's own map thread only. A reference is good until the next Open.
class BotReactions
{
public:
    // The bot's (new) skill; what it had seen is forgotten. World thread while the maps wait, as BotSkill::SetSkill
    void SetSkill(BotSkillProfile const& profile, uint64 guid);

    SkillReaction::Event& Open(SkillReaction::Key const& key, uint32 nowMs);
    void Add(SkillReaction::Event& event, SkillReaction::Additions const& additions, uint32 nowMs);
    bool Passes(SkillReaction::Event& event, uint32 nowMs) { return SkillReaction::Passes(ring, event, nowMs); }
    // The bar the event is about was gone at goneMs; it would have run to barEndMs (an aura: goneMs)
    void Ended(SkillReaction::Event& event, uint32 goneMs, uint32 barEndMs);
    // The bot's checks at fromMs and toMs had none between them: it could not look meanwhile. Before the second one
    void Away(uint32 fromMs, uint32 toMs) { SkillReaction::Away(ring, fromMs, toMs); }

    uint32 NextDue(uint32 nowMs) const { return SkillReaction::NextDue(ring, nowMs); }
    SkillReaction::Event* DueEvent(SkillReaction::Kind kind, uint32 nowMs)
    {
        return SkillReaction::DueEvent(ring, kind, nowMs);
    }
    SkillReaction::Event* Latest(SkillReaction::Kind kind, uint64 unit)
    {
        return SkillReaction::Latest(ring, kind, unit);
    }
    SkillReaction::Event* LatePick(uint32 nowMs) { return SkillReaction::LatePick(ring, nowMs); }
    SkillReaction::Event* Underway(SkillReaction::Kind kind, uint32 id, uint32 nowMs)
    {
        return SkillReaction::Underway(ring, kind, id, nowMs);
    }
    SkillReaction::Ring const& GetRing() const { return ring; }

private:
    SkillReaction::Ring ring;
    SkillReaction::Bot bot;
};

#endif
