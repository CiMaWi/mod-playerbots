/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the group's claims (src/Bot/Engine/GroupClaims.h, combat-foundation CF15, CF.125): a press's
// claim by its effect; I-FP7 (with no miss, one press per claim key, in any order of readers); I-FP8 (a claim ends with
// its time or its key, then the next bot may); I-FP9 (no press at a cast the tool cannot stop); the stable miss draw;
// the rank and its ties. Exit code 1 on a failed check.
#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "DispelRules.h"
#include "GroupClaims.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

using namespace GroupClaims;

constexpr std::uint32_t CAST_FLAG = CombatRecordRules::CAST_FLAG_INTERRUPT;
constexpr std::uint32_t CHANNEL_FLAG = CombatRecordRules::CHANNEL_FLAG_INTERRUPT;
constexpr std::uint32_t SILENCE = CombatRecordRules::PREVENTION_SILENCE;
constexpr std::uint32_t EFFECT_SCHOOL_DAMAGE = 2;

Effects Tool(std::uint32_t effect, std::uint32_t aura, bool lands, std::int32_t misc = 0)
{
    Effects effects{};
    effects[0] = Effect{effect, aura, misc, lands};
    return effects;
}

Effects Kick(bool lands = true) { return Tool(EFFECT_INTERRUPT_CAST, 0, lands); }
Effects Stun(bool lands = true) { return Tool(EFFECT_APPLY_AURA, AURA_MOD_STUN, lands); }
Effects Silence(bool lands = true) { return Tool(EFFECT_APPLY_AURA, AURA_MOD_SILENCE, lands); }

// A stoppable cast: the cast's interrupt flag, silence prevention
Cast Casting(std::uint32_t spell, std::uint32_t start, bool channel = false)
{
    Cast cast;
    cast.running = true;
    cast.channel = channel;
    cast.spell = spell;
    cast.start = start;
    cast.interruptFlags = channel ? 0 : CAST_FLAG;
    cast.channelInterruptFlags = channel ? CHANNEL_FLAG : 0;
    cast.preventionType = SILENCE;
    return cast;
}

Cast Unstoppable(std::uint32_t spell, std::uint32_t start)
{
    Cast cast = Casting(spell, start);
    cast.interruptFlags = 0;
    cast.preventionType = 0;
    return cast;
}

Key ClassifyAt(std::uint64_t unit, bool enemy, Effects const& effects, Cast const& cast = Cast{})
{
    Press press;
    press.unit = unit;
    press.enemy = enemy;
    press.effects = effects;
    press.cast = cast;
    return Classify(press);
}

// FightStops: only a creature's cast that still ran counts
void CountsStopChecks()
{
    Press press;
    press.creature = true;
    Check(CountsStop(Kind::Interrupt, press), "a stop of a creature's cast counts");
    Check(!CountsStop(Kind::Control, press), "a control alone is no stop");
    press.late = true;
    Check(!CountsStop(Kind::Interrupt, press), "a press after the cast's end stopped nothing");
    press.late = false;
    press.creature = false;
    Check(!CountsStop(Kind::Interrupt, press), "a player's guardian or a charmed creature does not count");
}

