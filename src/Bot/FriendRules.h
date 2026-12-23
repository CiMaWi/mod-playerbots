/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FRIENDRULES_H
#define _PLAYERBOT_FRIENDRULES_H

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GroupPurposeRules.h"

// The friendship of two random bots (groups and guilds WS11a, WS.6, WS.14): game-free rules and the book of pairs that
// FriendMgr keeps on the world thread and writes to `playerbots_friendship`. Real players' acquaintances with bots are
// another store (AcquaintanceMgr) on another scale: a caller compares a score only with its own store's threshold.
//
// - One pair, one record: the smaller guid is `a`, never a == b. A pair belongs to both bots, so whatever removes it
// for
//   one (the cap, the fading, a deleted bot) removes it for the other too.
// - The score: points per full minute grouped (minute crossings of the stored seconds, the samples being shorter than
//   a minute) and points per purpose finished together (`done`), capped at MaxScore.
// - The fading: `score` is the state as of `lastMet`; what readers see is the effective score, falling linearly from it
//   to 0 over FadeSeconds of running time apart (rounded up, so a few seconds apart lose nothing). A meeting fades
//   first and then adds its gain. The stored seconds and goals only grow; the score is never recomputed from them,
//   since that would undo the fading. A pair apart for FadeSeconds or longer is gone: the next touch erases it, a load
//   drops its row, and a meeting after it starts a new pair. Fading is lazy, nothing sweeps the pairs.
// - The cap counts friends only: pairs whose effective score is FriendScore or more (WS.18's threshold too). A pair
//   below it lives until it fades, so a new pair can grow at all. When a pair rises to FriendScore and a bot of it then
//   has more than MaxFriends friends, the weakest of that bot's friends leaves (lowest effective score, then the one
//   met longest ago, then the higher partner guid): its record is erased, also for its other bot. The newcomer may be
//   the weakest on either side; then it alone leaves and neither bot loses another friend for it. Friends only fall
//   below the threshold by fading, so a crossing is the only moment the count can grow; a lower MaxFriends after a
//   reload applies at the bot's next crossing.
namespace FriendRules
{
constexpr uint32_t SECONDS_PER_MINUTE = 60;

struct Tuning
{
    uint32_t pointsPerGroupMinute = 1;
    uint32_t pointsPerGoal = 15;
    uint32_t maxScore = 1000;
    uint32_t friendScore = 60;
    uint32_t maxFriends = 10;
    uint32_t fadeSeconds = 1209600;
};

struct Pair
{
    uint32_t a = 0;  // the smaller guid
    uint32_t b = 0;
    uint32_t firstMet = 0;  // unix seconds of game time (lab-clock shifts both times with the frozen clock)
    uint32_t lastMet = 0;
    uint32_t groupSeconds = 0;
    uint32_t goals = 0;
    uint32_t score = 0;  // as of lastMet
};

inline uint64_t PairKey(uint32_t x, uint32_t y)
{
    return (static_cast<uint64_t>(std::min(x, y)) << 32) | std::max(x, y);
}

inline uint32_t KeyA(uint64_t key) { return static_cast<uint32_t>(key >> 32); }
inline uint32_t KeyB(uint64_t key) { return static_cast<uint32_t>(key & 0xFFFFFFFFu); }

inline uint32_t SaturatingAdd(uint32_t value, uint64_t add)
{
    return static_cast<uint32_t>(
        std::min<uint64_t>(static_cast<uint64_t>(value) + add, std::numeric_limits<uint32_t>::max()));
}

inline uint32_t Apart(uint32_t lastMet, uint32_t now) { return now > lastMet ? now - lastMet : 0; }

// Gone: apart for the whole fading length (a fading length of 0 never fades)
inline bool Expired(Pair const& pair, uint32_t now, Tuning const& tuning)
{
    return tuning.fadeSeconds && Apart(pair.lastMet, now) >= tuning.fadeSeconds;
}

inline uint32_t Effective(Pair const& pair, uint32_t now, Tuning const& tuning)
{
    if (!tuning.fadeSeconds)
        return pair.score;
    uint32_t const apart = Apart(pair.lastMet, now);
    if (apart >= tuning.fadeSeconds)
        return 0;
    uint64_t const left = static_cast<uint64_t>(pair.score) * (tuning.fadeSeconds - apart);
    return static_cast<uint32_t>((left + tuning.fadeSeconds - 1) / tuning.fadeSeconds);
}

// Full minutes that `seconds` more grouped time completes
inline uint32_t MinutesCrossed(uint32_t before, uint32_t seconds)
{
    uint64_t const after = static_cast<uint64_t>(before) + seconds;
    return static_cast<uint32_t>(after / SECONDS_PER_MINUTE - before / SECONDS_PER_MINUTE);
}

// The score of fresh tallies (the console's set)
inline uint32_t ScoreOf(uint32_t groupSeconds, uint32_t goals, Tuning const& tuning)
{
    uint64_t const score = static_cast<uint64_t>(groupSeconds / SECONDS_PER_MINUTE) * tuning.pointsPerGroupMinute +
                           static_cast<uint64_t>(goals) * tuning.pointsPerGoal;
    return static_cast<uint32_t>(std::min<uint64_t>(score, tuning.maxScore));
}

// What changed, in order: a written pair is upserted, an erased one deleted (a key can appear several times; the last
// entry decides)
struct Change
{
    uint64_t key = 0;
    bool erased = false;
};
using Changes = std::vector<Change>;

class Book
{
public:
    // A stored row at startup; false (nothing kept) when it is malformed or expired: its row is to be deleted
    bool Load(Pair const& pair, uint32_t now, Tuning const& tuning)
    {
        if (!pair.a || pair.a >= pair.b || Expired(pair, now, tuning))
            return false;
        uint64_t const key = PairKey(pair.a, pair.b);
        if (_pairs.count(key))
            return true;
        _pairs.emplace(key, pair);
        _byBot[pair.a].push_back(pair.b);
        _byBot[pair.b].push_back(pair.a);
        return true;
    }

