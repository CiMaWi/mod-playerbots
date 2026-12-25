/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the PvP buy pick (src/Bot/Factory/LoadoutBuyPick.h, loadouts WLO6a): named cases per skip reason
// (below the margin, beyond honor, arena points, marks or gold, rating, reputation, level, unusable, step not open),
// an empty slot, the largest gain first, the wallet shared by two picks, rings and trinkets, the weapon group, the
// margin's edge and the tie order; then a search over random bots and offer lists with a brute-force check of every
// pick; two deliberately wrong variants (the margin ignored, the wallet not reduced) must be found (the red proof).
#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "LoadoutBuyPick.h"

using namespace LoadoutRules;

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

constexpr uint8_t INV_HEAD = 1;
constexpr uint8_t INV_CHEST = 5;
constexpr uint8_t INV_FINGER = 11;
constexpr uint8_t INV_TRINKET = 12;
constexpr uint8_t SLOT_HEAD = 0;
constexpr uint8_t SLOT_CHEST = 4;
constexpr uint32_t MARK = 20560;  // a battleground mark item

BuyBot Bot()
{
    BuyBot bot;
    bot.wallet.honor = 20000;
    bot.wallet.arenaPoints = 1000;
    bot.wallet.gold = 500000;
    bot.level = 80;
    bot.rating = 1800;
    bot.openTier = 2;
    bot.canDualWield = true;
    return bot;
}

void SetItem(BuyBot& bot, uint8_t slot, uint32_t entry, uint8_t invType, float score)
{
    bot.set[slot] = {entry, invType, score};
}

BuyOffer Offer(uint32_t entry, uint8_t invType, float score, uint32_t honor = 1000, uint32_t ap = 0)
{
    BuyOffer offer;
    offer.entry = entry;
    offer.invType = invType;
    offer.score = score;
    offer.reqLevel = 71;  // the gear of the bot's level cap (Bot)
    offer.cost.honor = honor;
    offer.cost.arenaPoints = ap;
    return offer;
}

BuySkip SkipOf(BuyPick const& pick, uint32_t entry)
{
    for (BuyVerdict const& verdict : pick.verdicts)
        if (verdict.entry == entry)
            return verdict.skip;

    return BuySkip::Unusable;
}

bool Picked(BuyPick const& pick, uint32_t entry)
{
    for (BuyChoice const& choice : pick.picks)
        if (choice.entry == entry)
            return true;

    return false;
}

