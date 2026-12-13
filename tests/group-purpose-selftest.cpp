/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of a group's purpose (src/Bot/GroupPurposeRules.h, groups and guilds WS10): the legal moves, the
// end reasons, the book's invariant (every live record has a deadline, at most one per asker and per group id, an
// ended record is out of the book and cannot end twice, every record is ended by the pass after its deadline), and
// the console's set and check grammars; the kind Questing (WS13a): a Ready party at once, no deadline, done at a
// disband; the kind EliteQuest (WS3b): never read as Questing, a questing group's purpose reopens as one, and its
// party quests on after it, handed over at Ready or returned at an earlier end.

#include <algorithm>
#include <iostream>
#include <string>

#include "GroupPurposeRules.h"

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

using namespace GroupPurposeRules;

Purpose Make(uint32_t asker, uint32_t group, uint32_t deadline)
{
    Purpose purpose;
    purpose.asker = asker;
    purpose.group = group;
    purpose.kind = Kind::Meet;
    purpose.map = 0;
    purpose.x = 1.0f;
    purpose.state = InitialState(group);
    purpose.deadline = deadline;
    return purpose;
}

void Moves()
{
    State const all[] = {State::Assembling, State::Gathering, State::Ready, State::Ended};
    int legal = 0;
    for (State const from : all)
        for (State const to : all)
            legal += IsLegalMove(from, to);

    // forward one state (2), Gathering back to Assembling (1), to Ended from each live state (3), nothing from Ended
    Check(legal == 6, "six legal moves");
    Check(IsLegalMove(State::Assembling, State::Gathering) && IsLegalMove(State::Gathering, State::Ready),
          "forward moves");
    Check(!IsLegalMove(State::Assembling, State::Ready), "no skip to Ready");
    Check(IsLegalMove(State::Gathering, State::Assembling), "a lost member: Gathering back to Assembling");
    Check(!IsLegalMove(State::Ready, State::Gathering) && !IsLegalMove(State::Ready, State::Assembling),
          "no move back from Ready");
    for (State const to : all)
        Check(!IsLegalMove(State::Ended, to), "Ended has no outgoing move");

    Check(InitialState(0) == State::Assembling && InitialState(7) == State::Gathering, "initial states");
    Check(EndsAtReady(Kind::Meet), "a Meet ends at Ready");
    Check(InitialState(7, Kind::Questing) == State::Ready && InitialState(0, Kind::Questing) == State::Ready &&
              InitialState(7, Kind::Meet) == State::Gathering,
          "a kind without assembly starts at Ready");
    Check(!EndsAtReady(Kind::Questing) && !Assembles(Kind::Questing) && Assembles(Kind::Meet),
          "Questing does not end at Ready and has no assembly");
    Check(MembersPlayFree(Kind::Questing) && !MembersPlayFree(Kind::Meet), "only Questing's members play free");
    Check(DisbandReason(Kind::Questing) == EndReason::Done && DisbandReason(Kind::Meet) == EndReason::Cancelled,
          "a disband ends Questing done (fewer than two members), a Meet cancelled");
}

void WordChecks()
{
    Check(KindWord(Kind::Meet) == "meet" && ParseKind("meet") == Kind::Meet && !ParseKind("raid"), "kind words");
    Check(KindWord(Kind::Questing) == "questing" && ParseKind("questing") == Kind::Questing && ValidKind(1) &&
              !ValidKind(2),
          "the questing word, the kind's number appended");
    // WS3b: 3 is the elite request; 2 is the dungeons plan's, whose word stays empty on this branch
    Check(static_cast<uint8_t>(Kind::EliteQuest) == 3 && KindWord(Kind::EliteQuest) == "elite" &&
              ParseKind("elite") == Kind::EliteQuest && ValidKind(3) && !ValidKind(4),
          "the elite kind is 3");
    Check(!ParseKind("") && !ValidKind(2), "the empty word names no kind and is not valid");
    Check(ParseState("gathering") == State::Gathering && !ParseState("none"), "state words");
    Check(EndWord(EndReason::Deadline) == "deadline" && EndWord(EndReason::LostMember) == "lost_member", "end words");
    for (uint8_t r = 1; r < END_WORDS.size(); ++r)
        Check(!END_WORDS[r].empty(), "every end reason has a word");
    Check(EndCode(EndReason::Deadline, 9) == 3 && EndCode(EndReason::Failed, 2) == 2 + 512, "end codes");
}

