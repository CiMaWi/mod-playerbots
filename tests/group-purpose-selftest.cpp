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
// party quests on after it, handed over at Ready or returned at an earlier end; a set-out dungeon party over generated
// entries, deaths, raises, held starts and restarts (EntryOrders), a refused start (StartRefusalOrders), its held
// end over ghosts (HeldEndOrders), and the party's record (src/Bot/PartyRecord.h): the phase of every step, and what
// each phase keeps (PhaseTable, RecordLife).

#include <algorithm>
#include <array>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "DungeonCompanyRules.h"
#include "GroupPurposeRules.h"
#include "PartyRecord.h"
#include "StatusEndRules.h"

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
    Check(!EndsAtReady(Kind::Dungeon), "a Dungeon goes on past Ready");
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
    Check(KindWord(Kind::Meet) == "meet" && ParseKind("meet") == Kind::Meet && !ParseKind("raids"), "kind words");
    Check(KindWord(Kind::Questing) == "questing" && ParseKind("questing") == Kind::Questing && ValidKind(1),
          "the questing word, the kind's number appended");
    // Dungeons WD5c: 2 is the dungeon; WS3b: 3 is the elite request
    Check(static_cast<uint8_t>(Kind::Dungeon) == 2 && KindWord(Kind::Dungeon) == "dungeon" &&
              ParseKind("dungeon") == Kind::Dungeon && ValidKind(2),
          "the dungeon kind is 2");
    Check(static_cast<uint8_t>(Kind::EliteQuest) == 3 && KindWord(Kind::EliteQuest) == "elite" &&
              ParseKind("elite") == Kind::EliteQuest && ValidKind(3) && !ValidKind(7),
          "the elite kind is 3");
    Check(!ParseKind("") && ValidKind(0), "the empty word names no kind");
    Check(ParseState("gathering") == State::Gathering && !ParseState("none"), "state words");
    Check(EndWord(EndReason::Deadline) == "deadline" && EndWord(EndReason::LostMember) == "lost_member", "end words");
    for (uint8_t r = 1; r < END_WORDS.size(); ++r)
        Check(r == HANDED_OVER_SLOT || !END_WORDS[r].empty(), "every end reason has a word");
    Check(EndWord(EndReason::NeverIn) == "never_in" && EndCode(EndReason::NeverIn, SET_OUT_STEP) == 10 &&
              ParseWord<EndReason>(END_WORDS, "never_in") == EndReason::NeverIn,
          "WE5: never_in is code 10, no step above it");
    Check(EndCode(EndReason::Stuck, 0) == 11 && EndWord(EndReason::Stuck) == "stuck" &&
              EndCode(EndReason::TooFew, 0) == 12 && EndWord(EndReason::TooFew) == "too_few",
          "WPE40: a raid's ends stuck and too_few are codes 11 and 12");
    Check(EndWord(EndReason::NoPlan) == "no_plan" && END_WORDS[HANDED_OVER_SLOT].empty(),
          "WS20f2: no_plan is code 7, the hand-over's 6 no purpose end");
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
    quest.state = State::Ready;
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

    // Groups-3 GC13: the person's word lives with the dungeon: it moves with the purpose and ends with it
    Book words;
    Purpose company;
    company.asker = 70;
    company.group = 80;
    company.kind = Kind::Company;
    company.origin = Kind::Questing;
    company.state = State::Ready;
    Check(words.Set(company, 1000) == Book::Result::Ok && !words.SetWord(70, 5) && !words.SetWord(99, 5),
          "a company keeps no word, nor does nobody");
    Purpose dungeon;
    dungeon.asker = 71;
    dungeon.kind = Kind::Dungeon;
    dungeon.target = 12;
    dungeon.deadline = 2000;
    dungeon.word = 7;
    Check(words.WalkIn(70, dungeon, 1000) && !words.ByAsker(71)->word, "a dungeon begins with nothing said");
    Check(words.SetWord(71, 5) && words.Reseat(71, 72) && words.ByAsker(72)->word == 5, "the word passes on");
    Purpose questing = company;
    questing.asker = 73;
    questing.group = 81;
    questing.kind = Kind::Questing;
    questing.origin = Kind::Meet;
    dungeon.asker = 73;
    Check(words.Set(questing, 1000) == Book::Result::Ok && words.Reopen(73, dungeon, 1000) && words.SetWord(73, 4) &&
              words.Return(73) && !words.ByAsker(73)->word,
          "a group back to questing has forgotten it");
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

// Dungeons WD5c: assembly hands a Ready dungeon over; its needs go, its deadline becomes the run's, and a restart
// admits it as it is (no needs: assembly loads no request for it)
void HandOverRules()
{
    Book book;
    uint32_t const now = 1000;
    Purpose dungeon = Make(2, 20, now + 60);
    dungeon.kind = Kind::Dungeon;
    dungeon.needs = "1 t40-80,a40-80";
    dungeon.step = 1;
    Check(book.Set(Make(1, 10, now + 60), now) == Book::Result::Ok && book.Set(dungeon, now) == Book::Result::Ok,
          "a meet and a dungeon set");
    Check(!book.HandOver(2, now + 600, now) && book.ByAsker(2)->needs == dungeon.needs,
          "a gathering purpose is not handed over");
    Check(book.Move(1, State::Ready) && !book.HandOver(1, now + 600, now) && book.ByAsker(1)->deadline == now + 60,
          "a meet is not handed over (it ends at Ready)");
    Check(book.Move(2, State::Ready) && !book.HandOver(2, now, now) && !book.HandOver(2, 0, now),
          "a hand-over's deadline lies after now");
    Check(book.HandOver(2, now + 600, now), "a ready dungeon is handed over");
    Purpose const* kept = book.ByAsker(2);
    Check(kept && kept->state == State::Ready && kept->needs.empty() && kept->step == 0 &&
              kept->deadline == now + 600 && kept->group == 20 && book.ByGroup(20) == kept && book.Holds(),
          "handed over: live at Ready, no needs, the run's deadline, still its group's");
    std::vector<uint32_t> const due = book.Due(now + 60);
    Check(due.size() == 1 && due[0] == 1, "the old deadline no longer ends it");
    Check(!book.HandOver(9, now + 600, now), "no hand-over without a purpose");

    Book restarted;
    Check(restarted.Admit(*kept) == Book::Result::Ok && restarted.ByAsker(2)->state == State::Ready &&
              restarted.ByAsker(2)->needs.empty(),
          "a restart admits the handed-over purpose at Ready");

    SetOrder order;
    Check(ParseSet("dungeon 0 1 2 3", order).empty() && order.kind == Kind::Dungeon, "a console dungeon purpose");
    CheckWants wants;
    Check(ParseCheck("members=3 purpose=dungeon state=ready", wants) && wants.purpose == Kind::Dungeon &&
              wants.state == State::Ready,
          "a check for a ready dungeon");
}

// Dungeons WD5f: a handed-over dungeon waits to set out until SetOut, and its members still meet until then; a
// restart keeps a set-out party set out, and the set-out step changes no end code
void SetOutRules()
{
    Book book;
    uint32_t const now = 1000;
    Purpose dungeon = Make(2, 20, now + 60);
    dungeon.kind = Kind::Dungeon;
    dungeon.needs = "1 t40-80,a40-80";
    dungeon.step = 1;
    Check(StillMeeting(Kind::Dungeon, State::Gathering, 0) && StillMeeting(Kind::Meet, State::Gathering, 3),
          "a gathering party still meets, whatever its step");
    Check(!StillMeeting(Kind::Dungeon, State::Assembling, 0) && !StillMeeting(Kind::Meet, State::Ready, 0),
          "an assembling party and a ready meet do not");
    Check(book.Set(dungeon, now) == Book::Result::Ok && !book.SetOut(2) && book.WaitingToSetOut().empty(),
          "a gathering dungeon does not set out");
    Check(book.Move(2, State::Ready) && book.HandOver(2, now + 600, now), "the dungeon is ready and handed over");
    Purpose const* held = book.ByAsker(2);
    Check(
        held && WaitsToSetOut(held->kind, held->state, held->step) && StillMeeting(held->kind, held->state, held->step),
        "handed over: it waits to set out, its members still meet");
    std::vector<uint32_t> const waiting = book.WaitingToSetOut();
    Check(waiting.size() == 1 && waiting[0] == 2, "the waiting dungeon is listed");
    Check(book.SetOut(2) && held->step == SET_OUT_STEP && !WaitsToSetOut(held->kind, held->state, held->step) &&
              !StillMeeting(held->kind, held->state, held->step) && book.WaitingToSetOut().empty() && book.Holds(),
          "set out: no longer waiting, the members no longer meet");
    Check(!book.SetOut(2) && !book.SetOut(9), "it sets out once; nothing sets out without a purpose");
    std::vector<uint32_t> const out = book.SetOutDungeons();
    Check(out.size() == 1 && out[0] == 2, "the set-out dungeon is listed as set out");

    Check(book.Set(Make(1, 10, now + 60), now) == Book::Result::Ok && book.Move(1, State::Ready) && !book.SetOut(1) &&
              !WaitsToSetOut(Kind::Meet, State::Ready, 0),
          "a meet never waits to set out");

    Book restarted;
    Check(restarted.Admit(*held) == Book::Result::Ok && restarted.WaitingToSetOut().empty() &&
              restarted.ByAsker(2)->step == SET_OUT_STEP,
          "a restart keeps a set-out party set out");
    std::optional<Purpose> const ended = book.End(2, EndReason::Done);
    Check(ended && ended->step == 0 && EndCode(EndReason::Done, ended->step) == 1, "the set-out step is not an end's");
    std::optional<Purpose> const failed = restarted.End(2, EndReason::Failed, 0);
    Check(failed && EndCode(EndReason::Failed, failed->step) == static_cast<int64_t>(EndReason::Failed),
          "a failed run of a set-out party ends at step 0");
}

