/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Value.h"
#include "PerfMonitor.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "StepKeptValue.h"
#include "TestConstraints.h"
#include "Timer.h"

UnitCalculatedValue::UnitCalculatedValue(PlayerbotAI* botAI, std::string const name, int32 checkInterval)
    : CalculatedValue<Unit*>(botAI, name, checkInterval)
{
}

std::string const UnitCalculatedValue::Format()
{
    Unit* unit = Calculate();
    return unit ? unit->GetName() : "<none>";
}

std::string const UnitManualSetValue::Format()
{
    Unit* unit = Get();
    return unit ? unit->GetName() : "<none>";
}

std::string const Uint8CalculatedValue::Format()
{
    std::ostringstream out;
    out << Calculate();
    return out.str();
}

std::string const Uint32CalculatedValue::Format()
{
    std::ostringstream out;
    out << Calculate();
    return out.str();
}

std::string const FloatCalculatedValue::Format()
{
    std::ostringstream out;
    out << Calculate();
    return out.str();
}

CDPairCalculatedValue::CDPairCalculatedValue(PlayerbotAI* botAI, std::string const name, int32 checkInterval)
    : CalculatedValue<CreatureData const*>(botAI, name, checkInterval)
{
    // lastCheckTime = getMSTime() - checkInterval / 2;
}

std::string const CDPairCalculatedValue::Format()
{
    CreatureData const* creatureData = Calculate();
    if (creatureData)
    {
        CreatureTemplate const* bmTemplate = sObjectMgr->GetCreatureTemplate(creatureData->id);
        return bmTemplate ? bmTemplate->Name : "<none>";
    }

    return "<none>";
}

CDPairListCalculatedValue::CDPairListCalculatedValue(PlayerbotAI* botAI, std::string const name, int32 checkInterval)
    : CalculatedValue<std::vector<CreatureData const*>>(botAI, name, checkInterval)
{
    // lastCheckTime = time(nullptr) - checkInterval / 2;
}

std::string const CDPairListCalculatedValue::Format()
{
    std::ostringstream out;
    out << "{";
    std::vector<CreatureData const*> cdPairs = Calculate();
    for (CreatureData const* cdPair : cdPairs)
    {
        out << cdPair->id << ",";
    }

    out << "}";
    return out.str();
}

ObjectGuidCalculatedValue::ObjectGuidCalculatedValue(PlayerbotAI* botAI, std::string const name, int32 checkInterval)
    : CalculatedValue<ObjectGuid>(botAI, name, checkInterval)
{
    // lastCheckTime = time(nullptr) - checkInterval / 2;
}

std::string const ObjectGuidCalculatedValue::Format()
{
    ObjectGuid guid = Calculate();
    return guid ? std::to_string(guid.GetRawValue()) : "<none>";
}

ObjectGuidListCalculatedValue::ObjectGuidListCalculatedValue(PlayerbotAI* botAI, std::string const name,
                                                             int32 checkInterval)
    : CalculatedValue<GuidVector>(botAI, name, checkInterval)
{
}

std::string const ObjectGuidListCalculatedValue::Format()
{
    std::ostringstream out;
    out << "{";

    GuidVector guids = Calculate();
    for (GuidVector::iterator i = guids.begin(); i != guids.end(); ++i)
    {
        ObjectGuid guid = *i;
        out << guid.GetRawValue() << ",";
    }
    out << "}";

    return out.str();
}

// A stored unit as the bot may read it (map chunks MC24): in the world and within reach, else none. One in the world
// beyond the reach or on another map is dropped, so its pointer is not read again once its own task may free it; one
// out of the world is kept, as before (a teleport)
static Unit* ReadInReach(PlayerbotAI* botAI, Unit*& value)
{
    if (!value || !value->IsInWorld())
        return nullptr;

    if (botAI && !ReachRule::InReach(botAI->GetBot(), value))
    {
        value = nullptr;
        return nullptr;
    }
    return value;
}

Unit* UnitCalculatedValue::Get()
{
    if (checkInterval < 2)
    {
        PerfMonitorOperation* pmo = PerfMonitor::IsEnabled()
                                        ? sPerfMonitor.start(PERF_MON_VALUE, this->getName(),
                                                             this->context ? &this->context->performanceStack : nullptr)
                                        : nullptr;
        value = Calculate();
        if (pmo)
            pmo->finish();
    }
    else
    {
        time_t now = getMSTime();
        if (!lastCheckTime || now - lastCheckTime >= checkInterval)
        {
            lastCheckTime = now;
            PerfMonitorOperation* pmo =
                PerfMonitor::IsEnabled()
                    ? sPerfMonitor.start(PERF_MON_VALUE, this->getName(),
                                         this->context ? &this->context->performanceStack : nullptr)
                    : nullptr;
            value = Calculate();
            if (pmo)
                pmo->finish();
        }
    }
    return ReadInReach(botAI, value);
}

Unit* UnitManualSetValue::Get() { return ReadInReach(botAI, value); }

bool StepStamp::Shadowed(PlayerbotAI* botAI) { return botAI && TestConstraints::ValueShadow(botAI->testConstraints); }

void StepStamp::NoteDiffers(PlayerbotAI* botAI, std::string const& name, std::string const& kept,
                            std::string const& fresh)
{
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    LOG_INFO("playerbots", "[Route] {} [ValueShadow] {} differs: kept {} fresh {}", bot ? bot->GetName() : "?", name,
             kept, fresh);
}

std::string StepStamp::Describe(GuidVector const& guids)
{
    std::string out = "[";
    for (ObjectGuid const& guid : guids)
    {
        if (out.size() > 1)
            out += ' ';
        out += std::to_string(guid.GetRawValue());
    }
    return out + "]";
}

std::string StepStamp::Describe(Unit* unit) { return unit ? std::to_string(unit->GetGUID().GetRawValue()) : "none"; }
