/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of the friendship of two bots (src/Bot/FriendRules.h, groups and guilds WS11a). The invariants,
// checked after every operation: one record per unordered pair (a < b, never a == b) and each pair indexed under both
// bots; no bot has more friends than the cap; the effective score never rises without a meeting and is 0 after the
// fading length. Cases: minute crossings, goals, a bot with more friends than the cap (the weakest leaves, for both of
// its bots; a newcomer below the friend score is not evicted), a pair not met for the fading length, the same pair
// asked from both sides, a deleted bot, the console's set and the check grammar. The view (WS11b): it equals each bot's
// FriendsOf at its publish (scores below the friend score included), a held view stays as it was, and a forgotten bot
// is in no view after the next build.

#include <iostream>
#include <string>

#include "FriendRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

using namespace FriendRules;

Tuning Small()
{
    Tuning tuning;
    tuning.pointsPerGroupMinute = 1;
    tuning.pointsPerGoal = 15;
    tuning.maxScore = 1000;
    tuning.friendScore = 10;
    tuning.maxFriends = 2;
    tuning.fadeSeconds = 1000;
    return tuning;
}

bool Erased(Changes const& changes, uint64_t key)
{
    bool erased = false;
    for (Change const& change : changes)
        if (change.key == key)
            erased = change.erased;
    return erased;
}

void Invariants(Book const& book, uint32_t now, Tuning const& tuning, std::string const& when)
{
    bool ok = true;
    for (auto const& [key, pair] : book.Pairs())
    {
        ok = ok && pair.a && pair.a < pair.b && key == PairKey(pair.a, pair.b) && key == PairKey(pair.b, pair.a);
        auto const a = book.ByBot().find(pair.a);
        auto const b = book.ByBot().find(pair.b);
        ok = ok && a != book.ByBot().end() && b != book.ByBot().end() &&
             std::count(a->second.begin(), a->second.end(), pair.b) == 1 &&
             std::count(b->second.begin(), b->second.end(), pair.a) == 1;
    }
    size_t links = 0;
    for (auto const& [bot, partners] : book.ByBot())
    {
        links += partners.size();
        ok = ok && !partners.empty() && book.FriendCount(bot, now, tuning) <= tuning.maxFriends;
        for (uint32_t const partner : partners)
            ok = ok && book.Find(bot, partner);
    }
    ok = ok && links == 2 * book.Size();
    Check(ok, "invariants " + when);
}

void Scores()
{
    Tuning const tuning = Small();
    Book book;
    Changes changes;
    // Samples of 10 s: a minute's point at each crossing, none in between
    for (uint32_t t = 1; t <= 6; ++t)
        book.Meet(5, 3, 1000 + 10 * t, 10, tuning, changes);
    Pair const* pair = book.Find(3, 5);
    Check(pair && pair->a == 3 && pair->b == 5 && pair->groupSeconds == 60 && pair->score == 1,
          "six samples of 10 s: 60 s, one point");
    Check(pair && pair->firstMet == 1010 && pair->lastMet == 1060, "first and last met");
    Check(book.Find(5, 3) == pair, "the same pair asked from both sides");
    Check(MinutesCrossed(55, 10) == 1 && MinutesCrossed(0, 59) == 0 && MinutesCrossed(50, 130) == 3,
          "minute crossings");
    book.Meet(3, 5, 1070, 25, tuning, changes);
    Check(book.Find(3, 5)->groupSeconds == 85 && book.Find(3, 5)->score == 1, "the remainder counts later");
    book.Goal(5, 3, 1080, tuning, changes);
    Check(book.Find(3, 5)->goals == 1 && book.Find(3, 5)->score == 16, "a goal adds its points");
    book.Meet(3, 3, 1090, 60, tuning, changes);
    Check(!book.Find(3, 3) && book.Size() == 1, "no pair with itself");
    Tuning capped = tuning;
    capped.maxScore = 20;
    book.Goal(3, 5, 1090, capped, changes);
    Check(book.Find(3, 5)->score == 20, "the score is capped");
    Invariants(book, 1090, tuning, "after scores");
}

