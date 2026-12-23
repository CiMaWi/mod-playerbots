/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline selftest of src/Ai/World/Rpg/ObjectiveWishRules.h (outdoor-pvp-objectives)

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "ObjectiveCrowd.h"
#include "ObjectiveWishRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}
}  // namespace

using namespace Objectives;

namespace
{
WishFacts Bot(std::uint8_t level = 60)
{
    WishFacts bot;
    bot.level = level;
    return bot;
}

AreaState Owned(AreaRow const& row, std::uint8_t side)
{
    AreaState state;
    for (std::size_t at = 0; at < row.points.size(); ++at)
        state.points[at].owner = side;
    return state;
}
}  // namespace

int main()
{
    AreaRow const& towers = RowOf(Area::EasternPlaguelands);
    AreaRow const& desert = RowOf(Area::Silithus);
    AreaRow const& forest = RowOf(Area::TerokkarForest);
    AreaRow const& marsh = RowOf(Area::Zangarmarsh);

    // Four towers with a company of five each: the twenty-first visitor is one too many
    {
        std::vector<CrowdSeat> visitors(20);
        for (CrowdSeat& seat : visitors)
        {
            seat.Take(Area::EasternPlaguelands, SIDE_ALLIANCE);
            seat.Take(Area::EasternPlaguelands, SIDE_ALLIANCE);
        }
        Check(Crowding(towers, SIDE_ALLIANCE, false) == 0, "a full company is no crowd, and a repeated seat is one");
        CrowdSeat const copy = visitors.front();
        Check(Crowding(towers, SIDE_ALLIANCE, false) == 1, "one more than the company is");
        Check(Crowding(towers, SIDE_ALLIANCE, true) == 0, "a visitor does not count itself");
        Check(Crowding(towers, SIDE_HORDE, false) == 0, "the other side is no company");
        visitors.front().Take(Area::Silithus, SIDE_ALLIANCE);
        Check(Crowding(towers, SIDE_ALLIANCE, false) == 0, "a visitor that went elsewhere is gone");
        visitors.front() = copy;
        Check(Crowding(towers, SIDE_ALLIANCE, false) == 1, "a visit that replaces another takes its seat over");
    }
    {
        CrowdSeat late;
        late.Take(Area::EasternPlaguelands, SIDE_ALLIANCE);
        Check(Crowding(towers, SIDE_ALLIANCE, true) == 0 && Detail::Seats(Area::EasternPlaguelands, SIDE_ALLIANCE) == 1,
              "every seat is given back with its visit");
    }

    auto const refused = [&towers](auto change)
    {
        WishFacts bot = Bot();
        change(bot);
        Wish const wish = WishFor(towers, bot);
        Check(!wish.Is() && wish.quests == 0.0f && wish.minutes == 0.0f, "a refused wish is worth nothing");
        return wish.refusal;
    };
    Check(refused([](WishFacts& bot) { bot.usable = false; }) == Refusal::Off, "off");
    Check(refused([](WishFacts& bot) { bot.open = false; }) == Refusal::Closed, "closed");
    Check(refused([](WishFacts& bot) { bot.level = 54; }) == Refusal::TooLow, "too low");
    Check(refused([](WishFacts& bot) { bot.fit = false; }) == Refusal::Unfit, "unfit");
    Check(refused([](WishFacts& bot) { bot.grouped = true; }) == Refusal::Grouped, "grouped");
    Check(refused([](WishFacts& bot) { bot.leftMinutesAgo = 3.0f; }) == Refusal::LeftLately, "left lately");
    Check(refused([](WishFacts& bot) { bot.failedMinutesAgo = 60.0f; }) == Refusal::FailedLately, "failed lately");
    Check(refused([&](WishFacts& bot) { bot.known = Owned(towers, SIDE_ALLIANCE); }) == Refusal::NothingToDo,
          "all towers are the side's");
    for (std::size_t at = 0; at < static_cast<std::size_t>(Refusal::Count); ++at)
        Check(std::string(Word(static_cast<Refusal>(at))).size() > 2, "every refusal has a word");

    WishFacts back = Bot();
    back.leftMinutesAgo = 46.0f;
    Check(WishFor(towers, back).Is(), "after a while the area is wished for again");
    WishFacts stale = Bot();
    stale.known = Owned(towers, SIDE_ALLIANCE);
    stale.knownMinutesAgo = 200;
    Check(WishFor(towers, stale).Is(), "old knowledge does not refuse");
    Check(WishFor(towers, Bot()).Is(), "an unknown state counts as ordinary");

    WishFacts locked = Bot(65);
    locked.known = Owned(forest, SIDE_HORDE);
    locked.known->locked = true;
    locked.known->lockMinutes = 90;
    locked.knownMinutesAgo = 89;
    Check(WishFor(forest, locked).refusal == Refusal::Locked, "locked as long as the banner said");
    locked.knownMinutesAgo = 90;
    Check(WishFor(forest, locked).Is(), "open again when the shown time is over");

    WishFacts planter = Bot(65);
    planter.known = Owned(marsh, SIDE_ALLIANCE);
    planter.known->holdsBoth = SIDE_ALLIANCE;
    planter.known->graveyard = SIDE_NEUTRAL;
    Check(WishFor(marsh, planter).Is(), "both points held and the graveyard open: work is left");
    planter.known->graveyard = SIDE_ALLIANCE;
    Check(WishFor(marsh, planter).refusal == Refusal::NothingToDo, "the graveyard too: none is left");

    WishFacts eager = Bot();
    eager.traits.aggression = 1.0f;
    WishFacts peaceable = Bot();
    peaceable.traits.aggression = -1.0f;
    peaceable.traits.caution = 1.0f;
    Check(WishFor(towers, eager).minutes > WishFor(towers, Bot()).minutes, "an aggressive bot wishes more");
    Check(WishFor(towers, peaceable).minutes < WishFor(towers, Bot()).minutes, "a peaceable bot wishes less");
    Check(WishFor(towers, peaceable).Is(), "and still a little");

    WishFacts attacked = Bot();
    attacked.known = Owned(towers, SIDE_ALLIANCE);
    attacked.known->points[1] = {SIDE_NEUTRAL, SIDE_HORDE};
    Wish const calm = WishFor(towers, attacked);
    attacked.traits.factionZeal = 1.0f;
    Wish const zealous = WishFor(towers, attacked);
    Check(zealous.minutes > calm.minutes && std::string(zealous.reason) == "defend", "zeal defends an attacked point");
    attacked.knownMinutesAgo = 5;
    Check(WishFor(towers, attacked).minutes < calm.minutes, "an attack seen five minutes ago calls no one");
    attacked.knownMinutesAgo = 0;
    attacked.side = SIDE_HORDE;
    Check(std::string(WishFor(towers, attacked).reason) == "pleasure", "its own attack is nothing to defend against");

    WishFacts quester = Bot();
    quester.questWorth = 1.0f;
    Wish const quest = WishFor(desert, quester);
    Check(WayRefusal(quest, 30.0f) == Refusal::None && WayRefusal(calm, 30.0f) == Refusal::TooFar &&
              WayRefusal(quest, 61.0f) == Refusal::TooFar && WayRefusal(quest, -1.0f) == Refusal::NoWay,
          "a quest is worth a longer way than a pastime");
    Check(quest.quests == 1.0f && std::string(quest.reason) == "quest", "a quest is the reason");
    Check(WishFor(desert, Bot()).quests == 0.0f, "no quest, no quest worth");
    WishFacts buyer = Bot();
    buyer.currencyMinutes = 30.0f;
    Check(std::string(WishFor(desert, buyer).reason) == "reward", "a reward it has a use for is the reason");
    Check(WayRefusal(WishFor(desert, buyer), 30.0f) == Refusal::None, "and worth a longer way");
    WishFacts greedy = buyer;
    greedy.currencyMinutes = 4000.0f;
    Check(WishFor(desert, greedy).minutes < 60.0f, "a reward's worth has a limit");

    Check(WishFor(towers, Bot(80)).minutes < WishFor(towers, Bot(60)).minutes, "a grown bot finds little in it");
    WishFacts driven = Bot();
    driven.traits.drive = 1.0f;
    Check(WishFor(towers, driven).stayMinutes > WishFor(towers, Bot()).stayMinutes, "drive stays longer");
    WishFacts wild = Bot();
    wild.traits = {-50.0f, 50.0f, -50.0f, -50.0f};
    Check(WishFor(towers, wild).minutes > 0.0f && WishFor(towers, wild).stayMinutes > 0.0f, "traits are bounded");

    WishFacts fresh;
    Check(!Fresh(fresh), "an area never seen is not known");
    fresh.known = AreaState();
    fresh.knownMinutesAgo = 10;
    Check(Fresh(fresh), "one just seen is");
    fresh.knownMinutesAgo = 45;
    Check(!Fresh(fresh), "after a long absence it may have changed");

    AreaRow const& town = RowOf(Area::Halaa);
    WishFacts member = Bot(70);
    Check(!NeedsParty(towers, member) && NeedsParty(town, member), "a town of unknown owner takes a party");
    member.known = AreaState();
    member.known->points[0].owner = SIDE_HORDE;
    Check(NeedsParty(town, member), "so does the enemy's");
    member.askedMinutesAgo = 10.0f;
    Check(WhyNot(town, member) == Refusal::AskedLately && std::string(Word(Refusal::AskedLately)) == "asked_lately",
          "nobody asks twice in a short while");
    member.askedMinutesAgo = 50.0f;
    Check(WishFor(town, member).Is(), "later it asks again");
    member.partied = true;
    Check(WhyNot(town, member) == Refusal::Grouped, "a bot in a party asks for none of its own");
    Check(WhyNot(towers, member) == Refusal::None, "a tower needs none");
    member.known->points[0] = {SIDE_NEUTRAL, SIDE_HORDE};
    Check(!NeedsParty(town, member) && WishFor(town, member).Is(),
          "the own town under attack is defended by whoever comes");
    member.known->points[0] = {SIDE_NEUTRAL, std::nullopt};
    Check(!NeedsParty(town, member) && WishFor(town, member).Is(), "a town no one holds is anyone's");
    member.knownMinutesAgo = 50;
    member.partied = false;
    Check(NeedsParty(town, member), "an old look at it says nothing");

    std::cout << "objective-wish: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
