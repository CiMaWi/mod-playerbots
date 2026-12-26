/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// AX33: the steering layer's whole selftest with room for 98 candidates (water and jumps bring more than land's 24):
// it must build, and every decision, the fingerprint included, must stay the same.

#define STEERING_CANDIDATES_MAX 98

#include "steering-rules-selftest.cpp"