void BookRules()
{
    Book book;
    uint32_t const now = 1000;
    Check(book.Set(Make(1, 10, now + 60), now) == Book::Result::Ok, "set a party's purpose");
    Check(book.ByGroup(10) && book.ByGroup(10)->asker == 1 && book.ByAsker(1)->state == State::Gathering,
          "found by group and asker, gathering");
    Check(book.Set(Make(1, 11, now + 60), now) == Book::Result::AskerBusy, "one live purpose per asker");
    Check(book.Set(Make(2, 10, now + 60), now) == Book::Result::GroupBusy, "one live purpose per group id");
    Check(book.Set(Make(3, 0, 0), now) == Book::Result::NoDeadline, "a purpose always has a deadline");
    Check(book.Set(Make(3, 0, now), now) == Book::Result::NoDeadline, "a deadline lies after now");
    Check(book.Set(Make(3, 0, now + 30), now) == Book::Result::Ok, "a lone bot's purpose (group 0)");
    Check(book.Set(Make(4, 0, now + 30), now) == Book::Result::Ok, "group 0 is shared");
    Check(book.ByAsker(3)->state == State::Assembling && !book.ByGroup(0), "group 0 assembles, no group lookup");
    Purpose ended = Make(5, 0, now + 30);
    ended.state = State::Ended;
    Check(book.Admit(ended) == Book::Result::Invalid, "an ended row is not admitted");
    Purpose badKind = Make(5, 0, now + 30);
    badKind.kind = static_cast<Kind>(200);
    Check(book.Admit(badKind) == Book::Result::Invalid, "an unknown kind is not admitted");
    Check(book.Admit(Make(6, 12, now - 10)) == Book::Result::Ok, "a stored overdue row is admitted");
    Check(book.Holds(), "invariant after the sets");

    Check(!book.Move(1, State::Ended), "no end by move");
    Check(
        book.Move(1, State::Assembling) && book.Move(1, State::Gathering) && book.ByAsker(1)->state == State::Gathering,
        "a lost member: back to assembling, then gathering again");
    Check(book.Move(1, State::Ready) && book.ByAsker(1)->state == State::Ready, "gathering to ready");
    Check(!book.Move(1, State::Assembling) && !book.Move(1, State::Gathering), "no move back from ready");
    Check(!book.Move(9, State::Gathering), "no move of a missing purpose");

    Check(book.AttachGroup(3, 20) && book.ByGroup(20)->asker == 3, "assembly attaches a group");
    Check(!book.AttachGroup(4, 20), "an attached group is not attached twice");
    Check(!book.AttachGroup(3, 21), "a grouped purpose keeps its group");
    // A group of two whose member cannot come (WS12d): detached first, so the core's disband finds no purpose
    Check(book.DetachGroup(3) && !book.ByGroup(20) && book.ByAsker(3) && book.ByAsker(3)->group == 0 && book.Holds(),
          "a detached purpose goes on alone, its old group holds none");
    Check(!book.DetachGroup(3) && !book.DetachGroup(9), "no detach without a group or a purpose");
    Check(book.AttachGroup(3, 20) && book.ByGroup(20)->asker == 3, "a detached purpose takes a new group");
    Check(book.Holds(), "invariant after the moves");

    // Assembly (WS12b) keeps its needs and current step in the live purpose
    Check(book.SetNeeds(4, "1234 d60-60", 2) && book.ByAsker(4)->needs == "1234 d60-60" && book.ByAsker(4)->step == 2 &&
              book.ByAsker(4)->state == State::Assembling,
          "needs and step of a live purpose");
    Check(!book.SetNeeds(9, "1 a1-2", 1), "no needs without a live purpose");

    // The deadline pass: every record whose deadline has come is due and leaves the book by its end
    std::vector<uint32_t> due = book.Due(now);
    Check(due.size() == 1 && due[0] == 6, "the overdue row is due at once");
    for (uint32_t const asker : due)
        Check(book.End(asker, EndReason::Deadline).has_value(), "the pass ends a due record");
    due = book.Due(now + 30);
    Check(due.size() == 2 && due[0] == 3 && due[1] == 4, "due at their deadline, in asker order");
    for (uint32_t const asker : due)
        book.End(asker, EndReason::Deadline);
    Check(book.Due(now + 30).empty(), "no record outlives the pass after its deadline");
    Check(book.Holds() && book.Size() == 1, "invariant after the pass");

    // Questing (WS13a): a Ready party with no deadline, never due; nothing else is admitted for it
    Purpose quest = Make(30, 40, 0);
    quest.kind = Kind::Questing;
    quest.state = InitialState(40, Kind::Questing);
    Purpose lone = quest;
    lone.asker = 31;
    lone.group = 0;
    Purpose timed = quest;
    timed.asker = 32;
    timed.group = 41;
    timed.deadline = now + 60;
    Purpose gathering = quest;
    gathering.asker = 33;
    gathering.group = 42;
    gathering.state = State::Gathering;
    Check(book.Set(lone, now) == Book::Result::Invalid && book.Set(gathering, now) == Book::Result::Invalid,
          "a Questing purpose needs a party at Ready");
    Check(book.Set(timed, now) == Book::Result::NoDeadline, "a Questing purpose stores no deadline");
    Check(book.Set(quest, now) == Book::Result::Ok && book.ByGroup(40)->state == State::Ready && book.Holds(),
          "a party's Questing purpose is Ready at once");
    std::vector<uint32_t> const late = book.Due(0xFFFFFFFFu);
    Check(std::find(late.begin(), late.end(), 30u) == late.end(), "no deadline: never due");
    Check(!book.Move(30, State::Gathering) && !book.Move(30, State::Assembling), "no move back from Ready");
    Purpose stored = quest;
    stored.asker = 34;
    stored.group = 43;
    Check(book.Admit(stored) == Book::Result::Ok && book.Holds(), "a stored Questing row is admitted after a restart");
    // WS13c: the asker leaves a group that lives on; the purpose passes to another member
    Check(!book.Reseat(30, 34) && !book.Reseat(30, 30) && !book.Reseat(99, 35), "a purpose passes only to a free bot");
    Check(book.Reseat(34, 35) && !book.ByAsker(34) && book.ByGroup(43) && book.ByGroup(43)->asker == 35 &&
              book.ByAsker(35)->state == State::Ready && book.Holds(),
          "the group keeps its purpose under its new asker, the old one is free");
    Check(book.Reseat(35, 34) && book.ByGroup(43)->asker == 34, "and back");
    Check(book.End(30, DisbandReason(Kind::Questing)) && book.End(34, EndReason::Cancelled) && book.Size() == 1 &&
              book.Holds(),
          "Questing ends like any purpose");

    std::optional<Purpose> const end = book.End(1, EndReason::Cancelled);
    Check(end && end->state == State::Ended && end->reason == EndReason::Cancelled && end->group == 10,
          "an end returns the ended record with its reason");
    Check(!book.End(1, EndReason::Cancelled), "an ended record cannot end twice");
    Check(!book.ByGroup(10) && book.Set(Make(2, 10, now + 60), now) == Book::Result::Ok,
          "a reused group id starts free");
    Check(!book.End(2, EndReason::None), "an end has a reason");
    std::optional<Purpose> const failedEnd = book.End(2, EndReason::Failed, 4);
    Check(failedEnd && failedEnd->step == 4, "failed keeps its step");
    Check(book.Size() == 0 && book.Holds(), "empty book holds");
}

