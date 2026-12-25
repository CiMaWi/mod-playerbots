/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDPERSONRULES_H
#define _PLAYERBOT_GUILDPERSONRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "GuildRules.h"

// How a bot answers who asks it into a person's guild, whom that guild's bots invite, and whether a bots' guild takes a
// person who asks to join. Game-free and without chance: joining is about knowing the person, on the groups'
// acquaintance scale. Reserved and open bots answer alike, so the facts hold neither.
namespace GuildRules
{
// Sociability (-1..+1) from which a guildless bot says yes to a complete stranger
constexpr float PERSON_VERY_SOCIABLE = 0.6f;
// What a bot in a guild wants on top of "knows well": full Loyalty, and each friend in that guild
constexpr float PERSON_LOYALTY_SCORE = 200.0f;
constexpr float PERSON_FRIEND_SCORE = 100.0f;

struct PersonAsk
{
    uint32_t score = 0;  // the bot's acquaintance with the person
    // The scale's two marks; unfilled, nobody counts as known
    uint32_t knowScore = NEVER;
    uint32_t knowWellScore = NEVER;
    float sociability = 0.0f;  // -1..+1
    float loyalty = 0.0f;      // -1..+1
    bool guilded = false;      // in a guild other than the person's, its own to lead or not
    uint32_t friendsHere = 0;  // friends in that guild
    // Changes no threshold: a leader's yes means it hands over first (MustHandOver)
    Rank rank = Rank::Member;
};

// Join, or the one term that says no
enum class PersonAnswer : uint8_t
{
    Join,
    Stranger,
    NotClose,
    Loyal,
    Friends,
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(PersonAnswer::Count)> PERSON_ANSWER_WORDS = {
    "join", "stranger", "not_close", "loyal", "friends"};

inline char const* PersonAnswerWord(PersonAnswer answer)
{
    std::size_t const index = static_cast<std::size_t>(answer);
    return index < PERSON_ANSWER_WORDS.size() ? PERSON_ANSWER_WORDS[index] : "stranger";
}

inline PersonAnswer AnswerPerson(PersonAsk const& ask)
{
    bool const knows = ask.score >= ask.knowScore;
    if (!ask.guilded)
        return knows || ask.sociability >= PERSON_VERY_SOCIABLE ? PersonAnswer::Join : PersonAnswer::Stranger;

    if (!knows)
        return PersonAnswer::Stranger;
    if (ask.score < ask.knowWellScore)
        return PersonAnswer::NotClose;

    float const beyond = static_cast<float>(ask.score - ask.knowWellScore);
    float const loyalty = PERSON_LOYALTY_SCORE * std::max(ask.loyalty, 0.0f);
    if (beyond < loyalty)
        return PersonAnswer::Loyal;
    if (beyond < loyalty + PERSON_FRIEND_SCORE * static_cast<float>(ask.friendsHere))
        return PersonAnswer::Friends;
    return PersonAnswer::Join;
}

// The guild's own worth rule for a person: friends inside and the levels near it count, no drive, role or craft. It
// sets no level or distance limit, and above the target each member costs more until only friends pass
inline bool TakesPerson(GuildFacts const& guild, uint32_t friendsInside)
{
    CandidateFacts person;
    person.friendsInside = friendsInside;
    return GuildWants(WorthToGuild(guild, person));
}

// ---- The bots' own inviting into a person's guild

// They bring in nobody from this size on; the person can
constexpr uint32_t PERSON_GUILD_MEMBERS = 60;

inline bool BotsBringMore(uint32_t members, uint32_t limit = PERSON_GUILD_MEMBERS) { return members < limit; }

// MayAsk for a member whose rank the person gave the right to invite: the ladder of the bots' guilds does not count,
// and a reserved bot is asked like an open one
inline AskVerdict MayAskForPerson(AskFacts facts)
{
    facts.inviter = Rank::Leader;
    facts.open = true;
    return MayAsk(facts);
}

// The index of the one to invite among those MayAskForPerson lets through. Such a guild has no aim to weigh a bot by:
// any of the nearest source, by the caller's roll
inline std::optional<std::size_t> PickForPerson(std::vector<InviteCandidate> const& candidates, uint32_t roll)
{
    std::vector<std::size_t> nearest;
    for (std::size_t i = 0; i < candidates.size(); ++i)
    {
        if (!nearest.empty() && candidates[i].source < candidates[nearest.front()].source)
            nearest.clear();
        if (nearest.empty() || candidates[i].source == candidates[nearest.front()].source)
            nearest.push_back(i);
    }
    return nearest.empty() ? std::nullopt : std::optional<std::size_t>(nearest[roll % nearest.size()]);
}

// What a person's ask in conversation for one guild with the bot comes to: the two are in one, the bot comes into the
// person's, the bot's invites the person, or the one term that says no
enum class PersonGuild : uint8_t
{
    Together,
    BotJoins,
    PersonJoins,
    NoGuild,   // neither has a guild the other could join
    NoRight,   // the person may not invite into its guild
    Stays,     // the bot is in another person's guild
    Stranger,  // AnswerPerson's terms
    NotClose,
    Loyal,
    Friends,
    NotTaken,    // TakesPerson says no
    AskOfficer,  // another member would have to invite the person
    CannotNow,   // the core would refuse
    Count
};
constexpr std::array<char const*, static_cast<std::size_t>(PersonGuild::Count)> PERSON_GUILD_WORDS = {
    "together",  "join",  "invite",  "no_guild",  "no_right",    "stays",     "stranger",
    "not_close", "loyal", "friends", "not_taken", "ask_officer", "cannot_now"};

constexpr char const* PersonGuildWord(PersonGuild end)
{
    std::size_t const index = static_cast<std::size_t>(end);
    return index < PERSON_GUILD_WORDS.size() ? PERSON_GUILD_WORDS[index] : "cannot_now";
}

constexpr bool Refuses(PersonGuild end) { return end >= PersonGuild::NoGuild; }

constexpr PersonGuild PersonGuildOf(PersonAnswer answer)
{
    switch (answer)
    {
        case PersonAnswer::Join:
            return PersonGuild::BotJoins;
        case PersonAnswer::NotClose:
            return PersonGuild::NotClose;
        case PersonAnswer::Loyal:
            return PersonGuild::Loyal;
        case PersonAnswer::Friends:
            return PersonGuild::Friends;
        default:
            return PersonGuild::Stranger;
    }
}
}  // namespace GuildRules

#endif