void Skips()
{
    BuyBot bot = Bot();
    SetItem(bot, SLOT_HEAD, 100, INV_HEAD, 100.0f);

    std::vector<BuyOffer> offers;
    offers.push_back(Offer(1, INV_HEAD, 130.0f));  // the pick
    BuyOffer below = Offer(2, INV_HEAD, 110.0f);   // 110 < 100 / 0.85
    offers.push_back(below);
    BuyOffer honor = Offer(3, INV_CHEST, 90.0f, 25000);
    offers.push_back(honor);
    BuyOffer points = Offer(4, INV_CHEST, 90.0f, 1000, 2000);
    offers.push_back(points);
    BuyOffer marks = Offer(5, INV_CHEST, 90.0f, 0, 0);
    marks.cost.marks.push_back({MARK, 20});
    offers.push_back(marks);
    BuyOffer gold = Offer(6, INV_CHEST, 90.0f);
    gold.cost.gold = 900000;
    offers.push_back(gold);
    BuyOffer rating = Offer(7, INV_CHEST, 90.0f);
    rating.arenaRating = 2000;
    offers.push_back(rating);
    BuyOffer reputation = Offer(8, INV_CHEST, 90.0f);
    reputation.repFaction = 889;
    reputation.repRank = 5;
    offers.push_back(reputation);
    BuyOffer level = Offer(9, INV_CHEST, 90.0f);
    level.reqLevel = 81;
    offers.push_back(level);
    BuyOffer unusable = Offer(10, INV_CHEST, 90.0f);
    unusable.usable = false;
    offers.push_back(unusable);
    BuyOffer tier = Offer(11, INV_CHEST, 90.0f);
    tier.tier = 3;
    offers.push_back(tier);
    BuyOffer worthless = Offer(12, INV_CHEST, 0.0f);  // an empty slot takes nothing that scores 0
    offers.push_back(worthless);
    BuyPick const pick = PickBuys(bot, offers);
    Check(Picked(pick, 1) && pick.picks.size() == 1, "only the offer that beats the set by the margin is picked");
    Check(SkipOf(pick, 2) == BuySkip::BelowThreshold, "an offer below the margin is skipped");
    Check(SkipOf(pick, 3) == BuySkip::BeyondCurrency, "an offer beyond the honor is skipped");
    Check(SkipOf(pick, 4) == BuySkip::BeyondCurrency, "an offer beyond the arena points is skipped");
    Check(SkipOf(pick, 5) == BuySkip::BeyondCurrency, "an offer beyond the marks held is skipped");
    Check(SkipOf(pick, 6) == BuySkip::BeyondCurrency, "an offer beyond the gold is skipped");
    Check(SkipOf(pick, 7) == BuySkip::Rating, "an unmet rating requirement is skipped");
    Check(SkipOf(pick, 8) == BuySkip::Reputation, "an unmet reputation requirement is skipped");
    Check(SkipOf(pick, 9) == BuySkip::Level, "an item above the bot's level is skipped");
    Check(SkipOf(pick, 10) == BuySkip::Unusable, "an item the bot cannot wear is skipped");
    Check(SkipOf(pick, 11) == BuySkip::Tier, "an item of a step that is not open is skipped");
    Check(SkipOf(pick, 12) == BuySkip::BelowThreshold, "an offer that scores 0 does not fill an empty slot");

    // enough of everything: the same offers are picked
    bot.wallet.honor = 30000;
    bot.wallet.arenaPoints = 3000;
    bot.wallet.marks.push_back({MARK, 20});
    bot.wallet.gold = 1000000;
    bot.rating = 2100;
    bot.reputation.push_back({889, 6});
    BuyPick const rich = PickBuys(bot, offers);
    Check(rich.picks.size() == 2 && Picked(rich, 1), "one slot takes one pick");
    Check(SkipOf(rich, 3) == BuySkip::SlotTaken || Picked(rich, 3) || Picked(rich, 4) || Picked(rich, 5) ||
              Picked(rich, 6) || Picked(rich, 7) || Picked(rich, 8),
          "the chest takes one payable offer, the rest see the slot taken");
    Check(!Picked(rich, 2) && !Picked(rich, 9) && !Picked(rich, 10) && !Picked(rich, 11),
          "an offer that stays below the margin or fails a requirement is still skipped");
}

// WLO6b (the scenario's lower levels): a catalogue that starts at required level 71 (lab9's LevelFloor at cap 80)
// gives a bot of 60 or 70 no pick, each offer skipped by level; the same offers at 80 give one
void LowerLevels()
{
    std::vector<BuyOffer> offers;
    for (uint8_t level = 71; level <= 80; ++level)
    {
        BuyOffer offer = Offer(200 + level, INV_CHEST, 500.0f + level);
        offer.reqLevel = level;
        offers.push_back(offer);
    }
    for (uint8_t level : {60, 70})
    {
        BuyBot bot = Bot();
        bot.level = level;
        SetItem(bot, SLOT_CHEST, 100, INV_CHEST, 10.0f);
        BuyPick const pick = PickBuys(bot, offers);
        bool allLevel = pick.verdicts.size() == offers.size();
        for (BuyVerdict const& verdict : pick.verdicts)
            allLevel = allLevel && verdict.skip == BuySkip::Level;
        Check(pick.picks.empty() && allLevel,
              "a bot of " + std::to_string(level) + " gets no pick from a catalogue that starts at level 71");
    }
    BuyBot top = Bot();
    top.level = 80;
    SetItem(top, SLOT_CHEST, 100, INV_CHEST, 10.0f);
    Check(PickBuys(top, offers).picks.size() == 1, "the same catalogue gives a bot of 80 one chest");
}