    // Grouped time of two bots
    void Meet(uint32_t x, uint32_t y, uint32_t now, uint32_t seconds, Tuning const& tuning, Changes& changes)
    {
        Pair* pair = Touch(x, y, now, tuning, changes);
        if (!pair)
            return;
        bool const wasFriend = pair->score >= tuning.friendScore;
        uint64_t const gain =
            static_cast<uint64_t>(MinutesCrossed(pair->groupSeconds, seconds)) * tuning.pointsPerGroupMinute;
        pair->groupSeconds = SaturatingAdd(pair->groupSeconds, seconds);
        Raise(*pair, gain, wasFriend, now, tuning, changes);
    }

    // A purpose finished together (`done`)
    void Goal(uint32_t x, uint32_t y, uint32_t now, Tuning const& tuning, Changes& changes)
    {
        Pair* pair = Touch(x, y, now, tuning, changes);
        if (!pair)
            return;
        bool const wasFriend = pair->score >= tuning.friendScore;
        pair->goals = SaturatingAdd(pair->goals, 1);
        Raise(*pair, tuning.pointsPerGoal, wasFriend, now, tuning, changes);
    }

    // Two bots that were friends before they set out (BotCircleRules.h): met now, with twice the friend score at least;
    // the tallies stay, they count what the two did together
    void Befriend(uint32_t x, uint32_t y, uint32_t now, Tuning const& tuning, Changes& changes)
    {
        Pair* pair = Touch(x, y, now, tuning, changes);
        if (!pair)
            return;
        bool const wasFriend = pair->score >= tuning.friendScore;
        uint64_t const start = static_cast<uint64_t>(tuning.friendScore) * 2;
        Raise(*pair, start > pair->score ? start - pair->score : 0, wasFriend, now, tuning, changes);
    }