void ClassifyChecks()
{
    Cast const cast = Casting(100, 5000);
    Key const kick = ClassifyAt(7, true, Kick(), cast);
    Check(kick.kind == Kind::Interrupt && kick.unit == 7 && kick.spell == 100 && kick.start == 5000,
          "a kick at a stoppable cast claims Interrupt on that cast (unit, spell, start)");
    Check(ClassifyAt(7, true, Kick()).kind == Kind::None, "a kick at a unit that casts nothing claims nothing");
    Check(ClassifyAt(7, true, Kick(), Unstoppable(100, 5000)).kind == Kind::None,
          "a kick at a cast it cannot stop claims nothing");
    Check(ClassifyAt(7, true, Kick(false), cast).kind == Kind::None, "a kick that does not land claims nothing");

    Key const stun = ClassifyAt(7, true, Stun(), Unstoppable(101, 6000));
    Check(stun == CastKey(7, 101, 6000),
          "a stun at any cast claims Interrupt on it (the core's stun stops every cast)");
    Check(ClassifyAt(7, true, Stun(false), cast).kind == Kind::None,
          "a stun at a unit immune to it claims nothing, neither Interrupt nor Control");
    Check(ClassifyAt(7, true, Stun()) == UnitKey(Kind::Control, 7),
          "a stun at a unit that casts nothing claims Control");

    Check(ClassifyAt(7, true, Silence(), cast) == CastKey(7, 100, 5000),
          "a silence at a silenceable cast claims Interrupt");
    Check(ClassifyAt(7, true, Silence(), Unstoppable(100, 5000)) == UnitKey(Kind::Control, 7),
          "a silence at a cast it cannot stop claims Control on the unit");
    for (std::uint32_t const aura : {AURA_MOD_FEAR, AURA_MOD_CONFUSE, AURA_MOD_CHARM, AURA_MOD_ROOT})
    {
        Check(ClassifyAt(8, true, Tool(EFFECT_APPLY_AURA, aura, true)) == UnitKey(Kind::Control, 8),
              "a control aura " + std::to_string(aura) + " claims Control");
        Check(ClassifyAt(8, true, Tool(EFFECT_APPLY_AURA, aura, false)).kind == Kind::None,
              "a control aura " + std::to_string(aura) + " that does not land claims nothing");
    }
    Check(ClassifyAt(8, true, Tool(EFFECT_APPLY_AURA, AURA_MOD_FEAR, true), cast) == UnitKey(Kind::Control, 8),
          "a fear at a caster claims Control (CF.125 names interrupt, silence and stun as stops)");

    Key const magic = ClassifyAt(9, false, Tool(EFFECT_DISPEL, 0, true, 1));
    Check(magic == DispelKey(9, 1) && magic.kind == Kind::Dispel, "a dispel claims Dispel on the unit and its type");
    Check(!(ClassifyAt(9, false, Tool(EFFECT_DISPEL, 0, true, 2)) == magic), "another dispel type is another claim");

    Check(ClassifyAt(10, true, Tool(EFFECT_ATTACK_ME, 0, true)) == UnitKey(Kind::Taunt, 10),
          "an attack-me effect on an enemy claims Taunt");
    Check(ClassifyAt(10, true, Tool(EFFECT_APPLY_AURA, AURA_MOD_TAUNT, true)) == UnitKey(Kind::Taunt, 10),
          "a taunt aura on an enemy claims Taunt");
    Check(ClassifyAt(10, false, Tool(EFFECT_ATTACK_ME, 0, true)).kind == Kind::None,
          "a taunt at a friend claims nothing");

    Check(ClassifyAt(0, true, Kick(), cast).kind == Kind::None, "an area press (no unit) claims nothing");
    Check(ClassifyAt(0, true, Stun()).kind == Kind::None, "an area stun (no unit) claims nothing");
    Check(ClassifyAt(11, true, Tool(EFFECT_SCHOOL_DAMAGE, 0, true), cast).kind == Kind::None,
          "a damage spell claims nothing");

    Effects stunTaunt = Stun();
    stunTaunt[1] = Effect{EFFECT_ATTACK_ME, 0, 0, true};
    Check(ClassifyAt(12, true, stunTaunt, cast).kind == Kind::Interrupt, "stun and taunt at a caster: Interrupt first");
    Check(ClassifyAt(12, true, stunTaunt).kind == Kind::Control, "stun and taunt at a unit casting nothing: Control");
    Effects late = Tool(EFFECT_SCHOOL_DAMAGE, 0, true);
    late[2] = Effect{EFFECT_INTERRUPT_CAST, 0, 0, true};
    Check(ClassifyAt(12, true, late, cast).kind == Kind::Interrupt, "an interrupt effect in the third slot counts");
}

// PvP round 2, VZ17a: a silence has two owners, the interrupt rows and the control choice. Whoever presses it first,
// the other bot sees it
void SilenceSeenChecks()
{
    constexpr std::uint32_t STRANGULATE = 47476;
    constexpr std::uint32_t KIDNEY = 408;
    auto const silences = [](std::uint32_t spell) { return spell == STRANGULATE; };
    auto const seen = [&](Store const& mate, std::uint64_t unit, std::uint32_t nowMs, std::uint32_t miss = 0)
    {
        std::array<Store const*, 1> const others{&mate};
        return SeenSilence(std::span<Store const* const>(others), unit, 1, miss, false, nowMs, silences);
    };
    Cast const cast = Casting(100, 5000);
    Store stopped;
    stopped.Write(ClassifyAt(7, true, Silence(), cast), STRANGULATE, 1000, 0);
    Check(seen(stopped, 7, 1100), "a silence that stopped a cast is seen on the unit");
    Check(!seen(stopped, 8, 1100), "on no other");
    Check(!seen(stopped, 7, 9000), "nor once its claim has ended");
    Check(!seen(stopped, 7, 1100, 100), "nor by who misses it");
    Store held;
    held.Write(ClassifyAt(7, true, Silence()), STRANGULATE, 1000, 0);
    Check(seen(held, 7, 1100), "a silence at a unit that casts nothing too");
    Store stun;
    stun.Write(ClassifyAt(7, true, Stun()), KIDNEY, 1000, 0);
    Check(!seen(stun, 7, 1100), "a stun is no silence");
}