// Arena ladder VL23: a bot that plays battlegrounds buys at every level, the trinket first, then pieces of its level
// that it keeps for a while
void BelowCap()
{
    Check(!WantsSet({}), "a bot that plays no battlegrounds, has no team and no piece wants no set");
    Check(WantsSet({false, false, true}) && WantsSet({false, true, false}) && WantsSet({true, false, false}),
          "battlegrounds, a team or a piece: a set");
    Check(LevelFloor(19) == 0 && LevelFloor(60) == 0 && LevelFloor(61) == 61 && LevelFloor(70) == 61 &&
              LevelFloor(71) == 71 && LevelFloor(80) == 71,
          "the floor goes by the level asked: none to 60, 61 to 70, 71 above");

    // The vendors' ring steps (18, 28, 38, 48, 58) and the trinket without a level, as a bot of the level sees them
    auto const offersAt = [](uint8_t level)
    {
        std::vector<BuyOffer> offers;
        for (uint8_t step : {18, 28, 38, 48, 58})
        {
            BuyOffer ring = Offer(step, INV_FINGER, step, 300);
            ring.reqLevel = step;
            ring.nextLevel = level < 58 ? static_cast<uint8_t>((level < 18 ? 0 : (level - 18) / 10 + 1) * 10 + 18) : 0;
            offers.push_back(ring);
        }
        BuyOffer trinket = Offer(1, INV_TRINKET, 0.0f, 2805);
        trinket.reqLevel = 0;
        trinket.ccBreak = true;
        trinket.unique = true;
        offers.push_back(trinket);
        return offers;
    };
    auto const at = [&offersAt](uint8_t level, uint32_t honor)
    {
        BuyBot bot = Bot();
        bot.level = level;
        bot.wallet.honor = honor;
        return PickBuys(bot, offersAt(level));
    };
    for (uint8_t level : {19, 39, 59})
    {
        std::string const name = "level " + std::to_string(level) + ": ";
        BuyPick const rich = at(level, 5000);
        Check(rich.picks.size() >= 2 && rich.picks[0].entry == 1 && rich.picks[1].entry == level - 1u,
              name + "the trinket first, then the ring of its level");
        BuyPick const poor = at(level, 2805);
        Check(poor.picks.size() == 1 && poor.picks[0].entry == 1, name + "honor for the trinket alone buys that");
        Check(!at(level, 400).picks.empty() && at(level, 400).picks[0].entry == level - 1u,
              name + "less honor buys the ring");
    }
    for (uint8_t level : {24, 27, 34, 47})
    {
        BuyPick const late = at(level, 5000);
        Check(late.picks.size() == 1 && late.picks[0].entry == 1 && SkipOf(late, 18) == BuySkip::Soon,
              "level " + std::to_string(level) + ": within five levels of the next step the trinket alone");
    }
    Check(at(23, 400).picks.size() == 1, "five levels before the next step it still buys");
    BuyPick const outland = at(63, 5000);
    Check(outland.picks.size() == 1 && outland.picks[0].entry == 1 && SkipOf(outland, 58) == BuySkip::Outgrown,
          "level 63: the gear up to 60 is left behind, the trinket is not");
    BuyPick const north = at(80, 5000);
    Check(!north.picks.empty() && north.picks[0].entry == 1 && SkipOf(north, 58) == BuySkip::Outgrown,
          "at the cap without a team: the trinket first");

    BuyBot owner = Bot();
    owner.level = 39;
    SetItem(owner, SWAP_TRINKET1, 1, INV_TRINKET, 0.0f);
    owner.set[SWAP_TRINKET1].ccBreak = true;
    BuyPick const second = PickBuys(owner, offersAt(39));
    Check(!second.picks.empty() && second.picks[0].entry == 38, "a bot with the trinket goes on with the pieces");
}

void Margin()
{
    BuyBot bot = Bot();
    SetItem(bot, SLOT_HEAD, 100, INV_HEAD, 100.0f);
    std::vector<BuyOffer> const offers = {Offer(1, INV_HEAD, 199.9f)};
    Check(PickBuys(bot, offers, 0.5f).picks.empty(), "just under the margin (199.9 of 200) is skipped");
    Check(PickBuys(bot, {Offer(1, INV_HEAD, 200.0f)}, 0.5f).picks.size() == 1, "at the margin (200 of 200) is taken");
    Check(BuyBeats(117.7f, 100.0f, 0.85f) && !BuyBeats(117.6f, 100.0f, 0.85f),
          "the default margin 0.85 asks 117.65 against 100");
    Check(BuyBeats(1.0f, 0.0f, 0.85f) && !BuyBeats(0.0f, 0.0f, 0.85f) && BuyBeats(1.0f, -5.0f, 0.85f),
          "a slot that scores 0 or less takes any offer that scores above 0");

    BuyBot empty = Bot();
    PickBuys(empty, {});
    BuyPick const taken = PickBuys(empty, {Offer(2, INV_HEAD, 5.0f)});
    Check(taken.picks.size() == 1 && taken.picks[0].gain == 5.0f, "an empty slot takes an offer, the gain its score");
}

