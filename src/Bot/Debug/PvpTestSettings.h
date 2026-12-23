/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTSETTINGS_H
#define _PLAYERBOT_PVPTESTSETTINGS_H

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Common.h"
#include "ObjectGuid.h"

class PlayerbotAI;
struct PvpTestSideRecord;

namespace Tune
{
struct TuneSet;  // Tune.h
}
namespace Without
{
struct Set;  // Without.h
}

// What an arena match, a plan or a forced fight may force on one side, for its own duration only
struct PvpTestSideSettings
{
    uint8 Skill = 0;  // G0a: skillA= / skillB=, the hidden skill (0 = the bots keep their own)
    // G0c: tacticsA=, the tactic mask edit ("+x,-y" on the empty mask, "" = no tactic), unset = no tactics row
    std::optional<std::string> Tactics;
    // VT5b: tuneA= (Tune.h's text, checked by the command), unset = none
    std::optional<std::string> Tune;
    // VT17: withoutA= (Without.h's text, checked by the command), unset = none
    std::optional<std::string> Without;
};

// Side A, side B
using PvpTestSidesSettings = std::array<PvpTestSideSettings, 2>;

namespace PvpTestSettings
{
enum class Option
{
    Taken,
    Bad,     // error says why
    Unknown  // no option of this kind
};

// tacticsA= / tacticsB= / tuneA= / tuneB= / withoutA= / withoutB=; key in lower case
Option Parse(std::string const& key, std::string const& value, PvpTestSidesSettings& sides, std::string& error);
// The number of skillA= and its like; false with the reason in error
bool ParseSkill(std::string const& value, uint8& skill, std::string& error);
}  // namespace PvpTestSettings

// One side's settings on the bots of a running job: read into the record, given to each bot at the start, taken away
// at the tear-down. World thread
class PvpTestForcedSide
{
public:
    // Also writes what is forced into the side's record
    void Resolve(PvpTestSideSettings const& settings, PvpTestSideRecord& record);
    // The forced skill, 0 = none
    uint8 Skill() const { return _skill; }
    // The skill and the test constraint row tactics, as one order the bot takes on its map thread
    void Post(PlayerbotAI* botAI);
    // The row off and the stored skill back, for every member that is still online
    void Release(std::vector<ObjectGuid> const& members);

private:
    uint8 _skill = 0;
    uint32 _mask = 0;
    std::shared_ptr<Tune::TuneSet const> _tune;
    std::shared_ptr<Without::Set const> _without;
    bool _rowPosted = false;
    bool _skillPosted = false;
};

#endif
