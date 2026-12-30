/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRIDGEBOTTOPICS_H
#define PLAYERBOTS_BRIDGEBOTTOPICS_H

// WT18a: the planner topics of BridgeBotState.h as rows, Player-free. BridgeBotState.cpp gathers the inputs on the
// world thread (the published plan view, the bags, the taxi mask and bind point, one route search); these functions
// only format and bound them. tests/bridge-bot-topics-selftest.cpp checks the limits, the order and the word forms.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "BridgeAbilities.h"
#include "BridgeBotState.h"
#include "BridgeTexts.h"
#include "GoalInterface.h"
#include "RouteRules.h"

namespace PlayerbotBridge::Topics
{
namespace Goals = Planner::Goals;
namespace GoalApply = Planner::GoalApply;

constexpr float SECONDS_CAP = 1.0e9f;
constexpr std::uint32_t MS_PER_SECOND = 1000;

// The topic row's limit (BridgeAbilities.h)
constexpr std::size_t Limit(BotStateTopic topic)
{
    TopicRow const* row = FindTopic(topic);
    return row ? row->Limit : BotStateTopicMaxItems;
}

// The row kinds (BotStateItem::code) of each topic
enum class PlanRow : std::uint8_t
{
    Goal,
    Source,
    Reason,
    Stop,
    StopElsewhere  // on another map than the bot's: no yards
};
enum class QuestRow : std::uint8_t
{
    Take,
    Task,
    TurnIn
};
enum class BagRow : std::uint8_t
{
    Free,
    Sell,
    Bag,
    MailWaiting,   // value = unopened mails
    MailSeen,      // value = copper worth the bot saw and left in the mail
    MailExpected,  // value = copper the bot expects
    Kept,          // name = the item, value = the level it is due at, extra = 1 in the bank, 0 in the bags
    BankFree       // value = free bank slots, extra = all of them
};
enum class PlaceRow : std::uint8_t
{
    Hearth,
    Flight,      // on the bot's map: extra = yards
    FlightAway,  // on another map: extra = its map id
};
enum class RouteRow : std::uint8_t
{
    Total,
    Leg,
    Failed,
    Way  // whether the legs are the trip the bot is on or the way it would take
};

enum class OptionRow : std::uint8_t
{
    Option,
    Current  // the goal the bot pursues now
};

// The row word of each kind of row (BotStateItem::word)
inline char const* RowWord(PlanRow row)
{
    namespace L = BridgeTexts::Lookups;
    static constexpr char const* words[] = {L::ROW_GOAL, L::ROW_SOURCE, L::ROW_REASON, L::ROW_STOP,
                                            L::ROW_STOP_ELSEWHERE};
    return words[static_cast<std::size_t>(row)];
}
inline char const* RowWord(OptionRow row)
{
    return row == OptionRow::Current ? BridgeTexts::Lookups::ROW_CURRENT : BridgeTexts::Lookups::ROW_OPTION;
}
inline char const* RowWord(QuestRow row)
{
    namespace L = BridgeTexts::Lookups;
    static constexpr char const* words[] = {L::ROW_TAKE, L::ROW_TASK, L::ROW_TURN_IN};
    return words[static_cast<std::size_t>(row)];
}
inline char const* RowWord(BagRow row)
{
    namespace L = BridgeTexts::Lookups;
    static constexpr char const* words[] = {L::ROW_FREE,      L::ROW_SELL,          L::ROW_BAG,  L::ROW_MAIL,
                                            L::ROW_MAIL_SEEN, L::ROW_MAIL_EXPECTED, L::ROW_KEPT, L::ROW_BANK_FREE};
    return words[static_cast<std::size_t>(row)];
}
inline char const* RowWord(PlaceRow row)
{
    namespace L = BridgeTexts::Lookups;
    static constexpr char const* words[] = {L::ROW_HEARTH, L::ROW_FLIGHT_HERE, L::ROW_FLIGHT_ELSEWHERE};
    return words[static_cast<std::size_t>(row)];
}
inline char const* RowWord(RouteRow row)
{
    namespace L = BridgeTexts::Lookups;
    static constexpr char const* words[] = {L::ROW_TOTAL, L::ROW_LEG, L::ROW_FAILED, L::ROW_WAY};
    return words[static_cast<std::size_t>(row)];
}

template <typename Row>
BotStateItem Item(std::string name, std::uint32_t value, std::uint32_t extra, Row row, std::string text = {})
{
    return {std::move(name), value, extra, static_cast<std::uint8_t>(row), std::move(text), RowWord(row)};
}

// Lower-case words of [a-z_] for the goal, reason and trait fields: digits, '.', '+' and '%' are dropped, so no trait
// or weight number reaches a model (C4); any other character separates words
inline std::string Words(std::string_view text)
{
    std::string words;
    bool gap = false;
    for (char const c : text)
    {
        char const lower = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        if ((lower >= 'a' && lower <= 'z') || lower == '_')
        {
            if (gap && !words.empty())
                words.push_back(' ');
            gap = false;
            words.push_back(lower);
        }
        else if (!(lower >= '0' && lower <= '9') && lower != '.' && lower != '+' && lower != '%')
            gap = true;
    }
    return words;
}

// One word: the words joined by '_'
inline std::string Word(std::string_view text)
{
    std::string word = Words(text);
    std::replace(word.begin(), word.end(), ' ', '_');
    return word;
}

inline std::uint32_t RoundUp(float seconds)
{
    return std::isfinite(seconds) && seconds > 0.0f
               ? static_cast<std::uint32_t>(std::ceil(std::min(seconds, SECONDS_CAP)))
               : 0;
}

inline std::uint32_t Rounded(float value)
{
    return std::isfinite(value) && value > 0.0f ? static_cast<std::uint32_t>(std::lround(std::min(value, SECONDS_CAP)))
                                                : 0;
}

// What the plan, options and quest_plan topics read: the published view, only for a bot in the planner's scope
struct PlanInput
{
    bool inScope{false};  // no real master and persistent: otherwise the planner sets no goal
    bool seen{false};     // the planner published the bot
    GoalApply::PlanView view;
    std::uint32_t nowMs{0};
    std::uint32_t mapId{0};  // the bot, for the orders' yards
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::function<bool(std::uint32_t)> open;          // the quest is in the log and not complete
    std::function<std::string(std::uint32_t)> title;  // the quest's title
};

inline bool Planned(PlanInput const& in) { return in.inScope && in.seen && in.view.plan; }

inline bool IsCurrent(Goals::Option const& option, GoalApply::Active const& goal)
{
    return goal.Is() && option.kind == goal.kind && option.target == goal.target &&
           option.targetType == goal.targetType;
}

// An order's need that is a task: neither a take at a giver nor a hand-in
inline bool IsTask(Planner::QuestOrderNeed const& need)
{
    return need.objective != Planner::ORDER_TAKE && need.objective != Planner::ORDER_HAND_IN;
}

// Goal (kind word, seconds in, seconds planned: left = extra - value), source, reason, then the quest route's next
// orders with a task of an incomplete log quest (first such quest's title, its open tasks there, yards from the bot;
// questing-3 QT6b: the circuit's stops before). A stop on another map has no yards. Without
// a goal: "none" and why (not_planner, paused, planning, the last fallback word or idle)
inline void PlanItems(PlanInput const& in, std::vector<BotStateItem>& items)
{
    items.clear();
    GoalApply::Active const& goal = in.view.goal;
    if (!in.inScope || !in.seen || !goal.Is())
    {
        items.push_back(Item(BridgeTexts::Lookups::PLAN_NONE, 0, 0, PlanRow::Goal));
        char const* why = !in.inScope || !in.seen ? BridgeTexts::Lookups::PLAN_NOT_PLANNER
                          : in.view.paused        ? BridgeTexts::Lookups::PLAN_PAUSED
                          : in.view.jobOut        ? BridgeTexts::Lookups::PLAN_PLANNING
                          : in.view.lastFallback != GoalApply::Fallback::None
                              ? GoalApply::FallbackWord(in.view.lastFallback)
                              : BridgeTexts::Lookups::PLAN_IDLE;
        items.push_back(Item(why, 0, 0, PlanRow::Reason));
        return;
    }
    std::uint32_t const since = goal.startedMs ? (in.nowMs - goal.startedMs) / MS_PER_SECOND : 0;
    items.push_back(
        Item(Goals::KindWord(goal.kind), since, RoundUp(goal.minutes * Goals::SECONDS_PER_MINUTE), PlanRow::Goal));
    items.push_back(Item(GoalApply::SourceWord(goal.source), 0, 0, PlanRow::Source));
    items.push_back(Item(Words(goal.reason), 0, 0, PlanRow::Reason));
    if (goal.kind == Goals::GoalKind::Quest && in.view.plan && in.open)
        for (Planner::QuestOrder const& order : in.view.plan->route.orders)
        {
            if (items.size() >= Limit(BotStateTopic::Plan))
                break;
            std::uint32_t openTasks = 0;
            std::uint32_t first = 0;
            for (Planner::QuestOrderNeed const& need : order.expected)
                if (IsTask(need) && in.open(need.quest) && !openTasks++)
                    first = need.quest;
            if (!openTasks)
                continue;
            std::string const title = in.title ? in.title(first) : std::string();
            if (order.mapId != in.mapId)
            {
                items.push_back(Item(title, openTasks, 0, PlanRow::StopElsewhere));
                continue;
            }
            float const dx = order.x - in.x;
            float const dy = order.y - in.y;
            float const dz = order.z - in.z;
            items.push_back(Item(title, openTasks, Rounded(std::sqrt(dx * dx + dy * dy + dz * dz)), PlanRow::Stop));
        }
}

// The ranking's top options: kind, reason and trait words; value per minute (rounded), seconds, code 1 = the goal the
// bot pursues now. Empty out of scope or before a plan (the live ranking may be short)
inline void OptionsItems(PlanInput const& in, std::vector<BotStateItem>& items)
{
    items.clear();
    if (!Planned(in))
        return;
    for (Goals::Option const& option : in.view.plan->ranked.options)
    {
        if (items.size() >= Limit(BotStateTopic::Options))
            break;
        std::string text = std::string(Goals::KindWord(option.kind)) + " " + option.reason;
        for (std::string const& note : option.traitNotes)
            text += " " + note;
        items.push_back(Item(Words(text), Rounded(option.valuePerMinute),
                             RoundUp(option.minutes * Goals::SECONDS_PER_MINUTE),
                             IsCurrent(option, in.view.goal) ? OptionRow::Current : OptionRow::Option));
    }
}

// The quest route's quests (questing-3 QT6b: the circuit's before), one row each, in walking order within each kind:
// taken at a giver, with tasks (extra = task points: the route's task needs of the quest), turned in; name = title,
// value = quest id. Empty out of scope or without a route order
inline void QuestPlanItems(PlanInput const& in, std::vector<BotStateItem>& items)
{
    items.clear();
    if (!Planned(in))
        return;
    std::vector<Planner::QuestOrder> const& orders = in.view.plan->route.orders;
    std::vector<std::uint32_t> listed;
    auto const add = [&](std::uint32_t quest, QuestRow row, std::uint32_t extra)
    {
        if (!quest || items.size() >= Limit(BotStateTopic::QuestPlan) ||
            std::find(listed.begin(), listed.end(), quest) != listed.end())
            return;
        listed.push_back(quest);
        items.push_back(Item(in.title ? in.title(quest) : std::string(), quest, extra, row));
    };
    for (Planner::QuestOrder const& order : orders)
        for (Planner::QuestOrderNeed const& need : order.expected)
            if (need.objective == Planner::ORDER_TAKE)
                add(need.quest, QuestRow::Take, 0);
    for (Planner::QuestOrder const& order : orders)
        for (Planner::QuestOrderNeed const& need : order.expected)
        {
            if (!IsTask(need))
                continue;
            std::uint32_t points = 0;
            for (Planner::QuestOrder const& other : orders)
                points += static_cast<std::uint32_t>(std::count_if(other.expected.begin(), other.expected.end(),
                                                                   [&need](Planner::QuestOrderNeed const& n)
                                                                   { return IsTask(n) && n.quest == need.quest; }));
            add(need.quest, QuestRow::Task, points);
        }
    for (Planner::QuestOrder const& order : orders)
        for (Planner::QuestOrderNeed const& need : order.expected)
            if (need.objective == Planner::ORDER_HAND_IN)
                add(need.quest, QuestRow::TurnIn, 0);
}

// The places a bot counts: the backpack and the plain bags. A quiver or a soul bag takes only its own kind.
struct BagPlaces
{
    std::uint32_t free{0};
    std::uint32_t slots{0};

