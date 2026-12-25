/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlaceFeed.h"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include "AiObjectContext.h"
#include "BotRowStore.h"
#include "BotTraitMgr.h"
#include "Chat.h"
#include "DatabaseEnv.h"
#include "EarnRecord.h"
#include "GoalInterface.h"
#include "ItemWorthRules.h"
#include "Log.h"
#include "Mail.h"
#include "NewRpgInfo.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PlaceMemoryRules.h"
#include "PlaceMemoryText.h"
#include "PlannerBotState.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotOperation.h"
#include "PlayerbotWorldThreadProcessor.h"
#include "Playerbots.h"
#include "PlayerbotsDatabase.h"
#include "ProfessionConfig.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "Timer.h"
#include "TraitRules.h"
#include "WorldLog.h"
#include "WorldSession.h"
#include "WorldThread.h"
#include "WorldTravelConfig.h"

namespace
{
using GatherPlaces::Key;
using GatherPlaces::Memory;

struct PlaceRowPolicy
{
    static char const* Name() { return "places"; }

    static void Save(uint32 guid, Memory const& memory)
    {
        PlayerbotsDatabase.Execute(
            Acore::StringFormat("REPLACE INTO playerbots_bot_places (guid, places, waiting) VALUES ({}, '{}', '{}')",
                                guid, GatherPlaces::Text::OfPlaces(memory), GatherPlaces::Text::OfWaiting(memory)));
    }
};

using PlaceStore = BotRowStore<Memory, PlaceRowPolicy>;

PlaceStore& Rows() { return PlaceStore::Instance(); }

// A change of a memory from a map thread: the store is written on the world thread (BotRowStore)
class PlaceOperation : public PlayerbotOperation
{
public:
    explicit PlaceOperation(std::function<void()> change) : _change(std::move(change)) {}

    bool Execute() override
    {
        _change();
        return true;
    }

    std::string GetName() const override { return "PlaceMemory"; }

private:
    std::function<void()> _change;
};

void OnWorldThread(std::function<void()> change)
{
    if (PlayerbotThreadCheck::IsWorldThread())
        change();
    else
        PlayerbotWorldThreadProcessor::instance().QueueOperation(std::make_unique<PlaceOperation>(std::move(change)));
}

constexpr std::array<GatherRate::Way, GatherRate::WAYS> WAYS = {GatherRate::Way::Herbalism, GatherRate::Way::Mining,
                                                                GatherRate::Way::Creatures};
constexpr std::array<std::string_view, GatherRate::WAYS> WAY_WORDS = {"herbalism", "mining", "creatures"};

uint32 OnlineMinutes(Player* bot) { return bot->GetTotalPlayedTime() / MINUTE; }

float GreedOf(Player* bot)
{
    std::optional<TraitRules::BotTraits> const traits = BotTraitMgr::instance().Find(bot->GetGUID().GetCounter());
    return traits ? -TraitRules::Unit(*traits, TraitRules::Trait::Generosity) : 0.0f;
}

double OwnRate(Player* bot, PlayerbotAI* botAI)
{
    return WorldTravel::CurrentRates(
               botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet(),
               sPlayerbotAIConfig.WorldTravel.SlotBands[WorldTravel::LevelBand(bot->GetLevel())])
        .EarnCopperPerMinute;
}

NewRpgInfo::DoGather* GatherOf(PlayerbotAI* botAI)
{
    return botAI ? std::get_if<NewRpgInfo::DoGather>(&botAI->rpgInfo.data) : nullptr;
}

void WriteRow(uint32 guid, Professions::Reason reason, float value, WorldLogFormat::Alternatives const& alternatives,
              uint32 zone)
{
    WorldLog::Decision(guid, WorldLogFormat::DecisionKind::Profession,
                       Professions::ChoiceWord(Professions::Choice::Gather), Professions::ReasonWord(reason), value,
                       alternatives, zone);
}

float WayNumber(Key const& key) { return static_cast<float>(static_cast<uint8>(key.way)); }

// World thread
void ChangeMemory(uint32 guid, std::function<void(Memory&)> const& change)
{
    Rows().Replace(guid,
                   [&change](Memory const* held)
                   {
                       Memory memory = held ? *held : Memory{};
                       change(memory);
                       return memory;
                   });
}

// A lap's goods: what nobody buys (a quest's item, a bound one without a price) is no part of a haul
bool IsGoods(ItemTemplate const* proto)
{
    return proto && proto->Class != ITEM_CLASS_QUEST && (proto->SellPrice || proto->Bonding == NO_BIND);
}
}  // namespace

