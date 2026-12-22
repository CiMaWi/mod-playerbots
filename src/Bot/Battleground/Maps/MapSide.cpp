/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MapSide.h"

#include "Battleground.h"

std::unique_ptr<MapSide> MapSide::For(Battleground const& bg)
{
    // The map that is played, in a random battleground too
    switch (bg.GetBgTypeID(true))
    {
        case BATTLEGROUND_WS:
            return MakeWarsongSide();
        case BATTLEGROUND_AB:
            return MakeArathiSide();
        default:
            return nullptr;
    }
}
