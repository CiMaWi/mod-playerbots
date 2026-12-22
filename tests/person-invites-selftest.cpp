/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Groups-2 F-U4: PersonInvites holds a person's invitation of a bot until the bot's plan answers it. One left by a bot
// that logged out must not keep the table non-empty for ever (every bot's update takes the lock while it is).
//
//   person-invites-selftest

#include <iostream>
#include <string>

#include "PersonInvites.h"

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

PersonInvites::Note NoteAt(uint32_t atMs)
{
    PersonInvites::Note note;
    note.atMs = atMs;
    return note;
}

constexpr uint32_t T0 = 1000000;
constexpr uint32_t BOUND = PersonInvites::BOUND_MS;

void Basics()
{
    PersonInvites table;
    Check(!table.Any(), "basics: a new table holds nothing");
    table.Put(7, NoteAt(T0));
    Check(table.Any(), "basics: a put note shows");
    Check(!table.TakeLate(7, T0 + BOUND - 1), "basics: a note under the bound is not late");
    Check(table.TakeLate(7, T0 + BOUND).has_value() && !table.Any(), "basics: at the bound it is taken late");
    table.Put(8, NoteAt(T0));
    Check(table.Take(8).has_value() && !table.Any() && !table.Take(8), "basics: a take empties it once");
}

void Pruning()
{
    // A note of a bot that logged out: another bot's late-check finds none for itself and drops the note once it is
    // older than twice the bound
    PersonInvites table;
    table.Put(1, NoteAt(T0));
    Check(!table.TakeLate(2, T0 + BOUND) && table.Any(), "prune: a note of twice the bound minus one stays");
    Check(!table.TakeLate(2, T0 + 2 * BOUND - 1) && table.Any(), "prune: a note under twice the bound stays");
    Check(!table.TakeLate(2, T0 + 2 * BOUND) && !table.Any(), "prune: a note of twice the bound is dropped");

    // A live note beside a stale one stays
    PersonInvites mixed;
    mixed.Put(1, NoteAt(T0));
    mixed.Put(3, NoteAt(T0 + 2 * BOUND - 5));
    Check(!mixed.TakeLate(2, T0 + 2 * BOUND + 10) && mixed.Any(), "prune: the live note is kept, the stale one goes");
    Check(!mixed.Take(1).has_value(), "prune: the stale note is gone");
    Check(mixed.Take(3).has_value() && !mixed.Any(), "prune: the live one is still taken");

    // A bot's own stale note is still handed to its own late-check (the answer `busy`), not dropped
    PersonInvites own;
    own.Put(4, NoteAt(T0));
    Check(own.TakeLate(4, T0 + 3 * BOUND).has_value() && !own.Any(), "prune: a bot's own late note is answered");

    // The sweep runs at most once per bound: a note that turns stale in between waits for the next sweep
    PersonInvites paced;
    paced.Put(1, NoteAt(T0));
    paced.Put(5, NoteAt(T0 + BOUND));
    Check(!paced.TakeLate(2, T0 + BOUND + 1) && paced.Any(), "prune: the first sweep keeps both");
    Check(!paced.TakeLate(2, T0 + 2 * BOUND) && paced.Any(), "prune: within the pace there is no sweep");
    Check(!paced.TakeLate(2, T0 + 2 * BOUND + 1) && !paced.Take(1) && paced.Take(5).has_value(),
          "prune: the next sweep drops the stale one only");
}
}  // namespace

int main()
{
    Basics();
    Pruning();
    std::cout << "person-invites: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