void Fading()
{
    Tuning const tuning = Small();
    Book book;
    Changes changes;
    book.Set(1, 2, 0, 400, tuning, changes);
    Check(book.Find(1, 2)->score == 400, "set: score from the minutes");
    // A few seconds apart lose nothing; the effective score never rises while apart and is 0 at the fading length
    Pair const pair = *book.Find(1, 2);
    Check(Effective(pair, 2, tuning) == 400, "two seconds apart lose nothing");
    uint32_t last = Effective(pair, 0, tuning);
    bool falls = true;
    for (uint32_t t = 0; t <= 1100; t += 7)
    {
        uint32_t const score = Effective(pair, t, tuning);
        falls = falls && score <= last;
        last = score;
    }
    Check(falls, "the effective score never rises while apart");
    Check(Effective(pair, 500, tuning) == 200, "half the fading length: half the score");
    Check(Effective(pair, 999, tuning) >= 1 && Effective(pair, 1000, tuning) == 0 && Expired(pair, 1000, tuning),
          "0 at the fading length");
    Pair future = pair;
    future.lastMet = 50;
    Check(Effective(future, 10, tuning) == 400, "a clock behind the last meeting does not underflow");

    // A meeting fades first, then adds
    book.Meet(1, 2, 500, 60, tuning, changes);
    Check(book.Find(1, 2)->score == 201 && book.Find(1, 2)->lastMet == 500, "a meeting fades first, then adds");

    // A pair not met for the fading length is gone: the next meeting starts a new one, a load drops it
    changes.clear();
    book.Meet(2, 1, 1500, 10, tuning, changes);
    Pair const* fresh = book.Find(1, 2);
    Check(fresh && fresh->firstMet == 1500 && fresh->groupSeconds == 10 && fresh->score == 0 && fresh->goals == 0,
          "an expired pair met again starts new");
    Check(changes.size() == 2 && changes[0].erased && !changes[1].erased, "its old row deleted, the new one written");
    Book loaded;
    Pair old = *fresh;
    Check(!loaded.Load(old, 1500 + 1000, tuning) && loaded.Size() == 0, "a load drops an expired row");
    Check(loaded.Load(old, 1600, tuning) && loaded.Size() == 1, "a load keeps a live row");
    Pair wrong = old;
    std::swap(wrong.a, wrong.b);
    Check(!loaded.Load(wrong, 1600, tuning), "a load drops a row with a > b");
    Invariants(book, 1500, tuning, "after fading");
}

