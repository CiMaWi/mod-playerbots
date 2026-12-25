/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of a bot's attention (skill-reaction VS17; Attention.h with Reaction.h): how many it follows and how
// often it looks around by Focus, whom it chooses, and that the answer to what happens elsewhere waits for a look
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Skill ... (tests/selftests.json lists the folders)

#include <algorithm>
#include <cstdio>
#include <vector>

#include "Attention.h"
#include "Reaction.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::printf("FAIL %s\n", what);
}

constexpr uint32 NOW = 500000;

Attention::State Of(uint64 bot, uint8 focus) { return Attention::Begin(bot, Attention::ComputeMind(focus, 1.0f)); }

void Size()
{
    Attention::Mind const weak = Attention::ComputeMind(1, 1.0f);
    Attention::Mind const strong = Attention::ComputeMind(99, 1.0f);
    Check(weak.Follows == 2 && weak.LookEveryMs == 5000, "Focus 1: two more, a look every 5 s");
    Check(strong.Follows == 6 && strong.LookEveryMs == 1200, "Focus 99: six more, a look every 1.2 s");
    Check(Attention::ComputeMind(0, 1.0f).LookEveryMs == 0, "full ability has no limit");
    bool steady = true;
    for (uint8 focus = 2; focus <= 99; ++focus)
    {
        Attention::Mind const less = Attention::ComputeMind(focus - 1, 1.0f);
        Attention::Mind const more = Attention::ComputeMind(focus, 1.0f);
        steady = steady && more.Follows >= less.Follows && more.LookEveryMs < less.LookEveryMs &&
                 more.Follows <= Attention::MOST;
    }
    Check(steady, "every point of Focus helps");
}

void Looks()
{
    bool ordered = true;
    bool agree = true;
    uint32 different = 0;
    for (uint64 bot = 1; bot <= 200; ++bot)
    {
        Attention::State const state = Of(bot, 20);
        uint32 const every = state.Of.LookEveryMs;
        uint32 look = Attention::NextLook(state, NOW);
        different += look != Attention::NextLook(Of(bot + 1, 20), NOW) ? 1 : 0;
        for (uint32 i = 0; i < 50; ++i)
        {
            uint32 const next = Attention::NextLook(state, look + 1);
            ordered = ordered && next - look >= every / 2 - 1 && next - look <= every + every / 2 + 1;
            // Whoever asks between the two gets these two
            uint32 const between = look + (next - look) / 2;
            agree = agree && Attention::NextLook(state, between) == next &&
                    Attention::LastLook(state, between) == look && Attention::LastLook(state, look) == look &&
                    Attention::NextLook(state, look) == look;
            look = next;
        }
    }
    Check(ordered, "two looks are a half to one and a half stretches apart");
    Check(agree, "the moments do not depend on who asks when");
    Check(different > 190, "every bot looks at its own moments");
}

void Whom()
{
    Attention::State state = Of(7, 1);
    std::vector<Attention::Candidate> around = {
        {1, 30.0f, false}, {2, 12.0f, false}, {3, 20.0f, true}, {4, 14.0f, true}, {5, 40.0f, false}};
    Check(Attention::HasToChoose(state, NOW), "nobody chosen yet");
    Attention::Choose(state, around, false, NOW);
    Check(state.Count == 2 && Attention::Find(state, 2) && Attention::Find(state, 4),
          "two are followed: the near enemy, and the near friend before the enemy far off");
    Check(!Attention::HasToChoose(state, NOW), "chosen until the next look");
    uint32 const look = Attention::NextLook(state, NOW + 1);
    Check(Attention::HasToChoose(state, look), "a look chooses anew");

    // 1 comes a little nearer than 4 counts: the one followed so far stays; clearly nearer it takes the place
    uint32 const since = Attention::Find(state, 4)->SinceMs;
    around = {{1, 25.0f, false}, {2, 12.0f, false}, {4, 14.0f, true}};
    Attention::Choose(state, around, false, look);
    Check(Attention::Find(state, 4) && Attention::Find(state, 4)->SinceMs == since, "no change for a few yards");
    around = {{1, 10.0f, false}, {2, 12.0f, false}, {4, 14.0f, true}};
    uint32 const later = Attention::NextLook(state, look + 1);
    Attention::Choose(state, around, false, later);
    Check(Attention::Find(state, 1) && Attention::Find(state, 1)->SinceMs == later && !Attention::Find(state, 4),
          "who is clearly nearer is followed from that look on");

    Attention::State healer = Of(7, 1);
    around = {{1, 10.0f, false}, {2, 12.0f, false}, {3, 20.0f, true}, {4, 14.0f, true}};
    Attention::Choose(healer, around, true, NOW);
    Check(Attention::Find(healer, 3) && Attention::Find(healer, 4), "a healer looks to its friends first");

    Attention::State strong = Of(7, 99);
    Attention::Choose(strong, around, false, NOW);
    Check(strong.Count == 4, "a strong bot follows all of a small fight");
    Attention::Choose(strong, {}, false, NOW);
    Check(strong.Count == 0, "nobody around");
}