// I-FP9 over a flag matrix: Stops is exactly the core's rule, and the pick never takes a cast the tool cannot stop
void StopMatrix()
{
    int cells = 0;
    int stopped = 0;
    for (int tool = 0; tool < 3; ++tool)
        for (bool const lands : {false, true})
            for (bool const running : {false, true})
                for (bool const channel : {false, true})
                    for (std::uint32_t const flags : {0u, CAST_FLAG, 0xFu, 0x7u})
                        for (std::uint32_t const channelFlags : {0u, CHANNEL_FLAG, 0x4u})
                            for (std::uint32_t const prevention : {0u, SILENCE, 2u})
                                for (bool const immune : {false, true})
                                {
                                    Cast cast;
                                    cast.running = running;
                                    cast.channel = channel;
                                    cast.spell = 300;
                                    cast.start = 40;
                                    cast.interruptFlags = flags;
                                    cast.channelInterruptFlags = channelFlags;
                                    cast.preventionType = prevention;
                                    cast.interruptImmune = immune;
                                    Effects const effects = tool == 0   ? Kick(lands)
                                                            : tool == 1 ? Silence(lands)
                                                                        : Stun(lands);
                                    bool const flag = channel ? (channelFlags & 0x8u) != 0 : (flags & 0x8u) != 0;
                                    bool expected = false;
                                    if (running && lands)
                                        expected = tool == 0   ? flag && prevention == 1 && !immune
                                                   : tool == 1 ? prevention == 1
                                                               : true;
                                    bool const stops = Stops(effects, cast);
                                    ++cells;
                                    stopped += stops;
                                    if (stops != expected)
                                        Check(false, "stop rule cell tool " + std::to_string(tool) + " lands " +
                                                         std::to_string(lands) + " running " + std::to_string(running) +
                                                         " channel " + std::to_string(channel) + " flags " +
                                                         std::to_string(flags) + "/" + std::to_string(channelFlags) +
                                                         " prevention " + std::to_string(prevention) + " immune " +
                                                         std::to_string(immune));

                                    Candidate candidate;
                                    candidate.stoppable = stops;
                                    candidate.leftMs = 3000;
                                    candidate.castMs = 3000;
                                    candidate.botTarget = true;
                                    std::array<Candidate, 1> const one{candidate};
                                    if ((Pick(one, 0) == 0) != stops)
                                        Check(false, "I-FP9: the pick follows the stop rule");
                                }
    Check(stopped > 0 && stopped < cells, "the stop matrix has stopped and unstopped cells");
    Check(true, "stop matrix: " + std::to_string(cells) + " cells");

    // The named cells, readable
    Check(Stops(Kick(), Casting(1, 1, true)), "a kick stops a channel by the channel flag");
    Cast channelCastFlagOnly = Casting(1, 1, true);
    channelCastFlagOnly.interruptFlags = CAST_FLAG;
    channelCastFlagOnly.channelInterruptFlags = 0;
    Check(!Stops(Kick(), channelCastFlagOnly), "a channel with only the cast's flag is not stopped by a kick");
    Cast immune = Casting(1, 1);
    immune.interruptImmune = true;
    Check(!Stops(Kick(), immune), "a kick does not stop a caster immune to interrupts");
    Check(Stops(Stun(), immune), "a stun stops a caster immune to interrupts but not to the stun");
    Check(!Stops(Stun(false), Casting(1, 1)), "a stun does not stop a caster immune to it");
    Check(!Stops(Kick(), Unstoppable(1, 1)), "I-FP9: a kick never presses at the unstoppable cast");
    // KE4a: the core's extra interrupt, whatever the tool's own effects do
    Effects extra = Stun(false);
    extra[EXTRA_EFFECT] = ExtraInterrupt(true, true, false);
    Check(Stops(extra, Casting(1, 1)), "KE4a: a creature immune to the stun is stopped by the extra interrupt");
    Check(!Stops(extra, Unstoppable(1, 1)), "KE4a: the extra interrupt stops no unstoppable cast");
    Check(!Stops(extra, immune), "KE4a: the extra interrupt stops no caster immune to interrupts");
    Check(Classify(Press{20, true, extra, Casting(100, 1000)}) == CastKey(20, 100, 1000),
          "KE4a: such a press claims the cast");
    Check(Classify(Press{20, true, extra, Cast{}}).kind == Kind::None,
          "KE4a: with no cast the extra interrupt claims nothing");
    for (int i = 0; i < 7; ++i)
        Check(ExtraInterrupt((i & 1) != 0, (i & 2) != 0, (i & 4) != 0).lands == (i == 3),
              "KE4a: the extra interrupt needs the attribute, a creature and no immunity to it");
    Check(!ExtraInterrupt(true, true, true).lands, "KE4a: no extra interrupt on a creature immune to it");

    Cast ended = Casting(1, 1);
    ended.running = false;
    Check(!Stops(Stun(), ended) && !Stops(Kick(), ended),
          "a cast another stopped (a human's press, seen by its effect) is no cast to stop");
}