void Cap()
{
    Tuning const tuning = Small();  // friend at 10, two friends at most
    Book book;
    Changes changes;
    // Bot 1 befriends 2 and 3 (two friends, the cap)
    book.Set(1, 2, 100, 30, tuning, changes);
    book.Set(1, 3, 100, 20, tuning, changes);
    Check(book.FriendCount(1, 100, tuning) == 2, "two friends");
    // Pairs below the friend score do not count: 1 meets 4 and 5 and keeps them
    book.Set(1, 4, 100, 5, tuning, changes);
    book.Set(1, 5, 100, 9, tuning, changes);
    Check(book.Size() == 4 && book.FriendCount(1, 100, tuning) == 2,
          "pairs below the friend score live beside the cap");
    Invariants(book, 100, tuning, "below the cap");

    // 1 and 5 finish a goal: 5 rises to 24, three friends; the weakest (1-3 at 20) leaves
    changes.clear();
    book.Goal(5, 1, 110, tuning, changes);
    Check(book.Find(1, 5) && !book.Find(1, 3), "over the cap the weakest friend leaves");
    Check(Erased(changes, PairKey(1, 3)) && !Erased(changes, PairKey(1, 5)), "the leaver's row is deleted");
    Check(book.FriendsOf(3, 110, tuning).empty(), "the leaver is gone for its other bot too");
    Invariants(book, 110, tuning, "after the weakest left");

    // A newcomer that is itself the weakest leaves at once
    changes.clear();
    book.Set(1, 6, 110, 10, tuning, changes);
    Check(!book.Find(1, 6) && Erased(changes, PairKey(1, 6)), "the newcomer that is weakest leaves");
    Check(book.Find(1, 2) && book.Find(1, 5) && book.Find(1, 4), "the stronger friends and the acquaintance stay");

    // A friend cap reached on the other bot's side: 7 has two strong friends, 1 becomes its weakest third
    book.Set(7, 8, 110, 500, tuning, changes);
    book.Set(7, 9, 110, 500, tuning, changes);
    changes.clear();
    book.Set(1, 7, 110, 50, tuning, changes);
    Check(!book.Find(1, 7) && Erased(changes, PairKey(1, 7)), "the cap of the other bot evicts the pair");
    Check(book.Find(1, 2) && book.Find(1, 5) && book.FriendCount(1, 110, tuning) == 2 &&
              book.FriendCount(7, 110, tuning) == 2,
          "neither bot loses another friend for a newcomer that leaves");
    Invariants(book, 110, tuning, "after the other side's cap");

    // Many crossings for one bot: never more than the cap
    for (uint32_t partner = 20; partner < 40; ++partner)
        book.Set(10, partner, 120 + partner, 10 + partner, tuning, changes);
    Check(book.FriendCount(10, 160, tuning) == 2, "twenty crossings keep two friends");
    std::vector<std::pair<uint32_t, uint32_t>> const list = book.FriendsOf(10, 160, tuning);
    Check(list.size() == 2 && list[0].first == 39 && list[1].first == 38, "the strongest stay, strongest first");
    Invariants(book, 160, tuning, "after twenty crossings");

    // A deleted bot leaves no pair
    std::vector<uint64_t> const keys = book.Forget(1);
    Check(keys.size() == 3 && !book.Find(1, 2) && !book.Find(1, 4) && !book.Find(1, 5) &&
              book.FriendsOf(2, 160, tuning).empty() && book.FriendsOf(1, 160, tuning).empty(),
          "a deleted bot leaves no pair");
    Invariants(book, 160, tuning, "after a delete");

    // Set 0 minutes erases the pair
    changes.clear();
    book.Set(39, 10, 170, 0, tuning, changes);
    Check(!book.Find(10, 39) && Erased(changes, PairKey(10, 39)), "set 0 erases the pair");
}

// Who was a friend before they set out: twice the friend score, never less than the pair has, within the cap
void Befriended()
{
    Tuning tuning = Small();
    tuning.pointsPerGroupMinute = 0;  // no hidden way through the minutes
    Book book;
    Changes changes;
    book.Befriend(2, 1, 100, tuning, changes);
    Pair const* pair = book.Find(1, 2);
    Check(pair && pair->score == 20 && pair->firstMet == 100 && pair->lastMet == 100 && !pair->groupSeconds &&
              !pair->goals && changes.size() == 1 && !Erased(changes, PairKey(1, 2)),
          "befriend: a new pair at twice the friend score, met now, no tallies, one row to write");
    book.Befriend(1, 1, 100, tuning, changes);
    book.Befriend(0, 1, 100, tuning, changes);
    Check(book.Size() == 1, "befriend: no pair of one bot or with nobody");

    // A pair that knows each other is raised to it, a stronger one keeps its score; the fading comes first
    book.Set(3, 4, 100, 60, tuning, changes);
    book.Goal(3, 4, 100, tuning, changes);
    book.Befriend(3, 4, 100, tuning, changes);
    Check(book.Find(3, 4)->score == 20 && book.Find(3, 4)->goals == 1 && book.Find(3, 4)->groupSeconds == 3600,
          "befriend: a weaker pair is raised, its tallies stay");
    book.Goal(3, 4, 100, tuning, changes);
    book.Befriend(3, 4, 100, tuning, changes);
    Check(book.Find(3, 4)->score == 35, "befriend: a stronger pair keeps its score");
    book.Befriend(1, 2, 600, tuning, changes);
    Check(book.Find(1, 2)->score == 20 && book.Find(1, 2)->lastMet == 600, "befriend: a faded pair is raised again");

    Tuning low = Small();
    low.maxScore = 15;
    Book capped;
    capped.Befriend(1, 2, 100, low, changes);
    Check(capped.Find(1, 2)->score == 15, "befriend: never over the highest score");

    // The cap holds: a third friend at the same score, met last, takes the place of one met before
    Book full;
    changes.clear();
    full.Befriend(1, 2, 100, tuning, changes);
    full.Befriend(1, 3, 101, tuning, changes);
    full.Befriend(1, 4, 102, tuning, changes);
    Check(full.FriendCount(1, 102, tuning) == 2 && full.Find(1, 4) && Erased(changes, PairKey(1, 2)),
          "befriend: the friend cap holds");
    Invariants(full, 102, tuning, "befriend");
}

