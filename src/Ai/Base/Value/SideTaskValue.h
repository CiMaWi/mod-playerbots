/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef PLAYERBOTS_SIDETASKVALUE_H
#define PLAYERBOTS_SIDETASKVALUE_H

#include <memory>
#include <optional>

#include "SideTypes.h"
#include "Value.h"

class PlayerbotAI;
class SidePlan;

// What the bot's side asks of it now ("side task"); empty outside a match whose map has a side plan
class SideTaskValue : public CalculatedValue<std::optional<BgSide::Task>>
{
public:
    SideTaskValue(PlayerbotAI* botAI) : CalculatedValue(botAI, "side task", 1 * IN_MILLISECONDS) {}

    std::optional<BgSide::Task> Calculate() override;
    // The bot's own eyes, for its side
    void See(GuidVector const& enemies);

private:
    SidePlan* Plan();

    std::shared_ptr<SidePlan> _plan;
};

#endif