// Dungeons WD6a: a set-out party's member goes in until it stands on the dungeon's map; its `enter` row is written
// once per member and purpose
void GoInRules()
{
    uint32_t const dungeon = 389;
    uint32_t const outside = 1;
    Check(GoesIn(Kind::Dungeon, State::Ready, SET_OUT_STEP, dungeon, outside), "a set-out member outside goes in");
    Check(!GoesIn(Kind::Dungeon, State::Ready, SET_OUT_STEP, dungeon, dungeon), "a member inside does not");
    Check(!GoesIn(Kind::Dungeon, State::Ready, 0, dungeon, outside) &&
              !GoesIn(Kind::Dungeon, State::Gathering, SET_OUT_STEP, dungeon, outside),
          "a party still waiting or gathering does not go in");
    Check(!GoesIn(Kind::Dungeon, State::Ready, SET_OUT_STEP, 0, outside) &&
              !GoesIn(Kind::Meet, State::Ready, SET_OUT_STEP, dungeon, outside),
          "a purpose without a catalogue dungeon, or another kind, does not go in");
    Check(!StillMeeting(Kind::Dungeon, State::Ready, SET_OUT_STEP) &&
              GoesIn(Kind::Dungeon, State::Ready, SET_OUT_STEP, dungeon, outside),
          "after the set-out the members no longer meet, but go in: the planner's Join comes back for them");

    // The world thread's looks, once a second: one row at the first look inside after one outside
    EntrySeen seen = EntrySeen::Unseen;
    int rows = 0;
    for (bool const onMap : {false, false, true, true, false, true})
    {
        EntryLook const look = LookAtEntry(seen, onMap);
        seen = look.next;
        rows += look.row ? 1 : 0;
    }
    Check(rows == 1 && seen == EntrySeen::Inside, "outside, in, out and in again: one row");
    EntryLook const restarted = LookAtEntry(EntrySeen::Unseen, true);
    Check(!restarted.row && restarted.next == EntrySeen::Inside, "a member inside at its first look writes none");
    EntryLook const stays = LookAtEntry(EntrySeen::Unseen, false);
    Check(!stays.row && stays.next == EntrySeen::Outside, "a member outside is noted outside");

    // Dungeons WD6c: a finder row's member on its way in takes no trip; one inside, or not set out, has no way in
    Check(WayInOf(Kind::Dungeon, State::Ready, SET_OUT_STEP, dungeon, outside, false, false, false) == WayIn::Walk &&
              WayInOf(Kind::Dungeon, State::Ready, SET_OUT_STEP, dungeon, outside, true, false, false) == WayIn::Finder,
          "a set-out member outside walks in, or waits for the finder where its row says finder");
    Check(WayInOf(Kind::Dungeon, State::Ready, SET_OUT_STEP, dungeon, dungeon, true, false, false) == WayIn::None &&
              WayInOf(Kind::Dungeon, State::Ready, 0, dungeon, outside, true, false, false) == WayIn::None &&
              WayInOf(Kind::Dungeon, State::Ready, ALL_IN_STEP, dungeon, outside, true, false, false) == WayIn::None,
          "inside, still waiting or all in: no way in by either");

    // Dungeons-2 WE3: a member on the run's map holds no trip from its entry on; anywhere else the rule says nothing
    for (uint8_t const step : {uint8_t(0), SET_OUT_STEP, ALL_IN_STEP, RUN_STEP})
        for (uint32_t const botMap : {dungeon, outside})
            for (State const state : {State::Ready, State::Gathering, State::Assembling})
                for (Kind const kind : {Kind::Dungeon, Kind::Meet})
                {
                    bool const expected =
                        kind == Kind::Dungeon && state == State::Ready && step >= SET_OUT_STEP && botMap == dungeon;
                    Check(HoldsNoTrip(kind, state, step, dungeon, botMap) == expected,
                          "a member inside its run holds no trip: step " + std::to_string(step) + ", map " +
                              std::to_string(botMap) + ", state " + std::to_string(static_cast<int>(state)) +
                              ", kind " + std::to_string(static_cast<int>(kind)));
                }
    Check(!HoldsNoTrip(Kind::Dungeon, State::Ready, RUN_STEP, 0, 0) &&
              !HoldsNoTrip(Kind::Dungeon, State::Ready, RUN_STEP, 0, outside),
          "a purpose without a catalogue dungeon: no rule");

    // Dungeons-3 WF13: every status with every holder of a trip against every purpose step. Inside the run the member
    // ends with join and no status's trip; anywhere else nothing changes. The follow code's trip is not the member's
    uint32_t const noTrip = StatusEnd::STATUS_COUNT + 1;  // past the follow code's holder (STATUS_COUNT)
    for (uint8_t const step : {uint8_t(0), SET_OUT_STEP, ALL_IN_STEP, RUN_STEP})
        for (uint32_t const botMap : {dungeon, outside})
            for (uint32_t status = 0; status < StatusEnd::STATUS_COUNT; ++status)
                for (uint32_t const holder : {status, StatusEnd::STATUS_COUNT, noTrip})
                {
                    bool const statusTrip = holder < StatusEnd::STATUS_COUNT;
                    InsideMove const move =
                        InsideMoveOf(HoldsNoTrip(Kind::Dungeon, State::Ready, step, dungeon, botMap),
                                     status == StatusEnd::STATUS_DO_JOIN, statusTrip);
                    InsideMove expected = InsideMove::Outside;
                    if (step >= SET_OUT_STEP && botMap == dungeon)
                    {
                        expected = InsideMove::Join;
                        if (status == StatusEnd::STATUS_DO_JOIN)
                            expected = holder == status ? InsideMove::EndTrip : InsideMove::Keep;
                    }
                    Check(move == expected, "one status inside a run: step " + std::to_string(step) + ", map " +
                                                std::to_string(botMap) + ", status " + std::to_string(status) +
                                                ", holder " + std::to_string(holder));
                }

    uint32_t const run = 14400;
    uint32_t const ready = 50000;
    Check(MinutesSinceReady(ready + run, run, ready + 125) == 2 && MinutesSinceReady(ready + run, run, ready) == 0,
          "the minutes since the Ready, whole");
    Check(MinutesSinceReady(100, run, 50) == 0 && MinutesSinceReady(ready + run, run, ready - 10) == 0,
          "no minutes before the Ready, nor from a deadline shorter than the run");
}

// Dungeons WD6c: the world thread's finder join, once a second for a set-out finder party
void FinderRules()
{
    Check(FinderMoveOf(true, true, false, false, 0) == FinderMove::Join, "a ready party out of the queue joins");
    Check(FinderMoveOf(true, true, true, false, 1) == FinderMove::Wait, "a queued party waits");
    Check(FinderMoveOf(true, true, false, true, 1) == FinderMove::Wait,
          "a party with a member inside or between maps waits: the finder's teleport is under way");
    Check(FinderMoveOf(true, false, false, false, 0) == FinderMove::Wait,
          "a member offline or a player leading: the party waits, the deadline bounds it");
    Check(FinderMoveOf(false, true, false, false, 0) == FinderMove::Fail, "a lone asker cannot queue: it fails");
    Check(FinderMoveOf(true, true, false, false, FINDER_JOINS - 1) == FinderMove::Join &&
              FinderMoveOf(true, true, false, false, FINDER_JOINS) == FinderMove::Fail,
          "a lost queue is joined again until the joins are spent, then the purpose fails");
    Check(FinderMoveOf(true, true, true, false, FINDER_JOINS) == FinderMove::Wait,
          "spent joins do not end a party still queued");

    using R = FinderRole;
    Check(FinderRoles({R::Tank, R::Healer, R::Damage, R::Damage, R::Damage}) ==
              std::vector<R>({R::Tank, R::Healer, R::Damage, R::Damage, R::Damage}),
          "an assembled party keeps its own roles");
    Check(FinderRoles({R::Damage, R::Tank, R::Tank, R::Damage, R::Damage}) ==
              std::vector<R>({R::Damage, R::Tank, R::Healer, R::Damage, R::Damage}),
          "a second tank takes the free healer slot");
    Check(FinderRoles({R::Damage, R::Damage, R::Damage, R::Damage, R::Healer}) ==
              std::vector<R>({R::Damage, R::Damage, R::Damage, R::Tank, R::Healer}),
          "a fourth damage dealer takes the free tank slot");
    Check(FinderRoles({R::Healer, R::Healer, R::Healer}) == std::vector<R>({R::Healer, R::Damage, R::Damage}),
          "a smaller party names no tank it does not have");
    std::vector<R> const all = FinderRoles({R::Tank, R::Tank, R::Tank, R::Tank, R::Tank});
    int tanks = 0;
    int healers = 0;
    for (R const role : all)
    {
        tanks += role == R::Tank ? 1 : 0;
        healers += role == R::Healer ? 1 : 0;
    }
    Check(tanks == 1 && healers == 1 && all.size() == 5, "five tanks: one tank, one healer, three damage");
    Check(FinderRoles({}).empty(), "no member, no roles");

    // Groups-3 GC12: a person's choice stands, the bots take the seats left
    uint8_t const tank = FinderBit(R::Tank);
    uint8_t const healer = FinderBit(R::Healer);
    uint8_t const damage = FinderBit(R::Damage);
    std::vector<R> const four = {R::Tank, R::Healer, R::Damage, R::Damage};
    Check(PartyRoles({tank}, four) == std::vector<R>({R::Damage, R::Healer, R::Damage, R::Damage}),
          "the person tanks: the tank bot deals damage");
    Check(PartyRoles({healer}, four) == std::vector<R>({R::Tank, R::Damage, R::Damage, R::Damage}),
          "the person heals: the healer bot deals damage");
    Check(PartyRoles({damage}, four) == four, "the person deals damage: the bots keep their roles");
    Check(PartyRoles({static_cast<uint8_t>(tank | damage)}, four) == four,
          "tank or damage: the one that leaves every bot its own");
    std::vector<R> const noTank = {R::Healer, R::Damage, R::Damage, R::Damage};
    Check(PartyRoles({static_cast<uint8_t>(tank | damage)}, noTank) == noTank, "the same choice fills the open seat");
    Check(PartyRoles({tank, damage}, {R::Tank, R::Healer, R::Damage}) ==
              std::vector<R>({R::Damage, R::Healer, R::Damage}),
          "two persons keep both choices");
    Check(PartyRoles({static_cast<uint8_t>(tank | healer), healer}, {R::Damage, R::Damage, R::Damage}) ==
              std::vector<R>({R::Damage, R::Damage, R::Damage}),
          "a choice of two gives way to another person's only one");
    Check(PartyRoles({tank}, {R::Tank}) == std::vector<R>({R::Damage}) &&
              PartyRoles({healer}, {R::Healer, R::Damage}) == std::vector<R>({R::Damage, R::Damage}),
          "fewer than five: a second tank or healer deals damage, the finder seeks the missing role");
    Check(PartyRoles({tank, tank}, {R::Tank, R::Healer}) == std::vector<R>({R::Tank, R::Healer}),
          "two persons for one seat fit no party: the bots name their own");
    for (std::vector<R> const& own :
         {four, noTank, std::vector<R>({R::Tank, R::Tank, R::Healer, R::Healer, R::Damage})})
        Check(PartyRoles({}, own) == FinderRoles(own), "bots alone: as before");
}

