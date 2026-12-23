/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpTestSettings.h"

#include <utility>

#include "AiObjectContext.h"
#include "BotProfileMgr.h"
#include "BotTactics.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PvpTestRecord.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Tactics.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "Timer.h"
#include "Tune.h"
#include "Without.h"

namespace
{
// G0c, CF.335: a side's tactic set, an edit of the empty mask checked against the names here so the match starts
// with a valid one. An edit that takes out a tactic of a base scope is refused: it is every bot's rule there (CF.342)
bool ParseTactics(std::string const& value, std::optional<std::string>& tactics, std::string& error)
{
    uint32 mask = 0;
    if (!ApplyTacticMaskEdit(0, value, mask, error))
        return false;

    uint32 kept = 0;
    if (value.find('-') != std::string::npos && ApplyTacticMaskEdit(TACTIC_ALL_MASK, value, kept, error) &&
        (TacticsWithBaseScope() & ~kept) != 0)
    {
        error = Acore::StringFormat(
            "tactics '{}': {} cannot be switched off, their base scope makes them every "
            "bot's rule there",
            value, FormatTacticMask(TacticsWithBaseScope() & ~kept));
        return false;
    }

    tactics = value;
    return true;
}

// What a job gives a bot of a side travels as one order, taken on the bot's map thread at its next update
void PostSideOrder(PlayerbotAI* botAI, TravelOrder order)
{
    order.postedMs = getMSTime();
    TravelOrders::Post(botAI, std::move(order));
}
}  // namespace

PvpTestSettings::Option PvpTestSettings::Parse(std::string const& key, std::string const& value,
                                               PvpTestSidesSettings& sides, std::string& error)
{
    PvpTestSideSettings& side = sides[!key.empty() && key.back() == 'b' ? 1 : 0];
    if (key == "tacticsa" || key == "tacticsb")
        return ParseTactics(value, side.Tactics, error) ? Option::Taken : Option::Bad;

    if (key == "tunea" || key == "tuneb")
    {
        Tune::TuneSet set;
        if (!Tune::Parse(value, set, error))
            return Option::Bad;

        side.Tune = value;
        return Option::Taken;
    }

    if (key == "withouta" || key == "withoutb")
    {
        Without::Set set;
        if (!AiObjectContext::ParseWithout(value, set, error))
            return Option::Bad;

        side.Without = value;
        return Option::Taken;
    }

    return Option::Unknown;
}

bool PvpTestSettings::ParseSkill(std::string const& value, uint8& skill, std::string& error)
{
    Optional<uint32> const number = Acore::StringTo<uint32>(value);
    if (!number || *number < BotProfileMgr::MinSkill || *number > BotProfileMgr::MaxSkill)
    {
        error = Acore::StringFormat("Skill '{}' is not a number from {} to {}", value,
                                    static_cast<uint32>(BotProfileMgr::MinSkill),
                                    static_cast<uint32>(BotProfileMgr::MaxSkill));
        return false;
    }

    skill = static_cast<uint8>(*number);
    return true;
}

void PvpTestForcedSide::Resolve(PvpTestSideSettings const& settings, PvpTestSideRecord& record)
{
    _skill = settings.Skill;
    if (_skill)
        record.ForcedSkill = _skill;

    uint32 mask = 0;
    std::string error;
    if (settings.Tactics && ApplyTacticMaskEdit(0, *settings.Tactics, mask, error))
    {
        _mask = mask;
        record.ForcedTactics = *settings.Tactics;
        record.ForcedTacticMask = mask;
    }

    Tune::TuneSet tune;
    if (settings.Tune && Tune::Parse(*settings.Tune, tune, error))
    {
        record.ForcedTune = Tune::Format(tune);
        if (!tune.Empty())
            _tune = std::make_shared<Tune::TuneSet const>(tune);
    }

    Without::Set without;
    if (settings.Without && AiObjectContext::ParseWithout(*settings.Without, without, error))
    {
        record.ForcedWithout = without.Empty() ? "none" : without.text;
        if (!without.Empty())
            _without = std::make_shared<Without::Set const>(std::move(without));
    }
}

void PvpTestForcedSide::Post(PlayerbotAI* botAI)
{
    TravelOrder order;
    if (_skill)
    {
        order.skill.emplace(_skill, 0);
        _skillPosted = true;
    }

    // G0c, CF.335, VT5b: the side's tactic set and settings, as the test constraint row tactics until the tear-down
    if (_mask || _tune || _without)
    {
        order.on = TestConstraints::TACTICS;
        order.tactics = _mask;
        order.tune = _tune;
        order.without = _without;
        _rowPosted = true;
    }

    if (order.on || order.skill)
        PostSideOrder(botAI, std::move(order));
}

// The forced skills were in memory only; the stored profile (never touched by the harness) gives them back. A bot that
// logged out meanwhile reloads its profile at login, and the constraint row is not saved with it
void PvpTestForcedSide::Release(std::vector<ObjectGuid> const& members)
{
    if (!_rowPosted && !_skillPosted)
        return;

    for (ObjectGuid const& guid : members)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;
        if (!botAI)
            continue;

        if (_rowPosted)
        {
            TravelOrder order;
            order.off = TestConstraints::TACTICS;
            PostSideOrder(botAI, std::move(order));
        }

        if (_skillPosted)
        {
            auto const profile = BotProfileMgr::instance().Find(guid.GetCounter());
            TravelOrder order;
            order.skill.emplace(profile ? profile->Skill : 0, profile ? BotProfileMgr::FirstRoll(*profile) : 0);
            PostSideOrder(botAI, std::move(order));
        }
    }

    _rowPosted = false;
    _skillPosted = false;
}