    // The console: the pair's grouped minutes replaced, met now, its score from the rules; 0 minutes erases the pair
    void Set(uint32_t x, uint32_t y, uint32_t now, uint32_t minutes, Tuning const& tuning, Changes& changes)
    {
        if (x == y || !x || !y)
            return;
        if (!minutes)
        {
            Erase(PairKey(x, y), changes);
            return;
        }
        Pair* pair = Touch(x, y, now, tuning, changes);
        bool const wasFriend = pair->score >= tuning.friendScore;
        pair->groupSeconds = SaturatingAdd(0, static_cast<uint64_t>(minutes) * SECONDS_PER_MINUTE);
        pair->score = ScoreOf(pair->groupSeconds, pair->goals, tuning);
        Raise(*pair, 0, wasFriend, now, tuning, changes);
    }

    // A deleted bot (memory only: the stores delete its rows by column); the keys of its pairs
    std::vector<uint64_t> Forget(uint32_t bot)
    {
        std::vector<uint64_t> keys;
        auto const it = _byBot.find(bot);
        if (it == _byBot.end())
            return keys;
        std::vector<uint32_t> const partners = it->second;
        Changes ignored;
        for (uint32_t const partner : partners)
        {
            keys.push_back(PairKey(bot, partner));
            Erase(keys.back(), ignored);
        }
        return keys;
    }

    Pair const* Find(uint32_t x, uint32_t y) const
    {
        auto const it = _pairs.find(PairKey(x, y));
        return it == _pairs.end() ? nullptr : &it->second;
    }

    Pair const* FindKey(uint64_t key) const
    {
        auto const it = _pairs.find(key);
        return it == _pairs.end() ? nullptr : &it->second;
    }

    // The bot's pairs that have not expired, (partner, effective score), strongest first
    std::vector<std::pair<uint32_t, uint32_t>> FriendsOf(uint32_t bot, uint32_t now, Tuning const& tuning) const
    {
        std::vector<std::pair<uint32_t, uint32_t>> list;
        auto const it = _byBot.find(bot);
        if (it == _byBot.end())
            return list;
        std::vector<std::pair<Pair const*, uint32_t>> ranked;
        for (uint32_t const partner : it->second)
            if (Pair const* pair = Find(bot, partner); pair && !Expired(*pair, now, tuning))
                ranked.emplace_back(pair, Effective(*pair, now, tuning));
        std::sort(ranked.begin(), ranked.end(), [bot](auto const& l, auto const& r) { return Stronger(l, r, bot); });
        list.reserve(ranked.size());
        for (auto const& [pair, score] : ranked)
            list.emplace_back(Other(*pair, bot), score);
        return list;
    }

    // Pairs at or above the friend score
    uint32_t FriendCount(uint32_t bot, uint32_t now, Tuning const& tuning) const
    {
        uint32_t count = 0;
        for (auto const& [partner, score] : FriendsOf(bot, now, tuning))
            if (score >= tuning.friendScore)
                ++count;
        return count;
    }

    size_t Size() const { return _pairs.size(); }
    size_t Bots() const { return _byBot.size(); }
    std::unordered_map<uint64_t, Pair> const& Pairs() const { return _pairs; }
    std::unordered_map<uint32_t, std::vector<uint32_t>> const& ByBot() const { return _byBot; }

private:
    static uint32_t Other(Pair const& pair, uint32_t bot) { return pair.a == bot ? pair.b : pair.a; }

    // Stronger first: higher effective score, then met later, then the lower partner guid
    static bool Stronger(std::pair<Pair const*, uint32_t> const& l, std::pair<Pair const*, uint32_t> const& r,
                         uint32_t bot)
    {
        if (l.second != r.second)
            return l.second > r.second;
        if (l.first->lastMet != r.first->lastMet)
            return l.first->lastMet > r.first->lastMet;
        return Other(*l.first, bot) < Other(*r.first, bot);
    }

