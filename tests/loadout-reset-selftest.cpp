/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the reset rule per talent group (src/Bot/Factory/LoadoutRules.h, loadouts WLO2): each group's
// stamp (premade, cap, link) against the build it should have; a cap raise resets both groups (era), a changed PvP
// link or pairing only group 2, an unchanged build nothing; the reason order era, pairing, build; the stamp's packing,
// the link hash and the one-login migration of global progression's talent_cap mark.
#include <iostream>
#include <string>
#include <vector>

#include "LoadoutRules.h"

using LoadoutRules::GroupReset;
using LoadoutRules::GroupStep;
using LoadoutRules::ResetReason;
using LoadoutRules::Stamp;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

bool Is(GroupReset const& r, GroupStep step, ResetReason reason) { return r.step == step && r.reason == reason; }

// A bot's two groups: the stamps it carries and the builds it should have, with points spent in both
struct Bot
{
    Stamp stamp[2];
    Stamp wanted[2];
    bool spent[2] = {true, true};

    GroupReset Of(uint8_t group) const
    {
        return LoadoutRules::ResetOf(group, stamp[group], wanted[group], spent[group]);
    }
};

Bot Stamped(uint32_t cap)
{
    Bot bot;
    bot.stamp[0] = {3, cap, 0x1234};
    bot.stamp[1] = {7, cap, 0x5678};
    bot.wanted[0] = bot.stamp[0];
    bot.wanted[1] = bot.stamp[1];
    return bot;
}

void ProveExit()
{
    Bot raised = Stamped(60);
    raised.wanted[0].cap = raised.wanted[1].cap = 70;
    Check(Is(raised.Of(0), GroupStep::Reset, ResetReason::Era), "a cap raise resets group 1 (era)");
    Check(Is(raised.Of(1), GroupStep::Reset, ResetReason::Era), "a cap raise resets group 2 (era)");

    Bot pvpLink = Stamped(80);
    pvpLink.wanted[1].link = 0x9999;
    Check(Is(pvpLink.Of(0), GroupStep::Keep, ResetReason::None), "a changed PvP link leaves group 1");
    Check(Is(pvpLink.Of(1), GroupStep::Reset, ResetReason::Build), "a changed PvP link resets group 2 (build)");

    Bot pairing = Stamped(80);
    pairing.wanted[1].spec = 8;
    pairing.wanted[1].link = 0x4321;
    Check(Is(pairing.Of(0), GroupStep::Keep, ResetReason::None), "a changed pairing leaves group 1");
    Check(Is(pairing.Of(1), GroupStep::Reset, ResetReason::Pairing), "a changed pairing resets group 2 (pairing)");

    Bot same = Stamped(80);
    Check(Is(same.Of(0), GroupStep::Keep, ResetReason::None), "an unchanged build keeps group 1");
    Check(Is(same.Of(1), GroupStep::Keep, ResetReason::None), "an unchanged build keeps group 2");
}