// Dungeons WD6b: a set-out party is all in once every member of its group stands in one instance of its dungeon;
// from then on nobody waits, meets or goes in (a member that walked out after the run stays out), and the driver's
// run is started at most once per purpose
void AllInRules()
{
    uint32_t const dungeon = 389;
    uint32_t const outside = 1;
    for (uint8_t const step : {ALL_IN_STEP, RUN_STEP})
        Check(!WaitsToSetOut(Kind::Dungeon, State::Ready, step) && !StillMeeting(Kind::Dungeon, State::Ready, step) &&
                  !GoesIn(Kind::Dungeon, State::Ready, step, dungeon, outside) &&
                  !GoesIn(Kind::Dungeon, State::Ready, step, dungeon, dungeon),
              "all in or running: nobody waits, meets or goes in, step " + std::to_string(step));

    MemberPlace const inside{true, true, dungeon, 7};
    std::vector<MemberPlace> five(5, inside);
    Check(AllInside(20, dungeon, five), "five bots in one instance of the dungeon are all in");
    Check(AllInside(20, dungeon, {inside, inside}), "every member of a smaller group counts");
    std::vector<MemberPlace> one = five;
    one[4].map = outside;
    Check(!AllInside(20, dungeon, one), "one member outside: not all in");
    one = five;
    one[2].instance = 8;
    Check(!AllInside(20, dungeon, one), "one member in a copy of its own: not all in");
    one = five;
    one[3].settled = false;
    Check(!AllInside(20, dungeon, one), "one member between maps: not all in");
    one = five;
    one[1] = MemberPlace{};
    Check(!AllInside(20, dungeon, one), "a player or an offline member: not all in");
    Check(!AllInside(0, dungeon, {inside}), "a lone asker is never all in");
    Check(!AllInside(20, 0, five) && !AllInside(20, dungeon, {}), "no catalogue dungeon or no member: not all in");
    one = five;
    one[0].alive = false;
    Check(!AllInside(20, dungeon, one) && AllInside(20, dungeon, one, true), "a body inside: all in by place only");
    one[0].map = outside;
    Check(!AllInside(20, dungeon, one, true), "a ghost outside is not inside by place");

    Book book;
    uint32_t const now = 1000;
    Purpose party = Make(2, 20, now + 60);
    party.kind = Kind::Dungeon;
    Check(book.Set(party, now) == Book::Result::Ok && book.Move(2, State::Ready) && book.HandOver(2, now + 600, now),
          "the dungeon party is ready and handed over");
    Purpose const* held = book.ByAsker(2);
    Check(!book.AllIn(2) && !book.RunStarted(2, now + 900) && held->step == 0 && held->deadline == now + 600,
          "a held party is not all in and starts no run; its deadline stays the hand-over's");
    Check(book.SetOut(2) && !book.RunStarted(2, now + 900) && held->deadline == now + 600,
          "set out: no run before the party is all in, the deadline unchanged");
    Check(book.AllIn(2) && held->step == ALL_IN_STEP && !book.AllIn(2) && held->deadline == now + 600,
          "all in once, the deadline unchanged");
    Check(book.SetOutDungeons().empty() && book.WaitingToSetOut().empty() && !book.SetOut(2),
          "all in: no longer set out, never sets out again");
    Check(book.SetOutDungeons(ALL_IN_STEP) == std::vector<uint32_t>{2}, "all in: listed until the run starts");
    Check(book.StepOut(2) && held->step == SET_OUT_STEP && held->deadline == now + 600 && !book.StepOut(2) &&
              GoesIn(held->kind, held->state, held->step, dungeon, outside) && book.AllIn(2),
          "a member outside again: back to set out, once, the deadline unchanged, and it goes in");
    int starts = 0;
    for (int pass = 0; pass < 3; ++pass)
        starts += book.RunStarted(2, now + 900 + static_cast<uint32_t>(pass)) ? 1 : 0;
    Check(starts == 1 && held->step == RUN_STEP && !book.AllIn(2) && !book.StepOut(2) &&
              book.SetOutDungeons(ALL_IN_STEP).empty(),
          "the run is started once per purpose, and no member outside undoes it");
    Check(held->deadline == now + 900, "WE5: at the start the deadline is the start's run seconds, set once");
    Check(book.Due(now + 899).empty() && book.Due(now + 900) == std::vector<uint32_t>{2},
          "WE5: the started run is due at the start's deadline, not the hand-over's");

    Book restarted;
    Check(restarted.Admit(*held) == Book::Result::Ok && restarted.ByAsker(2)->step == RUN_STEP &&
              !restarted.RunStarted(2, now + 5000) && !restarted.AllIn(2) && restarted.WaitingToSetOut().empty() &&
              restarted.ByAsker(2)->deadline == now + 900,
          "a restart keeps a started run started, with its saved deadline");
    // Groups-3 GC19: the run of a party with a person is not saved over a stop
    Check(restarted.RunStopped(2, now + 7000) && restarted.ByAsker(2)->step == SET_OUT_STEP &&
              restarted.ByAsker(2)->deadline == now + 7000 && !restarted.RunStopped(2, now + 9000) &&
              !restarted.RunStopped(9, now + 9000),
          "a stopped run is back at the set-out step, once, with a deadline of its own");
    // Groups-4 GD1: a stop that outlasted the deadline
    uint32_t const later = now + 20000;
    Purpose alone = *restarted.ByAsker(2);
    alone.asker = 12;
    alone.group = 120;
    Check(restarted.Admit(alone) == Book::Result::Ok && restarted.Due(later) == std::vector<uint32_t>{2, 12},
          "two set-out parties, both past their deadline at the start");
    Check(!restarted.RunStopped(2, later + 600) && restarted.ByAsker(2)->step == SET_OUT_STEP &&
              restarted.Due(later) == std::vector<uint32_t>{12} && restarted.Due(later + 600).size() == 2,
          "the one with a person goes on at its step with a new deadline, the one of bots alone ends");
    Check(restarted.AllIn(2) && restarted.RunStarted(2, now + 8000), "and it can be started again");
    Purpose gathers = Make(21, 210, now + 60);
    gathers.kind = Kind::Dungeon;
    gathers.state = State::Gathering;
    Check(restarted.Admit(gathers) == Book::Result::Ok && !restarted.RunStopped(21, later + 600) &&
              restarted.ByAsker(21)->state == State::Gathering && restarted.ByAsker(21)->deadline == later + 600,
          "one that still gathers has a new deadline too");
    std::optional<Purpose> const ended = book.End(2, EndReason::Done);
    Check(ended && EndCode(EndReason::Done, ended->step) == 1, "the run's steps are not an end's");

    Book meet;
    Check(meet.Set(Make(1, 10, now + 60), now) == Book::Result::Ok && meet.Move(1, State::Ready) && !meet.AllIn(1) &&
              !meet.RunStarted(1, now + 900),
          "another kind is never all in");
}

