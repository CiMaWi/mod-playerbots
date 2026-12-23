/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BWLStrategy.h"
#include "BWLHelpers.h"
#include "BWLMultipliers.h"
#include "Playerbots.h"

namespace
{
using EncounterGate::GENERAL;
using EncounterGate::Kind;

// DungeonEncounter ids
enum Encounters : uint32
{
    ENCOUNTER_RAZORGORE = 610,
    ENCOUNTER_VAELASTRASZ = 611,
    ENCOUNTER_BROODLORD_LASHLAYER = 612,
    ENCOUNTER_FIREMAW = 613,
    ENCOUNTER_EBONROC = 614,
    ENCOUNTER_FLAMEGOR = 615,
    ENCOUNTER_CHROMAGGUS = 616,
    ENCOUNTER_NEFARIAN = 617
};

constexpr EncounterGate::Row ENCOUNTER_TABLE[] = {
    {Kind::Trigger, "often", ENCOUNTER_FIREMAW},
    {Kind::Trigger, "often", ENCOUNTER_EBONROC},
    {Kind::Trigger, "often", ENCOUNTER_FLAMEGOR},
    {Kind::Trigger, "often", ENCOUNTER_NEFARIAN},
    {Kind::Trigger, "bwl suppression device", GENERAL},
    {Kind::Trigger, "bwl razorgore fire resistance", ENCOUNTER_RAZORGORE},
    {Kind::Trigger, "bwl razorgore not mind controlled", ENCOUNTER_RAZORGORE},
    {Kind::Trigger, "bwl vaelastrasz fire resistance", ENCOUNTER_VAELASTRASZ},
    {Kind::Trigger, "bwl vaelastrasz positioning", ENCOUNTER_VAELASTRASZ},
    {Kind::Trigger, "bwl vaelastrasz burning adrenaline", ENCOUNTER_VAELASTRASZ},
    {Kind::Trigger, "bwl broodlord fire resistance", ENCOUNTER_BROODLORD_LASHLAYER},
    {Kind::Trigger, "bwl broodlord ranged too close", ENCOUNTER_BROODLORD_LASHLAYER},
    {Kind::Trigger, "bwl firemaw fire resistance", ENCOUNTER_FIREMAW},
    {Kind::Trigger, "bwl firemaw not victim", ENCOUNTER_FIREMAW},
    {Kind::Trigger, "bwl ebonroc not victim", ENCOUNTER_EBONROC},
    {Kind::Trigger, "bwl ebonroc shadow tank swap", ENCOUNTER_EBONROC},
    {Kind::Trigger, "bwl flamegor fire resistance", ENCOUNTER_FLAMEGOR},
    {Kind::Trigger, "bwl flamegor not victim", ENCOUNTER_FLAMEGOR},
    {Kind::Trigger, "bwl chromaggus fire resistance", ENCOUNTER_CHROMAGGUS},
    {Kind::Trigger, "bwl affliction bronze", ENCOUNTER_CHROMAGGUS},
    {Kind::Trigger, "bwl nefarian positioning", ENCOUNTER_NEFARIAN},
    {Kind::Trigger, "bwl nefarian wild magic", ENCOUNTER_NEFARIAN},
    {Kind::Trigger, "bwl nefarian corrupted totem", ENCOUNTER_NEFARIAN},
    {Kind::Trigger, "bwl death talon wyrmguard tank", GENERAL},
    {Kind::Trigger, "bwl death talon wyrmguard ranged", GENERAL},
    {Kind::Multiplier, "razorgore tank multiplier", ENCOUNTER_RAZORGORE},
    {Kind::Multiplier, "vaelastrasz tank multiplier", ENCOUNTER_VAELASTRASZ},
    {Kind::Multiplier, "vaelastrasz burning adrenaline multiplier", ENCOUNTER_VAELASTRASZ},
    {Kind::Multiplier, "ebonroc shadow multiplier", ENCOUNTER_EBONROC},
    {Kind::Multiplier, "nefarian corrupted healing multiplier", ENCOUNTER_NEFARIAN},
    {Kind::Multiplier, "nefarian corrupted totem multiplier", ENCOUNTER_NEFARIAN},
    {Kind::Exclusion, "broodlord tanks", ENCOUNTER_BROODLORD_LASHLAYER},
    {Kind::Exclusion, "nefarian", ENCOUNTER_NEFARIAN},
};
}  // namespace