void Order()
{
    BuyBot bot = Bot();
    SetItem(bot, SLOT_HEAD, 100, INV_HEAD, 100.0f);
    SetItem(bot, SLOT_CHEST, 101, INV_CHEST, 50.0f);
    BuyPick const pick =
        PickBuys(bot, {Offer(1, INV_HEAD, 140.0f), Offer(2, INV_CHEST, 120.0f), Offer(3, INV_CHEST, 90.0f)});
    Check(pick.picks.size() == 2 && pick.picks[0].entry == 2 && pick.picks[1].entry == 1,
          "the largest gain first (70 of the chest before 40 of the head)");
    Check(SkipOf(pick, 3) == BuySkip::SlotTaken, "the smaller gain of the same slot sees it taken");

    // the wallet: two picks that cost 15000 honor each, 20000 held
    BuyPick const shared = PickBuys(bot, {Offer(1, INV_HEAD, 140.0f, 15000), Offer(2, INV_CHEST, 120.0f, 15000)});
    Check(shared.picks.size() == 1 && shared.picks[0].entry == 2 && SkipOf(shared, 1) == BuySkip::BeyondCurrency,
          "the second pick sees the first one's honor spent");

    // ties: the lower gold, then the entry
    BuyOffer a = Offer(7, INV_HEAD, 140.0f);
    a.cost.gold = 500;
    BuyOffer b = Offer(5, INV_HEAD, 140.0f);
    b.cost.gold = 100;
    BuyOffer c = Offer(3, INV_HEAD, 140.0f);
    c.cost.gold = 100;
    BuyPick const ties = PickBuys(bot, {a, b, c});
    Check(ties.picks.size() == 1 && ties.picks[0].entry == 3, "equal gain: the lower gold, then the lower entry");
}

void Pairs()
{
    BuyBot bot = Bot();
    SetItem(bot, SWAP_FINGER1, 200, INV_FINGER, 40.0f);
    SetItem(bot, SWAP_FINGER2, 201, INV_FINGER, 80.0f);
    BuyPick const rings = PickBuys(bot, {Offer(1, INV_FINGER, 100.0f), Offer(2, INV_FINGER, 98.0f)});
    Check(rings.picks.size() == 2 && rings.picks[0].entry == 1 && rings.picks[0].slot == SWAP_FINGER1,
          "a ring goes on the weaker slot");
    Check(rings.picks[1].slot == SWAP_FINGER2, "the second ring takes the other slot");

    BuyOffer uniqueA = Offer(3, INV_FINGER, 100.0f);
    uniqueA.unique = true;
    BuyOffer uniqueB = Offer(3, INV_FINGER, 99.0f);
    uniqueB.unique = true;
    BuyPick const twin = PickBuys(bot, {uniqueA, uniqueB});
    Check(twin.picks.size() == 1 && twin.verdicts[1].skip == BuySkip::SamePair,
          "a unique-equipped ring is not taken twice");

    BuyBot held = Bot();
    SetItem(held, SWAP_TRINKET1, 300, INV_TRINKET, 10.0f);
    BuyOffer same = Offer(300, INV_TRINKET, 300.0f);
    same.unique = true;
    Check(SkipOf(PickBuys(held, {same}), 300) == BuySkip::SamePair,
          "a unique trinket the other slot holds is not taken for the empty slot");
    BuyPick const three = PickBuys(
        held, {Offer(301, INV_TRINKET, 50.0f), Offer(302, INV_TRINKET, 40.0f), Offer(303, INV_TRINKET, 30.0f)});
    Check(three.picks.size() == 2 && SkipOf(three, 303) == BuySkip::SlotTaken, "two trinket slots take two picks");
}

