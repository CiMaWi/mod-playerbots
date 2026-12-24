/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GEMRULES_H
#define _PLAYERBOT_GEMRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <vector>

#include "PieceWorthRules.h"

// Which gem goes in which socket of one piece (item-use WI22c, WI.15): one rule for the factory and live bots. The
// value of a piece's gems is the piece's worth (PieceWorthRules.h, so the socket bonus counts when every socket fits)
// plus what the gems do for every meta gem worn. A meta counts in full when its condition holds; one that is off
// keeps a small share that shrinks with each gem it lacks, enough to place a meta and to lean the gems towards it,
// never enough to buy its activation at the price of a better gem. The rule picks the change of
// highest value; a changed socket must add value (the game destroys a replaced gem), a meta that is on stays on,
// unique-equipped and limit-category gems keep the core's caps. Pure and std only; the factory's adapter fills the
// inputs, tests/gem-rules-selftest.cpp checks the rule
namespace GemRules
{
constexpr std::size_t SOCKETS = PieceWorth::SOCKETS;
constexpr std::size_t COLOURS = 4;         // the core's gem counts: meta, red, yellow, blue
constexpr std::size_t CONDITION_ROWS = 5;  // SpellItemEnchantmentConditionEntry
constexpr std::uint8_t COLOUR_META = 1;    // SOCKET_COLOR_META, and a meta gem's colour mask
constexpr float SCORE_EPSILON = 0.001f;    // a change adds at least this (EnchantRules.h's role)
constexpr float DEFICIT_SPAN = 6.0f;       // a meta lacking this many gems counts nothing (the largest asks 2+2+2)
constexpr float OFF_SHARE = 0.25f;         // the most of its worth a meta that is off keeps

enum Comparator : std::uint8_t
{
    COMPARE_LESS = 2,
    COMPARE_MORE = 3,
    COMPARE_AT_LEAST = 5,
};

// One row of a meta's condition: the count of `colour` against `compareColour`'s count, or `value` without one
// (colours 1 meta .. 4 blue, 0 = unused row), as Player::EnchantmentFitsRequirements reads it
struct ConditionRow
{
    std::uint8_t colour = 0;
    std::uint8_t comparator = 0;
    std::uint8_t compareColour = 0;
    std::uint32_t value = 0;
};
using Condition = std::array<ConditionRow, CONDITION_ROWS>;
using Counts = std::array<std::uint32_t, COLOURS>;

// A gem: a candidate, or what sits in a socket (entry 0 = none)
struct Gem
{
    std::uint32_t entry = 0;
    std::uint32_t enchant = 0;
    std::uint8_t colour = 0;          // GemProperties colour mask
    float score = 0.0f;               // the gem enchant's worth to the bot (StatsWeightCalculator::CalculateEnchant)
    std::uint32_t limitCategory = 0;  // ItemLimitCategory, 0 = none
    std::uint32_t limitMax = 0;       // the category's maxCount
    bool unique = false;              // ITEM_FLAG_UNIQUE_EQUIPPABLE
    std::uint32_t conditionId = 0;    // the enchant's condition, 0 = none (a meta's activation)
    Condition condition{};
    // Arena ladder VL24, a stat with a goal over the whole set (spell penetration): what the gem has of it, what a
    // point is worth (counted in score) and how much of it the set's gems may bring; the rest is worth nothing
    float goalPoints = 0.0f;
    float goalWorth = 0.0f;
    float goalRoom = 0.0f;
    std::uint32_t held = 0;  // how many the bot holds, 0 = no limit (the factory's list); a pick uses no more (WI22d)
};

struct LimitCount
{
    std::uint32_t category = 0;
    std::uint32_t count = 0;
};

// The gems on the bot's other equipped pieces
struct Body
{
    Counts counts{};
    std::vector<LimitCount> limits;
    std::vector<std::uint32_t> uniques;  // unique-equipped gem entries
    std::vector<Gem> metas;              // gems with a condition
    float goalPoints = 0.0f;             // Gem::goalPoints together
};

// One piece: its sockets, what sits in them, and its worth's other parts
struct Piece
{
    std::array<std::uint8_t, SOCKETS> socket{};  // the template's socket colour, 0 = none
    std::array<bool, SOCKETS> prismatic{};       // the buckle's place (the first colourless one): any normal gem
    std::array<Gem, SOCKETS> gem{};
    float stats = 0.0f;  // template and permanent enchant (PieceWorth::Parts stats + enchant)
    float bonus = 0.0f;  // the socket bonus
};

// Per socket the candidate to put there (its index in the candidate list), -1 = leave as it is
struct Pick
{
    std::array<int, SOCKETS> choice{-1, -1, -1};
    float gain = 0.0f;