void StoreChecks()
{
    Key const a = CastKey(20, 100, 1000);
    Store store;
    store.Write(a, 1766, 1000, 0);
    Check(store.Find(a, 1999) && store.Find(a, 1999)->spellId == 1766, "an instant press claims for 1 s");
    Check(!store.Find(a, 2000), "I-FP8: the claim ends at its end time");
    store.Write(a, 1766, 3000, 1500);
    Check(store.Find(a, 5499) && !store.Find(a, 5500), "a press with a cast time claims for it and 1 s");
    Check(EndOf(10, 0) == 1010 && EndOf(10, 1500) == 2510, "the end is the cast time and 1 s");

    Check(!store.Find(CastKey(20, 100, 1200), 3100), "I-FP8: a new cast of the same unit and spell is a new key");
    Check(!store.Find(CastKey(20, 101, 1000), 3100), "another spell of the unit is another key");
    Check(!store.Find(CastKey(21, 100, 1000), 3100), "another unit is another key");
    Check(!store.Find(UnitKey(Kind::Control, 20), 3100), "a Control key is not the unit's Interrupt claim");

    std::uint32_t const nearWrap = 0xFFFFFE00u;
    Store wrap;
    wrap.Write(a, 1, nearWrap, 0);
    Check(wrap.Find(a, nearWrap + 999u) && !wrap.Find(a, nearWrap + 1000u), "the end holds across the clock's wrap");

    Store renew;
    renew.Write(a, 1, 0, 0);
    renew.Write(a, 2, 100, 0);
    Check(renew.Find(a, 500) && renew.Find(a, 500)->spellId == 2, "the same key again renews its claim");
    Check(renew.Find(a, 1050) != nullptr, "a renewed claim ends with the renewal");

    Store none;
    none.Write(Key{}, 5, 0, 0);
    Check(!none.Find(Key{}, 1), "a press with no claim writes none");

    // Six slots: the seventh claim takes the slot that ends first
    Key const k1 = UnitKey(Kind::Control, 31);
    Key const k2 = UnitKey(Kind::Control, 32);
    Key const k3 = UnitKey(Kind::Control, 33);
    Key const k4 = UnitKey(Kind::Control, 34);
    Key const k5 = UnitKey(Kind::Control, 35);
    Store full;
    full.Write(k1, 1, 0, 3000);
    full.Write(k2, 2, 0, 0);
    full.Write(k3, 3, 0, 2000);
    full.Write(k4, 4, 0, 1000);
    full.Write(UnitKey(Kind::Control, 36), 6, 0, 4000);
    full.Write(UnitKey(Kind::Control, 37), 7, 0, 5000);
    Check(full.Find(k1, 10) && full.Find(k2, 10) && full.Find(k3, 10) && full.Find(k4, 10), "the claims fit");
    full.Write(k5, 5, 10, 0);
    Check(!full.Find(k2, 20), "the seventh claim replaces the one ending first");
    Check(full.Find(k1, 20) && full.Find(k3, 20) && full.Find(k4, 20) && full.Find(k5, 20), "the other claims stay");

    Store reuse;
    reuse.Write(k1, 1, 0, 3000);
    reuse.Write(k2, 2, 0, 0);
    reuse.Write(k3, 3, 0, 2000);
    reuse.Write(k4, 4, 0, 1000);
    reuse.Write(k5, 5, 1500, 0);
    Check(reuse.Find(k1, 1600) && reuse.Find(k3, 1600) && reuse.Find(k4, 1600) && reuse.Find(k5, 1600),
          "an ended slot is taken before a live one");

    // The generic reader: a seen claim of a kind on a unit, its spell
    Store member;
    member.Write(CastKey(40, 200, 100), 72, 100, 0);
    member.Write(UnitKey(Kind::Control, 40), 118, 100, 1500);
    std::array<Store const*, 2> const others{nullptr, &member};
    Check(SeenOn(others, Kind::Control, 40, 1, 0, false, 200) == 118, "the reader finds the control claim's spell");
    Check(SeenOn(others, Kind::Interrupt, 40, 1, 0, false, 200) == 72,
          "the reader finds the interrupt claim on the unit");
    Check(SeenOn(others, Kind::Dispel, 40, 1, 0, false, 200) == 0, "no Dispel claim on the unit");
    Check(SeenOn(others, Kind::Control, 41, 1, 0, false, 200) == 0, "no claim on another unit");
    Check(SeenOn(others, Kind::Control, 40, 1, 0, false, 2600) == 0, "an ended control claim is not seen");
    Check(SeenOn(others, Kind::Control, 40, 1, 100, false, 200) == 0, "a reader that misses all sees none");
    Check(Seen(others, CastKey(40, 200, 100), 1, 0, false, 200), "Seen finds the key in another's store");
    Check(!Seen(others, CastKey(40, 200, 100), 1, 0, false, 1100), "Seen: I-FP8, the claim has ended");
}