// Dungeons-2 WE5: a set-out party without a run within the entry bound ends never_in; before and after it nothing does
void EntryBoundRules()
{
    uint32_t const out = 1000;
    uint32_t const bound = 60;
    Check(!EntryBoundPassed(SET_OUT_STEP, out, out, bound) && !EntryBoundPassed(SET_OUT_STEP, out, out + 59, bound),
          "before the bound: not passed");
    Check(EntryBoundPassed(SET_OUT_STEP, out, out + 60, bound) && EntryBoundPassed(SET_OUT_STEP, out, out + 600, bound),
          "at and after the bound: passed");
    Check(!EntryBoundPassed(ALL_IN_STEP, out, out + 59, bound) && EntryBoundPassed(ALL_IN_STEP, out, out + 60, bound),
          "WJ1b: all in without a start is bounded too");
    for (uint8_t const step : {uint8_t(0), RUN_STEP})
        Check(!EntryBoundPassed(step, out, out + 600, bound), "never at another step (held, running)");
    Check(!EntryBoundPassed(SET_OUT_STEP, out + 10, out, bound),
          "a set-out time after now (a clock set back): not passed");
    // The manager starts the clock at its first look at a set-out party, so a restart's party starts it again
    Check(!EntryBoundPassed(SET_OUT_STEP, out + 600, out + 600, bound),
          "a restart's first look: the clock starts again");
}

// Dungeons-4 WJ1b: a party of five bots from its set-out to its run's start or its end, as NoteEntries and the driver
// drive it, one Pass a second. The clock is checked against one of the test's own
struct EntryWorld
{
    static constexpr uint32_t GROUP = 20;
    static constexpr uint32_t ASKER = 2;
    static constexpr uint32_t DUNGEON = 389;

    struct Body
    {
        bool inside = false;
        bool alive = true;
        bool settled = true;
    };

    Book book;
    std::array<Body, 5> bodies;  // the first is the tank, without whom the driver refuses the start
    bool startsHeld = false;
    uint32_t bound = 60;
    bool tankBuild = true;                // without it the whole party has no tank: a lasting refusal
    StartWord foreign = StartWord::None;  // another passing refusal of the start
    StartRefusal refusal;
    uint32_t lasting = 0;  // the passes in a row whose start was refused with a lasting word, by the test's own count
    bool refusedEnd = false;
    uint32_t now = 1000;
    std::optional<uint32_t> setOutAt;
    uint32_t bounded = 1001;  // since when the bound runs: the first pass, the manager's first look
    bool started = false;
    bool ended = false;
    int stepsOut = 0;

    EntryWorld()
    {
        Purpose party = Make(ASKER, GROUP, now + 100000);
        party.kind = Kind::Dungeon;
        book.Set(party, now);
        book.Move(ASKER, State::Ready);
        book.HandOver(ASKER, now + 100000, now);
        book.SetOut(ASKER);
    }

    bool Over() const { return started || ended; }
    uint8_t Step() const { return ended ? 0 : book.ByAsker(ASKER)->step; }
    bool AllPlaced() const
    {
        return std::all_of(bodies.begin(), bodies.end(), [](Body const& body) { return body.inside && body.settled; });
    }
    bool AllAlive() const
    {
        return std::all_of(bodies.begin(), bodies.end(), [](Body const& body) { return body.alive; });
    }

    // The purpose is stored, the clock and a stop's hold are not
    void Restart()
    {
        if (Over())
            return;
        Purpose const stored = *book.ByAsker(ASKER);
        book = Book();
        book.Admit(stored);
        setOutAt.reset();
        startsHeld = false;
        refusal = {};
        lasting = 0;
        bounded = now + 1;
    }

    void Pass(std::string const& at)
    {
        if (Over())
            return;
        ++now;
        std::vector<DungeonCompanyRules::Place> places;
        for (Body const& body : bodies)
            places.push_back(
                {MemberPlace{true, body.settled, body.inside ? DUNGEON : 1u, body.inside ? 7u : 0u, body.alive}});
        uint8_t const before = Step();
        if (before == ALL_IN_STEP && startsHeld)
            bounded = now;
        DungeonCompanyRules::EntryLook look;
        look.step = before;
        look.allIn = DungeonCompanyRules::AllIn(false, GROUP, DUNGEON, places);
        look.allPlaced = DungeonCompanyRules::AllIn(false, GROUP, DUNGEON, places, true);
        look.mayStart = !startsHeld;
        look.now = now;
        look.boundSeconds = bound;
        if (startsHeld && refusal.word != StartWord::None)
            NoteStart(refusal, StartWord::StartsHeld, now);
        if (!setOutAt)
            setOutAt = now;
        switch (DungeonCompanyRules::EntryMoveOf(look, *setOutAt))
        {
            case DungeonCompanyRules::EntryMove::AllIn:
                Check(book.AllIn(ASKER) && AllPlaced() && AllAlive(), "all in: every member inside, no body" + at);
                break;
            case DungeonCompanyRules::EntryMove::StepOut:
                Check(book.StepOut(ASKER) && !AllPlaced(), "a step back has a member outside, not a body" + at);
                ++stepsOut;
                refusal.since = 0;
                break;
            case DungeonCompanyRules::EntryMove::Bound:
                Check(now - bounded >= bound, "no end before the bound" + at);
                book.End(ASKER, EndReason::NeverIn);
                ended = true;
                return;
            case DungeonCompanyRules::EntryMove::None:
                break;
        }
        Check(Step() != ALL_IN_STEP || AllPlaced(), "a member outside is sent in again" + at);
        StartWord const word = !tankBuild ? StartWord::NoTank : !bodies[0].alive ? StartWord::TankDead : foreign;
        bool const tried = Step() == ALL_IN_STEP && !startsHeld;
        lasting = tried && StartLasts(word) ? lasting + 1 : 0;
        if (tried && word == StartWord::None)
            started = book.RunStarted(ASKER, now + 100000);
        else if (tried)
        {
            NoteStart(refusal, word, now);
            if (StartEnds(refusal, false, now))
            {
                Check(lasting > LASTING_START_SECONDS, "only a lasting word, 60 s without a break, ends early" + at);
                book.End(ASKER, EndReason::Failed);
                ended = refusedEnd = true;
                return;
            }
        }
        Check(lasting <= LASTING_START_SECONDS, "a lasting word ends the party after 60 s" + at);
        Check(started || now - bounded <= bound, "started or ended within the bound" + at);
    }
};

void EntryOrders()
{
    // The night's order: all in, the tank dead before the start and raised outside, a restart in between
    {
        EntryWorld world;
        for (EntryWorld::Body& body : world.bodies)
            body.inside = true;
        world.startsHeld = true;
        world.Pass(", night");
        Check(world.Step() == ALL_IN_STEP, "night: all in, the start held");
        world.bodies[0].alive = false;
        for (int i = 0; i < 100; ++i)
            world.Pass(", night");
        Check(world.Step() == ALL_IN_STEP && !world.stepsOut, "night: a body inside is no step back, a hold no end");
        world.bodies[0] = {false, true};
        world.Restart();
        world.Pass(", night");
        Check(world.Step() == SET_OUT_STEP && GoesIn(Kind::Dungeon, State::Ready, world.Step(), EntryWorld::DUNGEON, 1),
              "night: the tank outside gets its way in");
        EntryWorld lost = world;
        for (int i = 0; i < 100 && !lost.Over(); ++i)
            lost.Pass(", night lost");
        Check(lost.ended && lost.now - world.now == lost.bound, "night: a tank that finds no way ends the party");
        world.bodies[0].inside = true;
        world.Pass(", night");
        Check(world.started, "night: back inside, the run starts");
    }
    // The tank's body inside and nobody to raise it: the refused start is bounded
    {
        EntryWorld world;
        world.bodies.fill({true, true});
        world.startsHeld = true;
        world.Pass(", body");
        world.startsHeld = false;
        world.bodies[0].alive = false;
        for (int i = 0; i < 100 && !world.Over(); ++i)
            world.Pass(", body");
        Check(world.ended && !world.stepsOut, "a refused start ends at the bound, without a step back");
    }
    // A refused start is tried again and accepted
    {
        EntryWorld world;
        world.bodies.fill({true, true});
        world.foreign = StartWord::LeaderOutside;
        for (int i = 0; i < 5; ++i)
            world.Pass(", retry");
        Check(!world.Over() && world.refusal.word == StartWord::LeaderOutside, "a refused start waits");
        world.foreign = StartWord::None;
        world.Pass(", retry");
        Check(world.started, "the next pass starts the refused run");
    }
    // A lasting word ends a party of bots, long before its entry bound
    {
        EntryWorld world;
        world.bodies.fill({true, true});
        world.bound = 600;
        world.tankBuild = false;
        for (int i = 0; i < 100 && !world.Over(); ++i)
            world.Pass(", for good");
        Check(world.ended && world.refusedEnd && !world.started, "a start refused for good ends the party");
    }

    std::mt19937 dice(4);
    auto const one = [&dice](uint32_t of) { return dice() % of == 0; };
    int starts = 0;
    int ends = 0;
    int stepsOut = 0;
    for (int order = 0; order < 20000; ++order)
    {
        EntryWorld world;
        std::string const at = ", order " + std::to_string(order);
        uint32_t const enters = 2 + dice() % 60;
        uint32_t const dies = 5 + dice() % 60;
        for (int second = 0; second < 2000 && !world.Over(); ++second)
        {
            for (EntryWorld::Body& body : world.bodies)
            {
                body.settled = !one(40);
                if (!body.inside && one(enters))
                    body = {true, true};  // a ghost rises at its entry
                else if (body.alive && one(dies))
                    body.alive = false;
                else if (!body.alive && one(8))
                    body.alive = true;  // raised where it lies, or by the graveyard's healer
                else if (body.inside && !body.alive && one(8))
                    body.inside = false;  // released
            }
            if (one(world.startsHeld ? 50 : 100))
                world.startsHeld = !world.startsHeld;
            if (one(150))
                world.Restart();
            world.Pass(at);
        }
        Check(world.Over(), "every order comes to its end" + at);
        starts += world.started;
        ends += world.ended;
        stepsOut += world.stepsOut;
    }
    Check(starts > 1000 && ends > 1000 && stepsOut > 1000, "the orders reach starts, ends and steps back");
}

