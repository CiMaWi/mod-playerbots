/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTHREATRULES_H
#define _PLAYERBOT_PVPTHREATRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "FightEnthusiasm.h"
#include "PvpCoverRules.h"
#include "PvpFlagRules.h"

// Who is a threat to a bot in the open world (WP66), without the game: an enemy player whose PvP flag is up and whom
// the bot does not want to fight. Such a player gets a reach in the bot's picture, as an aggressive creature has one.
// PvpThreat.cpp is the glue; tests/pvp-threat-selftest.cpp checks the code the server runs
namespace WorldPvp
{
// What an enemy player is to the bot: a threat it keeps away from, and whether that player may attack it now
enum class Threat : uint8_t
{
    None,
    Near,
    Attackable
};

constexpr std::array<char const*, 3> THREAT_WORDS = {"none", "near", "attackable"};
constexpr char const* Word(Threat threat) { return THREAT_WORDS[static_cast<std::size_t>(threat)]; }

// Why the bot does not want the fight
enum class ThreatWhy : uint8_t
{
    None,
    Red,         // the player is red to it
    Unwilling,   // its enthusiasm is not above its fight line
    Outnumbered  // it is above the line, but not above its start threshold with the sides as they stand
};

constexpr std::array<char const*, 4> THREAT_WHY_WORDS = {"none", "red", "unwilling", "outnumbered"};
constexpr char const* Word(ThreatWhy why) { return THREAT_WHY_WORDS[static_cast<std::size_t>(why)]; }

// The reach of a threat [E]: a flagged bot can be attacked, an unflagged one keeps its distance
constexpr float THREAT_REACH_FLAGGED_YARDS = 40.0f;
constexpr float THREAT_REACH_UNFLAGGED_YARDS = 25.0f;
// A threat lasts this long after the rule last held [E], so a value near a line does not flicker
constexpr uint32_t THREAT_HOLD_MS = 10 * 1000;
// As many as a picture holds units (AwarenessRules::PICTURE_SIZE)
constexpr std::size_t THREATS_MAX = 32;
// The look for threats (WP67a, LookForThreats): how far it reaches [E], its answer's length, and how often it searches
// for a flagged enemy while the bot's picture is out of date
constexpr float THREAT_LOOK_YARDS = 70.0f;
constexpr float THREAT_KEEP_LOOK_YARDS = 90.0f;  // one looked at already is let go only this far out [E]
constexpr std::size_t THREATS_NEAR_MAX = 8;
constexpr uint32_t THREAT_SEARCH_MS = 1000;
static_assert(THREATS_NEAR_MAX == COVER_THREATS_MAX, "every threat near the bot covers its work");

constexpr float ThreatReachYards(Threat threat)
{
    return threat == Threat::None         ? 0.0f
           : threat == Threat::Attackable ? THREAT_REACH_FLAGGED_YARDS
                                          : THREAT_REACH_UNFLAGGED_YARDS;
}

// Whether a player can be a threat to this bot at all
struct ThreatGate
{
    bool on = false;       // the switch, and the bot starts by the rules (open world, persistent)
    bool company = false;  // a person is in its group, or owns it: it goes where that person goes
    bool prohibitedZone = false;
};

constexpr bool ThreatsApply(ThreatGate const& gate) { return gate.on && !gate.company && !gate.prohibitedZone; }

// The bot's wish to fight as this rule reads it: its value, its fight line and its start threshold at even sides, both
// lower at an objective it wants to hold. As with a start, nothing lowers the threshold of a bot whose Aggression puts
// it at the scale's top
struct ThreatWish
{
    double value = 0.0;
    float line = 0.0f;
    float threshold = 0.0f;
};

inline ThreatWish WishOf(BotEnthusiasm const& bot, uint32_t nowMs, EnthusiasmValues const& values)
{
    ThreatWish wish;
    wish.value = ValueAt(bot, nowMs, values);
    wish.threshold = JoinBaseThreshold(bot.aggression, false, values);
    if (bot.atObjective && wish.threshold < values.max)
        wish.threshold -= values.joinObjective;
    wish.line = std::max(wish.threshold, static_cast<float>(EnterFloor(bot.flee, values)));
    return wish;
}

// One enemy player of the picture
struct ThreatFacts
{
    bool flagged = false;  // of the other faction, its PvP flag up, where players may fight (ShowsEnemyFlag)
    // The bot entered on it or fights it and has not left that fight: the fight's rules own it
    bool fought = false;
    Colour colour = Colour::Yellow;  // its level colour to the bot
    float heightYards = 0.0f;
};

// Whether that player is a threat by the rule, and why. `shift()`: the balance's term (BalanceJoinShift) less the
// grudge's (GrudgePoints), asked last.
// "Not above" and not "below": a bot whose line is the scale's top rests exactly there and never fights
template <typename Shift>
ThreatWhy WhyThreat(ThreatFacts const& facts, ThreatWish const& wish, Shift&& shift)
{
    if (!facts.flagged || facts.fought || facts.colour == Colour::Grey ||
        std::fabs(facts.heightYards) > REACH_HEIGHT_YARDS)
        return ThreatWhy::None;
    if (facts.colour == Colour::Red)
        return ThreatWhy::Red;
    if (wish.value <= wish.line)
        return ThreatWhy::Unwilling;
    return wish.value <= wish.threshold + shift() ? ThreatWhy::Outnumbered : ThreatWhy::None;
}

// The rule's answer for one enemy player
struct ThreatAnswer
{
    ThreatWhy why = ThreatWhy::None;  // None: no threat
    bool joins = false;               // it is none because the bot would join the fight against it
};

// WhyThreat, but for the enemy whose fight the bot would join: it attacks the bot's side and the entering check (PLAN
// 3.3) passes now. The bot wants that fight, and a keep-out would hold it off. `joins()`: asked last, also of a player
// that is `held` as a threat
template <typename Shift, typename Joins>
ThreatAnswer JudgeThreat(ThreatFacts const& facts, ThreatWish const& wish, bool held, Shift&& shift, Joins&& joins)
{
    ThreatAnswer answer;
    answer.why = WhyThreat(facts, wish, shift);
    if ((answer.why != ThreatWhy::None || held) && facts.flagged && !facts.fought && joins())
        return {ThreatWhy::None, true};
    return answer;
}

// --- The sides ---

// A living player of the picture. The bot itself is the caller's first entry
struct SidePlayer
{
    float x = 0.0f;
    float y = 0.0f;
    bool ownSide = false;
    Colour colour = Colour::Yellow;
    float healthShare = 1.0f;
};

// The local balance if the bot fought `foe` (an index): its own side near it against the enemies near it, as a start
// counts them, or near a foe that stands farther off. A foe's friends count before the bot is among them: else it
// would walk out of their reach, take them for even and come back. `level`: the bot's
inline float BalanceAgainst(std::span<SidePlayer const> players, std::size_t foe, uint32_t level,
                            EnthusiasmValues const& values)
{
    std::array<BalanceEntry, THREATS_MAX + 1> entries{};
    std::size_t count = 0;
    auto const within = [&](SidePlayer const& a, SidePlayer const& b)
    { return std::hypot(a.x - b.x, a.y - b.y) <= values.balanceYards; };
    SidePlayer const& bot = players[0];
    SidePlayer const& centre = within(bot, players[foe]) ? bot : players[foe];
    for (SidePlayer const& player : players)
        if (count < entries.size() && within(player, player.ownSide ? bot : centre))
            entries[count++] = {player.ownSide, player.colour, player.healthShare};
    return LocalBalance(std::span<BalanceEntry const>(entries.data(), count), level, values);
}

// --- The hold ---

struct HeldThreat
{
    uint64_t guid = 0;
    uint32_t sinceMs = 0;
    uint32_t trueMs = 0;  // the last picture in which the rule held
    float yards = 0.0f;   // in the last picture that showed it
    ThreatWhy why = ThreatWhy::None;
    bool shown = false;  // by the picture that is read now
    bool taken = false;  // in the look before (NearBy)
};

// Whether the look takes this threat at this distance. One it took stays a little longer: a way round planned where it
// is just out of the look would lead back into it, to and fro
inline bool NearBy(HeldThreat& threat, float yards)
{
    threat.taken = yards <= (threat.taken ? THREAT_KEEP_LOOK_YARDS : THREAT_LOOK_YARDS);
    return threat.taken;
}

// The threats of one bot, from picture to picture
struct ThreatMemo
{
    std::array<HeldThreat, THREATS_MAX> held{};
    uint8_t count = 0;
    uint32_t readMs = 0;  // the last picture's time
    CoverMemo cover;      // the work they cover (WP67b)