void MissChecks()
{
    int misses = 0;
    int draws = 0;
    bool zeroMisses = false;
    bool exemptMisses = false;
    bool tauntMisses = false;
    bool flicker = false;
    for (std::uint64_t reader = 1; reader <= 40; ++reader)
        for (std::uint32_t unit = 1; unit <= 500; ++unit)
        {
            Key const key = (unit % 3 == 0)   ? UnitKey(Kind::Control, unit)
                            : (unit % 3 == 1) ? CastKey(unit, 100 + unit, unit * 7)
                                              : DispelKey(unit, 1);
            bool const miss = Misses(reader, key, 60, false);
            ++draws;
            misses += miss;
            zeroMisses = zeroMisses || Misses(reader, key, 0, false);
            exemptMisses = exemptMisses || Misses(reader, key, 60, true);
            tauntMisses = tauntMisses || Misses(reader, UnitKey(Kind::Taunt, unit), 100, false);

            if (reader <= 8 && unit <= 50)
            {
                Store claimer;
                claimer.Write(key, 1, 1000, 60000);
                std::array<Store const*, 1> const others{&claimer};
                bool const first = Seen(others, key, reader, 60, false, 1000);
                for (std::uint32_t now = 1001; now < 1000 + 50 * 37; now += 37)
                    flicker = flicker || Seen(others, key, reader, 60, false, now) != first;
                flicker = flicker || first == miss;
            }
        }
    double const share = static_cast<double>(misses) / draws;
    Check(share > 0.57 && share < 0.63, "skill 1's 60 % miss chance draws about 60 % (" + std::to_string(share) + ")");
    Check(!zeroMisses, "skill 99 (0 %) never misses");
    Check(!exemptMisses, "an exempt bot never misses");
    Check(!tauntMisses, "a taunt is never missed, not even at 100 %");
    Check(!flicker, "the draw is stable per reader and claim over time (no roll per tick)");

    int differ = 0;
    for (std::uint32_t unit = 1; unit <= 200; ++unit)
        differ += Misses(1, CastKey(unit, 5, 9), 50, false) != Misses(2, CastKey(unit, 5, 9), 50, false);
    Check(differ > 0, "two readers draw apart on the same claim");
}

// I-FP7 and I-FP8 through the whole chain: four bots read, pick, press, classify and claim
int PressesAt(Cast const& cast, std::array<int, 4> const& order, std::uint32_t missPercent, bool exempt,
              std::uint32_t const* times = nullptr)
{
    std::array<Store, 4> stores{};
    std::uint64_t const unit = 500 + cast.spell;
    int presses = 0;
    for (std::size_t step = 0; step < order.size(); ++step)
    {
        int const bot = order[step];
        std::uint32_t const now = times ? times[step] : 2000;
        std::vector<Store const*> others;
        for (int other = 0; other < 4; ++other)
            if (other != bot)
                others.push_back(&stores[static_cast<std::size_t>(other)]);
        std::uint64_t const reader = 1000 + static_cast<std::uint64_t>(bot);

        Candidate candidate;
        candidate.stoppable = Stops(Kick(), cast);
        candidate.claimed = Seen(others, CastKey(unit, cast.spell, cast.start), reader, missPercent, exempt, now);
        candidate.leftMs = 2500;
        candidate.castMs = 3000;
        std::array<Candidate, 1> const casts{candidate};
        if (Pick(casts, 0) != 0)
            continue;

        ++presses;
        Press press;
        press.unit = unit;
        press.enemy = true;
        press.effects = Kick();
        press.cast = cast;
        stores[static_cast<std::size_t>(bot)].Write(Classify(press), 1766, now, 0);
    }
    return presses;
}

void GroupChecks()
{
    std::array<int, 4> order{0, 1, 2, 3};
    std::vector<std::array<int, 4>> orders;
    do
        orders.push_back(order);
    while (std::next_permutation(order.begin(), order.end()));

    bool one = true;
    bool unstoppableNone = true;
    bool exemptOne = true;
    bool atMostFour = true;
    int doubled = 0;
    int casts = 0;
    for (std::uint32_t spell = 1; spell <= 200; ++spell)
        for (std::array<int, 4> const& o : orders)
        {
            Cast const cast = Casting(spell, spell * 11);
            ++casts;
            one = one && PressesAt(cast, o, 0, false) == 1;
            exemptOne = exemptOne && PressesAt(cast, o, 60, true) == 1;
            unstoppableNone = unstoppableNone && PressesAt(Unstoppable(spell, spell * 11), o, 60, false) == 0;
            int const missed = PressesAt(cast, o, 60, false);
            doubled += missed >= 2;
            atMostFour = atMostFour && missed >= 1 && missed <= 4;
        }
    Check(one, "I-FP7: skill 99, four bots, every order of readers: one press per cast");
    Check(exemptOne, "I-FP7: exempt bots at 60 %: one press per cast");
    Check(doubled > 0 && doubled < casts,
          "skill 1: some casts get two presses (" + std::to_string(doubled) + " of " + std::to_string(casts) + ")");
    Check(atMostFour, "skill 1: every cast gets one to four presses");
    Check(unstoppableNone, "I-FP9: a cast that cannot be stopped gets no press");

    // I-FP8: a resisted press keeps the cast running; its claim ends after 1 s and the next bot may
    std::uint32_t const times[4] = {0, 500, 999, 1000};
    Check(PressesAt(Casting(7, 77), {0, 1, 2, 3}, 0, false, times) == 2,
          "I-FP8: after the first claim's end the next bot presses, before it none");
}

Candidate Cand(std::uint32_t leftMs, std::uint32_t castMs)
{
    Candidate c;
    c.stoppable = true;
    c.leftMs = leftMs;
    c.castMs = castMs;
    return c;
}