void Noticing()
{
    Attention::State state = Of(11, 20);
    std::vector<Attention::Candidate> around = {
        {1, 5.0f, false}, {2, 6.0f, false}, {3, 7.0f, false}, {4, 60.0f, false}};
    Attention::Choose(state, around, false, NOW);
    Check(Attention::NoticedMs(state, 1, NOW) == 0, "who is followed is seen at once");
    uint32 const seen = Attention::NoticedMs(state, 4, NOW);
    Check(seen >= NOW && seen == Attention::NextLook(state, NOW), "another at the next look");
    Check(Attention::NoticedMs(state, 1, state.ChosenMs - 10) == state.ChosenMs, "or at the look that chose him");
    Check(Attention::NoticedMs(Of(11, 0), 4, NOW) == 0, "full ability sees at once");
}

// The reaction to an event outside of what the bot follows
void Answers()
{
    using namespace SkillReaction;
    ReactionParams const params;
    Bot bot;
    bot.Guid = 5;
    bot.State = ComputeReactionState(params, 50, 1.0f);
    Key key{Kind::Cast, 77, 100, NOW, 9};

    Ring plain;
    Event const seen = SkillReaction::Open(plain, bot, params, key, NOW);
    Ring ring;
    key.NoticedMs = NOW + 1500;
    Event& event = SkillReaction::Open(ring, bot, params, key, NOW);
    Check(event.DueMs == seen.DueMs + 1500 && event.FloorMs == seen.FloorMs + 1500,
          "the whole reaction comes after the look");
    Check(!IsOpen(event, NOW + 1499) && OpenEvents(ring, NOW + 1499) == 0, "what is not noticed does not weigh");
    Check(IsOpen(event, NOW + 1500), "from the look on it does");
    Check(!Passes(ring, event, NOW + 1400), "no answer before the look");

    // Asked again it stays; once the bot turns to him, it is noticed there and then, and never later
    Check(SkillReaction::Open(ring, bot, params, key, NOW + 100).DueMs == seen.DueMs + 1500, "asked again: the same");
    key.NoticedMs = 0;
    Event& turned = SkillReaction::Open(ring, bot, params, key, NOW + 400);
    Check(turned.AtMs == NOW + 400 && turned.DueMs == seen.DueMs + 400, "the bot turns to him: noticed now");
    key.NoticedMs = NOW + 9000;
    Check(SkillReaction::Open(ring, bot, params, key, NOW + 500).DueMs == seen.DueMs + 400,
          "what is noticed stays noticed");

    // A bar gone before the look is never answered
    Ring gone;
    key.NoticedMs = NOW + 2000;
    Event& missed = SkillReaction::Open(gone, bot, params, key, NOW);
    Pick(missed, NOW + 1800);
    Ended(missed, bot, params, NOW + 1500, NOW + 1800);
    bool passes = false;
    for (uint32 at = NOW + 1500; at < NOW + 8000; at += 50)
        passes = passes || Passes(gone, missed, at);
    Check(!passes, "a cast that is over before the look is never answered");

    // What has no visible start: opened now, noticed at the look, asked at every check
    Ring control;
    Key const other{Kind::Control, 78, 0, NOW, 0, NOW + 3000};
    SkillReaction::Open(control, bot, params, other, NOW);
    bool early = false;
    uint32 first = 0;
    for (uint32 at = NOW; at < NOW + 8000 && !first; at += 100)
    {
        Key again = other;
        again.StartMs = at;
        again.NoticedMs = at + 3000;
        Event& asked = SkillReaction::Open(control, bot, params, again, at);
        if (Passes(control, asked, at))
            first = at;
        early = early || (first && first < NOW + 3000);
    }
    Check(first && !early, "a chance outside is taken after the look, once and not put off by asking");
}
}  // namespace

int main()
{
    Size();
    Looks();
    Whom();
    Noticing();
    Answers();
    std::printf("attention: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