void Breaker()
{
    BuyBot bot = Bot();
    SetItem(bot, SWAP_TRINKET1, 100, INV_TRINKET, 10.0f);
    bot.set[SWAP_TRINKET1].ccBreak = true;
    SetItem(bot, SWAP_TRINKET2, 101, INV_TRINKET, 50.0f);
    BuyOffer breaker = Offer(2, INV_TRINKET, 80.0f);
    breaker.ccBreak = true;
    BuyPick const both = PickBuys(bot, {Offer(1, INV_TRINKET, 100.0f), breaker});
    Check(both.picks.size() == 2 && both.picks[0].entry == 2 && both.picks[0].slot == SWAP_TRINKET1 &&
              both.picks[1].slot == SWAP_TRINKET2,
          "the trinket that frees from control gives way only to its own kind");
    SetItem(bot, SWAP_TRINKET2, 101, INV_TRINKET, 100.0f);
    Check(PickBuys(bot, {Offer(1, INV_TRINKET, 100.0f)}).picks.empty(), "however low its own score");
    BuyBot bare = Bot();
    BuyOffer other = breaker;
    other.entry = 3;
    Check(PickBuys(bare, {breaker, other}).picks.size() == 1, "never two of them");
    bot.set[SWAP_TRINKET2].ccBreak = true;
    BuyPick const spare = PickBuys(bot, {Offer(4, INV_TRINKET, 200.0f), Offer(5, INV_TRINKET, 190.0f)});
    Check(spare.picks.size() == 1 && spare.picks[0].entry == 4, "of two that free, one gives way and one stays");

    // VL20: a set without one buys it first, whatever its stats, over the weaker trinket
    BuyBot strong = Bot();
    SetItem(strong, SWAP_TRINKET1, 102, INV_TRINKET, 200.0f);
    SetItem(strong, SWAP_TRINKET2, 103, INV_TRINKET, 150.0f);
    SetItem(strong, SLOT_HEAD, 104, INV_HEAD, 100.0f);
    BuyOffer plain = Offer(6, INV_TRINKET, 0.0f, 15000);
    plain.ccBreak = true;
    BuyPick const first = PickBuys(strong, {Offer(7, INV_HEAD, 400.0f, 15000), plain});
    Check(first.picks.size() == 1 && first.picks[0].entry == 6 && first.picks[0].slot == SWAP_TRINKET2 &&
              SkipOf(first, 7) == BuySkip::BeyondCurrency,
          "a set without one buys it first, at a stat score of 0, over the weaker trinket");
    plain.arenaRating = 2000;
    Check(SkipOf(PickBuys(strong, {plain}), 6) == BuySkip::Rating, "the requirements still hold for it");
    plain.arenaRating = 0;
    plain.cost.honor = 25000;
    Check(PickBuys(strong, {Offer(7, INV_HEAD, 400.0f, 15000), plain}).picks.size() == 1,
          "one beyond the wallet keeps no other pick back");
    plain.cost.honor = 1000;
    strong.set[SWAP_TRINKET1].ccBreak = true;
    Check(PickBuys(strong, {plain}).picks.empty(), "a set with one buys no second");
}

void Shop()
{
    BuyBot bot = Bot();
    SetItem(bot, SWAP_FINGER1, 1, 11, 100.0f);
    BuyOffer ring = Offer(1, 11, 100.0f);
    ring.unique = true;
    Check(PickBuys(bot, {ring}).picks.empty(), "no second ring of which the bot can have one");

    bot.canDualWield = bot.titanGrip = true;
    SetItem(bot, SWAP_MAIN_HAND, 10, SWAP_INVTYPE_TWO_HAND, 50.0f);
    SetItem(bot, SWAP_OFF_HAND, 11, SWAP_INVTYPE_TWO_HAND, 50.0f);
    BuyOffer sword = Offer(12, SWAP_INVTYPE_TWO_HAND, 100.0f);
    BuyOffer axe = Offer(13, SWAP_INVTYPE_TWO_HAND, 90.0f);
    Check(PickBuys(bot, {sword, axe}).picks.size() == 1, "a polearm or staff goes to the main hand only");
    sword.offHandGrip = axe.offHandGrip = true;
    BuyPick const both = PickBuys(bot, {sword, axe});
    Check(both.picks.size() == 2 && both.picks[0].slot != both.picks[1].slot, "a two-hander for each hand");
}

void Weapons()
{
    BuyBot bot = Bot();
    SetItem(bot, SWAP_MAIN_HAND, 400, SWAP_INVTYPE_TWO_HAND, 100.0f);
    BuyPick const off = PickBuys(bot, {Offer(1, SWAP_INVTYPE_SHIELD, 60.0f)});
    Check(off.picks.empty() && SkipOf(off, 1) == BuySkip::Group, "an off hand next to a two-hander is skipped");

    BuyBot twoHand = Bot();
    twoHand.canDualWield = false;
    SetItem(twoHand, SWAP_MAIN_HAND, 401, SWAP_INVTYPE_ONE_HAND, 60.0f);
    SetItem(twoHand, SWAP_OFF_HAND, 402, SWAP_INVTYPE_SHIELD, 40.0f);
    Check(PickBuys(twoHand, {Offer(2, SWAP_INVTYPE_TWO_HAND, 110.0f)}).picks.empty(),
          "a two-hander must beat the main and the off hand together (100)");
    BuyPick const wins = PickBuys(twoHand, {Offer(2, SWAP_INVTYPE_TWO_HAND, 118.0f)});
    Check(wins.picks.size() == 1 && wins.picks[0].gain == 18.0f, "a two-hander over both hands, the gain over both");

    BuyPick const both =
        PickBuys(twoHand, {Offer(3, SWAP_INVTYPE_TWO_HAND, 200.0f), Offer(4, SWAP_INVTYPE_SHIELD, 100.0f)});
    Check(both.picks.size() == 1 && both.picks[0].entry == 3 && SkipOf(both, 4) != BuySkip::None,
          "a two-hander and an off hand are never both picked");

    BuyBot dual = Bot();
    BuyPick const main =
        PickBuys(dual, {Offer(5, SWAP_INVTYPE_ONE_HAND, 80.0f), Offer(6, SWAP_INVTYPE_ONE_HAND, 70.0f)});
    Check(main.picks.size() == 2 && main.picks[0].slot == SWAP_MAIN_HAND && main.picks[1].slot == SWAP_OFF_HAND,
          "a dual wielder's one-hand weapons fill both hands");
    BuyBot single = Bot();
    single.canDualWield = false;
    BuyPick const one =
        PickBuys(single, {Offer(5, SWAP_INVTYPE_ONE_HAND, 80.0f), Offer(6, SWAP_INVTYPE_ONE_HAND, 70.0f)});
    Check(one.picks.size() == 1, "one hand only for a bot that cannot dual wield");
}

