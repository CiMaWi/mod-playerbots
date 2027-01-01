/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_FISHSTANDTYPES_H
#define PLAYERBOTS_FISHSTANDTYPES_H

namespace Fish
{
// A stand and the water it faces
struct Stand
{
    float x{0.0f};
    float y{0.0f};
    float waterX{0.0f};
    float waterY{0.0f};
};
}  // namespace Fish

#endif
