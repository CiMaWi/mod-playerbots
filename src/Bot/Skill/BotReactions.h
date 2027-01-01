/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BOTREACTIONS_H
#define PLAYERBOTS_BOTREACTIONS_H

#include "Define.h"
#include "HoldEnd.h"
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

    // The trouble of the key, one without a visible start, stood again from its StartMs on, so an event before is over
    void Anew(SkillReaction::Key const& key) { SkillReaction::Anew(ring, key); }
    // The bot's reaction to the key alone, for who needs its length and no event
    uint32 DrawMs(SkillReaction::Key const& key) const;
    // From a hold's end to the bot's first press (HoldEnd.h)
    uint32 HandsMs(SkillReaction::Key const& key, HoldEnd::Kind kind) const;

    uint32 NextDue(uint32 nowMs) const { return SkillReaction::NextDue(ring, nowMs); }
    bool KickWaits(uint32 nowMs) const { return SkillReaction::KickWaits(ring, nowMs); }
    SkillReaction::Event* DueEvent(SkillReaction::Kind kind, uint32 nowMs)
    {
        return SkillReaction::DueEvent(ring, kind, nowMs);
    }
    SkillReaction::Event* Latest(SkillReaction::Kind kind, uint64 unit)
    {
        return SkillReaction::Latest(ring, kind, unit);
    }
    SkillReaction::Event* LatePick(uint32 nowMs, uint64 unit) { return SkillReaction::LatePick(ring, nowMs, unit); }
    void PressAt(SkillReaction::Kind kind, uint64 unit) { SkillReaction::PressAt(ring, kind, unit); }
    SkillReaction::Event* Underway(SkillReaction::Kind kind, uint32 id, uint32 nowMs)
    {
        return SkillReaction::Underway(ring, kind, id, nowMs);
    }
    SkillReaction::Ring const& GetRing() const { return ring; }

    // What the units round the bot read or note, on the thread of the map they share.
    // The last hit that took the bot's health through a band's edge (BotEvents::CrossesHealthBand); 0 for none
    void NoteFall(uint32 nowMs) { fallMs = nowMs; }
    uint32 FallMs() const { return fallMs; }
    // The types (bits of DispelType) the bot looks for on its friends with a spell it knows (PartyMemberToDispel)
    void NoteDispels(uint32 typeMask) { dispels |= typeMask; }
    uint32 Dispels() const { return dispels; }
    // A friend has a new aura the bot can remove (BotEvents::AllyAura), to be looked at in the bot's next check
    void NoteFriendAura() { friendAura = true; }
    bool FriendAura() const { return friendAura; }
    // Whether the action the skill multiplier let through last answers an event: then it has paid its reaction and
    // does not hesitate (Pace.h). Cleared by who asks the multipliers, before it does
    void NoteAnswer(bool answers) { answer = answers; }
    bool Answers() const { return answer; }
    // Something the bot did not foresee happened (BotEvents::SURPRISE), and it looks at it lookMs later: the first one
    // since its last check
    void NoteSurprise(uint32 nowMs, uint32 lookMs)
    {
        if (surpriseMs)
            return;

        surpriseMs = nowMs;
        surpriseLookMs = lookMs;
    }
    // The start of what the bot sees for the first time in this check and nothing dates
    uint32 FirstLook(uint32 nowMs) const { return SkillReaction::FirstLook(surpriseMs, surpriseLookMs, nowMs); }
    // The bot has looked at what had come up: its check is over
    void Looked()
    {
        friendAura = false;
        surpriseMs = 0;
    }

private:
    SkillReaction::Ring ring;
    SkillReaction::Bot bot;
    uint32 fallMs = 0;
    uint32 dispels = 0;
    bool friendAura = false;
    bool answer = false;
    uint32 surpriseMs = 0;  // 0 for none
    uint32 surpriseLookMs = 0;
};

#endif