namespace PlaceFeed
{
void Load()
{
    if (QueryResult result = PlayerbotsDatabase.Query("SELECT guid, places, waiting FROM playerbots_bot_places"))
    {
        do
        {
            Field* fields = result->Fetch();
            Rows().LoadRow(fields[0].Get<uint32>(),
                           GatherPlaces::Text::Read(fields[1].Get<std::string>(), fields[2].Get<std::string>()));
        } while (result->NextRow());
    }

    LOG_INFO("playerbots", "Bot places loaded: {} bots", Rows().Size());
    Rows().RegisterForget();
}

GatherPlaces::View ViewOf(Player* bot, PlayerbotAI* botAI, std::vector<uint32> stalledZones)
{
    GatherPlaces::View view;
    view.greed = GreedOf(bot);
    if (!view.Reads())
        return view;
    view.ownRate = OwnRate(bot, botAI);
    view.now = OnlineMinutes(bot);
    view.stalledZones = std::move(stalledZones);
    if (Planner::GoalApply::BotGoals const* goals = botAI->planner.goals.get())
        if (Planner::GoalApply::Active const* goal = goals->slot.Holding(Planner::Goals::GoalKind::Gather))
            view.goalStop = goal->target;
    if (NewRpgInfo::DoGather const* gather = GatherOf(botAI); gather && gather->visit.kept)
        view.underWay = gather->visit.key;
    view.memory = Rows().Find(bot->GetGUID().GetCounter()).value_or(Memory{});
    GatherPlaces::Expire(view.memory, view.now);
    return view;
}

GatherPlaces::Visit Begin(Player* bot, Key const& key)
{
    using Professions::Reason;
    GatherPlaces::Visit visit;
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || GreedOf(bot) <= 0.0f)
        return visit;
    visit.kept = true;
    visit.key = key;
    if (!GatherPlaces::Valid(key))
        return visit;
    uint32 const guid = bot->GetGUID().GetCounter();
    Memory memory = Rows().Find(guid).value_or(Memory{});
    GatherPlaces::Expire(memory, OnlineMinutes(bot));
    std::optional<double> const rate = GatherPlaces::RateOf(memory, key);
    visit.remembered = rate.has_value();
    Reason const reason = rate                              ? Reason::PlacePaid
                          : GatherPlaces::Find(memory, key) ? Reason::PlaceUnsold
                                                            : Reason::PlaceTried;
    WriteRow(guid, reason, static_cast<float>(rate.value_or(0.0)),
             {{"way", WayNumber(key)},
              {"creature", static_cast<float>(key.entry)},
              {"own", static_cast<float>(OwnRate(bot, botAI))},
              {"places", static_cast<float>(memory.places.size())}},
             key.zone);
    return visit;
}

void NoteArrival(PlayerbotAI* botAI)
{
    NewRpgInfo::DoGather* gather = GatherOf(botAI);
    if (!gather || !gather->visit.kept || gather->visit.atMs || !gather->nodeSpawnId)
        return;
    Player* bot = botAI->GetBot();
    if (bot->GetMapId() == gather->nodePos.GetMapId() &&
        bot->GetExactDist2d(gather->nodePos) <= bot->GetMap()->GetVisibilityRange())
        gather->visit.atMs = std::max<uint32>(getMSTime(), 1);
}

bool Tallies(Player* bot)
{
    NewRpgInfo::DoGather const* gather = GatherOf(GET_PLAYERBOT_AI(bot));
    return gather && gather->visit.kept && gather->visit.atMs;
}