// Dungeons-4 WJ23b: the start's words, and all-in parties over generated words, entries, deaths and restarts
void StartRefusalOrders()
{
    Check(StartWordName(StartWord::NoTank) == "no_tank" && StartWordName(StartWord::Player) == "player" &&
              StartWordName(StartWord::StartsHeld) == "starts_held" && StartWordName(StartWord::Other) == "other",
          "start: the words");
    int lastingWords = 0;
    for (uint8_t word = 0; word < START_WORDS.size(); ++word)
        lastingWords += StartLasts(static_cast<StartWord>(word));
    Check(lastingWords == 2, "start: only no_tank and player last");
    Check(NoLeaderWord(false, false, false, false) == StartWord::NoTank &&
              NoLeaderWord(false, false, false, true) == StartWord::MemberOffline &&
              NoLeaderWord(true, false, false, false) == StartWord::TankDead &&
              NoLeaderWord(true, false, true, false) == StartWord::TankAway &&
              NoLeaderWord(true, true, true, false) == StartWord::Other,
          "start: a party without a leader, an unread member is never no_tank");

    StartRefusal held;
    Check(NoteStart(held, StartWord::NoTank, 1000) && !NoteStart(held, StartWord::NoTank, 1059), "start: news once");
    Check(!StartEnds(held, false, 1059) && StartEnds(held, false, 1060) && !StartEnds(held, true, 1060),
          "start: a lasting word ends a party of bots at 60 s, a person's never");
    held.since = 0;
    Check(!StartEnds(held, false, 2000) && !NoteStart(held, StartWord::NoTank, 2000) && !StartEnds(held, false, 2059),
          "start: a break counts anew");
    Check(NoteStart(held, StartWord::TankDead, 3000) && !StartEnds(held, false, 9000), "start: passing never ends it");

    std::mt19937 dice(23);
    auto const one = [&dice](uint32_t of) { return dice() % of == 0; };
    int starts = 0;
    int refusedEnds = 0;
    int bounds = 0;
    for (int order = 0; order < 20000; ++order)
    {
        EntryWorld world;
        world.bound = 300;
        world.tankBuild = !one(2);
        std::string const at = ", start order " + std::to_string(order);
        for (int second = 0; second < 3000 && !world.Over(); ++second)
        {
            for (EntryWorld::Body& body : world.bodies)
            {
                if (!body.inside && one(10))
                    body = {true, true};
                else if (body.alive && one(400))
                    body.alive = false;
                else if (!body.alive && one(20))
                    body.alive = true;
                else if (body.inside && one(300))
                    body.inside = false;
            }
            if (one(100))
                world.tankBuild = !world.tankBuild;
            if (one(world.foreign == StartWord::None ? 3 : 100))
                world.foreign = world.foreign == StartWord::None ? StartWord::LeaderOutside : StartWord::None;
            if (one(world.startsHeld ? 50 : 200))
                world.startsHeld = !world.startsHeld;
            if (one(400))
                world.Restart();
            world.Pass(at);
        }
        Check(world.Over(), "every start order comes to its end" + at);
        starts += world.started;
        refusedEnds += world.refusedEnd;
        bounds += world.ended && !world.refusedEnd;
    }
    Check(starts > 1000 && refusedEnds > 1000 && bounds > 100, "the start orders reach starts and both ends");
}

// Dungeons-4 WJ1b: a held end over generated walks out, deaths, releases and returns
void HeldEndOrders()
{
    uint32_t const bound = 60;
    std::mt19937 dice(5);
    auto const one = [&dice](uint32_t of) { return dice() % of == 0; };
    int waited = 0;
    int atBound = 0;
    for (int order = 0; order < 20000; ++order)
    {
        struct Body
        {
            bool inside = true;
            bool alive = true;
            bool corpseInside = false;
        };
        std::array<Body, 5> bodies;
        uint32_t const leaves = 1 + dice() % 40;
        uint32_t const since = 1000;
        for (uint32_t now = since;; ++now)
        {
            for (Body& body : bodies)
            {
                if (body.inside && body.alive && one(leaves))
                    body.inside = false;
                else if (body.inside && body.alive && one(30))
                    body = {true, false, true};
                else if (body.inside && !body.alive && one(5))
                    body.inside = false;  // released: a ghost on its way back
                else if (!body.inside && !body.alive && one(20))
                    body = {one(2), true, false};  // back at its corpse, or raised outside
            }
            bool anyInside = false;
            bool ghostOnly = true;
            for (Body const& body : bodies)
            {
                anyInside = anyInside || NotOutYet(body.inside, body.alive, body.corpseInside);
                ghostOnly = ghostOnly && !body.inside;
            }
            bool const ghost =
                std::any_of(bodies.begin(), bodies.end(), [](Body const& body) { return !body.inside && !body.alive; });
            if (!EndsHeldRun(anyInside, since, now, bound))
            {
                Check(now - since < bound, "held: never past its bound");
                waited += ghost && ghostOnly;
                if (now - since > bound)
                    break;
                continue;
            }
            Check(now - since >= bound || (!ghost && ghostOnly), "held: a ghost on its way is waited for");
            atBound += now - since >= bound;
            break;
        }
    }
    Check(waited > 1000 && atBound > 100, "held: the orders reach ghosts and the bound");
    Check(!NotOutYet(false, true, true) && !NotOutYet(false, false, false),
          "held: alive outside, or dead with the corpse outside, is out");
}

// Dungeons-4 WJ25: a deadline that passed during a stop. The saved run's purpose waits for the restore and then has the
// time it had left; one without a saved run ends once the runs are read; a failed restore ends it by its held end
void ResumeRules()
{
    uint32_t const run = 3600;
    uint32_t const leave = 900;
    uint32_t const later = 100000;
    Check(ResumedDeadline(later, run, 600) == later + 3000, "resume: the time that was left");
    Check(ResumedDeadline(later, run, 3590) == later + 60 && ResumedDeadline(later, run, run) == later + 60 &&
              ResumedDeadline(later, run, 9000) == later + 60,
          "resume: at least 60 s");
    Check(EndsAtDeadline(false, false) && !EndsAtDeadline(true, false) && !EndsAtDeadline(false, true),
          "resume: a due purpose ends unless its restore or its person holds it");
    Check(HeldDeadline(later, later - 1, leave) == later + leave &&
              HeldDeadline(later, later, leave) == later + leave && HeldDeadline(later, later + 1, leave) == later + 1,
          "resume: a held end moves a passed deadline only");

    for (bool const saved : {true, false})
    {
        Book book;
        Purpose party = Make(2, 20, 5000);
        party.kind = Kind::Dungeon;
        party.state = State::Ready;
        party.step = RUN_STEP;
        Check(book.Admit(party) == Book::Result::Ok, "resume: the stored party of a run");
        auto const ends = [&](bool read, bool restoring)
        {
            std::vector<uint32_t> due;
            for (uint32_t const asker : book.Due(later))
                if (EndsAtDeadline(!read || restoring, false))
                    due.push_back(asker);
            return due.size();
        };
        Check(ends(false, false) == 0, "resume: nothing ends before the saved runs are read");
        Check(ends(true, saved) == (saved ? 0 : 1), "resume: only a saved run holds its purpose");
        if (!saved)
            continue;
        Check(book.SetDeadline(2, ResumedDeadline(later, run, 1200)) && ends(true, false) == 0 &&
                  book.ByAsker(2)->deadline == later + 2400 && book.Holds(),
              "resume: the resumed run has the time that was left");
        // A restore that fails instead: the held end's deadline
        Check(book.SetDeadline(2, HeldDeadline(later, 5000, leave)) && ends(true, false) == 0 &&
                  book.ByAsker(2)->deadline == later + leave,
              "resume: a failed restore walks out under its held end");
    }

    Book book;
    Purpose quest = Make(1, 10, 0);
    quest.kind = Kind::Questing;
    quest.state = State::Ready;
    Check(book.Admit(quest) == Book::Result::Ok && !book.SetDeadline(1, later) && !book.SetDeadline(9, later) &&
              book.Holds(),
          "resume: no deadline for a kind without one or for no purpose");
}

// Dungeons-4 WJ16b: every answer at the door is passing or lasting, and a lasting one ends the purpose once
void DoorRules()
{
    int passing = 0;
    for (uint8_t state = 1; state < DOOR_WORDS.size(); ++state)
    {
        passing += DoorPassing(state) ? 1 : 0;
        Check(!DoorWord(state).empty(), "door: every answer has its word");
    }
    Check(passing == 2 && DoorPassing(DOOR_MAX_PLAYERS) && DoorPassing(DOOR_ZONE_IN_COMBAT),
          "door: only a full instance and a boss fight pass");
    Check(DoorWord(200) == "unspecified", "door: an unknown answer is unspecified");
    Check(DoorRefusalMove(Kind::Dungeon, SET_OUT_STEP, false) == DoorMove::EndsParty &&
              DoorRefusalMove(Kind::Dungeon, SET_OUT_STEP, true) == DoorMove::StaysOutside,
          "door: a set-out party of bots ends, a person's party keeps the member outside");
    Check(DoorRefusalMove(Kind::Meet, SET_OUT_STEP, false) == DoorMove::None &&
              DoorRefusalMove(Kind::Dungeon, RUN_STEP, false) == DoorMove::None,
          "door: no other purpose and no other step");

    Book book;
    uint32_t const now = 1000;
    book.Set(Make(1, 10, now + 60), now);
    Check(book.End(1, EndReason::NeverIn).has_value() && !book.ByGroup(10), "door: the second report finds no purpose");
}

