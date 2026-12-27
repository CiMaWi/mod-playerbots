/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// PvP survival VR6, KE.3 (ProtectRules.h): whom a bot protects with a tool, verdict by verdict, and who comes next.

#include <iostream>
#include <string>
#include <vector>

#include "ProtectRules.h"

using namespace ProtectRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::cout << "FAIL: " << what << "\n";
}

AnswerRules::Tool Tool(std::uint32_t schools, float share, bool stops)
{
    AnswerRules::Tool tool;
    tool.kind = AnswerRules::Kind::Reduction;
    tool.schools = schools;
    tool.share = share;
    tool.stops = stops;
    return tool;
}

AnswerRules::Tool const HAND = Tool(AnswerRules::PHYSICAL, 1.0f, true);  // Hand of Protection
AnswerRules::Tool const SUPPRESSION = Tool(0, 0.4f, false);              // Pain Suppression

// A caster beaten by weapons
Mate Dying(float liveS)
{
    Mate mate;
    mate.liveS = liveS;
    mate.lossShare = 0.2f;
    mate.physicalShare = 1.0f;
    mate.attacksWell = false;
    return mate;
}

std::size_t PickOf(std::vector<Mate> const& mates, AnswerRules::Tool const& tool, std::size_t refused = NOBODY)
{
    return Pick(std::span<Mate const>(mates), tool, Asker{}, [refused](std::size_t i) { return i != refused; });
}
}  // namespace

int main()
{
    Asker const alone;
    Check(Decide(Dying(3.0f), HAND, alone) == Verdict::Press, "a caster under weapons");
    Check(Decide(Dying(4.5f), HAND, alone) == Verdict::Safe, "he lives long enough");

    Asker healer;
    healer.heals = true;
    Check(Decide(Dying(3.5f), HAND, healer) == Verdict::Safe, "the asker's own heal lands in time and is enough");
    Check(Decide(Dying(2.5f), HAND, healer) == Verdict::Press, "his heal is not enough");
    Check(Decide(Dying(1.5f), HAND, healer) == Verdict::Press, "his heal lands too late, the only healer or not");

    Mate magic = Dying(3.0f);
    magic.physicalShare = 0.2f;
    Check(Decide(magic, HAND, alone) == Verdict::School, "spells kill him: the hand does not help");
    Check(Decide(magic, SUPPRESSION, alone) == Verdict::Press, "spells kill him: suppression helps");

    Mate tank = Dying(3.0f);
    tank.tank = true;
    Check(Decide(tank, HAND, alone) == Verdict::Drops, "a tank keeps his enemies");
    Check(Decide(tank, SUPPRESSION, alone) == Verdict::Press, "a tank is suppressed for");
    tank.covered = 0.4f;
    Check(Decide(tank, SUPPRESSION, alone) == Verdict::Covered, "a tank under a strong protection needs no second");
    tank.covered = 0.0f;
    Check(PickOf({tank}, SUPPRESSION) == 0 && PickOf({tank}, HAND) == NOBODY, "a dying tank alone: suppression only");
    tank.guessed = true;
    Check(Decide(tank, SUPPRESSION, alone) == Verdict::Safe, "against creatures an expected loss presses nothing");
    Mate carrier = Dying(3.0f);
    carrier.flagCarrier = true;
    Check(Decide(carrier, HAND, alone) == Verdict::Drops, "a carrier keeps his flag");
    Check(Decide(carrier, SUPPRESSION, alone) == Verdict::Press, "a carrier is suppressed for");

    Mate fighter = Dying(3.0f);
    fighter.attacksWell = true;
    Check(Decide(fighter, HAND, alone) == Verdict::Work, "a fighter keeps his attacks while he lives");
    fighter.liveS = 1.5f;
    Check(Decide(fighter, HAND, alone) == Verdict::Press, "a fighter about to die");

    Mate covered = Dying(3.0f);
    covered.covered = 0.4f;
    Check(Decide(covered, HAND, alone) == Verdict::Covered, "a protection runs");
    Mate claimed = Dying(3.0f);
    claimed.claimed = true;
    Check(Decide(claimed, HAND, alone) == Verdict::Claimed, "two protectors: the second one keeps his tool");

    auto const under = [](std::uint32_t running)
    { return [running](std::uint32_t spell) { return spell == running; }; };
    Check(Saved(true, under(0)), "a claim holds until the aura is there");
    Check(Saved(false, under(33206)), "under Pain Suppression whose claim has ended: no second saver");
    Check(Saved(false, under(47788)), "under Guardian Spirit whose claim has ended: no second saver");
    Check(!Saved(false, under(0)), "no claim and no aura, as after a failed cast: the next one may save him");
    Check(!Saved(false, under(139)), "a heal over time is no saver");

    Mate controlled = Dying(3.0f);
    controlled.controlReady = true;
    Check(Decide(controlled, HAND, alone) == Verdict::Attacker, "the control on the attacker first");
    Check(PickOf({controlled, Dying(3.5f)}, HAND) == 1, "a control on one mate's attacker holds no tool from another");
    controlled.liveS = 1.9f;
    Check(Decide(controlled, HAND, alone) == Verdict::Press, "no time for a control");

    std::vector<Mate> const two = {Dying(3.0f), Dying(2.0f)};
    Check(PickOf(two, HAND) == 1, "who dies first");
    Check(PickOf(two, HAND, 1) == 0, "he has the tool's debuff: the next one");
    Check(PickOf({Dying(3.0f), claimed}, HAND) == 0, "the other one is protected already");
    Check(PickOf({Dying(9.0f)}, HAND) == NOBODY, "nobody in danger");

    std::cout << "protect-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