void NoteLoot(Player* bot, uint32 item, uint32 units)
{
    ItemTemplate const* const proto = units && Tallies(bot) ? sObjectMgr->GetItemTemplate(item) : nullptr;
    if (!IsGoods(proto))
        return;
    GatherPlaces::Visit& visit = GatherOf(GET_PLAYERBOT_AI(bot))->visit;
    // mod-junk-to-gold sells a grey item in its own loot hook, which runs before this one: no sale settles it later
    if (proto->Quality == ITEM_QUALITY_POOR && !bot->HasItemCount(item))
    {
        visit.coins += static_cast<double>(proto->SellPrice) * units;
        return;
    }
    std::vector<GatherPlaces::Haul>& haul = visit.haul;
    auto const held =
        std::find_if(haul.begin(), haul.end(), [item](GatherPlaces::Haul const& entry) { return entry.item == item; });
    if (held == haul.end())
        haul.push_back({item, units});
    else
        held->units += units;
}

void NoteCoins(PlayerbotAI* botAI, uint32 copper)
{
    NewRpgInfo::DoGather* gather = GatherOf(botAI);
    if (gather && gather->visit.kept && gather->visit.atMs)
        gather->visit.coins += copper;
}

void End(Player* bot, GatherPlaces::Visit const& visit)
{
    if (!bot || !visit.kept || !visit.atMs)
        return;
    GatherPlaces::Session session{
        visit.key, static_cast<double>(getMSTimeDiff(visit.atMs, getMSTime())) / MINUTE / IN_MILLISECONDS, visit.coins,
        visit.haul};
    if (session.minutes < GatherPlaces::MIN_SESSION_MINUTES)
        return;
    uint32 units = 0;
    for (GatherPlaces::Haul const& haul : session.haul)
        units += haul.units;
    uint32 const guid = bot->GetGUID().GetCounter();
    WriteRow(guid, Professions::Reason::PlaceHaul, static_cast<float>(session.minutes),
             {{"way", WayNumber(session.key)},
              {"creature", static_cast<float>(session.key.entry)},
              {"units", static_cast<float>(units)},
              {"coins", static_cast<float>(session.coins)},
              {"remembered", visit.remembered ? 1.0f : 0.0f}},
             session.key.zone);
    if (!GatherPlaces::Valid(session.key))
        return;
    uint32 const now = OnlineMinutes(bot);
    OnWorldThread([guid, now, session = std::move(session)]()
                  { ChangeMemory(guid, [&](Memory& memory) { GatherPlaces::NoteSession(memory, session, now); }); });
}

void NoteSale(Player* bot, uint32 item, uint32 units, uint32 copper)
{
    if (!bot || !units)
        return;
    uint32 const guid = bot->GetGUID().GetCounter();
    if (!Rows().Read(guid, false, [item](Memory const& memory) { return GatherPlaces::Waits(memory, item); }))
        return;
    uint32 const now = OnlineMinutes(bot);
    OnWorldThread(
        [guid, item, units, copper, now]()
        {
            std::vector<GatherPlaces::Credit> credits;
            ChangeMemory(guid,
                         [&](Memory& memory) { GatherPlaces::Settle(memory, item, units, copper, now, &credits); });
            Memory const memory = Rows().Find(guid).value_or(Memory{});
            for (GatherPlaces::Credit const& credit : credits)
                WriteRow(guid, Professions::Reason::PlaceSold,
                         static_cast<float>(static_cast<double>(copper) * credit.units / units),
                         {{"way", WayNumber(credit.key)},
                          {"creature", static_cast<float>(credit.key.entry)},
                          {"item", static_cast<float>(item)},
                          {"units", static_cast<float>(credit.units)},
                          {"rate", static_cast<float>(GatherPlaces::RateOf(memory, credit.key).value_or(-1.0))}},
                         credit.key.zone);
        });
}

void NoteAuctionSale(Player* bot, Mail const* mail)
{
    if (!bot || !mail || mail->messageType != MAIL_AUCTION || !mail->money)
        return;
    if (std::optional<WorldTravel::Earn::Sold> const sold =
            WorldTravel::Earn::SoldOf(mail->subject, mail->body, mail->money))
        NoteSale(bot, sold->item, sold->units, sold->copper);
}