void ProveRule()
{
    Bot pve = Stamped(80);
    pve.wanted[0].spec = 4;
    Check(Is(pve.Of(0), GroupStep::Reset, ResetReason::Build), "a changed PvE spec resets group 1 (build)");
    Check(Is(pve.Of(1), GroupStep::Keep, ResetReason::None), "a changed PvE spec alone leaves group 2");
    Bot pveLink = Stamped(80);
    pveLink.wanted[0].link = 0x1;
    Check(Is(pveLink.Of(0), GroupStep::Reset, ResetReason::Build), "an edited PvE link resets group 1 (build)");

    // the reason order: era before pairing before build
    Bot both = Stamped(60);
    both.wanted[0] = {4, 70, 0x1};
    both.wanted[1] = {8, 70, 0x2};
    Check(Is(both.Of(0), GroupStep::Reset, ResetReason::Era), "cap and spec differ: era first (group 1)");
    Check(Is(both.Of(1), GroupStep::Reset, ResetReason::Era), "cap and pairing differ: era first (group 2)");
    Bot pairAndLink = Stamped(80);
    pairAndLink.wanted[1] = {8, 80, 0x2};
    Check(Is(pairAndLink.Of(1), GroupStep::Reset, ResetReason::Pairing), "spec and link differ: pairing (group 2)");

    Bot lowered = Stamped(70);
    lowered.wanted[0] = {4, 60, 0x1};
    lowered.wanted[1].cap = 60;
    Check(Is(lowered.Of(0), GroupStep::Keep, ResetReason::None), "a lower cap changes nothing (group 1)");
    Check(Is(lowered.Of(1), GroupStep::Keep, ResetReason::None), "a lower cap changes nothing (group 2)");

    Bot fresh = Stamped(80);
    fresh.stamp[0] = fresh.stamp[1] = Stamp{};
    Check(Is(fresh.Of(0), GroupStep::Stamp, ResetReason::None), "a group with no stamp is stamped, not reset (1)");
    Check(Is(fresh.Of(1), GroupStep::Stamp, ResetReason::None), "a group with no stamp is stamped, not reset (2)");

    Bot empty = Stamped(60);
    empty.wanted[0].cap = empty.wanted[1].cap = 70;
    empty.spent[1] = false;
    Check(Is(empty.Of(0), GroupStep::Reset, ResetReason::Era), "a group with points is reset");
    Check(Is(empty.Of(1), GroupStep::Stamp, ResetReason::Era), "a group with nothing spent is only stamped");
}

void ProveStamp()
{
    Stamp const s{17, 80, 0xBEEF};
    Stamp const back = LoadoutRules::UnpackStamp(LoadoutRules::PackStamp(s));
    Check(back.spec == 17 && back.cap == 80 && back.link == 0xBEEF, "a stamp packs and unpacks");
    Check(LoadoutRules::PackStamp(Stamp{1, 0, 0}) != 0, "a stamp with a premade is never the empty value");
    Check(LoadoutRules::UnpackStamp(0).spec == 0, "the empty value is no stamp");
    Stamp const top = LoadoutRules::UnpackStamp(LoadoutRules::PackStamp(Stamp{63, 255, 0xFFFF}));
    Check(top.spec == 63 && top.cap == 255 && top.link == 0xFFFF, "the fields' largest values pack");

    std::vector<std::vector<uint32_t>> const link = {{0, 1, 2, 5}, {0, 2, 1, 3}};
    std::vector<std::vector<uint32_t>> other = link;
    other[1][3] = 2;
    std::vector<std::vector<uint32_t>> reordered = {link[1], link[0]};
    uint32_t const hash = LoadoutRules::LinkHash(link);
    Check(hash == LoadoutRules::LinkHash(link), "the same link, the same hash");
    Check(hash <= 0xFFFF, "the hash fits 16 bits");
    Check(hash != LoadoutRules::LinkHash(other), "a changed rank changes the hash");
    Check(hash == LoadoutRules::LinkHash(reordered), "another learning order is the same build");
    std::vector<std::vector<uint32_t>> const split = {{0, 1, 2, 2}, {0, 2, 1, 3}, {0, 1, 2, 5}};
    Check(hash == LoadoutRules::LinkHash(split), "a talent learned in two steps is the same build");
    Check(LoadoutRules::LinkBuild({{1, 0, 0, 1}, {0, 2, 1, 3}, {0, 1, 2, 2}, {0, 1, 2, 5}}) ==
              std::vector<std::vector<uint32_t>>{{0, 1, 2, 5}, {0, 2, 1, 3}, {1, 0, 0, 1}},
          "a link's build: the larger tree first, by row and column, each talent once");
    Check(LoadoutRules::LinkHash({}) != hash, "no link differs from a link");
}