// Dungeons WD5c: the driver's run end reaches a dungeon purpose only, and ends it once the members are out or at
// the bound
void RunEndRules()
{
    Check(TakesRunEnd(Kind::Dungeon) && TakesRunEnd(Kind::Raid) && !TakesRunEnd(Kind::Meet),
          "a dungeon and a raid take a run end, a meeting none");
    Check(RunEndReason(true) == EndReason::Done && RunEndReason(false) == EndReason::Failed,
          "all cleared is done, any other run end failed");
    Check(EndCode(RunEndReason(false), 0) == static_cast<int64_t>(EndReason::Failed), "a failed run ends at step 0");

    uint32_t const since = 5000;
    uint32_t const bound = 900;
    Check(!EndsHeldRun(true, since, since, bound), "a member inside: held");
    Check(!EndsHeldRun(true, since, since + bound - 1, bound), "held up to the bound");
    Check(EndsHeldRun(true, since, since + bound, bound), "the bound ends it with a member inside");
    Check(EndsHeldRun(false, since, since, bound), "all out: ends at once");
    Check(EndsHeldRun(false, since, since + 1, 1), "all out after a second");
}

// WS3b: an elite request assembles with a deadline and is never read as Questing; a questing group's purpose reopens
// as one; every way it goes on (Ready's hand-over, an earlier end with a group) leaves a questing party at Ready
// Outdoor-pvp-objectives WOP22, WOP22b: a party for an objective gathers as a dungeon's does and keeps its kind
void ObjectiveRules()
{
    Kind const kind = Kind::Objective;
    Check(static_cast<uint8_t>(kind) == 5 && KindWord(kind) == "objective" && ParseKind("objective") == kind &&
              ValidKind(5),
          "the objective's stored number and word");
    Check(Assembles(kind) && HasDeadline(kind) && !EndsAtReady(kind) && !MembersPlayFree(kind) &&
              AfterReady(kind) == kind && !QuestingParty(kind) && !ReopensAs(Kind::Questing, kind),
          "it assembles with a deadline, goes on as itself and holds its members");
    Check(RunsObjective(kind, State::Ready) && !RunsObjective(kind, State::Gathering) &&
              !RunsObjective(Kind::Dungeon, State::Ready) && !StillMeeting(kind, State::Ready, 0),
          "its visit runs from Ready on");
    Check(RunSeconds(kind, 7200) == OBJECTIVE_RUN_SECONDS && RunSeconds(Kind::Dungeon, 7200) == 7200 &&
              RunSeconds(Kind::EliteQuest, 7200) == 0,
          "each kind's time after Ready");
    Check(LeastMembers(5) == 3 && LeastMembers(2) == 2, "a party goes on with more than half of it");
    Check(TakesRunEnd(kind) && DisbandReason(kind) == EndReason::Cancelled, "its visit's end ends it");

    Book book;
    uint32_t const now = 1000;
    Purpose lone = Make(1, 0, now + 60);
    lone.kind = kind;
    lone.state = InitialState(0, kind);
    lone.target = 3518;
    Check(lone.state == State::Assembling && book.Set(lone, now) == Book::Result::Ok, "a lone bot asks");
    Check(!book.Return(1), "it returns to no other kind at its end");
}

// PvE development WPE31: a raid assembles with a deadline and goes on as itself, for WPE.18's three hours
void RaidRules()
{
    Kind const kind = Kind::Raid;
    Check(static_cast<uint8_t>(kind) == 6 && KindWord(kind) == "raid" && ParseKind("raid") == kind && ValidKind(6),
          "the raid's stored number and word");
    Check(Assembles(kind) && HasDeadline(kind) && !EndsAtReady(kind) && !MembersPlayFree(kind) &&
              AfterReady(kind) == kind && !QuestingParty(kind) && !ReopensAs(Kind::Questing, kind) &&
              DisbandReason(kind) == EndReason::Cancelled,
          "a raid assembles with a deadline, goes on as itself and holds its members");
    Check(RunSeconds(kind, 7200) == RAID_RUN_SECONDS && RAID_RUN_SECONDS == 3 * 3600, "a raid's running time");
    // WPE34: it goes in as a dungeon's party does, its leader first
    Check(GoesIn(kind, State::Ready, SET_OUT_STEP, 409, 0) && !GoesIn(kind, State::Ready, SET_OUT_STEP, 409, 409) &&
              WaitsToSetOut(kind, State::Ready, 0) && StillMeeting(kind, State::Ready, 0) &&
              HoldsNoTrip(kind, State::Ready, SET_OUT_STEP, 409, 409),
          "a raid waits, sets out and goes in");
    auto const way = [](uint32_t botMap, bool leads, bool leaderIn)
    { return WayInOf(kind, State::Ready, SET_OUT_STEP, 409, botMap, false, leads, leaderIn); };
    Check(way(0, true, false) == WayIn::Walk && way(0, false, false) == WayIn::Behind &&
              way(0, false, true) == WayIn::Walk && way(0, true, true) == WayIn::Walk &&
              way(409, false, false) == WayIn::None,
          "a raid's leader walks in first, the others once it is inside");

    Book book;
    uint32_t const now = 1000;
    Purpose lone = Make(1, 0, now + 60);
    lone.kind = kind;
    lone.state = InitialState(0, kind);
    lone.target = 48;
    Check(book.Set(lone, now) == Book::Result::Ok && book.AttachGroup(1, 9) && book.Move(1, State::Gathering) &&
              book.Move(1, State::Ready) && book.HandOver(1, now + RunSeconds(kind, 0), now),
          "a raid's purpose reaches Ready and is handed over with its deadline");
    Check(book.WaitingToSetOut() == std::vector<uint32_t>{1} && book.SetOut(1) &&
              book.SetOutDungeons() == std::vector<uint32_t>{1} && book.AllIn(1) && book.SetOutDungeons().empty() &&
              book.ByAsker(1)->step == ALL_IN_STEP && book.Holds(),
          "a raid sets out once and is all in once");

    // WPE40: the ends its driver does not bring
    uint32_t const due = 5000;
    Check(RaidEnds(36, 36, due, due - 1, false) == EndReason::None, "the least number, in time: it goes on");
    Check(ResumedDeadline(5000, 100, 30) == 5070 && ResumedDeadline(5000, 100, 0) == 5100 &&
              ResumedDeadline(5000, 100, 100) == 5060 && ResumedDeadline(5000, 100, 101) == 5060,
          "WPE43: a resumed raid has the running time it had left at the stop, at least a minute");
    Check(RaidEnds(35, 36, due, due - 1, false) == EndReason::TooFew &&
              RaidEnds(35, 36, due, due - 1, true) == EndReason::None,
          "one fewer: it ends, after the fight");
    Check(RaidEnds(1, 0, due, due - 1, false) == EndReason::None, "no size known: never too few");
    Check(RaidEnds(40, 36, due, due, false) == EndReason::Deadline &&
              RaidEnds(40, 36, due, due, true) == EndReason::None &&
              RaidEnds(40, 36, due, due + RAID_LAST_FIGHT_SECONDS, true) == EndReason::Deadline,
          "the evening is over after the fight, at the latest at the last fight's bound");
    Check(book.ReadyRaids() == std::vector<uint32_t>{1}, "the raid is at Ready");
    Check(book.SetDeadline(1, now + 5) && book.Due(now + 5) == std::vector<uint32_t>{1} && !book.SetDeadline(2, now) &&
              !book.SetDeadline(1, 0) && book.Holds(),
          "a fixture moves the deadline of a purpose that has one");
    Check(book.CloseWayIn(1) && !book.CloseWayIn(1) && book.ByAsker(1)->step == RUN_STEP &&
              !book.RunStarted(1, now + 60) && book.SetOutDungeons().empty() && book.WaitingToSetOut().empty() &&
              book.Holds(),
          "an end held before the run closes the way in: no run starts");
}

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
    Check(ReopensAs(Kind::Questing, Kind::EliteQuest) && ReopensAs(Kind::Questing, Kind::Dungeon) &&
              !ReopensAs(Kind::Questing, Kind::Questing) && !ReopensAs(Kind::Meet, Kind::EliteQuest) &&
              !ReopensAs(Kind::Questing, Kind::Meet) && !ReopensAs(Kind::EliteQuest, Kind::EliteQuest) &&
              !ReopensAs(Kind::Dungeon, Kind::EliteQuest) && !ReopensAs(Kind::Meet, Kind::Dungeon),
          "only a questing purpose reopens, as an elite request or a dungeon (WD26)");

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
    Check(reopened.origin == Kind::Questing && ReturnsAs(reopened) == Kind::Questing,
          "a reopened elite request remembers that it came from questing");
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
              back->deadline == 0 && back->group == 10 && back->origin == Kind::Meet && book.Holds(),
          "returned: questing at Ready, no needs, no deadline, no origin, still its group's");
    // Reopened again and handed over at Ready: questing, its origin forgotten
    Check(book.Reopen(1, request, now) && book.Move(1, State::Gathering) && book.Move(1, State::Ready) &&
              book.HandOver(1, 0, now) && book.ByAsker(1)->kind == Kind::Questing &&
              book.ByAsker(1)->origin == Kind::Meet && book.Holds(),
          "a reopened elite request handed over at Ready quests on without an origin");
    std::vector<uint32_t> const due = book.Due(0xFFFFFFFFu);
    Check(std::find(due.begin(), due.end(), 1u) == due.end(), "never due again");
    Check(book.Set(Make(2, 20, now + 60), now) == Book::Result::Ok && !book.Return(2), "a meet does not return");
    Check(book.Move(2, State::Ready) && !book.HandOver(2, 0, now), "nor is a meet handed over");
}