    // The pair faded to now (a new one when none or expired); the caller adds its gain
    Pair* Touch(uint32_t x, uint32_t y, uint32_t now, Tuning const& tuning, Changes& changes)
    {
        if (x == y || !x || !y)
            return nullptr;
        uint64_t const key = PairKey(x, y);
        auto it = _pairs.find(key);
        if (it != _pairs.end() && Expired(it->second, now, tuning))
        {
            Erase(key, changes);
            it = _pairs.end();
        }
        if (it == _pairs.end())
        {
            Pair pair;
            pair.a = KeyA(key);
            pair.b = KeyB(key);
            pair.firstMet = now;
            pair.lastMet = now;
            it = _pairs.emplace(key, pair).first;
            _byBot[pair.a].push_back(pair.b);
            _byBot[pair.b].push_back(pair.a);
        }
        Pair& pair = it->second;
        pair.score = Effective(pair, now, tuning);
        return &pair;
    }

    void Raise(Pair& pair, uint64_t gain, bool wasFriend, uint32_t now, Tuning const& tuning, Changes& changes)
    {
        pair.score =
            static_cast<uint32_t>(std::min<uint64_t>(static_cast<uint64_t>(pair.score) + gain, tuning.maxScore));
        pair.lastMet = std::max(pair.lastMet, now);
        uint64_t const key = PairKey(pair.a, pair.b);
        uint32_t const a = pair.a;
        uint32_t const b = pair.b;
        // `pair` may be erased below: only the copies are used from here
        changes.push_back({key, false});
        if (wasFriend || pair.score < tuning.friendScore)
            return;

        // The crossing pair is weighed on both sides first: when it is the weakest over the cap of either bot, it
        // leaves alone and neither bot loses another friend for it
        std::vector<uint64_t> gone;
        std::vector<uint64_t> const overA = Over(a, now, tuning, gone);
        std::vector<uint64_t> const overB = Over(b, now, tuning, gone);
        bool const newcomerLeaves = std::find(overA.begin(), overA.end(), key) != overA.end() ||
                                    std::find(overB.begin(), overB.end(), key) != overB.end();
        if (newcomerLeaves)
            gone.push_back(key);
        else
        {
            gone.insert(gone.end(), overA.begin(), overA.end());
            gone.insert(gone.end(), overB.begin(), overB.end());
        }
        for (uint64_t const leaving : gone)
            Erase(leaving, changes);
    }

    // The bot's friends beyond the cap, weakest last in rank; its expired pairs are added to `expired`
    std::vector<uint64_t> Over(uint32_t bot, uint32_t now, Tuning const& tuning, std::vector<uint64_t>& expired) const
    {
        std::vector<uint64_t> over;
        auto const it = _byBot.find(bot);
        if (it == _byBot.end())
            return over;
        std::vector<std::pair<Pair const*, uint32_t>> friends;
        for (uint32_t const partner : it->second)
        {
            Pair const* pair = Find(bot, partner);
            if (!pair)
                continue;
            if (Expired(*pair, now, tuning))
                expired.push_back(PairKey(bot, partner));
            else if (uint32_t const score = Effective(*pair, now, tuning); score >= tuning.friendScore)
                friends.emplace_back(pair, score);
        }
        if (friends.size() <= tuning.maxFriends)
            return over;
        std::sort(friends.begin(), friends.end(), [bot](auto const& l, auto const& r) { return Stronger(l, r, bot); });
        for (size_t i = tuning.maxFriends; i < friends.size(); ++i)
            over.push_back(PairKey(friends[i].first->a, friends[i].first->b));
        return over;
    }

    void Erase(uint64_t key, Changes& changes)
    {
        if (!_pairs.erase(key))
            return;
        Unlink(KeyA(key), KeyB(key));
        Unlink(KeyB(key), KeyA(key));
        changes.push_back({key, true});
    }