EncounterGate::Table RaidBwlStrategy::GetEncounterTable() const { return ENCOUNTER_TABLE; }

void RaidBwlStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("often", {
        NextAction("bwl check onyxia scale cloak", ACTION_RAID) }));
    triggers.push_back(new TriggerNode("bwl suppression device", {
        NextAction("bwl turn off suppression device", ACTION_RAID) }));

    triggers.push_back(new TriggerNode("bwl razorgore fire resistance", {
        NextAction("bwl razorgore fire resistance", ACTION_RAID) }));
    triggers.push_back(new TriggerNode("bwl razorgore not mind controlled", {
        NextAction("bwl razorgore avoid aoe", ACTION_RAID) }));
    triggers.push_back(new TriggerNode("bwl razorgore not mind controlled", {
        NextAction("bwl razorgore mark boss", ACTION_RAID + 1) }));

    triggers.push_back(new TriggerNode("bwl vaelastrasz fire resistance", {
        NextAction("bwl vaelastrasz fire resistance", ACTION_RAID) }));
    triggers.push_back(new TriggerNode("bwl vaelastrasz positioning", {
        NextAction("rear flank", ACTION_MOVE + 8) }));
    triggers.push_back(new TriggerNode("bwl vaelastrasz burning adrenaline", {
        NextAction("bwl vaelastrasz move away", ACTION_RAID + 5) }));

    triggers.push_back(new TriggerNode("bwl broodlord fire resistance", {
        NextAction("bwl broodlord fire resistance", ACTION_RAID) }));
    triggers.push_back(new TriggerNode("bwl broodlord ranged too close", {
        NextAction("bwl broodlord ranged move away", ACTION_RAID) }));

    triggers.push_back(new TriggerNode("bwl firemaw fire resistance", {
        NextAction("bwl firemaw fire resistance", ACTION_RAID) }));
    triggers.push_back(new TriggerNode("bwl firemaw not victim", {
        NextAction("bwl firemaw avoid breath", ACTION_MOVE + 4) }));
    triggers.push_back(new TriggerNode("bwl ebonroc not victim", {
        NextAction("bwl ebonroc avoid breath", ACTION_MOVE + 4) }));
    triggers.push_back(new TriggerNode("bwl ebonroc shadow tank swap", {NextAction("taunt spell", ACTION_RAID)}));
    triggers.push_back(new TriggerNode("bwl flamegor fire resistance", {
        NextAction("bwl flamegor fire resistance", ACTION_RAID) }));
    triggers.push_back(new TriggerNode("bwl flamegor not victim", {
        NextAction("bwl flamegor avoid breath", ACTION_MOVE + 4) }));

    triggers.push_back(new TriggerNode("bwl chromaggus fire resistance", {
        NextAction("bwl chromaggus fire resistance", ACTION_RAID) }));
    triggers.push_back(new TriggerNode("bwl affliction bronze", {
        NextAction("bwl use hourglass sand", ACTION_RAID) }));

    triggers.push_back(new TriggerNode("bwl nefarian positioning", {
        NextAction("bwl nefarian rear flank", ACTION_MOVE + 8) }));
    triggers.push_back(new TriggerNode("bwl nefarian wild magic", {
        NextAction("ice block", ACTION_RAID) }));
    triggers.push_back(new TriggerNode("bwl nefarian corrupted totem", {
        NextAction("bwl nefarian kill corrupted totem", ACTION_RAID + 1) }));

    triggers.push_back(new TriggerNode("bwl death talon wyrmguard tank", {
        NextAction("bwl death talon wyrmguard tank move away", ACTION_RAID) }));
    triggers.push_back(new TriggerNode("bwl death talon wyrmguard ranged", {
        NextAction("bwl death talon wyrmguard ranged move away", ACTION_RAID) }));
}

void RaidBwlStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new RazorgoreTankMultiplier(botAI));
    multipliers.push_back(new VaelastraszTankMultiplier(botAI));
    multipliers.push_back(new VaelastraszBurningAdrenalineMultiplier(botAI));
    multipliers.push_back(new EbonrocShadowMultiplier(botAI));
    multipliers.push_back(new NefarianCorruptedHealingMultiplier(botAI));
    multipliers.push_back(new NefarianCorruptedTotemMultiplier(botAI));
}