// Dungeons WD26 (WD.32): a questing group's purpose reopens as a dungeon request, remembers its origin over the
// hand-over, the run's steps and a restart, and returns to questing at Ready at every end while it holds a group; a
// lone asker's dungeon (no origin) ends as before; a stored origin that does not fit is refused
void DungeonReturnRules()
{
    uint32_t const now = 1000;
    auto const questing = [](uint32_t asker, uint32_t group)
    {
        Purpose purpose = Make(asker, group, 0);
        purpose.kind = Kind::Questing;
        purpose.state = InitialState(group, Kind::Questing);
        return purpose;
    };
    Purpose request;
    request.kind = Kind::Dungeon;
    request.map = 1;
    request.x = 5.0f;
    request.target = 7;
    request.deadline = now + 600;
    request.needs = "7 h15-21,d15-21";
    request.step = 1;

    // Every end: before Ready (assembly's failure, its deadline), at the meeting place, set out, all in, in the run
    struct EndAt
    {
        char const* name;
        uint8_t moves;  // 0 assembling, 1 gathering, 2 ready and handed over, 3 set out, 4 all in, 5 run started
    };
    std::array<EndAt, 6> const ends = {
        {{"assembling", 0}, {"gathering", 1}, {"ready", 2}, {"set out", 3}, {"all in", 4}, {"in the run", 5}}};
    for (EndAt const& end : ends)
    {
        Book book;
        Check(book.Set(questing(3, 30), now) == Book::Result::Ok && book.Reopen(3, request, now),
              std::string("a questing group's purpose reopens as a dungeon (") + end.name + ")");
        Purpose const reopened = *book.ByAsker(3);
        Check(reopened.kind == Kind::Dungeon && reopened.origin == Kind::Questing &&
                  reopened.state == State::Assembling && reopened.group == 30 && reopened.target == 7 &&
                  reopened.needs == request.needs && book.Holds(),
              std::string("reopened: a dungeon request of its group that came from questing (") + end.name + ")");
        bool moved = true;
        if (end.moves >= 1)
            moved = moved && book.Move(3, State::Gathering);
        if (end.moves >= 2)
            moved = moved && book.Move(3, State::Ready) && book.HandOver(3, now + 3600, now) &&
                    book.ByAsker(3)->kind == Kind::Dungeon;
        if (end.moves >= 3)
            moved = moved && book.SetOut(3);
        if (end.moves >= 4)
            moved = moved && book.AllIn(3);
        if (end.moves >= 5)
            moved = moved && book.RunStarted(3, now + 3600);
        Purpose const before = *book.ByAsker(3);
        Book restarted;
        Check(moved && before.origin == Kind::Questing && restarted.Admit(before) == Book::Result::Ok &&
                  restarted.ByAsker(3)->origin == Kind::Questing && restarted.Holds(),
              std::string("the origin survives the hand-over, the steps and a restart (") + end.name + ")");
        Check(book.Return(3) && restarted.Return(3), std::string("it returns (") + end.name + ")");
        for (Book const* each : {&book, &restarted})
        {
            Purpose const* back = each->ByAsker(3);
            std::vector<uint32_t> const due = each->Due(0xFFFFFFFFu);
            Check(back && back->kind == Kind::Questing && back->state == State::Ready && back->needs.empty() &&
                      back->step == 0 && back->deadline == 0 && back->origin == Kind::Meet && back->group == 30 &&
                      each->ByGroup(30) == back && std::find(due.begin(), due.end(), 3u) == due.end() && each->Holds(),
                  std::string("returned: questing at Ready, no needs, step, deadline or origin, its group's, never "
                              "due (") +
                      end.name + ")");
        }
        Check(!book.Return(3) && !book.HandOver(3, 0, now), "a returned purpose neither returns nor hands over again");
        Check(book.Reopen(3, request, now) && book.ByAsker(3)->origin == Kind::Questing,
              "the group asks again: it reopens");
    }

    // A lone asker's dungeon remembers no origin and ends, as before: no return, also with a group
    Book book;
    Purpose lone = Make(4, 0, now + 600);
    lone.kind = Kind::Dungeon;
    lone.state = InitialState(0, Kind::Dungeon);
    Check(book.Set(lone, now) == Book::Result::Ok && book.ByAsker(4)->origin == Kind::Meet && !book.Return(4),
          "a lone dungeon request has no origin and does not return");
    Check(book.AttachGroup(4, 40) && book.Move(4, State::Gathering) && book.Move(4, State::Ready) &&
              book.HandOver(4, now + 3600, now) && !book.Return(4) && book.ByAsker(4)->kind == Kind::Dungeon,
          "its party does not return either: it ends");
    // A reopened dungeon that lost its group (a restart without it) ends too
    Purpose groupless = Make(5, 0, now + 600);
    groupless.kind = Kind::Dungeon;
    groupless.origin = Kind::Questing;
    Check(book.Admit(groupless) == Book::Result::Ok && !book.Return(5), "without a group a reopened dungeon ends");

    // Stored origins that do not fit are refused at load
    Purpose meetFrom = Make(6, 60, now + 600);
    meetFrom.origin = Kind::Questing;
    Purpose fromDungeon = Make(7, 70, now + 600);
    fromDungeon.kind = Kind::Dungeon;
    fromDungeon.origin = Kind::Dungeon;
    Purpose questingFrom = questing(8, 80);
    questingFrom.origin = Kind::Questing;
    Purpose unknown = Make(9, 90, now + 600);
    unknown.kind = Kind::Dungeon;
    unknown.origin = static_cast<Kind>(200);
    Check(book.Admit(meetFrom) == Book::Result::Invalid && book.Admit(fromDungeon) == Book::Result::Invalid &&
              book.Admit(questingFrom) == Book::Result::Invalid && book.Admit(unknown) == Book::Result::Invalid &&
              book.Holds(),
          "an origin that does not fit its kind, or an unknown one, is refused");

    // The questing rule's size after the return: the last members to join leave, never the asker or a player
    using Leavers = std::vector<size_t>;
    Check(QuestingLeavers({false, true, true, true, true}, 4) == Leavers{4}, "five: the last to join leaves");
    Check(QuestingLeavers({true, true, false, true, false}, 4) == Leavers{3},
          "the last that may leave goes, not a player or the asker after it");
    Check(QuestingLeavers({false, true, true, true}, 4).empty() && QuestingLeavers({}, 4).empty(),
          "four or fewer: nobody leaves");
    Check(QuestingLeavers({false, false, false, false, false}, 4).empty(), "nobody that may leave: none leaves");
    Check(QuestingLeavers({false, true, true, true, true}, 2) == Leavers{4, 3, 2}, "down to the limit, last first");
}