    void Unlink(uint32_t bot, uint32_t partner)
    {
        auto const it = _byBot.find(bot);
        if (it == _byBot.end())
            return;
        std::erase(it->second, partner);
        if (it->second.empty())
            _byBot.erase(it);
    }

    std::unordered_map<uint64_t, Pair> _pairs;
    std::unordered_map<uint32_t, std::vector<uint32_t>> _byBot;
};

// `friends check <bot> <expr>`: pairs=N seconds=S goals=G, each optional, at least one
struct CheckWants
{
    std::optional<uint32_t> pairs;
    std::optional<uint32_t> seconds;
    std::optional<uint32_t> goals;
};

inline bool ParseCheck(std::string_view text, CheckWants& wants)
{
    std::vector<std::string_view> const words = GroupPurposeRules::Words(text);
    if (words.empty())
        return false;
    for (std::string_view const word : words)
    {
        size_t const eq = word.find('=');
        if (eq == std::string_view::npos)
            return false;
        std::string_view const name = word.substr(0, eq);
        uint32_t value = 0;
        if (!GroupPurposeRules::ParseUint(word.substr(eq + 1), value))
            return false;
        if (name == "pairs")
            wants.pairs = value;
        else if (name == "seconds")
            wants.seconds = value;
        else if (name == "goals")
            wants.goals = value;
        else
            return false;
    }
    return true;
}

// The mismatches of a bot's pairs against the wants (empty: ok); seconds match within the tolerance either side
inline std::string CheckGaps(CheckWants const& wants, std::vector<Pair const*> const& pairs, uint32_t tolerance)
{
    std::string gaps;
    auto const add = [&gaps](std::string const& gap) { gaps += (gaps.empty() ? "" : ", ") + gap; };
    if (wants.pairs && pairs.size() != *wants.pairs)
        add("pairs " + std::to_string(pairs.size()) + " not " + std::to_string(*wants.pairs));
    for (Pair const* pair : pairs)
    {
        std::string const which = std::to_string(pair->a) + "-" + std::to_string(pair->b);
        if (wants.seconds)
        {
            uint32_t const have = pair->groupSeconds;
            uint32_t const diff = have > *wants.seconds ? have - *wants.seconds : *wants.seconds - have;
            if (diff > tolerance)
                add("pair " + which + " seconds " + std::to_string(have) + " not " + std::to_string(*wants.seconds) +
                    " +-" + std::to_string(tolerance));
        }
        if (wants.goals && pair->goals != *wants.goals)
            add("pair " + which + " goals " + std::to_string(pair->goals) + " not " + std::to_string(*wants.goals));
    }
    return gaps;
}

// What the planner's workers and the assembly manager read (WS11b): per bot its pairs that had not faded out at the
// publish, (partner, effective score at the publish), strongest first. Scores below the friend score are included,
// as FriendsOf gives them: a reader applies its threshold. A copy of the book, immutable once published; between
// publishes it lags the book
struct FriendView
{
    std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> byBot;
    uint32_t takenAt = 0;   // game time of the publish
    uint64_t sequence = 0;  // the publish's number, from 1 (0: nothing published yet)

    // The bot's pairs, empty when it has none
    std::vector<std::pair<uint32_t, uint32_t>> const& Of(uint32_t bot) const
    {
        static std::vector<std::pair<uint32_t, uint32_t>> const none;
        auto const it = byBot.find(bot);
        return it == byBot.end() ? none : it->second;
    }
};

// O(all pairs): the view of the book now; a bot whose pairs all faded out is not listed
inline FriendView BuildView(Book const& book, uint32_t now, Tuning const& tuning)
{
    FriendView view;
    view.takenAt = now;
    view.byBot.reserve(book.Bots());
    for (auto const& entry : book.ByBot())
    {
        std::vector<std::pair<uint32_t, uint32_t>> list = book.FriendsOf(entry.first, now, tuning);
        if (!list.empty())
            view.byBot.emplace(entry.first, std::move(list));
    }
    return view;
}
}  // namespace FriendRules

#endif