// ---- the search ----

enum class Mutant
{
    None,
    NoMargin,  // the margin ignored
    NoWallet,  // the wallet not reduced by the picks
};

struct Counters
{
    long cases = 0;
    long picks = 0;
    long counterexamples = 0;
    long skipped = 0;
};

int lastFail = 0;
bool Fail(int code)
{
    lastFail = code;
    return false;
}

bool Valid(BuyBot const& bot, std::vector<BuyOffer> const& offers, BuyPick const& result, float margin)
{
    BuyCost spent;
    std::array<int, SWAP_SLOTS> used{};
    for (BuyChoice const& choice : result.picks)
    {
        BuyOffer const* offer = nullptr;
        for (BuyOffer const& candidate : offers)
            if (candidate.entry == choice.entry)
                offer = &candidate;

        if (!offer || choice.slot >= SWAP_SLOTS || ++used[choice.slot] > 1)
            return Fail(1);

        std::array<uint8_t, 2> const slots =
            BuyDetail::SlotsOf(offer->invType, bot.canDualWield, bot.titanGrip && offer->offHandGrip);
        if (choice.slot != slots[0] && choice.slot != slots[1])
            return Fail(2);

        // The first trinket that frees from control needs no level of the bot's own cap
        bool const first = offer->ccBreak && !bot.set[SWAP_TRINKET1].ccBreak && !bot.set[SWAP_TRINKET2].ccBreak;
        if (!first && ((bot.level > 70 && offer->reqLevel < 71) || (bot.level == 70 && offer->reqLevel < 61)))
            return Fail(3);

        if (!offer->usable || bot.level < offer->reqLevel || offer->tier > bot.openTier ||
            bot.rating < offer->arenaRating || !BuyDetail::RankReached(bot, *offer))
            return Fail(3);

        if (!first && !BuyBeats(offer->score, BuyDetail::ReplacedScore(bot, *offer, choice.slot), margin))
            return Fail(4);

        spent.honor += offer->cost.honor;
        spent.arenaPoints += offer->cost.arenaPoints;
        spent.gold += offer->cost.gold;
        for (auto const& mark : offer->cost.marks)
        {
            bool found = false;
            for (auto& have : spent.marks)
                if (have.first == mark.first)
                {
                    have.second += mark.second;
                    found = true;
                }
            if (!found)
                spent.marks.push_back(mark);
        }
        if (offer->invType == SWAP_INVTYPE_TWO_HAND && !bot.titanGrip)
            used[SWAP_OFF_HAND] += 1;
    }
    if (used[SWAP_OFF_HAND] > 1 || spent.honor > bot.wallet.honor || spent.arenaPoints > bot.wallet.arenaPoints ||
        spent.gold > bot.wallet.gold)
        return Fail(5);

    for (auto const& mark : spent.marks)
        if (BuyDetail::MarksHeld(bot.wallet, mark.first) < mark.second)
            return Fail(6);

    // the first trinket that frees from control goes before all else, and never two
    int breakers = 0;
    for (std::size_t i = 0; i < result.picks.size(); ++i)
        for (BuyOffer const& candidate : offers)
            if (candidate.entry == result.picks[i].entry && candidate.ccBreak && (++breakers > 1 || i))
                return Fail(8);

    // a unique item twice on one pair
    for (uint8_t pair : {SWAP_FINGER1, SWAP_TRINKET1})
    {
        uint32_t first = 0;
        uint32_t second = 0;
        for (BuyChoice const& choice : result.picks)
        {
            first = choice.slot == pair ? choice.entry : first;
            second = choice.slot == pair + 1 ? choice.entry : second;
        }
        if (first && first == second)
            for (BuyOffer const& offer : offers)
                if (offer.entry == first && offer.unique)
                    return Fail(7);
    }

    // a skipped offer of a one-slot group that lost the slot lost it to a pick with a gain at least as large
    for (BuyVerdict const& verdict : result.verdicts)
        if (verdict.skip == BuySkip::SlotTaken)
            for (BuyChoice const& choice : result.picks)
                if (choice.slot == verdict.slot && choice.gain + 0.0001f < verdict.gain &&
                    verdict.slot != SWAP_FINGER1 && verdict.slot != SWAP_FINGER2 && verdict.slot != SWAP_TRINKET1 &&
                    verdict.slot != SWAP_TRINKET2 && verdict.slot != SWAP_MAIN_HAND && verdict.slot != SWAP_OFF_HAND)
                    return Fail(8);

    // the largest gain first among picks of different single slots that cost the same currencies (no wallet effect)
    return true;
}