void OnLogin(Player* bot)
{
    if (!bot)
        return;
    uint32 const guid = bot->GetGUID().GetCounter();
    std::optional<Memory> const memory = Rows().Find(guid);
    if (!memory)
        return;
    Key best;
    double rate = -1.0;
    for (GatherPlaces::Place const& place : memory->places)
        if (std::optional<double> const measured = GatherPlaces::RateOf(place); measured && *measured > rate)
        {
            best = place.key;
            rate = *measured;
        }
    uint32 units = 0;
    for (GatherPlaces::Waiting const& entry : memory->waiting)
        units += entry.units;
    WriteRow(guid, Professions::Reason::PlaceStored, static_cast<float>(memory->places.size()),
             {{"waiting", static_cast<float>(units)}, {"rate", static_cast<float>(rate)}, {"way", WayNumber(best)}},
             best.zone);
}

void OnLogout(Player* bot, PlayerbotAI* botAI)
{
    if (NewRpgInfo::DoGather* gather = GatherOf(botAI))
        End(bot, std::exchange(gather->visit, GatherPlaces::Visit{}));
}

bool HandlePlacesCommand(ChatHandler* handler, std::vector<std::string> const& args)
{
    PLAYERBOT_CHECK_WORLD_THREAD("professions places");
    std::string name = args.empty() ? "" : args[0];
    Player* bot = !name.empty() && normalizePlayerName(name) ? ObjectAccessor::FindPlayerByName(name) : nullptr;
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    std::string const verb = args.size() > 1 ? args[1] : "";
    auto const number = [&args](std::size_t at)
    { return args.size() > at ? Acore::StringTo<uint32>(args[at]).value_or(0) : 0u; };
    Key key;
    key.zone = number(2);
    for (std::size_t way = 0; way < WAYS.size(); ++way)
        if (args.size() > 3 && args[3] == WAY_WORDS[way])
            key.way = WAYS[way];
    key.entry = number(4);
    bool const set = verb == "set";
    bool const haul = verb == "haul";
    bool const known = verb.empty() || verb == "clear" ||
                       ((set || haul) && GatherPlaces::Valid(key) && number(5) && (!haul || (number(6) && number(7))));
    WorldSession* const session = handler->GetSession();
    if (!botAI || !known || (!verb.empty() && session && session->GetSecurity() < SEC_GAMEMASTER))
    {
        handler->SendErrorMessage(
            "Usage: playerbots professions places <bot> [set <zone> herbalism|mining|creatures <creature> <minutes> "
            "<copper> | haul <zone> <way> <creature> <minutes> <item> <units> | clear] (an online bot; the changes "
            "are a game master's test fixtures)");
        return false;
    }
    uint32 const guid = bot->GetGUID().GetCounter();
    uint32 const now = OnlineMinutes(bot);
    if (verb == "clear")
        ChangeMemory(guid, [](Memory& memory) { memory = {}; });
    else if (!verb.empty())
        ChangeMemory(guid,
                     [&](Memory& memory)
                     {
                         GatherPlaces::Session visit{key, static_cast<double>(number(5)), 0.0, {}};
                         if (set)
                             visit.coins = number(6);
                         else
                             visit.haul = {{number(6), number(7)}};
                         GatherPlaces::NoteSession(memory, visit, now);
                     });
    Memory const memory = Rows().Find(guid).value_or(Memory{});
    handler->PSendSysMessage("Places of {} (greed {:.2f}, own rate {:.1f} copper a minute, {} online minutes): {}",
                             bot->GetName(), GreedOf(bot), OwnRate(bot, botAI), now, memory.places.size());
    for (GatherPlaces::Place const& place : memory.places)
    {
        std::optional<double> const rate = GatherPlaces::RateOf(place);
        handler->PSendSysMessage("  zone {} {} {}: {} copper a minute, {:.1f} min, {:.0f} of {:.0f} units settled",
                                 place.key.zone, WAY_WORDS[static_cast<std::size_t>(place.key.way)], place.key.entry,
                                 rate ? Acore::StringFormat("{:.1f}", *rate) : std::string("no"), place.minutes,
                                 place.settled, place.units);
    }
    for (GatherPlaces::Waiting const& entry : memory.waiting)
        handler->PSendSysMessage("  unsold: {} of item {} from zone {}, since minute {}", entry.units, entry.item,
                                 entry.key.zone, entry.at);
    return true;
}
}  // namespace PlaceFeed