void Grammars()
{
    SetOrder order;
    Check(ParseSet("meet 0 -8913.2 554.5 93.1", order).empty() && order.seconds == DEFAULT_DEADLINE_SECONDS &&
              order.map == 0 && order.x < -8913.0f,
          "set without seconds takes the default");
    Check(ParseSet("meet 1 1 2 3 20", order).empty() && order.seconds == 20 && order.map == 1, "set with seconds");
    Check(!ParseSet("raids 0 1 2 3", order).empty(), "unknown kind refused");
    Check(!ParseSet("meet 0 1 2", order).empty(), "missing place refused");
    Check(!ParseSet("meet 0 1 2 3 0", order).empty(), "zero seconds refused");
    Check(!ParseSet("meet 0 1 x 3", order).empty(), "non-number refused");
    Check(!ParseSet("meet 0 1 2 3 99999999", order).empty(), "too long refused");
    Check(ParseSet("meet 1 1 2 3 20", order).empty() && order.target == 0, "no target without the word");
    Check(ParseSet("dungeon 1 1 2 3 600 4", order).empty() && order.kind == Kind::Dungeon && order.seconds == 600 &&
              order.target == 4,
          "a dungeon with a catalogue target (WD6a)");
    Check(ParseSet("dungeon 1 1 2 3 600", order).empty() && order.target == 0, "a later set without one clears it");
    Check(!ParseSet("meet 1 1 2 3 600 4", order).empty() && !ParseSet("dungeon 1 1 2 3 600 0", order).empty() &&
              !ParseSet("dungeon 1 1 2 3 600 x", order).empty() && !ParseSet("dungeon 1 1 2 3 600 4 5", order).empty(),
          "a target on another kind, a zero or non-number target, an extra word refused");

    CheckWants wants;
    Check(ParseCheck("members=3 purpose=meet state=gathering", wants) && wants.members == 3u && wants.purposeWanted &&
              wants.purpose == Kind::Meet && wants.state == State::Gathering,
          "check grammar");
    CheckWants none;
    Check(ParseCheck("members=0 purpose=none", none) && none.purposeWanted && !none.purpose, "purpose=none");
    CheckWants bad;
    Check(!ParseCheck("", bad) && !ParseCheck("members=x", bad) && !ParseCheck("color=red", bad) &&
              !ParseCheck("purpose=raids", bad) && !ParseCheck("members", bad),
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

    // Members together in one instance (groups-3 GC9c): a person counts, one between maps or elsewhere does not
    CheckWants together;
    Check(ParseCheck("members=3 inside=34/2", together) && together.inside && together.inside->map == 34 &&
              together.inside->members == 2,
          "inside key parsed");
    std::vector<MemberPlace> places = {{false, true, 34, 7}, {true, true, 34, 7}, {true, true, 0, 0}};
    Check(CheckGaps(together, 3, nullptr, party, places).empty(), "two of three together");
    places[1].instance = 8;
    Check(CheckGaps(together, 3, nullptr, party, places) == "inside 34 want 2 got 1", "two instances are not one");
    places[1] = {true, false, 34, 7};
    Check(CheckGaps(together, 3, nullptr, party, places) == "inside 34 want 2 got 1", "one between maps");
    Check(CheckGaps(together, 3, nullptr, party) == "inside 34 want 2 got 0", "nobody inside");
    CheckWants badInside;
    Check(!ParseCheck("inside=34", badInside) && !ParseCheck("inside=x/2", badInside) &&
              !ParseCheck("inside=34/", badInside),
          "malformed inside refused");
    Check(SecondsLeft(purpose, 1990) == 10 && SecondsLeft(purpose, 2010) == 0, "seconds left");
}

// The stored step and the held end, and the phase and the one clock they become
void PhaseTable()
{
    using PartyRecord::Phase;
    using PartyRecord::Record;
    struct Row
    {
        State state;
        uint8_t step;
        bool held;
        Phase phase;
        uint32_t Record::* clock;  // the way in's; Leaves has the held end's own, Runs the purpose's deadline
    };
    Row const rows[] = {
        {State::Assembling, 0, false, Phase::None, nullptr},
        {State::Assembling, 2, false, Phase::None, nullptr},  // assembly's step, no dungeon's
        {State::Gathering, 0, false, Phase::None, nullptr},
        {State::Gathering, 1, false, Phase::None, nullptr},
        {State::Ready, 0, false, Phase::Waits, &Record::waitsSince},
        {State::Ready, SET_OUT_STEP, false, Phase::SetsOut, &Record::setOutAt},
        {State::Ready, ALL_IN_STEP, false, Phase::AllInside, &Record::setOutAt},
        {State::Ready, RUN_STEP, false, Phase::Runs, nullptr},
        {State::Assembling, 0, true, Phase::Leaves, nullptr},
        {State::Gathering, 0, true, Phase::Leaves, nullptr},
        {State::Ready, 0, true, Phase::Leaves, &Record::waitsSince},
        {State::Ready, SET_OUT_STEP, true, Phase::Leaves, &Record::setOutAt},
        {State::Ready, ALL_IN_STEP, true, Phase::Leaves, &Record::setOutAt},
        {State::Ready, RUN_STEP, true, Phase::Leaves, nullptr},
    };
    for (Kind const kind : {Kind::Dungeon, Kind::Raid})
        for (Row const& row : rows)
        {
            std::string const at = ", " + std::string(KindWord(kind)) + " " + std::string(StateWord(row.state)) + " " +
                                   std::to_string(row.step) + (row.held ? " held" : "");
            Check(PartyRecord::PhaseOf(kind, row.state, row.step, row.held) == row.phase, "phase" + at);
            if (row.state != State::Ready)
                continue;

            // The same state reached by the book's and the record's own moves, a look in each second
            Book book;
            Purpose purpose = Make(7, 70, 9000);
            purpose.kind = kind;
            purpose.state = State::Ready;
            Check(book.Set(purpose, 1) == Book::Result::Ok, "set" + at);
            Record record;
            PartyRecord::Begin(record.waitsSince, 100);
            if (row.step >= SET_OUT_STEP)
            {
                Check(book.SetOut(7), "sets out" + at);
                record.SetOut();
                PartyRecord::Begin(record.setOutAt, 200);
            }
            if (row.step >= ALL_IN_STEP)
            {
                Check(book.AllIn(7), "all in" + at);
                record.refusal.emplace();
                NoteStart(*record.refusal, StartWord::NoTank, 300);
            }
            if (row.step >= RUN_STEP)
            {
                Check(book.RunStarted(7, 9500), "runs" + at);
                record.RunStarted();
            }
            if (row.held)
                Check(record.Hold(EndReason::Failed, 400), "held" + at);

            Check(PartyRecord::PhaseOf(kind, book.ByAsker(7)->state, book.ByAsker(7)->step,
                                       record.heldEnd.has_value()) == row.phase,
                  "phase by its moves" + at);
            Check(record.waitsSince == (row.clock == &Record::waitsSince ? 100u : 0u), "the wait's clock" + at);
            Check(record.setOutAt == (row.clock == &Record::setOutAt ? 200u : 0u),
                  "the entry's clock, not begun again inside" + at);
            Check(record.refusal.has_value() == (row.step == ALL_IN_STEP), "the refused start" + at);
            Check(record.heldEnd.has_value() == row.held && (!row.held || record.heldEnd->since == 400),
                  "the held end's clock" + at);
        }
    for (Kind const kind : {Kind::Meet, Kind::Questing, Kind::EliteQuest, Kind::Company, Kind::Objective})
        for (uint8_t step = 0; step <= RUN_STEP; ++step)
        {
            std::string const at = ", " + std::string(KindWord(kind)) + " " + std::to_string(step);
            Check(PartyRecord::PhaseOf(kind, State::Ready, step, false) == Phase::None, "no phase" + at);
            Check(PartyRecord::PhaseOf(kind, State::Ready, step, true) == Phase::Leaves, "a held end" + at);
        }
}

// The moves the table does not reach: back out, a raid's early end, a second end, another asker
void RecordLife()
{
    using namespace PartyRecord;
    Record out;
    out.setOutAt = 200;
    out.StepOut();
    Check(!out.refusal && out.setOutAt == 200, "back out without a refused start");
    out.refusal = StartRefusal{StartWord::NoTank, 300};
    out.StepOut();
    Check(out.setOutAt == 200 && out.refusal && out.refusal->word == StartWord::NoTank && !out.refusal->since,
          "back out: the entry's clock goes on, the refused start's is broken");

    Record raid;
    raid.waitsSince = 100;
    raid.setOutAt = 200;
    raid.refusal = StartRefusal{StartWord::NoTank, 300};
    raid.CloseWayIn();
    Check(!raid.waitsSince && !raid.setOutAt && raid.refusal, "a closed way in drops the way's clocks");

    Record bots;
    Check(bots.HoldRunEnd(EndReason::Failed, 10) && !bots.HoldRunEnd(EndReason::Done, 20) &&
              bots.heldEnd->reason == EndReason::Failed && bots.heldEnd->since == 10,
          "a party of bots keeps its first end");
    Record company;
    company.persons.emplace();
    Check(company.HoldRunEnd(EndReason::Failed, 10) && !company.Hold(EndReason::Done, 15) &&
              !company.HoldRunEnd(EndReason::Stuck, 15) && company.heldEnd->since == 10,
          "with a person only a done run is a second end");
    Check(company.HoldRunEnd(EndReason::Done, 20) && company.heldEnd->reason == EndReason::Done &&
              company.heldEnd->since == 20 && !company.HoldRunEnd(EndReason::Done, 30) && company.heldEnd->since == 20,
          "a done run after a failed one, once");

    Records records;
    Record& record = records[7];
    record.waitsSince = 1;
    record.setOutAt = 2;
    record.finderJoins = 3;
    record.leaderIn = true;
    record.entries[70] = EntrySeen::Inside;
    record.refusal = StartRefusal{StartWord::NoTank, 4};
    record.persons.emplace().personInAt = 5;
    record.Hold(EndReason::Done, 6);
    records[8].finderJoins = 9;
    PartyRecord::Pass(records, 7, 8);
    Purpose purpose = Make(8, 70, 9000);
    Check(records.size() == 1 && Find(records, 8) == &record && !Find(records, 7), "the record passes whole");
    Check(record.waitsSince == 1 && record.setOutAt == 2 && record.finderJoins == 3 && record.leaderIn &&
              record.entries.at(70) == EntrySeen::Inside && record.refusal->since == 4 && record.heldEnd->since == 6,
          "all of it");
    Check(PersonsOf(records, &purpose) == &*record.persons && record.persons->personInAt == 5, "its person too");
    PartyRecord::Pass(records, 7, 9);
    Check(records.size() == 1, "no record to pass");
    purpose.asker = 7;
    record.persons.reset();
    Check(!PersonsOf(records, nullptr) && !PersonsOf(records, &purpose), "no purpose, no record: no person");
    purpose.asker = 8;
    Check(!PersonsOf(records, &purpose), "a party of bots: no person");
}
}  // namespace

int main()
{
    Moves();
    WordChecks();
    BookRules();
    HandOverRules();
    SetOutRules();
    GoInRules();
    FinderRules();
    AllInRules();
    EntryBoundRules();
    EntryOrders();
    StartRefusalOrders();
    ResumeRules();
    DoorRules();
    RunEndRules();
    HeldEndOrders();
    PhaseTable();
    RecordLife();
    EliteRules();
    ObjectiveRules();
    RaidRules();
    DungeonReturnRules();
    Grammars();
    std::cout << "group-purpose: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