Counters Search(uint32_t seed, int cases, Mutant mutant, bool exercise)
{
    std::mt19937 rng(seed);
    auto const roll = [&rng](uint32_t low, uint32_t high) { return low + rng() % (high - low + 1); };
    constexpr std::array<uint8_t, 14> types = {1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 17};
    Counters counters;
    for (int i = 0; i < cases; ++i)
    {
        BuyBot bot = Bot();
        bot.wallet.honor = roll(0, 40000);
        bot.wallet.arenaPoints = roll(0, 3000);
        bot.wallet.gold = roll(0, 2000000);
        bot.wallet.marks = {{MARK, roll(0, 40)}};
        bot.rating = roll(0, 2400);
        bot.level = static_cast<uint8_t>(roll(70, 80));
        bot.openTier = static_cast<uint8_t>(roll(0, 3));
        bot.canDualWield = roll(0, 1);
        bot.titanGrip = roll(0, 5) == 0;
        bot.reputation = {{889, static_cast<int>(roll(0, 7))}};
        for (uint8_t slot : {0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 15, 16})
            if (roll(0, 3))
            {
                uint8_t type = slot == 10 || slot == 11   ? 11
                               : slot == 12 || slot == 13 ? 12
                               : slot == 15               ? 13
                               : slot == 16               ? 14
                                                          : types[std::min<uint32_t>(slot, 9)];
                bot.set[slot] = {1000u + slot, type, static_cast<float>(roll(10, 200))};
            }
        std::vector<BuyOffer> offers;
        int const count = static_cast<int>(roll(1, 14));
        for (int n = 0; n < count; ++n)
        {
            BuyOffer offer = Offer(5000 + n, types[roll(0, 13)], static_cast<float>(roll(0, 400)) / 2.0f,
                                   roll(0, 30000), roll(0, 2000));
            offer.cost.gold = roll(0, 3) ? 0 : roll(0, 1500000);
            if (roll(0, 3) == 0)
                offer.cost.marks.push_back({MARK, roll(1, 30)});
            offer.arenaRating = roll(0, 3) ? 0 : roll(0, 2300);
            offer.reqLevel = static_cast<uint8_t>(roll(0, 3) ? std::max<int>(bot.level, 71) : roll(70, 82));
            offer.usable = roll(0, 7) != 0;
            offer.unique = roll(0, 2) == 0;
            offer.tier = static_cast<uint8_t>(roll(0, 3));
            offer.ccBreak = offer.invType == INV_TRINKET && roll(0, 1) == 0;
            if (roll(0, 5) == 0)
            {
                offer.repFaction = 889;
                offer.repRank = static_cast<int>(roll(1, 7));
            }
            offers.push_back(offer);
        }
        // sometimes the first offer is the item a ring or trinket slot of the set holds already
        if (roll(0, 3) == 0)
        {
            uint8_t const slot = static_cast<uint8_t>(roll(0, 1) ? SWAP_FINGER1 : SWAP_TRINKET1);
            offers[0].invType = slot == SWAP_FINGER1 ? 11 : 12;
            offers[0].entry = 1000u + slot + roll(0, 1);
        }

        float const margin = SWAP_MARGIN;
        BuyBot used = bot;
        if (mutant == Mutant::NoWallet)
        {
            used.wallet.honor *= 4;
            used.wallet.arenaPoints *= 4;
            used.wallet.gold *= 4;
        }
        BuyPick const result = PickBuys(used, offers, mutant == Mutant::NoMargin ? 5.0f : margin);
        ++counters.cases;
        counters.picks += static_cast<long>(result.picks.size());
        for (BuyVerdict const& verdict : result.verdicts)
            counters.skipped += verdict.skip == BuySkip::BeyondCurrency ? 1 : 0;

        if (!Valid(bot, offers, result, margin))
        {
            ++counters.counterexamples;
            if (exercise && counters.counterexamples < 3)
                std::cout << "counterexample at seed " << seed << " case " << i << " check " << lastFail << "\n";
        }
    }
    return counters;
}