void RankChecks()
{
    Candidate heal = Cand(1500, 1500);
    heal.heal = true;
    heal.healTargetPct = 50;
    Candidate const longCast = Cand(2000, 3000);
    Candidate const shortCast = Cand(900, 1000);
    Check(Rank(heal) == 2 && Rank(longCast) == 1 && Rank(shortCast) == 0, "the three ranks");

    std::array<Candidate, 3> a{shortCast, longCast, heal};
    std::array<Candidate, 3> b{heal, shortCast, longCast};
    Check(Pick(a, 0) == 2 && Pick(b, 0) == 0, "a heal on a hurt enemy first, in any order");
    std::array<Candidate, 2> c{shortCast, longCast};
    std::array<Candidate, 2> d{longCast, shortCast};
    Check(Pick(c, 0) == 1 && Pick(d, 0) == 0, "a long cast before a short one");

    Candidate full = heal;
    full.healTargetPct = 100;
    Candidate edge = heal;
    edge.healTargetPct = HURT_PCT;
    Candidate hurt = heal;
    hurt.healTargetPct = HURT_PCT - 1;
    Check(Rank(full) == 0 && Rank(edge) == 0 && Rank(hurt) == 2, "a heal ranks first only on a hurt enemy");
    Candidate control = shortCast;
    control.control = true;
    Check(Rank(control) == 2, "a control on one of ours ranks first");
    Candidate channel = shortCast;
    channel.channel = true;
    Candidate area = shortCast;
    area.area = true;
    Check(Rank(channel) == 1 && Rank(area) == 1, "a channel and an area cast rank as long");
    Check(Rank(Cand(1000, LONG_CAST_MS - 1)) == 0 && Rank(Cand(1000, LONG_CAST_MS)) == 1, "2 s is long");

    Candidate target = Cand(2500, 3000);
    target.botTarget = true;
    Candidate early = Cand(2100, 3000);
    std::array<Candidate, 2> t1{early, target};
    std::array<Candidate, 2> t2{target, early};
    Check(Pick(t1, 0) == 1 && Pick(t2, 0) == 0, "at equal rank the bot's target, though it ends later");
    Candidate later = Cand(2600, 3000);
    std::array<Candidate, 2> e1{later, early};
    std::array<Candidate, 2> e2{early, later};
    Check(Pick(e1, 0) == 1 && Pick(e2, 0) == 0, "then the cast that ends first");
    Candidate targetHigher = heal;
    std::array<Candidate, 2> r{target, targetHigher};
    Check(Pick(r, 0) == 1, "rank goes before the bot's target");

    Candidate claimed = heal;
    claimed.claimed = true;
    std::array<Candidate, 2> skip{claimed, shortCast};
    Check(Pick(skip, 0) == 1, "a cast with a seen claim is skipped");
    Candidate stopless = heal;
    stopless.stoppable = false;
    std::array<Candidate, 2> skip2{stopless, shortCast};
    Check(Pick(skip2, 0) == 1, "a cast the tool cannot stop is skipped");
    Candidate ending = heal;
    ending.leftMs = 200;
    std::array<Candidate, 2> skip3{ending, shortCast};
    Check(Pick(skip3, 0) == 1, "a cast with too little left is skipped");
    Check(EnoughLeft(LAND_MARGIN_MS, 0) && !EnoughLeft(LAND_MARGIN_MS - 1, 0) && EnoughLeft(1750, 1500) &&
              !EnoughLeft(1749, 1500),
          "enough left: the press's cast time and the margin");
    std::array<Candidate, 1> tooLate{Cand(1000, 3000)};
    Check(Pick(tooLate, 0) == 0 && Pick(tooLate, 1000) == -1, "a press with a cast time needs that much more left");
    Check(Pick(std::span<Candidate const>(), 0) == -1, "no cast, no pick");
    std::array<Candidate, 3> none{claimed, stopless, ending};
    Check(Pick(none, 0) == -1, "nothing to take, no pick");
}

