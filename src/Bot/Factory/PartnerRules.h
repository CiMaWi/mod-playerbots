/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PARTNERRULES_H
#define _PLAYERBOT_PARTNERRULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "CompStrength.h"

// Who partners whom in a bot arena team: one score and one pick for founding, joining at login, recruiting and
// refilling, for every team size. A bot is known by its stored spec and skill, so an offline bot scores as an online
// one. Pure: tests/partner-rules-selftest.cpp runs the same code.
namespace PartnerRules
{
constexpr float Unfit = -1.0f;
// Closeness of a candidate whose skill (or whose team's) is unknown
constexpr float UnknownCloseness = 0.5f;
constexpr float MinTemperature = 0.01f;
// The specs of the ten classes; with every spec equally common each has this share of the bots in teams
constexpr float SpecCount = 30.0f;
// One team of three in this many goes without a healer; every team of five has one
constexpr std::uint32_t ThreesWithoutHealer = 5;

// Class synergy: what speaks for a partner where no line-up strengths are known
constexpr float SynergyBase = 0.5f;
constexpr float SynergyFirstHealer = 0.3f;
constexpr float SynergyDamageBesideHealer = 0.2f;
constexpr float SynergyTankAndHealer = 0.1f;
constexpr float SynergySameClass = 0.3f;
constexpr float SynergyNoHealerInThree = 0.2f;

struct Settings
{
    float ToleranceBottom = 40.0f;  // skill points: the largest gap to the team's mean, at the ladder's bottom
    float ToleranceTop = 8.0f;
    float SynergyWeight = 0.4f;
    float StrengthWeightBottom = 0.2f;
    float StrengthWeightTop = 0.5f;
    float RareBonus = 0.1f;  // for a spec no team of the size has; nothing from an average share on
    float TemperatureBottom = 0.25f;
    float TemperatureTop = 0.05f;
};

struct Partner
{
    std::string Spec;  // "class/spec" as the match records name it, or "class" while the spec is not known
    bool SkillKnown = false;
    float Skill = 0.0f;
};

struct Team
{
    std::uint32_t Size = 2;
    // The team's place among the teams of its size, 0 the bottom .. 1 the top
    float Percentile = 0.0f;
    bool HealerExpected = false;
    std::vector<Partner> Members;
};

inline std::string ClassOf(std::string const& spec) { return spec.substr(0, spec.find('/')); }

// By the spec; a bot whose spec is not known counts as a healer when its class can heal
inline bool IsHealer(std::string const& spec)
{
    if (spec.find('/') == std::string::npos)
        return spec == "priest" || spec == "paladin" || spec == "druid" || spec == "shaman";

    return spec == "priest/disc" || spec == "priest/holy" || spec == "paladin/holy" || spec == "druid/resto" ||
           spec == "shaman/resto";
}

inline bool IsTank(std::string const& spec)
{
    if (spec.find('/') == std::string::npos)
        return spec == "warrior" || spec == "deathknight";

    return spec == "warrior/prot" || spec == "paladin/prot";
}

// The specs in alphabetical order with "+" between them
inline std::string LineUp(std::vector<std::string> specs)
{
    std::sort(specs.begin(), specs.end());
    std::string key;
    for (std::string const& spec : specs)
        key += (key.empty() ? "" : "+") + spec;

    return key;
}

// The teams of one size as they stand: what makes a spec rare and a line-up too common
struct Field
{
    std::uint32_t LineUpCap = 0;  // the most teams of one line-up; 0 no cap
    std::uint32_t Bots = 0;
    std::map<std::string, std::uint32_t> Specs;
    std::map<std::string, std::uint32_t> LineUps;