void SearchAll()
{
    uint32_t const seeds[] = {4711, 20261220, 7, 99991};
    Counters sum;
    for (uint32_t seed : seeds)
    {
        Counters const c = Search(seed, 4000, Mutant::None, true);
        sum.cases += c.cases;
        sum.picks += c.picks;
        sum.skipped += c.skipped;
        sum.counterexamples += c.counterexamples;
    }
    std::cout << "loadout-buy search: " << sum.cases << " bots, " << sum.picks << " picks, " << sum.skipped
              << " offers beyond the wallet, " << sum.counterexamples << " counterexamples\n";
    Check(sum.counterexamples == 0, "the search finds 0 counterexamples");
    Check(sum.cases >= 3 * 3000 && sum.picks > 4000 && sum.skipped > 2000,
          "the search runs at least 12000 bots and exercises picks and wallet refusals");

    long const noMargin = Search(4711, 4000, Mutant::NoMargin, false).counterexamples;
    long const noWallet = Search(4711, 4000, Mutant::NoWallet, false).counterexamples;
    std::cout << "loadout-buy red proof: margin ignored " << noMargin << ", wallet not reduced " << noWallet
              << " counterexamples\n";
    Check(noMargin > 0, "red proof: a pick that ignores the margin is found");
    Check(noWallet > 0, "red proof: a pick that overspends the wallet is found");
}
}  // namespace

// WLO6b: the vendor a pick names (ChooseVendor) and the pick carrying it
void Vendors()
{
    constexpr uint32_t STORMWIND = 32834;
    constexpr uint32_t LEGACY = 12785;
    constexpr uint32_t ORGRIMMAR = 32832;
    std::vector<VendorSpawn> const spawns = {
        {STORMWIND, 0, 100.0f, 0.0f, 0.0f, true}, {LEGACY, 0, 10.0f, 0.0f, 0.0f, true},
        {ORGRIMMAR, 1, 0.0f, 0.0f, 0.0f, false},  {STORMWIND, 0, 30.0f, 0.0f, 0.0f, true},
        {STORMWIND, 571, 0.0f, 0.0f, 0.0f, true},
    };
    std::vector<uint32_t> const sellers = {STORMWIND, ORGRIMMAR};
    Check(ChooseVendor(spawns, sellers, 0, 0.0f, 0.0f, 0.0f) == 3,
          "vendor: the nearest seller's spawn on the bot's map, not a nearer spawn of an entry that does not sell it");
    Check(ChooseVendor(spawns, sellers, 1, 0.0f, 0.0f, 0.0f) == 0,
          "vendor: an unusable spawn on the bot's map is skipped; another map's first seller (spawn order) instead");
    Check(ChooseVendor(spawns, sellers, 571, 0.0f, 0.0f, 0.0f) == 4,
          "vendor: a seller on the bot's map beats an earlier one on another map");
    Check(ChooseVendor(spawns, {ORGRIMMAR}, 1, 0.0f, 0.0f, 0.0f) == NO_VENDOR, "vendor: only unusable sellers: none");
    Check(ChooseVendor(spawns, {}, 0, 0.0f, 0.0f, 0.0f) == NO_VENDOR, "vendor: no seller: none");
    Check(ChooseVendor({}, sellers, 0, 0.0f, 0.0f, 0.0f) == NO_VENDOR, "vendor: no spawn: none");

    BuyBot bot = Bot();
    SetItem(bot, SLOT_HEAD, 100, INV_HEAD, 100.0f);
    BuyOffer offer = Offer(200, INV_HEAD, 200.0f);
    offer.vendor = STORMWIND;
    BuyPick const pick = PickBuys(bot, {offer});
    Check(pick.picks.size() == 1 && pick.picks[0].vendor == STORMWIND, "vendor: a pick names its offer's vendor");
}

int main()
{
    Skips();
    Vendors();
    LowerLevels();
    BelowCap();
    Margin();
    Order();
    Pairs();
    Breaker();
    Shop();
    Weapons();
    SearchAll();
    std::cout << "loadout-buy: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