// KE4a: a creature's summon and area rank with a heal on a hurt unit; a player's cast ranks as before
void CreatureRankChecks()
{
    Candidate bolt = Cand(2500, 3000);
    bolt.creature = true;
    bolt.botTarget = true;
    Candidate quick = Cand(900, 1000);
    quick.creature = true;
    Candidate summon = quick;
    summon.summon = true;
    Candidate area = quick;
    area.area = true;
    Candidate heal = quick;
    heal.heal = true;
    heal.healTargetPct = 50;
    Candidate channel = quick;
    channel.channel = true;
    Check(Rank(summon) == 2 && Rank(area) == 2 && Rank(heal) == 2 && Rank(bolt) == 1 && Rank(channel) == 1 &&
              Rank(quick) == 0,
          "KE4a: a creature's summon, area and heal, then its long casts, then the rest");
    for (Candidate const& first : {summon, area, heal})
    {
        std::array<Candidate, 2> const there{bolt, first};
        std::array<Candidate, 2> const back{first, bolt};
        Check(Pick(there, 0) == 1 && Pick(back, 0) == 0, "KE4a: before the long bolt of the bot's own target");
    }
    Candidate full = heal;
    full.healTargetPct = 100;
    Check(Rank(full) == 0, "KE4a: a creature's heal at a unit that is not hurt stays last");
    Candidate summonTarget = summon;
    summonTarget.botTarget = true;
    std::array<Candidate, 2> const tie{area, summonTarget};
    Check(Pick(tie, 0) == 1, "KE4a: at equal rank still the bot's target");

    // every player's cast: today's three lines
    for (int bits = 0; bits < 64; ++bits)
        for (std::uint32_t const castMs : {1000u, LONG_CAST_MS, 3000u})
            for (std::uint32_t const pct : {HURT_PCT - 1, HURT_PCT})
            {
                Candidate c = Cand(900, castMs);
                c.heal = (bits & 1) != 0;
                c.control = (bits & 2) != 0;
                c.channel = (bits & 4) != 0;
                c.area = (bits & 8) != 0;
                c.summon = (bits & 16) != 0;
                c.botTarget = (bits & 32) != 0;
                c.healTargetPct = pct;
                int const before = (c.heal && pct < HURT_PCT) || c.control         ? 2
                                   : castMs >= LONG_CAST_MS || c.channel || c.area ? 1
                                                                                   : 0;
                if (Rank(c) != before)
                    Check(false, "KE4a: a player's cast ranks as before, bits " + std::to_string(bits));
            }

    using CombatTally::CastKind;
    for (int bits = 0; bits < 16; ++bits)
    {
        bool const heals = (bits & 1) != 0;
        bool const summons = (bits & 2) != 0;
        bool const controls = (bits & 4) != 0;
        CastKind expected = (bits & 8) != 0 ? CastKind::Area : CastKind::Bolt;
        if (controls)
            expected = CastKind::Control;
        if (summons)
            expected = CastKind::Summon;
        if (heals)
            expected = CastKind::Heal;
        Check(KindOf(heals, summons, controls, (bits & 8) != 0) == expected,
              "KE4a: the kind of a cast, bits " + std::to_string(bits));
    }
}