// WS3b: an elite request assembles with a deadline and is never read as Questing; a questing group's purpose reopens
// as one; every way it goes on (Ready's hand-over, an earlier end with a group) leaves a questing party at Ready
void EliteRules()
{
    Check(!MembersPlayFree(Kind::EliteQuest) && Assembles(Kind::EliteQuest) && HasDeadline(Kind::EliteQuest) &&
              !EndsAtReady(Kind::EliteQuest) && DisbandReason(Kind::EliteQuest) == EndReason::Cancelled,
          "an elite request assembles with a deadline, goes on at Ready and is never read as questing");
    Check(AfterReady(Kind::EliteQuest) == Kind::Questing && AfterReady(Kind::Meet) == Kind::Meet &&
              AfterReady(Kind::Questing) == Kind::Questing,
          "an elite party goes on as questing, the others keep their kind");
    Check(QuestingParty(Kind::Questing) && QuestingParty(Kind::EliteQuest) && !QuestingParty(Kind::Meet),
          "questing parties");
    Check(ReopensAs(Kind::Questing, Kind::EliteQuest) && !ReopensAs(Kind::Questing, Kind::Questing) &&
              !ReopensAs(Kind::Meet, Kind::EliteQuest) && !ReopensAs(Kind::Questing, Kind::Meet) &&
              !ReopensAs(Kind::EliteQuest, Kind::EliteQuest),
          "only a questing purpose reopens, only as an elite request");

    Book book;
    uint32_t const now = 1000;
    // A lone asker's request: assembling, group 0, a deadline
    Purpose lone = Make(1, 0, now + 60);
    lone.kind = Kind::EliteQuest;
    lone.state = InitialState(0, Kind::EliteQuest);
    lone.target = 1488;
    lone.needs = "123 a10-20,a10-20";
    lone.step = 1;
    Check(lone.state == State::Assembling && book.Set(lone, now) == Book::Result::Ok, "a lone elite request assembles");
    Check(!book.HandOver(1, 0, now) && !book.Return(1),
          "neither handed over before Ready nor returned without a group");
    Check(book.AttachGroup(1, 10) && book.Move(1, State::Gathering) && book.Move(1, State::Ready),
          "its group made, gathered, ready");
    Check(!book.HandOver(1, now + 600, now) && book.ByAsker(1)->kind == Kind::EliteQuest,
          "a questing party takes no deadline");
    Check(book.HandOver(1, 0, now), "handed over at Ready");
    Purpose const* kept = book.ByAsker(1);
    Check(kept && kept->kind == Kind::Questing && kept->state == State::Ready && kept->needs.empty() &&
              kept->step == 0 && kept->deadline == 0 && kept->group == 10 && book.ByGroup(10) == kept && book.Holds(),
          "handed over: questing at Ready, no needs, no deadline, still its group's");
    Check(!book.HandOver(1, 0, now) && !book.Return(1), "a questing purpose is neither handed over nor returned");

    // The questing group asks: its purpose reopens as the request
    Purpose request;
    request.kind = Kind::EliteQuest;
    request.map = 1;
    request.x = 5.0f;
    request.target = 1488;
    request.deadline = now + 60;
    request.needs = "123 a10-20";
    request.step = 1;
    Purpose late = request;
    late.deadline = now;
    Purpose meet = request;
    meet.kind = Kind::Meet;
    Check(!book.Reopen(1, late, now) && !book.Reopen(1, meet, now) && !book.Reopen(9, request, now),
          "a reopen needs a deadline after now, the elite kind and a purpose");
    Check(book.Reopen(1, request, now), "a questing group's purpose reopens");
    Purpose const reopened = *book.ByAsker(1);
    Check(reopened.kind == Kind::EliteQuest && reopened.state == State::Assembling && reopened.group == 10 &&
              reopened.asker == 1 && reopened.needs == request.needs && reopened.deadline == now + 60 &&
              reopened.target == 1488 && reopened.map == 1 && book.ByGroup(10) == book.ByAsker(1) && book.Holds(),
          "reopened: assembling for its group with the request's place, needs, target and deadline");
    Check(!book.Reopen(1, request, now), "an assembling purpose does not reopen again");
    Book restarted;
    Check(restarted.Admit(reopened) == Book::Result::Ok && restarted.Holds(),
          "a stored reopened purpose is admitted after a restart");

    // Its request ends before Ready (failed, deadline, cancelled): the group quests on as at a hand-over
    Check(book.Return(1), "an elite purpose with a group returns");
    Purpose const* back = book.ByAsker(1);
    Check(back && back->kind == Kind::Questing && back->state == State::Ready && back->needs.empty() &&
              back->deadline == 0 && back->group == 10 && book.Holds(),
          "returned: questing at Ready, no needs, no deadline, still its group's");
    std::vector<uint32_t> const due = book.Due(0xFFFFFFFFu);
    Check(std::find(due.begin(), due.end(), 1u) == due.end(), "never due again");
    Check(book.Set(Make(2, 20, now + 60), now) == Book::Result::Ok && !book.Return(2), "a meet does not return");
    Check(book.Move(2, State::Ready) && !book.HandOver(2, 0, now), "nor is a meet handed over");
}

