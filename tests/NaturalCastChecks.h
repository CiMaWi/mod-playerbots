/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NATURALCASTCHECKS_H
#define PLAYERBOTS_NATURALCASTCHECKS_H

#include <algorithm>
#include <cmath>
#include <string>

#include "NaturalCast.h"

// tests/tactics-selftest, suite fake: the pure policy over many hashes
template <typename Check>
void RunFakeChecks(Check&& check)
{
    FakeConfig const config;
    auto const attributesAt = [](uint8 ability, uint8 patience)
    {
        BotAttributeValues values;
        for (uint32 index = 0; index < BOT_ATTRIBUTE_COUNT; ++index)
            values.Value[index] = index >= BOT_ABILITY_COUNT ? 50 : ability;

        values.Value[static_cast<uint32>(BotAttribute::Patience)] = patience;
        return values;
    };

    FakeParams const p99 = ComputeFakeParams(99, attributesAt(99, 50), config);
    FakeParams const p80 = ComputeFakeParams(80, attributesAt(80, 50), config);
    FakeParams const p70 = ComputeFakeParams(70, attributesAt(70, 50), config);
    FakeParams const p60 = ComputeFakeParams(60, attributesAt(60, 50), config);
    FakeParams const p0 = ComputeFakeParams(0, attributesAt(0, 50), config);
    FakeParams const impatient = ComputeFakeParams(99, attributesAt(99, 0), config);
    FakeParams const patient = ComputeFakeParams(99, attributesAt(99, 100), config);

    // Who knows fakes, and the chance by Knowledge
    check(p99.Known && p80.Known && p70.Known && !p60.Known, "fakes are known from skill 70");
    check(p0.Known && p0.ChancePct == config.ChancePctAtSkill99, "skill 0 is full ability");
    check(p70.ChancePct == config.ChancePctAtSkill70 && p99.ChancePct == config.ChancePctAtSkill99,
          "the chance is 40 % at skill 70 and 90 % at 99");
    check(p80.ChancePct > p70.ChancePct && p80.ChancePct < p99.ChancePct, "the chance rises with skill");
    check(p99.RemembersKicks && ComputeFakeParams(39, attributesAt(39, 50), config).RemembersKicks == false,
          "kicks seen used are remembered from skill 40");
    check(impatient.CancelPct == config.CancelPctAtPatience0 && patient.CancelPct == config.CancelPctAtPatience100,
          "the cancel point is 35 % of the bar at Patience 0 and 75 % at 100");
    check(impatient.RepeatMs == config.RepeatMsAtPatience0 && patient.RepeatMs == config.RepeatMsAtPatience100,
          "the gap is 4 s at Patience 0 and 10 s at 100");

    // The cast
    check(FakeCastVerdict(p99, 2500, true) == FakeVerdict::Fake, "a kickable 2.5 s cast may be a bait");
    check(FakeCastVerdict(p99, 1000, true) == FakeVerdict::Short, "a 1 s cast is no bait");
    check(FakeCastVerdict(p99, 2500, false) == FakeVerdict::NotKickable, "a cast no kick interrupts is no bait");
    check(FakeCastVerdict(p60, 2500, true) == FakeVerdict::Unknown, "skill 60 does not fake");
    check(FakeCastVerdict(p99, 3000, true, false) == FakeVerdict::Utility &&
              std::string(FakeVerdictName(FakeVerdict::Utility)) == "utility",
          "a cast outside the fight (conjure mana gem) is no bait");
    FakeParams roomless = p99;
    roomless.MinCastMs = 100;
    check(FakeCastVerdict(roomless, 500, true) == FakeVerdict::Short, "no room between CancelMinMs and the end");

    // The kicker in view
    check(FakeKickerReachYards(FAKE_CLASS_ROGUE, p99) == 8 && FakeKickerReachYards(FAKE_CLASS_MAGE, p99) == 33 &&
              FakeKickerReachYards(FAKE_CLASS_SHAMAN, p99) == 28 && FakeKickerReachYards(FAKE_CLASS_HUNTER, p99) == 33,
          "kick reach: melee 5, Wind Shear 25, Counterspell 30, Silencing Shot capped at 30, plus 3");
    check(FakeKickerReachYards(2, p99) == 0 && FakeKickerReachYards(11, p99) == 0 && FakeKickerReachYards(9, p99) == 0,
          "paladins, druids and warlocks are no kickers");
    check(FakeKickerSees(false, true, p99) && FakeKickerSees(true, false, p99) && !FakeKickerSees(false, false, p99),
          "a kicker faces or targets the bot");
    FakeParams anyFacing = p99;
    anyFacing.KickerNeedFacing = false;
    check(FakeKickerSees(false, false, anyFacing), "KickerNeedFacing 0: any kicker in reach");
    check(FakeKickerLive(false, true) && !FakeKickerLive(true, true) && FakeKickerLive(true, false),
          "a kick seen used takes the kicker out only for a bot that remembers");

    // No fake without an observed kicker, over many casts; with one the share follows the chance
    uint32 const startMs = 100000;
    uint32 fakesWithout = 0;
    uint32 fakes99 = 0;
    uint32 fakes70 = 0;
    uint32 fakesUnknown = 0;
    uint32 const casts = 4000;
    for (uint32 index = 0; index < casts; ++index)
    {
        FakeInput input;
        input.CastMs = 2500;
        input.NowMs = startMs + index * 37;
        input.Hash = FakeCastHash(1000 + index % 17, input.NowMs, 116 + index % 5);
        input.KickersSeen = 0;
        input.KickersLive = 0;
        fakesWithout += DecideFake(p99, input) == FakeVerdict::Fake ? 1 : 0;
        input.KickersSeen = 1;
        input.KickersLive = 1;
        fakes99 += DecideFake(p99, input) == FakeVerdict::Fake ? 1 : 0;
        fakes70 += DecideFake(p70, input) == FakeVerdict::Fake ? 1 : 0;
        fakesUnknown += DecideFake(p60, input) == FakeVerdict::Fake ? 1 : 0;
    }

    check(fakesWithout == 0, "no fake without an observed kicker (" + std::to_string(casts) + " casts)");
    check(fakesUnknown == 0, "no fake below skill 70");
    check(fakes99 * 100 >= casts * (p99.ChancePct - 3) && fakes99 * 100 <= casts * (p99.ChancePct + 3),
          "skill 99 fakes about 90 % of the casts with a kicker (" + std::to_string(fakes99) + ")");
    check(fakes70 * 100 >= casts * (p70.ChancePct - 3) && fakes70 * 100 <= casts * (p70.ChancePct + 3),
          "skill 70 fakes about 40 % of them (" + std::to_string(fakes70) + ")");

    // Memory expiry: a kick seen used takes its kicker out for KickSeenMs, then it counts again
    OpponentMemory memory;
    uint32 const kicker = 4242;
    uint32 const seenMs = 200000;
    memory.NoteKick(kicker, 1766, seenMs);
    auto const live = [&](uint32 atMs, FakeParams const& params)
    { return FakeKickerLive(memory.KickSeenWithin(kicker, atMs, params.KickSeenMs), params.RemembersKicks); };
    check(!live(seenMs + 100, p99), "a kick seen 100 ms ago: the kicker is out");
    check(!live(seenMs + config.KickSeenMs, p99), "a kick seen KickSeenMs ago: still out");
    check(live(seenMs + config.KickSeenMs + 1, p99), "after KickSeenMs the kicker counts again");
    check(!memory.KickSeenWithin(7, seenMs + 100, config.KickSeenMs), "another enemy's kick is not this one's");
    memory.Expire(seenMs + config.KickSeenMs + 1, config.KickSeenMs);
    check(!memory.AnyKickSeenWithin(seenMs + config.KickSeenMs + 1, 60000), "Expire forgets the kick");
    FakeInput remembered;
    remembered.CastMs = 2500;
    remembered.KickersSeen = 1;
    remembered.KickersLive = 0;
    remembered.NowMs = startMs;
    check(DecideFake(p99, remembered) == FakeVerdict::KickSeen, "only a kicker whose kick was seen used: no fake");

    // Cancel times spread over the bar, inside their bounds; Patience moves them
    auto const cancelStats =
        [&](FakeParams const& params, uint32 castMs, double& mean, double& sd, uint32& low, uint32& high)
    {
        double sum = 0.0;
        double squares = 0.0;
        low = castMs;
        high = 0;
        uint32 const draws = 3000;
        for (uint32 index = 0; index < draws; ++index)
        {
            uint32 const ms = PickCancelMs(params, castMs, FakeCastHash(77 + index % 13, 5000 + index * 101, 133));
            sum += ms;
            squares += static_cast<double>(ms) * ms;
            low = std::min(low, ms);
            high = std::max(high, ms);
        }

        mean = sum / draws;
        sd = std::sqrt(std::max(0.0, squares / draws - mean * mean));
    };
    double mean = 0.0;
    double sd = 0.0;
    uint32 low = 0;
    uint32 high = 0;
    cancelStats(p99, 2500, mean, sd, low, high);
    check(low >= config.CancelMinMs && high <= 2500 - config.CancelMinLeftMs,
          "cancels stay between CancelMinMs and CancelMinLeftMs before the end");
    check(mean > 2500 * 0.50 && mean < 2500 * 0.62, "the mean cancel is near 55 % of the bar at Patience 50 (" +
                                                        std::to_string(static_cast<uint32>(mean)) + " ms)");
    check(sd > 120.0, "cancel times spread (sd " + std::to_string(static_cast<uint32>(sd)) + " ms)");
    check(high - low > 600, "cancel times cover a wide part of the bar");
    double meanImpatient = 0.0;
    double meanPatient = 0.0;
    cancelStats(impatient, 2500, meanImpatient, sd, low, high);
    cancelStats(patient, 2500, meanPatient, sd, low, high);
    check(meanImpatient + 500.0 < meanPatient, "patient bots cancel later in the bar");
    check(PickCancelMs(p99, 550, 12345) >= 300 && PickCancelMs(p99, 550, 12345) <= 300,
          "a bar with just enough room cancels at its only point");

    // The pace: the gap and the minute cap
    uint32 gapLow = UINT32_MAX;
    uint32 gapHigh = 0;
    for (uint32 index = 0; index < 1000; ++index)
    {
        uint32 const gap = NextFakeGapMs(p99, FakeCastHash(3, index * 13, 9));
        gapLow = std::min(gapLow, gap);
        gapHigh = std::max(gapHigh, gap);
    }

    check(gapLow >= p99.RepeatMs * 70 / 100 && gapHigh <= p99.RepeatMs * 130 / 100 + 1 && gapHigh - gapLow > 2000,
          "the gap to the next fake is RepeatMs +- 30 %");
    FakeBotState state;
    state.Params = p99;
    state.SpellId = 116;
    state.CastStartMs = startMs;
    state.CastMs = 2500;
    state.CancelAtMs = startMs + 1400;
    state.NoteCancel(startMs + 1410, 7000);
    check(!state.Pending() && state.Fakes == 1 && state.LastCancelPct == 56 && state.LastErrorMs == 10,
          "a cancel ends the pending fake and keeps its point and error");
    FakeInput again;
    again.CastMs = 2500;
    again.KickersSeen = 1;
    again.KickersLive = 1;
    again.NextFakeAtMs = state.NextFakeAtMs;
    again.MinuteStartMs = state.MinuteStartMs;
    again.MinuteFakes = state.MinuteFakes;
    again.NowMs = startMs + 3000;
    check(DecideFake(p99, again) == FakeVerdict::Repeat, "no second fake within the gap");
    again.NowMs = state.NextFakeAtMs;
    again.MinuteFakes = p99.MaxPerMinute;
    check(DecideFake(p99, again) == FakeVerdict::Rate, "no fake past MaxPerMinute in the minute");
    again.NowMs = state.MinuteStartMs + FAKE_MINUTE_MS;
    check(FakeMinuteFakes(again.MinuteStartMs, again.MinuteFakes, again.NowMs) == 0, "the minute's count resets");

    // The cancel's instant at the pre-gate and the baited window
    check(FakeCancelDue(1000, 1000, 40) && FakeCancelDue(1000, 980, 40) && !FakeCancelDue(1000, 979, 40),
          "the cancel comes up to half a tick early");
    check(!FakeCancelDue(1000, 900, 500) && FakeCancelDue(1000, 950, 500), "half a tick is capped at 50 ms");
    check(FakeCancelDue(5, UINT32_MAX - 10, 20) == false && FakeCancelDue(UINT32_MAX - 5, 3, 20),
          "the instant survives the clock's wrap");
    check(FakeBaited(1000, 1300, 300) && !FakeBaited(1000, 1301, 300) && !FakeBaited(0, 100, 300),
          "a kick within 300 ms after the cancel is baited");

    // 13e-decide (HealGuardPct): no fake heal while it is urgent
    {
        FakeInput heal;
        heal.CastMs = 2500;
        heal.KickersSeen = 1;
        heal.KickersLive = 1;
        heal.NowMs = 100000;
        heal.Heal = true;
        heal.HealTargetHpPct = 60;
        bool const lowTarget = DecideFake(p99, heal) == FakeVerdict::Urgent;
        heal.HealTargetHpPct = 70;
        bool const atGuard = DecideFake(p99, heal) != FakeVerdict::Urgent;
        heal.HealTargetHpPct = 90;
        heal.LowestFriendHpPct = 50;
        heal.OnlyHealer = true;
        bool const lowFriend = DecideFake(p99, heal) == FakeVerdict::Urgent;
        heal.OnlyHealer = false;
        bool const otherHealer = DecideFake(p99, heal) != FakeVerdict::Urgent;
        heal.Heal = false;
        heal.HealTargetHpPct = 10;
        heal.OnlyHealer = true;
        bool const damage = DecideFake(p99, heal) != FakeVerdict::Urgent;
        check(lowTarget && atGuard && lowFriend && otherHealer && damage && p99.HealGuardPct == 70,
              "no fake heal on a target below 70 %, nor as the only healer with a friend below 70 %; damage casts as "
              "before");
    }
}

#endif
