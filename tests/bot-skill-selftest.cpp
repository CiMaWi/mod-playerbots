/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of what a hidden skill derives (src/Bot/Skill/BotSkillProfile.h): every number for the skills 0, 1,
// 50 and 99, three guids and two config sets, against the values printed by the code before BotSkill existed
// (BotTactics::SetSkill at 68ae54fd). Tactics added after those values were printed stand behind them in TacticId and
// are left out of the line. A printed value depends on its place in TacticId, so a removed tactic shortens the lists at
// their end.
#include <algorithm>
#include <cstdio>
#include <format>
#include <optional>
#include <string>

#include "BotSkillProfile.h"

namespace
{
// The two config sets and the guids of the comparison: set 0 = the struct defaults, set 1 = a non-neutral set
struct Inputs
{
    SkillConfig Skill;
    BotAttributeParams Attributes;
    TacticGateParams Gate;
    std::array<TacticSettings, TACTIC_COUNT> Tactics{};
    ReactionParams Reaction;
};

Inputs MakeInputs(int set)
{
    Inputs in;
    in.Reaction.MedianMsAtSkill1 = 690.0f;  // the default when the values were printed
    // as were these: every ability the skill itself, every trait neutral
    in.Attributes.Loading.fill(1.0f);
    std::fill(in.Attributes.Loading.begin() + BOT_ABILITY_COUNT, in.Attributes.Loading.end(), 0.0f);
    in.Attributes.Spread.fill(0.0f);
    if (set == 0)
        return in;

    in.Skill.NoticeMissPercentLow = 60;
    in.Skill.NoticeMissPercentHigh = 0;
    in.Skill.NoticeActive = true;
    in.Gate.CurveExponent = 2.0f;
    in.Gate.EffortAtSkill1 = 40;
    in.Gate.EffortSpread = 10;
    in.Gate.StyleSpread = 20;
    for (uint32 index = 0; index < BOT_ABILITY_COUNT; ++index)
        in.Attributes.Loading[index] = 0.6f;
    for (uint32 index = BOT_ABILITY_COUNT; index < BOT_ATTRIBUTE_COUNT; ++index)
        in.Attributes.Spread[index] = 1.0f;
    for (uint32 index = 0; index < TACTIC_COUNT; ++index)
        in.Tactics[index] = TacticSettings{false, static_cast<uint8>((index * 17) % 101), 20, 90};
    return in;
}

// The tactics the printed values hold: those before the ones positioning added (VP14a to VP16)
constexpr uint32 PRINTED_TACTICS = static_cast<uint32>(TacticId::Stand);
static_assert(PRINTED_TACTICS == 4);

constexpr uint64 GUIDS[] = {1, 4711, 123456};
constexpr uint8 SKILLS[] = {0, 1, 50, 99};

// Every derived number of one bot, as one line of text
std::string Dump(int set, uint64 guid, uint8 skill, BotAttributeValues const& attributes, TacticGateState const& gate,
                 ReactionState const& reaction, ReactionTypeState const& types, uint32 miss)
{
    std::string text = std::format("set {} guid {} skill {} attr", set, guid, skill);
    for (uint8 value : attributes.Value)
        text += std::format(" {}", value);
    text += std::format(" gate {} {} from", gate.KnownMask & ((1u << PRINTED_TACTICS) - 1u), gate.Effort);
    for (uint32 index = 0; index < PRINTED_TACTICS; ++index)
        text += std::format(" {}", gate.KnownFrom[index]);
    text += " use";
    for (uint32 index = 0; index < PRINTED_TACTICS; ++index)
        text += std::format(" {}", gate.UseChance[index]);
    text += " style";
    for (uint8 value : gate.Style)
        text += std::format(" {}", value);
    text +=
        std::format(" react {:.9g} {:.9g} types {:.9g} {} {} {:.9g} ease", reaction.Mu, reaction.Sigma,
                    types.HickMsPerDoubling, types.LoadMsPerEvent, types.LoadMissPercentPerEvent, types.LoadTopProtect);
    for (uint32 value : types.EaseMs)
        text += std::format(" {}", value);
    text += std::format(" think {} {} {} {} ahead {:.9g}", types.ThinkShortcutMs, types.ThinkDeepMs,
                        types.ThinkDeepPercent, types.PatienceWaitMs, types.AnticipateShare);
    text += std::format(" miss {}", miss);
    return text;
}

constexpr char const* EXPECTED[] = {
    "set 0 guid 1 skill 0 attr 0 0 0 0 0 0 0 0 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100 style 50 50"
    " 50 react 5.39362764 0.25 types 0 0 0 0 ease 0 0 0 0 think 0 0 0 0 ahead 0 miss 0",
    "set 0 guid 1 skill 1 attr 1 1 1 1 1 1 1 1 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100 style 50 50"
    " 50 react 6.53669167 0.449999988 types 120 200 10 0 ease 0 250 450 450 think 40 400 0 750 ahead 0.150000006 miss"
    " 0",
    "set 0 guid 1 skill 50 attr 50 50 50 50 50 50 50 50 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100"
    " style 50 50 50 react 6.12029743 0.349999994 types 85 140 6 0.400000006 ease 0 165 235 315 think 30 275 50 750"
    " ahead 0.150000006 miss 0",
    "set 0 guid 1 skill 99 attr 99 99 99 99 99 99 99 99 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100"
    " style 50 50 50 react 5.39362764 0.25 types 50 80 2 0.800000012 ease 0 80 120 180 think 20 150 100 750 ahead "
    "0.150000006"
    " miss 0",
    "set 0 guid 4711 skill 0 attr 0 0 0 0 0 0 0 0 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100 style 50"
    " 50 50 react 5.39362764 0.25 types 0 0 0 0 ease 0 0 0 0 think 0 0 0 0 ahead 0 miss 0",
    "set 0 guid 4711 skill 1 attr 1 1 1 1 1 1 1 1 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100 style 50"
    " 50 50 react 6.53669167 0.449999988 types 120 200 10 0 ease 0 250 450 450 think 40 400 0 750 ahead 0.150000006"
    " miss 0",
    "set 0 guid 4711 skill 50 attr 50 50 50 50 50 50 50 50 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100"
    " style 50 50 50 react 6.12029743 0.349999994 types 85 140 6 0.400000006 ease 0 165 235 315 think 30 275 50 750"
    " ahead 0.150000006 miss 0",
    "set 0 guid 4711 skill 99 attr 99 99 99 99 99 99 99 99 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100"
    " style 50 50 50 react 5.39362764 0.25 types 50 80 2 0.800000012 ease 0 80 120 180 think 20 150 100 750 ahead "
    "0.150000006"
    " miss 0",
    "set 0 guid 123456 skill 0 attr 0 0 0 0 0 0 0 0 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100 style 50"
    " 50 50 react 5.39362764 0.25 types 0 0 0 0 ease 0 0 0 0 think 0 0 0 0 ahead 0 miss 0",
    "set 0 guid 123456 skill 1 attr 1 1 1 1 1 1 1 1 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100 style 50"
    " 50 50 react 6.53669167 0.449999988 types 120 200 10 0 ease 0 250 450 450 think 40 400 0 750 ahead 0.150000006"
    " miss 0",
    "set 0 guid 123456 skill 50 attr 50 50 50 50 50 50 50 50 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100"
    " style 50 50 50 react 6.12029743 0.349999994 types 85 140 6 0.400000006 ease 0 165 235 315 think 30 275 50 750"
    " ahead 0.150000006 miss 0",
    "set 0 guid 123456 skill 99 attr 99 99 99 99 99 99 99 99 50 50 50 50 gate 15 100 from 0 0 0 0 use 100 100 100 100"
    " style 50 50 50 react 5.39362764 0.25 types 50 80 2 0.800000012 ease 0 80 120 180 think 20 150 100 750 ahead "
    "0.150000006"
    " miss 0",
    "set 1 guid 1 skill 0 attr 0 0 0 0 0 0 0 0 50 50 50 50 gate 15 100 from 0 27 32 65 use 100 100 100 100 style 50"
    " 50 50 react 5.39362764 0.25 types 0 0 0 0 ease 0 0 0 0 think 0 0 0 0 ahead 0 miss 0",
    "set 1 guid 1 skill 1 attr 21 21 21 21 21 21 21 21 29 71 69 76 gate 1 62 from 0 27 32 65 use 46 46 46 46 style 29"
    " 71 69 react 6.24947023 0.376697183 types 94.3440247 156 7 0.293211192 ease 0 188 351 351 think 33 308 37 1035"
    " ahead 0.150000006 miss 38",
    "set 1 guid 1 skill 50 attr 50 50 50 50 50 50 50 50 29 71 69 76 gate 7 85 from 0 27 32 65 use 73 73 73 73 style"
    " 29 71 69 react 5.82156563 0.300000012 types 67.5 110 4 0.600000024 ease 0 123 178 248 think 25 213 75 1035"
    " ahead 0.150000006 miss 15",
    "set 1 guid 1 skill 99 attr 79 79 79 79 79 79 79 79 29 71 69 76 gate 15 98 from 0 27 32 65 use 87 87 87 87 style"
    " 29 71 69 react 5.47886753 0.258329868 types 52.915451 85 2 0.766680539 ease 0 87 130 191 think 21 160 96 1035"
    " ahead 0.150000006 miss 2",
    "set 1 guid 4711 skill 0 attr 0 0 0 0 0 0 0 0 50 50 50 50 gate 15 100 from 0 25 40 36 use 100 100 100 100 style"
    " 50 50 50 react 5.39362764 0.25 types 0 0 0 0 ease 0 0 0 0 think 0 0 0 0 ahead 0 miss 0",
    "set 1 guid 4711 skill 1 attr 21 21 21 21 21 21 21 21 51 78 31 32 gate 1 62 from 0 25 40 36 use 46 46 46 46 style"
    " 51 78 31 react 6.24947023 0.376697183 types 94.3440247 156 7 0.293211192 ease 0 188 351 351 think 33 308 37 465"
    " ahead 0.150000006 miss 38",
    "set 1 guid 4711 skill 50 attr 50 50 50 50 50 50 50 50 51 78 31 32 gate 15 85 from 0 25 40 36 use 73 73 73 73"
    " style 51 78 31 react 5.82156563 0.300000012 types 67.5 110 4 0.600000024 ease 0 123 178 248 think 25 213 75 465"
    " ahead 0.150000006 miss 15",
    "set 1 guid 4711 skill 99 attr 79 79 79 79 79 79 79 79 51 78 31 32 gate 15 98 from 0 25 40 36 use 87 87 87 87"
    " style 51 78 31 react 5.47886753 0.258329868 types 52.915451 85 2 0.766680539 ease 0 87 130 191 think 21 160 96"
    " 465 ahead 0.150000006 miss 2",
    "set 1 guid 123456 skill 0 attr 0 0 0 0 0 0 0 0 50 50 50 50 gate 15 100 from 0 29 31 64 use 100 100 100 100 style"
    " 50 50 50 react 5.39362764 0.25 types 0 0 0 0 ease 0 0 0 0 think 0 0 0 0 ahead 0 miss 0",
    "set 1 guid 123456 skill 1 attr 21 21 21 21 21 21 21 21 39 53 40 32 gate 1 62 from 0 29 31 64 use 46 46 46 46"
    " style 39 53 40 react 6.24947023 0.376697183 types 94.3440247 156 7 0.293211192 ease 0 188 351 351 think 33 308"
    " 37 600 ahead 0.150000006 miss 38",
    "set 1 guid 123456 skill 50 attr 50 50 50 50 50 50 50 50 39 53 40 32 gate 7 85 from 0 29 31 64 use 73 73 73 73"
    " style 39 53 40 react 5.82156563 0.300000012 types 67.5 110 4 0.600000024 ease 0 123 178 248 think 25 213 75 600"
    " ahead 0.150000006 miss 15",
    "set 1 guid 123456 skill 99 attr 79 79 79 79 79 79 79 79 39 53 40 32 gate 15 98 from 0 29 31 64 use 87 87 87 87"
    " style 39 53 40 react 5.47886753 0.258329868 types 52.915451 85 2 0.766680539 ease 0 87 130 191 think 21 160 96"
    " 600 ahead 0.150000006 miss 2",
};
}  // namespace