    void Add(bool plain, std::uint32_t bagFree, std::uint32_t bagSlots)
    {
        if (!plain)
            return;

        free += bagFree;
        slots += bagSlots;
    }
};

// A carried stack: the item's entry and its inventory row (value the quality, extra the count)
struct CarriedStack
{
    std::uint32_t entry{0};
    BotStateItem row;
};

// One row per item whatever its stacks, the best quality first; the order is kept otherwise
inline std::vector<BotStateItem> SumByEntry(std::vector<CarriedStack> const& stacks)
{
    std::vector<CarriedStack> summed;
    for (CarriedStack const& stack : stacks)
    {
        auto const found = std::find_if(summed.begin(), summed.end(),
                                        [&stack](CarriedStack const& held) { return held.entry == stack.entry; });
        if (found == summed.end())
            summed.push_back(stack);
        else
            found->row.extra += stack.row.extra;
    }
    std::stable_sort(summed.begin(), summed.end(),
                     [](CarriedStack const& a, CarriedStack const& b) { return a.row.value > b.row.value; });

    std::vector<BotStateItem> rows;
    for (CarriedStack const& stack : summed)
        rows.push_back(stack.row);
    return rows;
}

// One item the bank rule keeps for a later level, its name resolved by the gather
struct KeptLine
{
    std::string name;
    std::uint32_t dueLevel{0};
    bool inBank{false};
    bool due{false};  // due at the bot's level now
};

// The kept items shown at most (about four)
constexpr std::size_t KEPT_SHOWN = 4;
// The longest item name in a kept row's sentence, so the sentence stays under the wire's 200 bytes
constexpr std::size_t KEPT_NAME_CUT = 100;

struct BagsInput
{
    std::uint32_t freeSlots{0};
    std::uint32_t slots{0};  // backpack and bags together
    PlanInput const* plan{nullptr};
    std::uint32_t mailWaiting{0};         // unopened mails (a count only; what is inside stays unknown, WB.4)
    std::uint32_t mailSeenCopper{0};      // worth the bot saw and left in the mail
    std::uint32_t mailExpectedCopper{0};  // gold the bot expects there
    bool keepsPossessions{false};         // the bank rule governs this bot
    std::vector<KeptLine> kept;           // bank items, then bag items, each by later worth
    std::uint32_t bankFree{0};
    std::uint32_t bankSlots{0};
};

// What follows a kept item's name: where it is, and whether it still waits for a level
inline char const* KeptText(KeptLine const& line)
{
    namespace Lookups = BridgeTexts::Lookups;
    if (line.due)
        return line.inBank ? Lookups::BAGS_TEXT_DUE_BANK : Lookups::BAGS_TEXT_DUE_BAGS;
    return line.inBank ? Lookups::BAGS_TEXT_KEPT_BANK : Lookups::BAGS_TEXT_KEPT_BAGS;
}

// free_slots (value free, extra all), then the plan's first errand (the next sell stop) and bag purchase: reason word,
// seconds, extra = the option's target (vendor or item); then the waiting mail (any bot: mail_waiting, mail_seen,
// mail_expected, each when above 0) and, for a bot the bank rule governs, up to KEPT_SHOWN kept items (due first) and
// bank_free
inline void BagsItems(BagsInput const& in, std::vector<BotStateItem>& items)
{
    items.clear();
    items.push_back(Item(BridgeTexts::Lookups::BAGS_FREE_SLOTS, in.freeSlots, in.slots, BagRow::Free));
    if (in.plan && Planned(*in.plan))
    {
        bool sell = false;
        bool bag = false;
        for (Goals::Option const& option : in.plan->view.plan->ranked.options)
        {
            bool& seen = option.kind == Goals::GoalKind::Errand ? sell : bag;
            if ((option.kind != Goals::GoalKind::Errand && option.kind != Goals::GoalKind::BuyBag) || seen)
                continue;
            seen = true;
            items.push_back(Item(Word(option.reason), RoundUp(option.minutes * Goals::SECONDS_PER_MINUTE),
                                 option.target, option.kind == Goals::GoalKind::Errand ? BagRow::Sell : BagRow::Bag));
        }
    }
    if (in.mailWaiting)
        items.push_back(Item(BridgeTexts::Lookups::BAGS_MAIL_WAITING, in.mailWaiting, 0, BagRow::MailWaiting,
                             BridgeTexts::Lookups::BAGS_TEXT_MAIL_WAITING));
    if (in.mailSeenCopper)
        items.push_back(Item(BridgeTexts::Lookups::BAGS_MAIL_SEEN, in.mailSeenCopper, 0, BagRow::MailSeen,
                             BridgeTexts::Lookups::BAGS_TEXT_MAIL_SEEN));
    if (in.mailExpectedCopper)
        items.push_back(Item(BridgeTexts::Lookups::BAGS_MAIL_EXPECTED, in.mailExpectedCopper, 0, BagRow::MailExpected,
                             BridgeTexts::Lookups::BAGS_TEXT_MAIL_EXPECTED));
    if (in.keepsPossessions)
    {
        std::size_t shown = 0;
        for (bool const dueNow : {true, false})
            for (KeptLine const& line : in.kept)
                if (line.due == dueNow && shown < KEPT_SHOWN)
                {
                    items.push_back(Item(line.name, line.dueLevel, line.inBank ? 1 : 0, BagRow::Kept,
                                         line.name.substr(0, KEPT_NAME_CUT) + KeptText(line)));
                    ++shown;
                }
        if (in.bankFree)
            items.push_back(Item(BridgeTexts::Lookups::BAGS_BANK_FREE, in.bankFree, in.bankSlots, BagRow::BankFree,
                                 BridgeTexts::Lookups::BAGS_TEXT_BANK_FREE));
    }
    if (items.size() > Limit(BotStateTopic::Bags))
        items.resize(Limit(BotStateTopic::Bags));
}

struct TaxiPlace
{
    std::uint32_t node{0};
    std::string name;
    TravelRoute::Point at;
};

struct PlacesInput
{
    TravelRoute::Point bot;
    bool hasHearthstone{false};
    std::uint32_t hearthCooldownMs{0};
    std::string hearthArea;
    std::vector<TaxiPlace> known;  // the flight points the bot knows
};

// The hearth (bind area, seconds of cooldown left, extra 1 = carries a hearthstone), then the known flight points:
// those on the bot's map nearest first (extra = yards), then the others by node (extra = map id); value = taxi node
inline void PlacesItems(PlacesInput const& in, std::vector<BotStateItem>& items)
{
    items.clear();
    items.push_back(Item(in.hearthArea, (in.hearthCooldownMs + MS_PER_SECOND - 1) / MS_PER_SECOND,
                         in.hasHearthstone ? 1 : 0, PlaceRow::Hearth));
    std::vector<std::pair<float, TaxiPlace const*>> order;
    order.reserve(in.known.size());
    for (TaxiPlace const& place : in.known)
        order.push_back(
            {place.at.mapId == in.bot.mapId ? TravelRoute::Distance(place.at, in.bot) : TravelRoute::UNREACHED,
             &place});
    std::stable_sort(order.begin(), order.end(), [](auto const& a, auto const& b)
                     { return a.first != b.first ? a.first < b.first : a.second->node < b.second->node; });
    for (auto const& [yards, place] : order)
    {
        if (items.size() >= Limit(BotStateTopic::Places))
            break;
        bool const here = place->at.mapId == in.bot.mapId;
        items.push_back(Item(place->name, place->node, here ? Rounded(yards) : place->at.mapId,
                             here ? PlaceRow::Flight : PlaceRow::FlightAway));
    }
}

struct RouteInput
{
    bool known{false};          // the argument named a place or gave "x,y,z,map"
    std::string place;          // the place's word ("position" for a literal one)
    TravelRoute::Point goal;    // the place asked about
    TravelRoute::Result route;  // the search's answer, unused when the trip leads there
    // The trip the bot is on (no legs: none): its destination, the current leg, the seconds it has run and whether a
    // flight on it is paid already
    TravelRoute::Point tripEnd;
    std::vector<TravelRoute::Leg> tripLegs;
    std::uint32_t tripLeg{0};
    std::uint32_t legGoneSeconds{0};
    bool farePaid{false};
};

// The bot's trip leads to the place asked: legs are left and its end lies within GIVER_YARDS of the place
inline bool OnTheWay(RouteInput const& in)
{
    if (!in.known || in.tripLeg >= in.tripLegs.size() || in.tripEnd.mapId != in.goal.mapId)
        return false;
    return std::hypot(in.tripEnd.x - in.goal.x, in.tripEnd.y - in.goal.y) <= GoalApply::GIVER_YARDS;
}

// The trip from its current leg on, the current one's time less what it has run and a paid fare left out
inline TravelRoute::Result TripLeft(RouteInput const& in)
{
    TravelRoute::Result left;
    left.ok = true;
    left.legs.assign(in.tripLegs.begin() + in.tripLeg, in.tripLegs.end());
    TravelRoute::Leg& current = left.legs.front();
    current.seconds = std::max(current.seconds - static_cast<float>(in.legGoneSeconds), 0.0f);
    if (in.farePaid)
        current.fareCopper = 0;
    for (TravelRoute::Leg const& leg : left.legs)
        left.totalSeconds += leg.seconds;
    return left;
}

// total (place word, seconds, extra = fare copper), then the legs (leg word, seconds, fare), then the way row's
// sentence; failed: unknown_place or the search's failure as one word (graph_not_ready, no_route, ...)
inline void RouteItems(RouteInput const& in, std::vector<BotStateItem>& items)
{
    items.clear();
    if (!in.known)
    {
        items.push_back(Item(BridgeTexts::Lookups::ROUTE_UNKNOWN_PLACE, 0, 0, RouteRow::Failed));
        return;
    }
    bool const taking = OnTheWay(in);
    TravelRoute::Result const route = taking ? TripLeft(in) : in.route;
    if (!route.ok)
    {
        items.push_back(Item(Word(TravelRoute::FailureWord(route.failure)), 0, 0, RouteRow::Failed));
        return;
    }
    items.push_back(Item(Word(in.place), RoundUp(route.totalSeconds), TravelRoute::RouteFare(route), RouteRow::Total));
    for (TravelRoute::Leg const& leg : route.legs)
    {
        if (items.size() + 1 >= Limit(BotStateTopic::Route))
            break;
        items.push_back(Item(TravelRoute::LegTypeWord(leg.type), RoundUp(leg.seconds), leg.fareCopper, RouteRow::Leg));
    }
    items.push_back(Item(Word(in.place), 0, 0, RouteRow::Way,
                         taking ? BridgeTexts::Lookups::ROUTE_WAY_TAKING : BridgeTexts::Lookups::ROUTE_WAY_WOULD));
}
}  // namespace PlayerbotBridge::Topics

#endif
