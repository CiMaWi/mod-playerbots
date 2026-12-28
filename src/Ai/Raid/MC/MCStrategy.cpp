/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MCStrategy.h"
#include "MCHelpers.h"
#include "MCMultipliers.h"
#include "Playerbots.h"
#include "RtiTargetValue.h"
#include "Strategy.h"

using namespace MoltenCoreHelpers;

namespace
{
using EncounterGate::GENERAL;
using EncounterGate::Kind;

// DungeonEncounter ids
enum Encounters : uint32
{
    ENCOUNTER_LUCIFRON = 663,
    ENCOUNTER_MAGMADAR = 664,
    ENCOUNTER_GEHENNAS = 665,
    ENCOUNTER_GARR = 666,
    ENCOUNTER_SHAZZRAH = 667,
    ENCOUNTER_BARON_GEDDON = 668,
    ENCOUNTER_SULFURON_HARBINGER = 669,
    ENCOUNTER_GOLEMAGG = 670,
    ENCOUNTER_MAJORDOMO_EXECUTUS = 671,
    ENCOUNTER_RAGNAROS = 672
};

constexpr EncounterGate::Row ENCOUNTER_TABLE[] = {
    {Kind::Trigger, "mc lucifron shadow resistance", ENCOUNTER_LUCIFRON},
    {Kind::Trigger, "mc magmadar fire resistance", ENCOUNTER_MAGMADAR},
    {Kind::Trigger, "mc gehennas shadow resistance", ENCOUNTER_GEHENNAS},
    {Kind::Trigger, "mc garr fire resistance", ENCOUNTER_GARR},
    {Kind::Trigger, "mc baron geddon fire resistance", ENCOUNTER_BARON_GEDDON},
    {Kind::Trigger, "mc living bomb debuff", ENCOUNTER_BARON_GEDDON},
    {Kind::Trigger, "mc baron geddon inferno", ENCOUNTER_BARON_GEDDON},
    {Kind::Trigger, "mc shazzrah ranged", ENCOUNTER_SHAZZRAH},
    {Kind::Trigger, "mc sulfuron harbinger fire resistance", ENCOUNTER_SULFURON_HARBINGER},
    {Kind::Trigger, "mc golemagg fire resistance", ENCOUNTER_GOLEMAGG},
    {Kind::Trigger, "mc golemagg mark boss", ENCOUNTER_GOLEMAGG},
    {Kind::Trigger, "mc golemagg is main tank", ENCOUNTER_GOLEMAGG},
    {Kind::Trigger, "mc golemagg is assist tank", ENCOUNTER_GOLEMAGG},
    {Kind::Trigger, "mc golemagg magma splash", ENCOUNTER_GOLEMAGG},
    {Kind::Trigger, "mc golemagg is healer", ENCOUNTER_GOLEMAGG},
    {Kind::Trigger, "mc majordomo shadow resistance", ENCOUNTER_MAJORDOMO_EXECUTUS},
    {Kind::Trigger, "mc majordomo damage shield", ENCOUNTER_MAJORDOMO_EXECUTUS},
    {Kind::Trigger, "mc ragnaros fire resistance", ENCOUNTER_RAGNAROS},
    {Kind::Trigger, "mc core hound mark", GENERAL},
    {Kind::Trigger, "mc in lava", GENERAL},
    {Kind::Multiplier, "garr disable dps aoe multiplier", ENCOUNTER_GARR},
    {Kind::Multiplier, "baron geddon ability multiplier", ENCOUNTER_BARON_GEDDON},
    {Kind::Multiplier, "golemagg multiplier", ENCOUNTER_GOLEMAGG},
    {Kind::Multiplier, "majordomo reflection multiplier", ENCOUNTER_MAJORDOMO_EXECUTUS},
    {Kind::Exclusion, "golemagg core ragers", ENCOUNTER_GOLEMAGG},
    {Kind::Exclusion, "majordomo", ENCOUNTER_MAJORDOMO_EXECUTUS},
    {Kind::Exclusion, "core hounds", GENERAL},
};
}  // namespace

EncounterGate::Table RaidMcStrategy::GetEncounterTable() const { return ENCOUNTER_TABLE; }

void RaidMcStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // Lucifron
    triggers.push_back(
        new TriggerNode("mc lucifron shadow resistance",
                        { NextAction("mc lucifron shadow resistance", ACTION_RAID) }));

    // Magmadar
    // TODO: tremor totem, or general anti-fear strat development. Same as King Dred (Drak'Tharon) and faction commander (Nexus).
    triggers.push_back(
        new TriggerNode("mc magmadar fire resistance",
                        { NextAction("mc magmadar fire resistance", ACTION_RAID) }));

    // Gehennas
    triggers.push_back(
        new TriggerNode("mc gehennas shadow resistance",
                        { NextAction("mc gehennas shadow resistance", ACTION_RAID) }));

    // Garr
    triggers.push_back(
        new TriggerNode("mc garr fire resistance",
                        { NextAction("mc garr fire resistance", ACTION_RAID) }));

    // Baron Geddon
    triggers.push_back(
        new TriggerNode("mc baron geddon fire resistance",
                        { NextAction("mc baron geddon fire resistance", ACTION_RAID) }));
    triggers.push_back(
        new TriggerNode("mc living bomb debuff",
                        { NextAction("mc move from group", ACTION_RAID) }));
    triggers.push_back(
        new TriggerNode("mc baron geddon inferno",
                        { NextAction("mc move from baron geddon", ACTION_RAID) }));

    // Shazzrah
    triggers.push_back(
        new TriggerNode("mc shazzrah ranged",
                        { NextAction("mc shazzrah move away", ACTION_RAID) }));

    // Sulfuron Harbinger
    // Alternatively, shadow resistance is also possible.
    triggers.push_back(
        new TriggerNode("mc sulfuron harbinger fire resistance",
                        { NextAction("mc sulfuron harbinger fire resistance", ACTION_RAID) }));

    // Golemagg the Incinerator
    triggers.push_back(
        new TriggerNode("mc golemagg fire resistance",
                        { NextAction("mc golemagg fire resistance", ACTION_RAID) }));
    triggers.push_back(
        new TriggerNode("mc golemagg mark boss",
                        { NextAction("mc golemagg mark boss", ACTION_RAID) }));
    triggers.push_back(
        new TriggerNode("mc golemagg is main tank",
                        { NextAction("mc golemagg main tank attack golemagg", ACTION_RAID) }));
    triggers.push_back(
        new TriggerNode("mc golemagg is assist tank",
                        { NextAction("mc golemagg assist tank attack core rager", ACTION_RAID) }));
    triggers.push_back(
        new TriggerNode("mc golemagg magma splash",
                        { NextAction("mc golemagg back off", ACTION_RAID + 1) }));
    triggers.push_back(
        new TriggerNode("mc golemagg is healer",
                        { NextAction("mc golemagg healer position", ACTION_RAID) }));

    // Majordomo Executus
    triggers.push_back(
        new TriggerNode("mc majordomo shadow resistance",
                        { NextAction("mc majordomo shadow resistance", ACTION_RAID) }));
    triggers.push_back(
        new TriggerNode("mc majordomo damage shield",
                        { NextAction("mc majordomo stop attack", ACTION_RAID + 1) }));

    // Ragnaros
    triggers.push_back(
        new TriggerNode("mc ragnaros fire resistance",
                        { NextAction("mc ragnaros fire resistance", ACTION_RAID) }));

    // Trash
    triggers.push_back(
        new TriggerNode("mc core hound mark",
                        { NextAction("mc core hound mark", ACTION_RAID) }));

    // Anywhere in MC: escaping a lava pool outranks everything else.
    triggers.push_back(
        new TriggerNode("mc in lava",
                        { NextAction("mc move from lava", ACTION_RAID + 1) }));
}

void RaidMcStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new GarrDisableDpsAoeMultiplier(botAI));
    multipliers.push_back(new BaronGeddonAbilityMultiplier(botAI));
    multipliers.push_back(new GolemaggMultiplier(botAI));
    multipliers.push_back(new MajordomoReflectionMultiplier(botAI));
}

void RaidMcStrategy::AppendTargetExclusions(GuidSet& exclusions, TargetValueExclusionType type)
{
    if (type == TargetValueExclusionType::TankTarget ||
        (type == TargetValueExclusionType::Aoe && PlayerbotAI::IsTank(botAI->GetBot())))
        return;

    // Damage into these is wasted: Core Ragers are unkillable while Golemagg
    // lives (full heal at 50%), and Majordomo cannot die; his encounter ends
    // when the eight adds are dead. Tanks still pick them up through their own
    // target selection.
    AiObjectContext* context = botAI->GetAiObjectContext();
    bool const golemaggAlive = AI_VALUE2(Unit*, "find target", "golemagg the incinerator") != nullptr;
    // The DPS target search skips the moon (crowd control) mark, so a moon-marked healer does not count.
    Group const* group = botAI->GetBot()->GetGroup();
    ObjectGuid const moonGuid = group ? group->GetTargetIcon(RtiTargetValue::moonIndex) : ObjectGuid::Empty;
    bool flamewakerHealerAlive = false;
    GuidVector flamewakerElites;
    std::vector<McHoundRules::Hound> hounds;
    for (ObjectGuid const guid : AI_VALUE(GuidVector, "attackers"))
    {
        Unit* unit = botAI->GetUnit(guid);
        if (!unit)
            continue;

        if (golemaggAlive && unit->GetEntry() == NPC_CORE_RAGER)
            Exclude(exclusions, "golemagg core ragers", guid);
        else if (unit->GetEntry() == NPC_MAJORDOMO_EXECUTUS)
            Exclude(exclusions, "majordomo", guid);
        else if (unit->GetEntry() == NPC_FLAMEWAKER_HEALER && unit->IsAlive() && guid != moonGuid)
            flamewakerHealerAlive = true;
        else if (unit->GetEntry() == NPC_FLAMEWAKER_ELITE)
            flamewakerElites.push_back(guid);
        else if (unit->GetEntry() == NPC_CORE_HOUND && unit->IsAlive())
            hounds.push_back(HoundOf(unit));
    }

    // Core Hounds fall together: each member hits its own one, area damage waits while one of them is spared.
    bool const area = type == TargetValueExclusionType::Aoe;
    std::uint64_t const own = McHoundRules::Own(hounds, botAI->GetBot()->GetGUID().GetRawValue());
    bool const areaWaits = area && McHoundRules::AreaWaits(hounds);
    for (McHoundRules::Hound const& hound : hounds)
        if (area ? (areaWaits || hound.down) : hound.guid != own)
            Exclude(exclusions, "core hounds", ObjectGuid(hound.guid));

    // Majordomo's healers first: they heal the elites and each other.
    if (type == TargetValueExclusionType::DpsTarget && flamewakerHealerAlive)
        for (ObjectGuid const guid : flamewakerElites)
            Exclude(exclusions, "majordomo", guid);
}