int main()
{
    unsigned checks = 0;
    unsigned failed = 0;
    for (int set = 0; set < 2; ++set)
        for (uint64 guid : GUIDS)
            for (uint8 skill : SKILLS)
            {
                Inputs const in = MakeInputs(set);
                BotSkillProfile const profile = ComputeBotSkillProfile(in.Skill, in.Attributes, in.Gate, in.Tactics,
                                                                       in.Reaction, skill, skill, guid);
                std::string const text = Dump(set, guid, skill, profile.attributes, profile.tacticGate,
                                              profile.reactionState, profile.reactionTypes, profile.noticeMissPercent);
                if (text != EXPECTED[checks])
                {
                    std::printf("FAIL %u\n  got      %s\n  expected %s\n", checks, text.c_str(), EXPECTED[checks]);
                    ++failed;
                }

                ++checks;
            }

    // VS19: the personality's traits replace the drawn ones everywhere, and nothing else; none at skill 0
    BotStyle const style{StyleFromTrait(-100), StyleFromTrait(100), StyleFromTrait(41)};
    auto const expect = [&](bool ok, char const* what)
    {
        ++checks;
        if (ok)
            return;

        ++failed;
        std::printf("FAIL %s\n", what);
    };
    expect(style.Aggression == 0 && style.Caution == 100 && style.Patience == 70 && StyleFromTrait(0) == 50,
           "a trait's place on the 0-100 scale");
    for (int set = 0; set < 2; ++set)
    {
        Inputs const in = MakeInputs(set);
        auto const compute = [&](uint8 skill, std::optional<BotStyle> const& given)
        {
            return ComputeBotSkillProfile(in.Skill, in.Attributes, in.Gate, in.Tactics, in.Reaction, skill, skill, 4711,
                                          given);
        };
        BotSkillProfile const plain = compute(50, std::nullopt);
        BotSkillProfile const styled = compute(50, style);
        BotAttributeValues const& traits = styled.attributes;
        expect(traits.Get(BotAttribute::Aggression) == 0 && traits.Get(BotAttribute::Caution) == 100 &&
                   traits.Get(BotAttribute::Patience) == 70,
               "the attributes hold the personality");
        expect(styled.tacticGate.Style[0] == 0 && styled.tacticGate.Style[1] == 100 && styled.tacticGate.Style[2] == 70,
               "the tactics' style is the personality");
        expect(styled.reactionTypes.PatienceWaitMs != plain.reactionTypes.PatienceWaitMs,
               "the patient wait reads the personality");
        expect(std::equal(traits.Value.begin(), traits.Value.begin() + BOT_ABILITY_COUNT,
                          plain.attributes.Value.begin()) &&
                   traits.Get(BotAttribute::Teamwork) == plain.attributes.Get(BotAttribute::Teamwork) &&
                   styled.reactionState.Mu == plain.reactionState.Mu,
               "no ability changes with the personality");
        expect(compute(0, style).attributes.Value == compute(0, std::nullopt).attributes.Value,
               "full ability has no personality");
    }

    std::printf("bot-skill selftest: %u passed, %u failed\n", checks - failed, failed);
    return failed ? 1 : 0;
}
