/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CASTSOURCE_H
#define PLAYERBOTS_CASTSOURCE_H

#include <string>

#include "BotRpgState.h"
#include "Event.h"
#include "PlayerbotAI.h"

// Event::GetSource() returns a copy; this reads the trigger name without one
struct EventSourceAccess : Event
{
    static std::string const& Of(Event const& event) { return event.*(&EventSourceAccess::source); }
};

// The source of an escape pressed outside the tables (a hinder, a kite's snare, a flag carrier's tool): the cast gate
// reads it as AreaRules::ESCAPE_PRESS_ROW (KD.7)
inline std::string const ESCAPE_PRESS_SOURCE = "escape press";

// BotRpgState::castSource while a table row's rule is asked or an event's action is tested and run; an empty source
// keeps the outer one (an action another action runs). The source must outlive the scope
class CastSourceScope
{
public:
    CastSourceScope(PlayerbotAI* botAI, std::string const& source) : held(botAI->rpgState->castSource), outer(held)
    {
        if (!source.empty())
            held = &source;
    }
    CastSourceScope(PlayerbotAI* botAI, Event const& event) : CastSourceScope(botAI, EventSourceAccess::Of(event)) {}
    ~CastSourceScope() { held = outer; }
    CastSourceScope(CastSourceScope const&) = delete;
    CastSourceScope& operator=(CastSourceScope const&) = delete;

private:
    std::string const*& held;
    std::string const* outer;
};

#endif