// CF.281 (1): a Dispel claim stops another bot's press for any type its spell removes, not only its key's type
void DispelSeenChecks()
{
    constexpr std::uint32_t CLEANSE = 4987;
    constexpr std::uint32_t REMOVE_CURSE = 475;
    constexpr std::uint32_t POISON = 4;
    constexpr std::uint32_t DISEASE = 3;
    constexpr std::uint32_t MAGIC = 1;
    constexpr std::uint32_t CURSE = 2;
    auto const effectsOf = [](std::uint32_t spell)
    {
        DispelRules::SpellEffects effects{};
        if (spell == CLEANSE)
        {
            effects[0] = DispelRules::SpellEffect{EFFECT_DISPEL, static_cast<std::int32_t>(POISON)};
            effects[1] = DispelRules::SpellEffect{EFFECT_DISPEL, static_cast<std::int32_t>(DISEASE)};
            effects[2] = DispelRules::SpellEffect{EFFECT_DISPEL, static_cast<std::int32_t>(MAGIC)};
        }
        else if (spell == REMOVE_CURSE)
            effects[0] = DispelRules::SpellEffect{EFFECT_DISPEL, static_cast<std::int32_t>(CURSE)};
        return effects;
    };
    Store paladin;
    paladin.Write(DispelKey(30, POISON), CLEANSE, 1000, 0);
    Store mage;
    mage.Write(DispelKey(31, CURSE), REMOVE_CURSE, 1000, 0);
    std::array<Store const*, 2> const others{&paladin, &mage};
    auto const seen = [&](std::uint64_t unit, std::uint32_t type, std::uint32_t now, std::uint32_t miss = 0)
    {
        return SeenWhere(others, Kind::Dispel, unit, 99, miss, false, now,
                         [&](Claim const& claim) { return DispelRules::RemovesType(effectsOf(claim.spellId), type); });
    };
    Check(seen(30, POISON, 1500) && seen(30, MAGIC, 1500) && seen(30, DISEASE, 1500),
          "a Cleanse claim keyed by poison is seen for every type it removes");
    Check(!seen(30, CURSE, 1500), "a claim whose spell does not remove the type stops no press");
    Check(seen(31, CURSE, 1500) && !seen(31, MAGIC, 1500), "a one-type claim covers its type only");
    Check(!seen(32, POISON, 1500), "another unit is not claimed");
    Check(!seen(30, POISON, 2000), "the claim ends with its time");
    Check(!seen(30, POISON, 1500, 100), "a reader that misses the claim does not see it");
    Check(!SeenWhere(std::span<Store const* const>(), Kind::Dispel, 30, 99, 0, false, 1500,
                     [](Claim const&) { return true; }),
          "alone nothing is seen");
}
// PvP targets VG6: goals live beside the claims
void IntentChecks()
{
    Store store;
    Check(!store.IntentOf(Intent::Target, 0), "a new store has no goal");
    Check(store.WriteIntent(Intent::Target, 7, 1000), "a first goal is new");
    Check(!store.WriteIntent(Intent::Target, 7, 2000), "the same one confirmed is not");
    Goal const* goal = store.IntentOf(Intent::Target, 4999);
    Check(goal && goal->unit == 7 && goal->sinceMs == 1000, "confirmed, it keeps its start and lasts longer");
    Check(!store.IntentOf(Intent::Target, 5000), "unconfirmed, it ends");
    Check(!store.WriteIntent(Intent::Target, 7, 6000) && store.IntentOf(Intent::Target, 6100)->sinceMs == 1000,
          "taken up soon after, it is the old one");
    Check(!store.WriteIntent(Intent::Target, 7, 6100, 500) && store.IntentOf(Intent::Target, 8900),
          "a shorter keep does not cut it");
    Check(store.WriteIntent(Intent::Target, 7, 9000 + INTENT_GAP_MS), "taken up long after, it is new");
    Check(store.WriteIntent(Intent::Target, 8, 14500) && store.IntentOf(Intent::Target, 14600)->unit == 8,
          "another unit replaces it");
    Check(!store.IntentOf(Intent::Burst, 6600), "a kind does not answer for another");
    store.EndIntent(Intent::Target, IntentEnd::Reached);
    Check(!store.IntentOf(Intent::Target, 14600), "an ended goal is none");
    Check(!store.WriteIntent(Intent::Burst, 0, 6600), "no unit, no goal");
    Check(!store.WriteIntent(Intent::Hold, 0, 6600) && store.WriteIntent(Intent::Hold, 9, 6600) &&
              store.IntentOf(Intent::Hold, 6700)->unit == 9,
          "a hold names whom it is for");
    Check(store.WriteIntent(Intent::Retreat, 0, 6600) && store.IntentOf(Intent::Retreat, 6700), "a retreat needs none");

    // The clock wraps
    Check(store.WriteIntent(Intent::Burst, 9, 0xFFFFFF00u, 1000) && store.IntentOf(Intent::Burst, 100) &&
              !store.IntentOf(Intent::Burst, 1000),
          "a goal across the clock's turn");

    // Neither pushes the other out
    Store full;
    full.WriteIntent(Intent::Target, 7, 1000, 60000);
    full.WriteIntent(Intent::Burst, 8, 1000, 60000);
    for (std::uint64_t unit = 1; unit <= 3 * SLOTS; ++unit)
        full.Write(UnitKey(Kind::Control, unit), 1, 1000, 30000 + static_cast<std::uint32_t>(unit));
    Check(full.IntentOf(Intent::Target, 2000) && full.IntentOf(Intent::Burst, 2000), "presses evict no goal");
    Store press;
    for (std::uint64_t unit = 1; unit <= SLOTS; ++unit)
        press.Write(UnitKey(Kind::Control, unit), 1, 1000, 30000 + static_cast<std::uint32_t>(unit));
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(Intent::Count); ++i)
        press.WriteIntent(static_cast<Intent>(i), 50 + i, 1000);
    std::size_t kept = 0;
    for (std::uint64_t unit = 1; unit <= SLOTS; ++unit)
        kept += press.Find(UnitKey(Kind::Control, unit), 2000) ? 1 : 0;
    Check(kept == SLOTS, "goals evict no press");
    press.Write(CastKey(99, 5, 6), 1, 1500, 0);
    Check(press.Find(CastKey(99, 5, 6), 1600) && !press.Find(UnitKey(Kind::Control, 1), 1600) &&
              press.Find(UnitKey(Kind::Control, 2), 1600),
          "one press more takes the place of the claim that ends first");

    // The draw of a missed goal: its share, the same while the goal is kept up, new for another mate, goal or start
    std::uint32_t missed = 0;
    std::uint32_t mateDiffers = 0;
    std::uint32_t startDiffers = 0;
    bool steady = true;
    for (std::uint64_t reader = 1; reader <= 10000; ++reader)
    {
        Goal goal{true, 77, 1000, 4000, IntentEnd::None};
        bool const miss = MissesGoal(reader, 5, Intent::Target, goal, 30, false);
        missed += miss;
        goal.endMs = 9000;
        steady = steady && miss == MissesGoal(reader, 5, Intent::Target, goal, 30, false);
        mateDiffers += miss != MissesGoal(reader, 6, Intent::Target, goal, 30, false);
        goal.sinceMs = 1001;
        startDiffers += miss != MissesGoal(reader, 5, Intent::Target, goal, 30, false);
    }
    Check(missed > 2800 && missed < 3200, "a goal is missed as often as the skill says");
    Check(steady, "keeping a goal up draws nothing new");
    Check(mateDiffers > 3500 && startDiffers > 3500, "each mate and each goal has its own draw");
    Goal const missable{true, 77, 1000, 4000, IntentEnd::None};
    Check(
        !MissesGoal(1, 5, Intent::Target, missable, 100, true) && !MissesGoal(1, 5, Intent::Target, missable, 0, false),
        "an exempt or a full reader misses none");
}
}  // namespace

int main()
{
    CountsStopChecks();
    ClassifyChecks();
    SilenceSeenChecks();
    StopMatrix();
    StoreChecks();
    MissChecks();
    GroupChecks();
    RankChecks();
    CreatureRankChecks();
    DispelSeenChecks();
    IntentChecks();

    std::cout << "group-claims: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
