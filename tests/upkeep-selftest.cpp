/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the upkeep rules (src/Ai/World/Rpg/UpkeepRules.h): the grant (only a bot that keeps no
// possessions), the guid mix of ShareSlot.h that world PvP's start-cost share uses (stable, monotone, near its
// percent, the SQL form), the kind table, the sick gate (a sick bot rests: the status pick, the status update and the
// rest timeout over a table of statuses) and the errand start.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <string_view>

#include "AwarenessRules.h"
#include "BotKindRules.h"
#include "ProfessionConfig.h"
#include "ShareSlot.h"
#include "UpkeepRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& what)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

static_assert(Upkeep::KIND_RULES.size() == static_cast<size_t>(UpkeepKind::Profession) + 1, "a rule per kind");

// Every persistent bot pays its own way (needs-and-errands NE.2, planner PW.3): a handout only for a bot that is not
// persistent (arena role, ArenaOnly lab, non-random: test tooling), whoever leads it, never for a persistent bot
void CheckPredicate()
{
    static_assert(Upkeep::Granted(false), "a bot that is not persistent gets a handout");
    static_assert(!Upkeep::Granted(true), "a persistent bot gets no handout");
    Check(Upkeep::Granted(false), "a non-persistent bot gets a handout");
    Check(!Upkeep::Granted(true), "a persistent bot gets no handout");

    using BotKindRules::MasterKind;
    MasterKind const masters[] = {MasterKind::None, MasterKind::Bot, MasterKind::RealPlayer, MasterKind::SelfBot};
    bool persistentNever = true;
    bool otherAlways = true;
    bool oldRuleGranted = false;
    for (bool livingWorld : {false, true})
        for (bool randomBot : {false, true})
            for (MasterKind master : masters)
            {
                bool const persistent = BotKindRules::IsPersistentBot(livingWorld, randomBot);
                bool const granted = Upkeep::Granted(persistent);
                if (persistent)
                    persistentNever = persistentNever && !granted;
                else
                    otherAlways = otherAlways && granted;
                // The old rule read who leads the bot: a persistent bot a game client leads was granted
                if (persistent && Upkeep::Granted(BotKindRules::KeepsPossessions(persistent, master)))
                    oldRuleGranted = true;
            }
    Check(persistentNever, "a persistent bot gets no handout whoever leads it (none, bot, player, selfbot)");
    Check(otherAlways, "a bot that is not persistent gets a handout whoever leads it");
    Check(oldRuleGranted, "the old rule granted a persistent bot a client leads: the new rule differs");
}

// The guid mix of ShareSlot.h (world PvP's start-cost share; its only test)
void CheckShare()
{
    using BotShare::InShare;
    using BotShare::SHARE_PERCENT_MAX;
    using BotShare::ShareSlot;
    bool stable = true;
    bool monotone = true;
    bool inRange = true;
    for (uint32_t guid = 0; guid < 10000; ++guid)
    {
        uint32_t const slot = ShareSlot(guid);
        stable = stable && slot == ShareSlot(guid);
        inRange = inRange && slot < SHARE_PERCENT_MAX;
        for (uint32_t share = 0; share < SHARE_PERCENT_MAX; ++share)
            if (InShare(guid, share) && !InShare(guid, share + 1))
                monotone = false;
    }
    Check(stable, "the same guid always lands in the same slot");
    Check(inRange, "every slot is 0..99");
    Check(monotone, "a guid in the share at p% stays in at any larger p");
    Check(!InShare(12345, 0), "share 0 holds nobody");
    Check(InShare(12345, 100), "share 100 holds everybody");

    // The formula as conf.dist and server-tools.md give it for SQL, with 64-bit arithmetic
    bool sqlMatches = true;
    for (uint64_t guid : {0ull, 1ull, 2ull, 1000ull, 65535ull, 123456ull, 4000000ull, 4294967295ull})
    {
        uint64_t const sql = (((guid * 2654435761ull) & 0xFFFFFFFFull) >> 16) % 100;
        sqlMatches = sqlMatches && sql == ShareSlot(static_cast<uint32_t>(guid));
    }
    Check(sqlMatches, "the SQL formula gives the same slot");

    // Over 10000 consecutive guids (bot guids are dense) the share lands within 1.5 points of p
    for (uint32_t share : {1u, 5u, 10u, 25u, 50u, 90u})
    {
        uint32_t count = 0;
        for (uint32_t guid = 1; guid <= 10000; ++guid)
            count += InShare(guid, share) ? 1 : 0;
        int32_t const deviation = static_cast<int32_t>(count) - static_cast<int32_t>(share * 100);
        Check(std::abs(deviation) <= 150,
              "share " + std::to_string(share) + "% holds " + std::to_string(count) + " of 10000 guids");
    }
}

void CheckKinds()
{
    std::set<std::string_view> words;
    for (Upkeep::KindRule const& rule : Upkeep::KIND_RULES)
        words.insert(EventLog::HonestyKindWord(rule.kind));
    Check(words.size() == Upkeep::KIND_COUNT, "every kind has its own honesty word");
    Check(!words.count("Item") && !words.count("Spell") && !words.count("Skill"),
          "no kind reuses the gear row Item or the old mixed rows Spell and Skill");
    Check(std::string_view(Upkeep::KindWord(UpkeepKind::Food)) == "Food", "Food keeps its old row word");
    Check(std::string_view(Upkeep::KindWord(UpkeepKind::Repair)) == "Repair", "Repair keeps its old row word");
    Check(std::string_view(Upkeep::KindWord(UpkeepKind::Resurrect)) == "Resurrect", "Resurrect keeps its word");
    Check(std::string_view(Upkeep::KindWord(UpkeepKind::Gold)) == "Gold", "Gold keeps its old row word");
    Check(std::string_view(Upkeep::KindWord(UpkeepKind::Talent)) == "Talent", "Talent keeps its old row word");
    Check(std::string_view(Upkeep::KindWord(UpkeepKind::Profession)) == "Profession" &&
              EventLog::Word(EventLog::TypeOf(Upkeep::HonestyKindOf(UpkeepKind::Profession))) == "HonestyProfession",
          "Profession's honesty row is the professions plan's HonestyProfession");
    Check(std::string_view(Upkeep::KindWord(static_cast<UpkeepKind>(Upkeep::KIND_COUNT))) == "Other",
          "a kind out of range is Other");

    // The class-quest kind keeps its row word: the completion (WU21a) writes it; no handout is left (WU40)
    Check(std::string_view(Upkeep::KindWord(UpkeepKind::ClassQuest)) == "ClassQuest",
          "ClassQuest keeps its row word for the class-quest completion");
}

void PrintKinds()
{
    std::cout << "Kinds (honesty words):\n";
    for (Upkeep::KindRule const& rule : Upkeep::KIND_RULES)
        std::cout << "  " << EventLog::HonestyKindWord(rule.kind) << "\n";
}

// NewRpgStatus as PlayerbotAIConfig.h numbers it (NewRpgBaseAction.cpp asserts the ones UpkeepRules.h names).
// fights: the activity fights; sickOpen: a sick bot may enter or stay in it (only idle and rest); interrupts: an
// errand may end it
// (questing only for a due need)
struct StatusRow
{
    uint32_t status;
    char const* word;
    bool fights;
    bool sickOpen;
    bool interrupts;
};

constexpr StatusRow STATUS_ROWS[] = {
    {0, "idle", false, true, true},         {1, "go_grind", true, false, true},
    {2, "go_camp", false, false, true},     {3, "wander_random", true, false, true},
    {4, "wander_npc", false, false, true},  {5, "do_quest", true, false, false},
    {6, "flight", false, false, false},     {7, "rest", false, true, true},
    {8, "outdoor_pvp", true, false, false}, {9, "do_gather", true, false, true},
    {10, "travel", false, false, false},    {11, "errands", false, false, false},
    {12, "do_fish", false, false, false},   {13, "do_join", false, false, false},
};

void CheckSickGate()
{
    std::cout << "Sick gate (status: healthy / sick):\n";
    for (StatusRow const& row : STATUS_ROWS)
    {
        bool const healthy = Upkeep::StatusAllowed(row.status, false);
        bool const sick = Upkeep::StatusAllowed(row.status, true);
        std::cout << "  " << row.word << ": " << (healthy ? "allowed" : "refused") << " / "
                  << (sick ? "allowed" : "refused") << "\n";
        Check(Upkeep::StatusFights(row.status) == row.fights,
              std::string(row.word) + (row.fights ? " fights" : " does not fight"));
        Check(healthy, std::string(row.word) + " is open to a healthy bot");
        Check(sick == row.sickOpen,
              std::string(row.word) + (row.sickOpen ? " stays open" : " is closed") + " to a sick bot");
    }
    Check(Upkeep::StatusAllowed(7, true), "a sick bot can always rest");
    Check(!Upkeep::StatusAllowed(11, true), "a sick bot leaves its errand (WU8b: the death loop at the healer)");
    Check(!Upkeep::StatusFights(32) && !Upkeep::StatusFights(1000), "a status out of range never fights");
    Check(!Upkeep::StatusAllowed(32, true) && Upkeep::StatusAllowed(32, false),
          "a status out of range is closed to a sick bot only");
}

// A sick bot rests (WU8b-fix 2): the status pick, the end of a status in the status update and the rest timeout
void CheckSickRests()
{
    std::cout << "Sick bot rests (status: pick healthy / needs rest / sick; ended while sick on the ground / in the "
                 "air):\n";
    for (StatusRow const& row : STATUS_ROWS)
    {
        bool const healthy = Upkeep::StatusPickable(row.status, false, false);
        bool const needsRest = Upkeep::StatusPickable(row.status, false, true);
        bool const sick = Upkeep::StatusPickable(row.status, true, false);
        bool const ground = Upkeep::SickEndsStatus(row.status, true, false, false);
        bool const air = Upkeep::SickEndsStatus(row.status, true, true, false);
        // NE11: an errand that started after the rise stays; for every other status that fact changes nothing
        bool const sinceRise = Upkeep::SickEndsStatus(row.status, true, false, true);
        std::cout << "  " << row.word << ": " << healthy << " / " << needsRest << " / " << sick << "; " << ground
                  << " / " << air << "\n";
        std::string const word(row.word);
        Check(healthy, word + " may be picked by a healthy bot");
        Check(needsRest == !row.fights, word + (row.fights ? " is not" : " is") + " picked by a bot that needs rest");
        Check(sick == row.sickOpen && !(row.sickOpen && row.fights), word + " picked by a sick bot only if open");
        Check(Upkeep::StatusPickable(row.status, true, true) == row.sickOpen, word + ": sick and needing rest");
        Check(ground == !row.sickOpen, word + (row.sickOpen ? " stays" : " ends") + " while the bot is sick");
        Check(!air && !Upkeep::SickEndsStatus(row.status, true, true, true),
              word + ": a flight in the air lands first");
        bool const handedOver =
            row.status == 11 || row.status == 10 || row.status == 5 || row.status == 9 || row.status == 12;
        Check(sinceRise == (ground && !handedOver),
              word + (handedOver ? ": a sick bot keeps the goal it started after the rise (errand, bind walk, safe "
                                   "route order, safe lap or fishing trip)"
                                 : ": the goal's start time does not keep it"));
        Check(!Upkeep::SickEndsStatus(row.status, false, false, false) &&
                  !Upkeep::SickEndsStatus(row.status, false, false, true),
              word + " never ends for a healthy bot");
    }
    // Rest: its duration ends it, a sick bot's only once the sickness has ended
    Check(Upkeep::RestEnds(true, false) && !Upkeep::RestEnds(false, false), "rest ends after its duration");
    Check(!Upkeep::RestEnds(true, true) && !Upkeep::RestEnds(false, true), "a sick bot's rest does not time out");
    // NQ31: the rest to full. It begins below the one threshold (45 % health, 40 % mana here) and lasts until full
    {
        constexpr float LOW_HEALTH = 45.0f;
        constexpr float LOW_MANA = 40.0f;
        auto const goesOn = [&](bool resting, float health, float mana, bool dead = false)
        { return Upkeep::RestGoesOn(resting, health, mana, dead, LOW_HEALTH, LOW_MANA); };
        Check(goesOn(false, 40.0f, -1.0f) && goesOn(false, 100.0f, 39.0f) && !goesOn(false, 70.0f, -1.0f) &&
                  !goesOn(false, 70.0f, 60.0f),
              "rest to full: it begins below the threshold of health or mana, not above it");
        Check(goesOn(true, 70.0f, -1.0f) && goesOn(true, 99.0f, 100.0f) && goesOn(true, 100.0f, 99.0f) &&
                  !goesOn(true, 100.0f, -1.0f) && !goesOn(true, 100.0f, 100.0f),
              "rest to full: once begun it lasts until health and mana are full (no 85 %; a bot without mana: health)");
        Check(!goesOn(true, 30.0f, 30.0f, true) && !goesOn(false, 0.0f, -1.0f, true), "rest to full: death ends it");
        Check(Upkeep::MealHolds(true, false, true, false) && Upkeep::MealHolds(false, true, false, true) &&
                  !Upkeep::MealHolds(false, true, true, false) && !Upkeep::MealHolds(true, true, false, false) &&
                  !Upkeep::MealHolds(false, false, true, true),
              "rest to full: it sits while a meal of a pool it still fills runs, never without one");
        // PT8: a cast keeps a meal-seated bot seated out of combat; only a heal of another below critical stands it
        {
            constexpr float CRITICAL = 25.0f;
            auto const keeps = [&](bool seated, bool runs, bool combat, bool healsOther, float pct)
            { return Upkeep::CastKeepsMeal(seated, runs, combat, healsOther, pct, CRITICAL); };
            Check(keeps(true, true, false, false, 100.0f) && keeps(true, true, false, false, 40.0f),
                  "meal seat: a buff, a self-heal at low health or Life Tap waits for the meal's end");
            Check(!keeps(true, true, false, true, 20.0f) && keeps(true, true, false, true, 80.0f),
                  "meal seat: a heal of a mate below critical stands the eater, one at 80 % waits");
            Check(!keeps(false, true, false, false, 100.0f) && !keeps(true, false, false, false, 100.0f) &&
                      !keeps(true, true, true, false, 100.0f),
                  "meal seat: standing, no meal running or in combat: the cast goes as before");
            // the table: every (seated, meal runs, combat, heals another, mate low)
            constexpr struct
            {
                int bits;
                bool keeps;
            } TABLE[] = {
                {0, false},  {1, false},  {2, false},  {3, true},   {4, false},  {5, false},  {6, false},  {7, false},
                {8, false},  {9, false},  {10, false}, {11, true},  {12, false}, {13, false}, {14, false}, {15, false},
                {16, false}, {17, false}, {18, false}, {19, true},  {20, false}, {21, false}, {22, false}, {23, false},
                {24, false}, {25, false}, {26, false}, {27, false}, {28, false}, {29, false}, {30, false}, {31, false},
            };
            bool sweep = true;
            for (auto const& row : TABLE)
            {
                int const b = row.bits;
                bool const got = keeps(b & 1, b & 2, b & 4, b & 8, (b & 16) ? 10.0f : 90.0f);
                if (got != row.keeps)
                    std::cout << "  meal seat row " << b << ": " << got << "\n";
                sweep = sweep && got == row.keeps;
            }
            Check(sweep, "meal seat: every state of the table (seated, meal, combat, heal of another, mate low)");
            // the master's calm tick (no cast, no heal): it keeps only a seated bot whose meal runs out of combat
            bool master = true;
            for (int b = 0; b < 8; ++b)
                master = master && Upkeep::CastKeepsMeal(b & 1, b & 2, b & 4, false, 100.0f, CRITICAL) == (b == 3);
            Check(master, "meal seat: a master's calm tick stands every bot but one whose meal runs");
        }
        // AT8: the rest holds, never gives up, in every state that may not start a piece while a meal is needed
        bool gates = true;
        for (int bits = 0; bits < 32; ++bits)
        {
            bool const need = bits & 1;
            bool const blocked = bits >> 1;
            gates = gates && Upkeep::RestStepOf(need, bits & 2, bits & 4, bits & 8, bits & 16) ==
                                 (need && blocked ? Upkeep::RestStep::Hold : Upkeep::RestStep::Meal);
        }
        Check(gates, "rest to full: no new piece while moving, under the layer, before a loot or in the combat flag");
        // Every rest ends: a sweep of start states, pieces in the bags and a meal's gain; a meal runs for 3 steps
        bool allEnd = true;
        for (float const start : {5.0f, 40.0f, 44.0f})
            for (float const startMana : {-1.0f, 10.0f, 80.0f})
                for (int const pieces : {0, 1, 3, 20})
                    for (float const gain : {0.0f, 2.0f, 15.0f})
                    {
                        float health = start;
                        float mana = startMana;
                        int food = pieces;
                        int water = pieces;
                        int eatLeft = 0;
                        int drinkLeft = 0;
                        bool resting = false;
                        int steps = 0;
                        for (; steps < 10000; ++steps)
                        {
                            resting = goesOn(resting, health, mana);
                            if (!resting)
                                break;
                            bool const needHealth = health < 100.0f;
                            bool const needMana = mana >= 0.0f && mana < 100.0f;
                            bool started = false;
                            if (needMana && !drinkLeft && water)
                            {
                                --water;
                                drinkLeft = 3;
                                started = true;
                            }
                            else if (needHealth && !eatLeft && food)
                            {
                                --food;
                                eatLeft = 3;
                                started = true;
                            }
                            if (!started && !Upkeep::MealHolds(needHealth, needMana, eatLeft > 0, drinkLeft > 0))
                            {
                                // nothing to eat or drink: the bot goes on and regains as the game gives (1 a step)
                                health = std::min(100.0f, health + 1.0f);
                                if (mana >= 0.0f)
                                    mana = std::min(100.0f, mana + 1.0f);
                            }
                            if (eatLeft)
                            {
                                --eatLeft;
                                health = std::min(100.0f, health + gain + 1.0f);
                            }
                            if (drinkLeft)
                            {
                                --drinkLeft;
                                mana = std::min(100.0f, mana + gain + 1.0f);
                            }
                        }
                        allEnd = allEnd && !resting && steps < 10000;
                    }
        Check(allEnd, "rest to full: every rest ends (at full: by meals, else as the game regains), whatever the bags");
    }
    // The WU8b deaths while sick by the bot's status (review of WU8b-fix): the errand (914), go camp and wander npc
    // picks after a 13-35 s rest (168: go camp, killed, healer, go camp), an inn trip kept through death (636, 904)
    Check(Upkeep::SickEndsStatus(11, true, false, false), "914: an errand from before the death ends at the healer");
    Check(!Upkeep::SickEndsStatus(11, true, false, true),
          "NE11: the errand recover handed over goes on while sick (mutant: it ends at once, errand_sick)");
    Check(!Upkeep::RestEnds(true, true) && !Upkeep::StatusPickable(2, true, false) &&
              !Upkeep::StatusPickable(4, true, false),
          "168: the rest outlasts its 35 s and the pick offers no go camp or wander npc");
    Check(Upkeep::SickEndsStatus(10, true, false, false) && !Upkeep::SickEndsStatus(10, true, false, true),
          "636: the inn trip kept from before the death ends; NR3: the bind walk recover handed over goes on");
    Check(Upkeep::SickEndsStatus(6, true, false, false) && !Upkeep::SickEndsStatus(6, true, true, false),
          "a flight not yet in the air ends, one in the air lands");
    // Questing-3 QT8: a sick bot's order of a route built of safe hand-ins and takes (RoutePlan::safeVisits) is a goal
    // recover hands over: started after the rise it stays, one from before the death ends. An order of any other
    // route (field work), of the circuit or a delivery is no such goal, so the caller's goalSinceRise stays false
    Check(Upkeep::SickGoal(5, false, true, false) && !Upkeep::SickEndsStatus(5, true, false, true),
          "QT8: the order of a safe route started after the rise goes on while sick (mutant: it ends, sick)");
    Check(Upkeep::SickEndsStatus(5, true, false, false),
          "QT8: a quest order from before the death ends at the healer (mutant: goalSinceRise not asked)");
    Check(!Upkeep::SickGoal(5, false, false, false) && !Upkeep::SickGoal(5, true, false, true),
          "QT8: an order of a route with field work, the circuit or a delivery is no sick goal (mutant: any DO_QUEST)");
    Check(Upkeep::SickGoal(11, false, false, false) && Upkeep::SickGoal(10, true, false, false) &&
              !Upkeep::SickGoal(10, false, true, true) && !Upkeep::SickGoal(2, true, true, true) &&
              !Upkeep::SickGoal(7, true, true, true),
          "QT8: the errand and the bind walk stay sick goals; another trip, go camp or rest are none");
    // Economy EC11 (NR.4): a lap or a fishing trip the sick gate passed (safe: no fight, the safe area) is a goal
    // recover hands over; a gather or fishing status without that mark is none
    Check(Upkeep::SickGoal(9, false, false, true) && Upkeep::SickGoal(12, false, false, true) &&
              !Upkeep::SickGoal(9, true, true, false) && !Upkeep::SickGoal(12, true, true, false) &&
              !Upkeep::SickEndsStatus(12, true, false, true) && Upkeep::SickEndsStatus(12, true, false, false),
          "EC11: a safe lap or fishing trip started after the rise goes on while sick, an unmarked one is no sick goal "
          "(mutant: the fishing trip ends, sick)");
    // The sickness over: rest times out and the pick offers every status again, the errand start too
    bool everyStatus = true;
    for (StatusRow const& row : STATUS_ROWS)
        everyStatus = everyStatus && Upkeep::StatusPickable(row.status, false, false);
    Check(Upkeep::RestEnds(true, false) && everyStatus && Upkeep::ErrandMayStart(7, false, false),
          "the sickness over, the normal pick and the errand start resume");
}

// The errand trigger's start (WT3b's interruptible statuses and the sick gate; planning 3.19 (3.6): never questing)
void CheckErrandStart()
{
    std::cout << "Errand start (status: well / sick / sick with the repair handed over):\n";
    for (StatusRow const& row : STATUS_ROWS)
    {
        bool const well = Upkeep::ErrandMayStart(row.status, false, false);
        bool const sick = Upkeep::ErrandMayStart(row.status, true, false);
        bool const open = Upkeep::ErrandMayStart(row.status, true, true);
        std::cout << "  " << row.word << ": " << well << " / " << sick << " / " << open << "\n";
        Check(well == row.interrupts && Upkeep::ErrandMayStart(row.status, false, true) == well,
              std::string(row.word) + (row.interrupts ? " may" : " may not") + " be ended by the errand trigger");
        Check(!sick, std::string(row.word) + ": a sick bot starts no errand until recover hands a due repair over");
        Check(open == row.interrupts,
              std::string(row.word) + (row.interrupts ? ": the handed-over repair may end it" : ": never ended"));
    }
    // The healer revive in rest, a questing bot (the planner weighs its needs, WT63c), a bot on a planned trip
    Check(!Upkeep::ErrandMayStart(7, true, false) && Upkeep::ErrandMayStart(7, false, false),
          "revived sick at the healer the bot rests; the errand waits for recover's hand-over");
    Check(Upkeep::ErrandMayStart(7, true, true) && Upkeep::ErrandMayStart(0, true, true),
          "NE11: the sick rest (and idle) give way to the due repair recover handed over (mutant: open is ignored)");
    Check(!Upkeep::ErrandMayStart(5, false, false) && !Upkeep::ErrandMayStart(5, true, true),
          "the errand trigger never ends questing, a due need neither");
    Check(!Upkeep::ErrandMayStart(10, false, false) && !Upkeep::ErrandMayStart(6, false, false),
          "travel and flights are not ended by an errand");
    Check(!Upkeep::ErrandMayStart(32, false, false), "a status out of range is never ended");
}

// NR3 (NR.4): the hand-over of recover to the sick gate. Open only when sick, the recovery over (AS15: rested to
// full, the net or a fight, AwarenessRules::RecoveryOver) and on a clear point, with or without a repair due (NE11
// needed one); which goal then is the goal model's gate. Every other case rests as before, and the rest ends with the
// sickness (RestEnds), so the wait has its exit
void CheckSickErrandOpen()
{
    AwarenessRules::RecoverFacts facts;
    facts.sick = true;
    facts.resting = false;
    auto const open = [](AwarenessRules::RecoverFacts const& f, bool clear)
    { return Upkeep::SickErrandOpen(f.sick, AwarenessRules::RecoveryOver(f), clear); };
    Check(open(facts, true), "sick, the recovery over, on a clear point: the hand-over opens");
    AwarenessRules::RecoverFacts well = facts;
    well.sick = false;
    Check(!open(well, true), "a bot that is not sick is not this rule's (the errand rules of a healthy bot)");
    Check(!open(facts, false), "on a place someone reaches the errand waits (the layer's stay keeps creatures off)");
    AwarenessRules::RecoverFacts low = facts;
    low.resting = true;
    Check(!open(low, true) && AwarenessRules::Recovering(low) && !AwarenessRules::KeepsOnFoot(low),
          "the recovery still runs: not over, the bot rests (a sick bot is not kept on foot)");
    // Nothing due: the hand-over opens, the goal model's sick gate finds no option and the bot rests (forced), as
    // GoalModelHarness's "a sick bot with nothing due rests" proves
    Check(!Upkeep::ErrandMayStart(7, true, open(low, true)) && Upkeep::RestEnds(true, false) &&
              !Upkeep::RestEnds(true, true),
          "a closed hand-over leaves the old rule: the sick bot rests until the sickness ends");
    // The upkeep row sick_area (NR3): the city before a hub, outside in none
    Upkeep::SafeAreas areas;
    std::string const outside = Upkeep::SafeAreaWord(areas);
    areas.hubs.push_back(3);
    std::string const hub = Upkeep::SafeAreaWord(areas);
    areas.city = 1519;
    std::string const city = Upkeep::SafeAreaWord(areas);
    Check(outside == "outside" && hub == "hub" && city == "city",
          "NR3: the sick_area word names the widest safe area the bot stands in");
}
}  // namespace

int main()
{
    CheckPredicate();
    CheckShare();
    CheckKinds();
    PrintKinds();
    CheckSickGate();
    CheckSickRests();
    CheckErrandStart();
    CheckSickErrandOpen();

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