// The view equals FriendsOf of every bot of the book, and lists no bot without pairs
bool ViewMatches(FriendView const& view, Book const& book, uint32_t now, Tuning const& tuning)
{
    size_t listed = 0;
    for (auto const& [bot, partners] : book.ByBot())
    {
        std::vector<std::pair<uint32_t, uint32_t>> const list = book.FriendsOf(bot, now, tuning);
        if (view.Of(bot) != list)
            return false;
        listed += list.empty() ? 0 : 1;
    }
    return view.byBot.size() == listed;
}

void View()
{
    Tuning const tuning = Small();
    Book book;
    Changes changes;
    FriendView const empty = BuildView(book, 0, tuning);
    Check(empty.byBot.empty() && empty.Of(1).empty(), "view: an empty book gives an empty view");

    book.Set(1, 2, 100, 30, tuning, changes);
    book.Set(1, 3, 100, 5, tuning, changes);
    book.Set(2, 4, 100, 12, tuning, changes);
    FriendView const first = BuildView(book, 100, tuning);
    Check(ViewMatches(first, book, 100, tuning), "view: equals every bot's FriendsOf");
    Check(first.Of(1).size() == 2 && first.Of(1)[0].first == 2 && first.Of(1)[1].first == 3 &&
              first.Of(1)[1].second < tuning.friendScore,
          "view: strongest first, a score below the friend score included");
    Check(first.takenAt == 100, "view: the publish's game time");

    // A deleted bot: in no list of the next view, while a view built before keeps it (a copy)
    book.Forget(1);
    FriendView const second = BuildView(book, 110, tuning);
    bool gone = second.Of(1).empty();
    for (auto const& [bot, list] : second.byBot)
        for (auto const& [partner, score] : list)
            gone = gone && partner != 1;
    Check(gone && ViewMatches(second, book, 110, tuning), "view: a forgotten bot is in no view after the next build");
    Check(first.Of(1).size() == 2 && first.Of(2).size() == 2, "view: a view built before is unchanged");

    // Faded pairs leave the view; a bot whose pairs all faded is not listed
    FriendView const late = BuildView(book, 100 + tuning.fadeSeconds + 1, tuning);
    Check(late.byBot.empty(), "view: faded pairs leave the view");
}

void Grammar()
{
    CheckWants wants;
    Check(ParseCheck("pairs=2 seconds=60 goals=1", wants) && wants.pairs == 2u && wants.seconds == 60u &&
              wants.goals == 1u,
          "check grammar");
    CheckWants bad;
    Check(
        !ParseCheck("", bad) && !ParseCheck("pairs", bad) && !ParseCheck("score=3", bad) && !ParseCheck("pairs=x", bad),
        "check grammar refusals");
    Pair one;
    one.a = 1;
    one.b = 2;
    one.groupSeconds = 55;
    one.goals = 1;
    Pair two = one;
    two.b = 3;
    two.groupSeconds = 72;
    std::vector<Pair const*> const pairs = {&one, &two};
    CheckWants within;
    within.pairs = 2;
    within.seconds = 60;
    within.goals = 1;
    Check(CheckGaps(within, pairs, 12).empty(), "seconds within the tolerance");
    Check(!CheckGaps(within, pairs, 10).empty(), "seconds outside the tolerance");
    within.pairs = 3;
    Check(CheckGaps(within, pairs, 12).find("pairs 2 not 3") != std::string::npos, "a pair count gap");
}
}  // namespace

int main()
{
    Scores();
    Fading();
    Cap();
    Befriended();
    View();
    Grammar();
    std::cout << "friend-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