void RaidBwlStrategy::AppendTargetExclusions(GuidSet& exclusions, TargetValueExclusionType type)
{
    AiObjectContext* context = botAI->GetAiObjectContext();
    if (type == TargetValueExclusionType::DpsTarget || type == TargetValueExclusionType::DebuffTarget)
    {
        // Nefarian is not a target while Bone Constructs are in combat, so DPS clear them first. His tank stays on him.
        Player* bot = botAI->GetBot();
        if (!PlayerbotAI::IsTank(bot) && !PlayerbotAI::IsHeal(bot) &&
            BlackwingLairHelpers::HasBoneConstructAttacker(botAI))
        {
            if (Unit* nefarian = AI_VALUE2(Unit*, "find target", "nefarian"))
                Exclude(exclusions, "nefarian", nefarian->GetGUID());
        }
        return;
    }

    if (type != TargetValueExclusionType::TankTarget)
        return;

    if (Unit* broodlord = AI_VALUE2(Unit*, "find target", "broodlord lashlayer"))
    {
        Unit* bossVictim = broodlord->GetVictim();
        Player* bossVictimPlayer = bossVictim ? bossVictim->ToPlayer() : nullptr;

        Unit* bot = botAI->GetBot();
        if (!bossVictimPlayer || !PlayerbotAI::IsTank(bossVictimPlayer) || bossVictim == bot)
        {
            // Only the tank actually holding the boss keeps it as its target at all times.
            // All other tanks may switch to non-whelp targets (other branch).
            // This should not happen, if the elites were killed before the encounter, but just in case...
            // If the boss targets a non-tank, all tanks should ignore the adds and attack the boss only.
            for (ObjectGuid const guid : AI_VALUE(GuidVector, "attackers"))
            {
                Unit* unit = botAI->GetUnit(guid);
                if (unit != broodlord)
                    Exclude(exclusions, "broodlord tanks", guid);
            }
        }
        else
        {
            // Prevents the tanks from changing targets to a whelp during the encounter.
            // Tanks should build threat on the boss. DPS handles whelps on their own.
            // Change target if it isn't a whelp (boss or respawned elite NPCs).
            for (ObjectGuid const guid : AI_VALUE(GuidVector, "attackers"))
            {
                Unit* unit = botAI->GetUnit(guid);
                if (BlackwingLairHelpers::IsCorruptedWhelp(unit))
                    Exclude(exclusions, "broodlord tanks", guid);
            }
        }
    }

    if (Unit* nefarian = AI_VALUE2(Unit*, "find target", "nefarian"))
    {
        // The tank holding Nefarian ignores everything else, e.g. the Bone Constructs he raises at 20%.
        // While no tank holds him (tank died), the main tank, or the first living assist tank, takes him.
        Player* bot = botAI->GetBot();
        Unit* bossVictim = nefarian->GetVictim();
        Player* bossVictimPlayer = bossVictim ? bossVictim->ToPlayer() : nullptr;
        bool holdsBoss = bossVictim == bot;
        if (!holdsBoss && (!bossVictimPlayer || !PlayerbotAI::IsTank(bossVictimPlayer)))
        {
            Unit* mainTank = botAI->GetUnit(PlayerbotAI::GetMainTankGuid(bot->GetGroup()));
            holdsBoss = mainTank && mainTank->IsAlive() ? PlayerbotAI::IsMainTank(bot)
                                                        : PlayerbotAI::IsAssistTankOfIndex(bot, 0, true);
        }

        if (holdsBoss)
        {
            for (ObjectGuid const guid : AI_VALUE(GuidVector, "attackers"))
            {
                if (guid != nefarian->GetGUID())
                    Exclude(exclusions, "nefarian", guid);
            }
        }
        // While a tank holds him, the other tanks stay on the constructs. Loose on the raid, any tank may take him.
        else if (bossVictimPlayer && PlayerbotAI::IsTank(bossVictimPlayer) &&
                 BlackwingLairHelpers::HasBoneConstructAttacker(botAI))
            Exclude(exclusions, "nefarian", nefarian->GetGUID());
    }
}