void ProveMigration()
{
    Stamp const wanted{3, 80, 0x1234};
    Stamp const legacy = LoadoutRules::Migrated(Stamp{}, 60, wanted);
    Check(legacy.spec == 3 && legacy.cap == 60 && legacy.link == 0x1234, "talent_cap 60 reads as a cap stamp");
    Check(Is(LoadoutRules::ResetOf(0, legacy, wanted, true), GroupStep::Reset, ResetReason::Era),
          "talent_cap below the cap: the era reset is not lost");
    Stamp const current = LoadoutRules::Migrated(Stamp{}, 80, wanted);
    Check(Is(LoadoutRules::ResetOf(0, current, wanted, true), GroupStep::Keep, ResetReason::None),
          "talent_cap at the cap: kept");
    Check(LoadoutRules::Migrated(Stamp{}, 0, wanted).spec == 0, "no talent_cap: no stamp");
    Stamp const own{5, 70, 0x2};
    Check(LoadoutRules::Migrated(own, 60, wanted).cap == 70, "a group's own stamp wins over talent_cap");

    // a migrated mark above today's cap (the cap lowered since) is kept with its own cap, not today's
    Stamp const higher = LoadoutRules::Migrated(Stamp{}, 80, Stamp{3, 70, 0x1234});
    GroupReset const keepHigher = LoadoutRules::ResetOf(0, higher, Stamp{3, 70, 0x1234}, true);
    Check(Is(keepHigher, GroupStep::Keep, ResetReason::None), "talent_cap above the cap: kept");
    Check(LoadoutRules::StampAfterCheck(keepHigher.step, higher, Stamp{3, 70, 0x1234}).cap == 80,
          "talent_cap above the cap: the stamp keeps the higher cap");
    Check(Is(LoadoutRules::ResetOf(0, higher, Stamp{3, 80, 0x1234}, true), GroupStep::Keep, ResetReason::None),
          "a raise back to talent_cap's cap: no reset");
    Check(LoadoutRules::StampAfterCheck(GroupStep::Stamp, Stamp{}, wanted).spec == 3, "a stamped group: the wanted");
    Check(LoadoutRules::StampAfterCheck(GroupStep::Reset, legacy, wanted).cap == 80, "a reset group: the wanted");

    Check(std::string(LoadoutRules::ReasonName(ResetReason::Era)) == "era", "reason name era");
    Check(std::string(LoadoutRules::ReasonName(ResetReason::Build)) == "build", "reason name build");
    Check(std::string(LoadoutRules::ReasonName(ResetReason::Pairing)) == "pairing", "reason name pairing");
}
// A learn writes its build's stamp only from a cleared group: a level-up after a changed pairing keeps the old stamp,
// so the login still resets group 2 (the review's probe: pvpspec other, a level-up, then the login's check)
void ProveLearn()
{
    Stamp const oldPair{5, 80, 0x5678};
    Stamp const newPair{6, 80, 0x4321};
    Stamp const afterLevelUp = LoadoutRules::StampAfterLearn(oldPair, newPair, 21);
    Check(afterLevelUp.spec == 5 && afterLevelUp.link == 0x5678, "a level-up on points keeps the group's stamp");
    Check(Is(LoadoutRules::ResetOf(1, afterLevelUp, newPair, true), GroupStep::Reset, ResetReason::Pairing),
          "pairing changed, then a level-up: the login resets group 2 (pairing)");
    Stamp const sameLink = LoadoutRules::StampAfterLearn(oldPair, oldPair, 21);
    Check(Is(LoadoutRules::ResetOf(1, sameLink, oldPair, true), GroupStep::Keep, ResetReason::None),
          "a level-up on the same link: kept, no reset per level");
    Stamp const cleared = LoadoutRules::StampAfterLearn(oldPair, newPair, 0);
    Check(cleared.spec == 6 && cleared.link == 0x4321, "a learn from a cleared group names the learned build");
    Check(Is(LoadoutRules::ResetOf(1, cleared, newPair, true), GroupStep::Keep, ResetReason::None),
          "after the reset's learn: kept");
    Check(LoadoutRules::StampAfterLearn(Stamp{}, newPair, 21).spec == 0,
          "no stamp and points spent: left to the login's check");
}
}  // namespace

int main()
{
    ProveExit();
    ProveRule();
    ProveStamp();
    ProveMigration();
    ProveLearn();
    std::cout << "loadout-reset: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
