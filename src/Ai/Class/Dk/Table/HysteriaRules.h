/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_HYSTERIARULES_H
#define PLAYERBOTS_HYSTERIARULES_H

// Who may pay for Hysteria (class combat KC20e-1, KC.255): it costs 30 % of the target's health in 30 s. Pure:
// CastHysteriaAction reads the units, the selftest spec-death-knight decides them
namespace deathknight::HysteriaRules
{
constexpr float MEMBER_PCT = 70.0f;
constexpr float SELF_PCT = 80.0f;

// The bot itself, asked only while it is alone: a grouped tank keeps its health
constexpr bool SelfTakes(float healthPct) { return healthPct >= SELF_PCT; }

constexpr bool MemberTakes(float healthPct) { return healthPct >= MEMBER_PCT; }
}  // namespace deathknight::HysteriaRules

#endif