    void Add(std::vector<std::string> const& specs, std::uint32_t size)
    {
        for (std::string const& spec : specs)
        {
            ++Specs[spec];
            ++Bots;
        }

        if (specs.size() == size)
            ++LineUps[LineUp(specs)];
    }
};

// A tenth of the teams wanted may share a line-up
inline std::uint32_t LineUpCap(std::uint32_t teams) { return std::max<std::uint32_t>(1, teams / 10); }

inline bool HealerExpected(std::uint32_t size, std::uint32_t teamKey)
{
    return size >= 5 || (size == 3 && teamKey % ThreesWithoutHealer != 0);
}

inline std::uint32_t MaxHealers(std::uint32_t size) { return size > 2 ? 2 : 1; }

inline float Lerp(float bottom, float top, float percentile)
{
    return bottom + (top - bottom) * std::clamp(percentile, 0.0f, 1.0f);
}

// 0 (poor) .. 1 (good)
inline float ClassSynergy(std::vector<Partner> const& members, std::string const& candidate)
{
    bool teamHealer = false;
    bool teamTank = false;
    std::uint32_t sameClass = 0;
    for (Partner const& member : members)
    {
        teamHealer = teamHealer || IsHealer(member.Spec);
        teamTank = teamTank || IsTank(member.Spec);
        sameClass += ClassOf(member.Spec) == ClassOf(candidate);
    }

    bool const healer = IsHealer(candidate);
    float synergy = SynergyBase - SynergySameClass * static_cast<float>(sameClass);
    if (!teamHealer && healer)
        synergy += SynergyFirstHealer;

    if (teamHealer && !healer && !IsTank(candidate))
        synergy += SynergyDamageBesideHealer;

    if ((teamTank && healer) || (teamHealer && IsTank(candidate)))
        synergy += SynergyTankAndHealer;

    if (members.size() >= 2 && !teamHealer && !healer)
        synergy -= SynergyNoHealerInThree;

    return std::clamp(synergy, 0.0f, 1.0f);
}

// How well a candidate fits a team, about 0 .. 1.1, or Unfit: its skill is out of the team's tolerance, it would be a
// healer too many, it takes the last place of a team that still wants its healer, or its line-up is too common.
// strengths: those of the team's size, or nullptr
inline float Score(Team const& team, Partner const& candidate, CompStrength::SizeTable const* strengths,
                   Field const& field, Settings const& settings)
{
    float skillSum = 0.0f;
    std::uint32_t skillCount = 0;
    std::uint32_t healers = 0;
    std::vector<std::string> specs;
    for (Partner const& member : team.Members)
    {
        specs.push_back(member.Spec);
        healers += IsHealer(member.Spec);
        if (member.SkillKnown)
        {
            skillSum += member.Skill;
            ++skillCount;
        }
    }

    bool const healer = IsHealer(candidate.Spec);
    if (healer && healers >= MaxHealers(team.Size))
        return Unfit;

    if (team.HealerExpected && !healer && !healers && team.Members.size() + 1 >= team.Size)
        return Unfit;

    float closeness = UnknownCloseness;
    if (candidate.SkillKnown && skillCount)
    {
        float const tolerance = std::max(1.0f, Lerp(settings.ToleranceBottom, settings.ToleranceTop, team.Percentile));
        float const gap = std::fabs(candidate.Skill - skillSum / static_cast<float>(skillCount));
        if (gap > tolerance)
            return Unfit;

        closeness = 1.0f - gap / tolerance;
    }

    if (field.LineUpCap && team.Members.size() + 1 == team.Size)
    {
        std::vector<std::string> whole = specs;
        whole.push_back(candidate.Spec);
        auto const it = field.LineUps.find(LineUp(std::move(whole)));
        if (it != field.LineUps.end() && it->second >= field.LineUpCap)
            return Unfit;
    }

    float other = 0.0f;
    float weight = std::clamp(settings.SynergyWeight, 0.0f, 1.0f);
    if (strengths)
    {
        other = CompStrength::Chance(CompStrength::AddedStrength(*strengths, team.Size, specs, candidate.Spec));
        weight = Lerp(settings.StrengthWeightBottom, settings.StrengthWeightTop, team.Percentile);
    }
    else
        other = ClassSynergy(team.Members, candidate.Spec);

    float share = 0.0f;
    if (auto const it = field.Specs.find(candidate.Spec); it != field.Specs.end())
        share = static_cast<float>(it->second) / static_cast<float>(field.Bots) * SpecCount;

    return closeness * (1.0f - weight) + other * weight + settings.RareBonus * std::max(0.0f, 1.0f - share);
}

// One of the fits (roll 0 .. 1): at the top of the ladder nearly always the best, at the bottom a good one more often
// than a poor one. The index, or fits.size() when none fits
inline std::size_t Pick(std::vector<float> const& fits, float percentile, Settings const& settings, float roll)
{
    float best = Unfit;
    for (float fit : fits)
        best = std::max(best, fit);

    if (best < 0.0f)
        return fits.size();

    float const temperature =
        std::max(MinTemperature, Lerp(settings.TemperatureBottom, settings.TemperatureTop, percentile));
    std::vector<float> weights;
    float total = 0.0f;
    for (float fit : fits)
    {
        weights.push_back(fit < 0.0f ? 0.0f : std::exp((fit - best) / temperature));
        total += weights.back();
    }

    float rest = roll * total;
    std::size_t last = fits.size();
    for (std::size_t i = 0; i < weights.size(); ++i)
    {
        if (weights[i] <= 0.0f)
            continue;

        last = i;
        rest -= weights[i];
        if (rest < 0.0f)
            break;
    }

    return last;
}

// Fills a team up to its size from the bots not yet taken (taken grows with it); the new members' indices. Fewer than
// the free places when nobody fits any more. roll() gives 0 .. 1
template <typename Roll>
std::vector<std::size_t> Fill(Team& team, std::vector<Partner> const& bots, std::vector<bool>& taken,
                              CompStrength::SizeTable const* strengths, Field const& field, Settings const& settings,
                              Roll&& roll)
{
    std::vector<std::size_t> joined;
    while (team.Members.size() < team.Size)
    {
        std::vector<float> fits;
        for (std::size_t i = 0; i < bots.size(); ++i)
            fits.push_back(taken[i] ? Unfit : Score(team, bots[i], strengths, field, settings));

        std::size_t const pick = Pick(fits, team.Percentile, settings, roll());
        if (pick >= bots.size())
            break;

        taken[pick] = true;
        joined.push_back(pick);
        team.Members.push_back(bots[pick]);
    }

    return joined;
}
}  // namespace PartnerRules

#endif