    bool Any() const
    {
        return std::any_of(choice.begin(), choice.end(), [](int c) { return c >= 0; });
    }
};

inline void AddColours(Counts& counts, std::uint8_t colour)
{
    for (std::size_t b = 0; b < COLOURS; ++b)
        if (colour & (1u << b))
            ++counts[b];
}

// Count a worn gem into the body
inline void Wear(Body& body, Gem const& gem)
{
    if (!gem.entry)
        return;
    AddColours(body.counts, gem.colour);
    body.goalPoints += gem.goalPoints;
    if (gem.unique)
        body.uniques.push_back(gem.entry);
    if (gem.limitCategory)
    {
        auto it = std::find_if(body.limits.begin(), body.limits.end(),
                               [&gem](LimitCount const& l) { return l.category == gem.limitCategory; });
        if (it == body.limits.end())
            body.limits.push_back({gem.limitCategory, 1});
        else
            ++it->count;
    }
    if (gem.conditionId)
        body.metas.push_back(gem);
}

// How many gems the condition still lacks on these counts; 0 = it holds (the core's activation)
inline std::uint32_t Deficit(Condition const& condition, Counts const& counts)
{
    std::uint32_t deficit = 0;
    for (ConditionRow const& row : condition)
    {
        if (!row.colour || row.colour > COLOURS || row.compareColour > COLOURS)
            continue;
        std::uint32_t const cur = counts[row.colour - 1];
        std::uint32_t const cmp = row.compareColour ? counts[row.compareColour - 1] : row.value;
        switch (row.comparator)
        {
            case COMPARE_LESS:
                deficit += cur < cmp ? 0 : cur - cmp + 1;
                break;
            case COMPARE_MORE:
                deficit += cur > cmp ? 0 : cmp - cur + 1;
                break;
            case COMPARE_AT_LEAST:
                deficit += cur >= cmp ? 0 : cmp - cur;
                break;
            default:
                break;
        }
    }
    return deficit;
}

// The share of a gem's worth it gives on these counts: 1 without a condition or when it holds
inline float Activation(Gem const& gem, Counts const& counts)
{
    if (!gem.conditionId)
        return 1.0f;
    std::uint32_t const deficit = Deficit(gem.condition, counts);
    if (!deficit)
        return 1.0f;
    return OFF_SHARE * std::max(0.0f, 1.0f - static_cast<float>(deficit) / DEFICIT_SPAN);
}

inline bool Active(Gem const& gem, Counts const& counts)
{
    return !gem.conditionId || Deficit(gem.condition, counts) == 0;
}

// The core's socket test (WorldSession::HandleSocketOpcode): meta only in a meta socket and only meta there; the
// buckle's place takes any normal gem
inline bool Fits(Piece const& piece, std::size_t i, Gem const& gem)
{
    if (piece.socket[i] == COLOUR_META)
        return gem.colour == COLOUR_META;
    if (gem.colour == COLOUR_META)
        return false;
    return piece.socket[i] != 0 || piece.prismatic[i];
}

using Gems = std::array<Gem, SOCKETS>;

inline Counts CountsWith(Body const& body, Gems const& gems)
{
    Counts counts = body.counts;
    for (Gem const& gem : gems)
        if (gem.entry)
            AddColours(counts, gem.colour);
    return counts;
}

// The piece's sockets and worth parts with these gems (PieceWorthRules.h); gemsFit as Item::GemsFitSockets
inline PieceWorth::Sockets SocketsWith(Piece const& piece, Gems const& gems)
{
    PieceWorth::Sockets sockets;
    sockets.gemsFit = true;
    for (std::size_t i = 0; i < SOCKETS; ++i)
    {
        sockets.socket[i] = piece.socket[i] != 0;
        sockets.gem[i] = gems[i].entry != 0;
        if (piece.socket[i] && (!gems[i].entry || !(gems[i].colour & piece.socket[i])))
            sockets.gemsFit = false;
    }
    return sockets;
}

// What the piece's gems count too much for the goal: the points above it that the other pieces' gems do not account for
inline float PastGoal(Gems const& gems, Body const& body)
{
    float points = body.goalPoints;
    float worth = 0.0f;
    float room = 0.0f;
    for (Gem const& gem : gems)
        if (gem.entry && gem.goalPoints > 0.0f)
        {
            points += gem.goalPoints;
            worth = gem.goalWorth;
            room = gem.goalRoom;
        }
    return worth * (std::max(points - room, 0.0f) - std::max(body.goalPoints - room, 0.0f));
}

// The value of the piece holding these gems: its worth, meta gems by their activation, plus the metas worn elsewhere
inline float ValueOf(Piece const& piece, Gems const& gems, Body const& body)
{
    Counts const counts = CountsWith(body, gems);
    PieceWorth::Parts parts;
    parts.stats = piece.stats;
    parts.bonus = piece.bonus;
    for (std::size_t i = 0; i < SOCKETS; ++i)
        if (gems[i].entry)
            parts.gems[i] = gems[i].score * Activation(gems[i], counts);
    float value = PieceWorth::ScoreOf(SocketsWith(piece, gems), parts) - PastGoal(gems, body);
    for (Gem const& meta : body.metas)
        value += meta.score * Activation(meta, counts);
    return value;
}

// The worth parts of a piece from its whole score with no gem in it (bonus counted, flat factor on every socket)
inline float StatsOf(float bareScore, Piece const& piece)
{
    PieceWorth::Counted counted;
    for (std::uint8_t colour : piece.socket)
        if (colour)
            ++counted.flatSockets;
    float const sum = bareScore > 0.0f ? bareScore / PieceWorth::FlatFactor(counted) : bareScore;
    return sum - piece.bonus;
}

// Whether the changed sockets keep the core's caps and every meta that is on stays on
inline bool Allowed(Piece const& piece, Gems const& after, std::array<bool, SOCKETS> const& changed, Body const& body)
{
    for (std::size_t i = 0; i < SOCKETS; ++i)
    {
        if (!changed[i] || !after[i].entry)
            continue;
        Gem const& gem = after[i];
        if (!Fits(piece, i, gem))
            return false;
        if (gem.unique)
        {
            if (std::find(body.uniques.begin(), body.uniques.end(), gem.entry) != body.uniques.end())
                return false;
            for (std::size_t j = 0; j < SOCKETS; ++j)
                if (j != i && after[j].entry == gem.entry)
                    return false;
        }
        if (gem.limitCategory)
        {
            std::uint32_t count = 0;
            for (LimitCount const& l : body.limits)
                if (l.category == gem.limitCategory)
                    count += l.count;
            for (Gem const& other : after)
                if (other.entry && other.limitCategory == gem.limitCategory)
                    ++count;
            if (count > gem.limitMax)
                return false;
        }
    }
    Counts const before = CountsWith(body, piece.gem);
    Counts const now = CountsWith(body, after);
    for (Gem const& meta : body.metas)
        if (Active(meta, before) && !Active(meta, now))
            return false;
    for (std::size_t i = 0; i < SOCKETS; ++i)
        if (!changed[i] && piece.gem[i].entry && Active(piece.gem[i], before) && !Active(piece.gem[i], now))
            return false;
    return true;
}

// The candidates worth trying: a gem a cap or a unique already worn rules out goes; of gems alike in colour,
// condition, caps and goal points only the best few can be the right pick (one where nothing limits it, one per socket
// where a unique or a limit may rule out another)
inline std::vector<int> Shortlist(Body const& body, std::vector<Gem> const& candidates)
{
    std::vector<int> order;
    for (int c = 0; c < static_cast<int>(candidates.size()); ++c)
    {
        Gem const& gem = candidates[c];
        if (!gem.entry)
            continue;
        if (gem.unique && std::find(body.uniques.begin(), body.uniques.end(), gem.entry) != body.uniques.end())
            continue;
        if (gem.limitCategory)
        {
            std::uint32_t worn = 0;
            for (LimitCount const& l : body.limits)
                if (l.category == gem.limitCategory)
                    worn += l.count;
            if (worn >= gem.limitMax)
                continue;
        }
        order.push_back(c);
    }
    auto const key = [&candidates](int c)
    {
        Gem const& g = candidates[c];
        return std::make_tuple(g.colour, g.limitCategory, g.unique, g.conditionId, g.goalPoints);
    };
    std::stable_sort(order.begin(), order.end(),
                     [&](int a, int b)
                     {
                         if (key(a) != key(b))
                             return key(a) < key(b);
                         if (candidates[a].score != candidates[b].score)
                             return candidates[a].score > candidates[b].score;
                         return candidates[a].entry < candidates[b].entry;
                     });
    std::vector<int> kept;
    std::size_t inGroup = 0;
    for (std::size_t n = 0; n < order.size(); ++n)
    {
        inGroup = (n > 0 && key(order[n]) == key(order[n - 1])) ? inGroup + 1 : 0;
        Gem const& gem = candidates[order[n]];
        std::size_t const room = (gem.unique || gem.limitCategory || (gem.held && gem.held < SOCKETS)) ? SOCKETS : 1;
        if (inGroup < room)
            kept.push_back(order[n]);
    }
    return kept;
}

// Whether the pick puts in a held gem more often than the bot holds it
inline bool Overdrawn(std::array<int, SOCKETS> const& choice, std::vector<Gem> const& candidates)
{
    for (int c : choice)
        if (c >= 0 && candidates[c].held &&
            static_cast<std::uint32_t>(std::count(choice.begin(), choice.end(), c)) > candidates[c].held)
            return true;
    return false;
}

// The change of highest value for one piece: the factory asks it for every piece it fills, a live bot for the piece
// it gems. Each changed socket adds at least SCORE_EPSILON, so no gem is replaced or filled for nothing
inline Pick Choose(Piece const& piece, Body const& body, std::vector<Gem> const& candidates)
{
    std::vector<int> const shortlist = Shortlist(body, candidates);
    std::array<std::vector<int>, SOCKETS> options;
    for (std::size_t i = 0; i < SOCKETS; ++i)
    {
        options[i].push_back(-1);
        if (!piece.socket[i] && !piece.prismatic[i])
            continue;
        for (int c : shortlist)
            if (Fits(piece, i, candidates[c]) && candidates[c].entry != piece.gem[i].entry)
                options[i].push_back(c);
    }

    float const base = ValueOf(piece, piece.gem, body);
    Pick best;
    float bestKey = base;
    for (int a : options[0])
        for (int b : options[1])
            for (int c : options[2])
            {
                std::array<int, SOCKETS> const choice{a, b, c};
                Gems after = piece.gem;
                std::array<bool, SOCKETS> changed{};
                int changes = 0;
                for (std::size_t i = 0; i < SOCKETS; ++i)
                    if (choice[i] >= 0)
                    {
                        after[i] = candidates[choice[i]];
                        changed[i] = true;
                        ++changes;
                    }
                if (!changes || Overdrawn(choice, candidates))
                    continue;
                float const value = ValueOf(piece, after, body);
                float const key = value - SCORE_EPSILON * static_cast<float>(changes);
                if (key <= bestKey || !Allowed(piece, after, changed, body))
                    continue;
                bestKey = key;
                best.choice = choice;
                best.gain = value - base;
            }
    return best;
}

// One piece of a set gemmed as a whole: its candidates (a piece takes no gem above its own quality) and whether its
// gems count for the others' conditions and caps (a broken piece's do not)
struct SetPiece
{
    Piece piece;
    std::vector<Gem> candidates;
    bool counted = true;
};

inline Body BodyOfOthers(std::vector<SetPiece> const& set, std::size_t except)
{
    Body body;
    for (std::size_t p = 0; p < set.size(); ++p)
        if (p != except && set[p].counted)
            for (Gem const& gem : set[p].piece.gem)
                Wear(body, gem);
    return body;
}

inline bool HasMetaSocket(Piece const& piece)
{
    return std::find(piece.socket.begin(), piece.socket.end(), COLOUR_META) != piece.socket.end();
}

// What the set's pieces are worth with their gems, each conditional gem by its condition over the set
inline float ValueOfSet(std::vector<SetPiece> const& set)
{
    float value = 0.0f;
    float goalPoints = 0.0f;  // of the pieces before: each piece answers for what it adds past the goal
    for (std::size_t p = 0; p < set.size(); ++p)
    {
        Body others;
        others.counts = BodyOfOthers(set, p).counts;
        others.goalPoints = goalPoints;
        value += ValueOf(set[p].piece, set[p].piece.gem, others);
        for (Gem const& gem : set[p].piece.gem)
            goalPoints += gem.goalPoints;
    }
    return value;
}

// Socket i of piece p with candidate c in it, when the core's caps allow it and no conditional gem goes off
inline bool Put(std::vector<SetPiece>& set, std::vector<Pick>& picks, std::size_t p, std::size_t i, int c)
{
    SetPiece& at = set[p];
    Gems after = at.piece.gem;
    after[i] = at.candidates[c];
    std::array<bool, SOCKETS> changed{};
    changed[i] = true;
    if (!Allowed(at.piece, after, changed, BodyOfOthers(set, p)))
        return false;
    at.piece.gem = after;
    picks[p].choice[i] = c;
    return true;
}

// The gems the condition lacks, put in one at a time where they cost the least worth per gem it lacked; false when
// the set cannot meet it
inline bool Complete(std::vector<SetPiece>& set, std::vector<Pick>& picks, Condition const& condition)
{
    Counts counts = BodyOfOthers(set, set.size()).counts;
    for (std::uint32_t lacks = Deficit(condition, counts); lacks; lacks = Deficit(condition, counts))
    {
        float least = 0.0f;
        std::vector<SetPiece> best;
        std::vector<Pick> bestPicks;
        for (std::size_t p = 0; p < set.size(); ++p)
        {
            if (!set[p].counted)
                continue;
            Body const others = BodyOfOthers(set, p);
            Piece const& piece = set[p].piece;
            float const now = ValueOf(piece, piece.gem, others);
            for (int c : Shortlist(others, set[p].candidates))
                for (std::size_t i = 0; i < SOCKETS; ++i)
                {
                    Gem const& gem = set[p].candidates[c];
                    if (gem.colour == COLOUR_META || !Fits(piece, i, gem))
                        continue;
                    Gems after = piece.gem;
                    after[i] = gem;
                    std::uint32_t const left = Deficit(condition, CountsWith(others, after));
                    if (left >= lacks)
                        continue;
                    float const cost = (now - ValueOf(piece, after, others)) / static_cast<float>(lacks - left);
                    if (!best.empty() && cost >= least)
                        continue;
                    std::vector<SetPiece> with = set;
                    std::vector<Pick> withPicks = picks;
                    if (!Put(with, withPicks, p, i, c))
                        continue;
                    least = cost;
                    best = std::move(with);
                    bestPicks = std::move(withPicks);
                }
        }
        if (best.empty())
            return false;
        set = std::move(best);
        picks = std::move(bestPicks);
        counts = BodyOfOthers(set, set.size()).counts;
    }
    return true;
}

// Piece by piece a meta gem stays off that lacks gems of several pieces: no single piece gains by the first of them.
// Here the set is asked as a whole: each meta gem with the gems its condition lacks, the best of them kept when the
// set is worth more with it. The changes, one pick per piece; none when every meta gem is on
inline std::vector<Pick> TurnMetaOn(std::vector<SetPiece>& set)
{
    std::vector<Pick> none(set.size());
    std::vector<Pick> picks = none;
    std::vector<SetPiece> const before = set;
    Counts const counts = BodyOfOthers(before, before.size()).counts;
    float most = ValueOfSet(before) + SCORE_EPSILON;
    for (std::size_t p = 0; p < before.size(); ++p)
        for (std::size_t i = 0; i < SOCKETS; ++i)
        {
            Piece const& piece = before[p].piece;
            if (piece.socket[i] != COLOUR_META || (piece.gem[i].entry && Active(piece.gem[i], counts)))
                continue;
            for (int c : Shortlist(BodyOfOthers(before, p), before[p].candidates))
            {
                Gem const& meta = before[p].candidates[c];
                std::vector<SetPiece> with = before;
                std::vector<Pick> withPicks = none;
                if (meta.colour != COLOUR_META || !Put(with, withPicks, p, i, c) ||
                    !Complete(with, withPicks, meta.condition))
                    continue;
                float const value = ValueOfSet(with);
                if (value <= most)
                    continue;
                most = value;
                set = std::move(with);
                picks = std::move(withPicks);
            }
        }
    return picks;
}

// The gems of a whole set, worn or stored: colours, caps and meta conditions count over the set, which holds the
// gems its pieces have now. Piece by piece: prepare(p) brings piece p up to date (its enchant, an added socket, its
// candidates), then its pick goes into the set and to apply(p, pick). The pieces with a meta socket are picked last,
// since a meta's condition counts the gems of every other piece; a meta that is still off then is turned on where that
// is worth it (TurnMetaOn, a second apply for the pieces it changes)
template <typename Prepare, typename Apply>
inline void GemSet(std::vector<SetPiece>& set, Prepare const& prepare, Apply const& apply)
{
    auto const gem = [&set, &apply](std::size_t p)
    {
        SetPiece& at = set[p];
        Pick const pick = Choose(at.piece, BodyOfOthers(set, p), at.candidates);
        for (std::size_t i = 0; i < SOCKETS; ++i)
            if (pick.choice[i] >= 0)
                at.piece.gem[i] = at.candidates[pick.choice[i]];
        apply(p, pick);
    };
    std::vector<std::size_t> metas;
    for (std::size_t p = 0; p < set.size(); ++p)
    {
        prepare(p);
        if (HasMetaSocket(set[p].piece))
            metas.push_back(p);
        else
            gem(p);
    }
    for (std::size_t p : metas)
        gem(p);
    std::vector<Pick> const more = TurnMetaOn(set);
    for (std::size_t p = 0; p < set.size(); ++p)
        if (more[p].Any())
            apply(p, more[p]);
}

// The set's gems whose condition does not hold over the set
inline std::uint32_t InactiveIn(std::vector<SetPiece> const& set)
{
    Counts const counts = BodyOfOthers(set, set.size()).counts;
    std::uint32_t inactive = 0;
    for (SetPiece const& at : set)
        for (Gem const& gem : at.piece.gem)
            inactive += gem.entry && !Active(gem, counts) ? 1 : 0;
    return inactive;
}

// What an added socket gains on the piece (item-use WI22e, PLAN 3.18.4): the buckle's or a blacksmith's socket opens
// the buckle's place (the first colourless socket, Fits) and is worth the best change the candidates make with it
// above the best change they make without it. 0 where the piece has that place already (the core overwrites it, and
// its gem with it), where all its sockets are coloured (the place would be beyond the last), or no candidate gains
inline float SocketGain(Piece const& piece, Body const& body, std::vector<Gem> const& candidates)
{
    bool const hasPlace = std::any_of(piece.prismatic.begin(), piece.prismatic.end(), [](bool open) { return open; });
    if (candidates.empty() || hasPlace)
        return 0.0f;
    std::size_t place = 0;
    while (place < SOCKETS && piece.socket[place])
        ++place;
    if (place == SOCKETS)
        return 0.0f;
    Piece opened = piece;
    opened.prismatic[place] = true;
    return std::max(Choose(opened, body, candidates).gain - Choose(piece, body, candidates).gain, 0.0f);
}
}  // namespace GemRules

#endif