    HeldThreat const* Find(uint64_t guid) const
    {
        auto const end = held.begin() + count;
        auto const found =
            std::find_if(held.begin(), end, [guid](HeldThreat const& threat) { return threat.guid == guid; });
        return found == end ? nullptr : &*found;
    }
};

// Why a threat ended
enum class ThreatEnd : uint8_t
{
    None,
    Gone,       // out of the picture, or dead
    Unflagged,  // its flag went, or it is where nobody attacks it (ShowsEnemyFlag)
    Fought,     // the bot fights it
    Lapsed,     // the rule has not held, or no picture was taken, for THREAT_HOLD_MS
    Closed,     // nobody is a threat to the bot any more (ThreatsApply)
    Joins       // the bot would join a fight against it
};

// What one look did with one player
struct ThreatNote
{
    bool holds = false;
    bool began = false;
    ThreatEnd end = ThreatEnd::None;
    HeldThreat threat;  // the one that holds, began or ended
};

inline void RemoveThreat(ThreatMemo& memo, std::size_t at)
{
    memo.held[at] = memo.held[memo.count - 1];
    --memo.count;
}

// All of them end for one cause. `ended(threat, end)` is told of each
template <typename Ended>
void EndThreats(ThreatMemo& memo, ThreatEnd end, Ended&& ended)
{
    std::array<HeldThreat, THREATS_MAX> const held = memo.held;
    std::size_t const count = memo.count;
    memo.count = 0;
    for (std::size_t i = 0; i < count; ++i)
        ended(held[i], end);
}

// A new picture. After a gap as long as the hold nothing is known of the time between (ThreatFrom answered none), so a
// player that is a threat now begins as one: `sinceMs` counts one unbroken stay
template <typename Ended>
void BeginLook(ThreatMemo& memo, uint32_t nowMs, Ended&& ended)
{
    if (memo.count && nowMs - memo.readMs >= THREAT_HOLD_MS)
        EndThreats(memo, ThreatEnd::Lapsed, ended);
    memo.readMs = nowMs;
    for (std::size_t i = 0; i < memo.count; ++i)
        memo.held[i].shown = false;
}

// One player of the picture, by the rule (JudgeThreat). A threat the bot fights or would join against, or whose flag
// went, ends at once
inline ThreatNote NoteThreat(ThreatMemo& memo, uint64_t guid, ThreatFacts const& facts, ThreatAnswer const& answer,
                             float yards, uint32_t nowMs)
{
    ThreatWhy const why = answer.why;
    ThreatNote note;
    HeldThreat const* const known = memo.Find(guid);
    if (!known)
    {
        if (why == ThreatWhy::None || memo.count >= memo.held.size())
            return note;
        note.holds = note.began = true;
        note.threat = memo.held[memo.count++] = {guid, nowMs, nowMs, yards, why, true};
        return note;
    }
    std::size_t const at = static_cast<std::size_t>(known - memo.held.data());
    HeldThreat& threat = memo.held[at];
    threat.shown = true;
    threat.yards = yards;
    if (why != ThreatWhy::None)
    {
        threat.why = why;
        threat.trueMs = nowMs;
    }
    else if (!facts.flagged)
        note.end = ThreatEnd::Unflagged;
    else if (facts.fought)
        note.end = ThreatEnd::Fought;
    else if (answer.joins)
        note.end = ThreatEnd::Joins;
    else if (nowMs - threat.trueMs >= THREAT_HOLD_MS)
        note.end = ThreatEnd::Lapsed;
    note.threat = threat;
    note.holds = note.end == ThreatEnd::None;
    if (!note.holds)
        RemoveThreat(memo, at);
    return note;
}

// After the last player: the threats the picture does not show. A picture that left units out cannot say that one is
// gone, so there it lasts for the hold. `ended(threat, end)` is told of each
template <typename Ended>
void EndLook(ThreatMemo& memo, bool holdsEveryone, uint32_t nowMs, Ended&& ended)
{
    for (std::size_t i = memo.count; i-- > 0;)
    {
        HeldThreat const threat = memo.held[i];
        if (threat.shown || (!holdsEveryone && nowMs - threat.trueMs < THREAT_HOLD_MS))
            continue;
        RemoveThreat(memo, i);
        ended(threat, ThreatEnd::Gone);
    }
}

// What a player is between two pictures; a memo older than the hold says nothing
inline Threat ThreatFrom(ThreatMemo const& memo, uint64_t guid, bool ownFlag, uint32_t nowMs)
{
    if (!memo.count || nowMs - memo.readMs >= THREAT_HOLD_MS || !memo.Find(guid))
        return Threat::None;
    return ownFlag ? Threat::Attackable : Threat::Near;
}

// --- Giving the place up (WP68; PvpPlace.cpp is the glue) ---

enum class PlaceWhy : uint8_t
{
    None,
    Left,     // it left a fight by its enthusiasm, and the fight is over
    Driven,   // its flag is up and a threat has been in its picture
    Covered,  // threats have covered what it came for
    Rose      // it has risen from the dead with a threat near (WP61)
};

constexpr std::array<char const*, 5> PLACE_WHY_WORDS = {"none", "left", "driven", "covered", "rose"};
constexpr char const* Word(PlaceWhy why) { return PLACE_WHY_WORDS[static_cast<std::size_t>(why)]; }

constexpr uint32_t PLACE_DRIVEN_MS = 60 * 1000;  // [E]
// Below a bot's patience (SteeringRules::THREAT_PATIENCE_MS): judged before it would go past the threat [E]
constexpr uint32_t PLACE_COVERED_MS = 45 * 1000;
constexpr uint32_t PLACE_SHORT = 12;             // both by this much shorter under the test constraint shortgiveup
constexpr uint32_t PLACE_BOUND_MS = 600 * 1000;  // one place in this time [E]
constexpr uint32_t PLACE_LEFT_MS = 60 * 1000;    // a fight it left counts this long after the fight's end
constexpr uint32_t PLACE_LOOK_MS = 500;          // the trigger looks this often ...
constexpr uint32_t PLACE_QUIET_LOOK_MS = 2000;   // ... this often while no threat is known [E] ...
constexpr uint32_t PLACE_STAY_MS = 60 * 1000;    // ... and this long not after an answer that it stays

struct PlaceMemo
{
    // Where the fight was that the bot left
    bool fightKnown = false;
    uint32_t fightMap = 0;
    CoverPoint fight;
    uint32_t leftMs = 0;    // that fight's end; 0: none that counts
    uint32_t lookMs = 0;    // the trigger's last look; 0: none
    uint32_t stayMs = 0;    // the last answer that it stays; 0: none
    uint32_t gaveUpMs = 0;  // the last place given up; 0: none
    ClearWatch clear;       // of the leaving
};

struct PlaceFacts
{
    bool flagged = false;
    bool left = false;       // PlaceMemo::leftMs, within PLACE_LEFT_MS
    uint32_t threatMs = 0;   // the longest stay of a threat in the picture
    uint32_t coveredMs = 0;  // how long what it came for has been covered
    bool passes = false;     // it waited long enough and goes past the threats now: the clocks of its work run on
    bool shortened = false;
};

constexpr PlaceWhy WhyGivesUp(PlaceFacts const& facts)
{
    uint32_t const by = facts.shortened ? PLACE_SHORT : 1;
    if (facts.left)
        return PlaceWhy::Left;
    if (facts.flagged && facts.threatMs >= PLACE_DRIVEN_MS / by)
        return PlaceWhy::Driven;
    return !facts.passes && facts.coveredMs >= PLACE_COVERED_MS / by ? PlaceWhy::Covered : PlaceWhy::None;
}

// A bot nobody may attack goes on where it is when it has nothing to do elsewhere
constexpr bool StaysHere(bool flagged, bool elsewhere) { return !flagged && !elsewhere; }

// Whether a place may be given up now: the bound, and the time after an answer that the bot stays
constexpr bool MayGiveUp(PlaceMemo const& memo, uint32_t nowMs)
{
    return (!memo.gaveUpMs || nowMs - memo.gaveUpMs >= PLACE_BOUND_MS) &&
           (!memo.stayMs || nowMs - memo.stayMs >= PLACE_STAY_MS);
}

constexpr bool LeftFight(PlaceMemo const& memo, uint32_t nowMs)
{
    return memo.leftMs && nowMs - memo.leftMs < PLACE_LEFT_MS;
}

// Whether the trigger looks at all: a fight was left, a threat is known, or the bot's flag is up. Somebody may come for
// a flagged bot that stands and does nothing which looks round for it (a walk, a rest and a pick do)
constexpr bool WatchesPlace(bool left, bool known, bool flagged) { return left || known || flagged; }

inline bool PlaceLookDue(PlaceMemo& memo, uint32_t nowMs, bool quiet = false)
{
    if (memo.lookMs && nowMs - memo.lookMs < (quiet ? PLACE_QUIET_LOOK_MS : PLACE_LOOK_MS))
        return false;
    memo.lookMs = CoverStamp(nowMs);
    return true;
}

// The longest unbroken stay of a threat in the picture; 0: none is in it, or the picture is too old to say
inline uint32_t LongestStayMs(ThreatMemo const& memo, uint32_t nowMs)
{
    uint32_t longest = 0;
    if (nowMs - memo.readMs < THREAT_HOLD_MS)
        for (std::size_t i = 0; i < memo.count; ++i)
            longest = std::max(longest, nowMs - memo.held[i].sinceMs);
    return longest;
}

inline bool ThreatInPicture(ThreatMemo const& memo, uint32_t nowMs)
{
    return memo.count && nowMs - memo.readMs < THREAT_HOLD_MS;
}

// What a place far enough off is worth to a bot that leaves because of these threats; the higher, the better
enum class Retreat : uint8_t
{
    None,  // in a threat's reach
    Past,  // the straight way there leads into one, or deeper into it
    Near,  // a threat that stays where it is still sees the bot there
    Far
};

constexpr float RETREAT_SLACK_YARDS = 1.0f;

// How near the straight way from a to b comes to a point
inline float WayYards(CoverPoint const& a, CoverPoint const& b, CoverPoint const& point)
{
    float const dx = b.x - a.x;
    float const dy = b.y - a.y;
    float const length = dx * dx + dy * dy;
    float const along =
        length > 0.0f ? std::clamp(((point.x - a.x) * dx + (point.y - a.y) * dy) / length, 0.0f, 1.0f) : 0.0f;
    return std::hypot(a.x + along * dx - point.x, a.y + along * dy - point.y);
}

inline Retreat JudgeRetreat(Cover const& threats, CoverPoint const& bot, CoverPoint const& place, float sightYards)
{
    Retreat worst = Retreat::Far;
    for (std::size_t i = 0; i < threats.count; ++i)
    {
        CoverPoint const& threat = threats.each[i];
        float const there = std::hypot(place.x - threat.x, place.y - threat.y);
        float const now = std::hypot(bot.x - threat.x, bot.y - threat.y);
        if (there < threats.reachYards)
            return Retreat::None;
        if (WayYards(bot, place, threat) < std::min(now, threats.reachYards) - RETREAT_SLACK_YARDS)
            worst = std::min(worst, Retreat::Past);
        else if (there < sightYards)
            worst = std::min(worst, Retreat::Near);
    }
    return worst;
}

// --- The row PvpThreat (event-words.md) ---

constexpr char const* THREAT_ROW_BEGIN = "begin";
constexpr char const* THREAT_ROW_END = "end";

// The row's amount: yards (10 bits) | why (3) | the bot's own flag (1) | the end's cause (3) | seconds since the begin
constexpr int64_t ThreatAmount(HeldThreat const& threat, bool ownFlag, ThreatEnd end, uint32_t nowMs)
{
    int64_t const yards = static_cast<int64_t>(std::clamp(threat.yards, 0.0f, 1023.0f) + 0.5f);
    int64_t const seconds = end == ThreatEnd::None ? 0 : (nowMs - threat.sinceMs) / 1000;
    return std::min<int64_t>(yards, 1023) | static_cast<int64_t>(threat.why) << 10 | int64_t{ownFlag} << 13 |
           static_cast<int64_t>(end) << 14 | seconds << 17;
}
}  // namespace WorldPvp

#endif