void Grammars()
{
    SetOrder order;
    Check(ParseSet("meet 0 -8913.2 554.5 93.1", order).empty() && order.seconds == DEFAULT_DEADLINE_SECONDS &&
              order.map == 0 && order.x < -8913.0f,
          "set without seconds takes the default");
    Check(ParseSet("meet 1 1 2 3 20", order).empty() && order.seconds == 20 && order.map == 1, "set with seconds");
    Check(!ParseSet("raid 0 1 2 3", order).empty(), "unknown kind refused");
    Check(!ParseSet("meet 0 1 2", order).empty(), "missing place refused");
    Check(!ParseSet("meet 0 1 2 3 0", order).empty(), "zero seconds refused");
    Check(!ParseSet("meet 0 1 x 3", order).empty(), "non-number refused");
    Check(!ParseSet("meet 0 1 2 3 99999999", order).empty(), "too long refused");

    CheckWants wants;
    Check(ParseCheck("members=3 purpose=meet state=gathering", wants) && wants.members == 3u && wants.purposeWanted &&
              wants.purpose == Kind::Meet && wants.state == State::Gathering,
          "check grammar");
    CheckWants none;
    Check(ParseCheck("members=0 purpose=none", none) && none.purposeWanted && !none.purpose, "purpose=none");
    CheckWants bad;
    Check(!ParseCheck("", bad) && !ParseCheck("members=x", bad) && !ParseCheck("color=red", bad) &&
              !ParseCheck("purpose=raid", bad) && !ParseCheck("members", bad),
          "malformed checks refused");

    Purpose purpose = Make(1, 10, 2000);
    RoleCount const party{1, 1, 3};
    Check(CheckGaps(wants, 3, &purpose, party).empty(), "check holds");
    Check(CheckGaps(wants, 2, &purpose, party) == "members want 3 got 2", "member gap");
    Check(CheckGaps(wants, 3, nullptr, party) == "purpose want meet got none; state want gathering got none",
          "purpose and state gaps");
    Check(CheckGaps(none, 0, nullptr, party).empty(), "a released bot: no members, no purpose");
    Check(CheckGaps(none, 0, &purpose, party) == "purpose want none got meet", "none wanted");

    // The composition by spec (groups and guilds WS12c): tanks/healers/damage
    CheckWants composed;
    Check(ParseCheck("members=5 roles=1/1/3", composed) && composed.roles && *composed.roles == party &&
              RoleText(party) == "1/1/3",
          "roles key parsed");
    Check(CheckGaps(composed, 5, nullptr, party).empty(), "roles hold");
    Check(CheckGaps(composed, 5, nullptr, RoleCount{2, 0, 3}) == "roles want 1/1/3 got 2/0/3", "roles gap");
    CheckWants badRoles;
    Check(!ParseCheck("roles=1/1", badRoles) && !ParseCheck("roles=1/1/x", badRoles) &&
              !ParseCheck("roles=1/1/3/1", badRoles) && !ParseCheck("roles=", badRoles),
          "malformed roles refused");
    Check(SecondsLeft(purpose, 1990) == 10 && SecondsLeft(purpose, 2010) == 0, "seconds left");
}
}  // namespace

int main()
{
    Moves();
    WordChecks();
    BookRules();
    EliteRules();
    Grammars();
    std::cout << "group-purpose: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
