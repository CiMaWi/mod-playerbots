/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MotionCompare.h"

#include <cmath>
#include <string>
#include <string_view>

#include "BotMotion.h"
#include "EventLog.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "ObjectDefines.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SteeringStore.h"
#include "StringFormat.h"
#include "Timer.h"

namespace MotionCompare
{
namespace
{
using BotMotionRules::End;
using BotMotionRules::Owner;
using BotMotionRules::Word;

constexpr std::array<char const*, static_cast<std::size_t>(Guess::Count)> WORDS = {"own",  "path", "foreign", "since",
                                                                                   "stop", "raw",  "held"};
// Two ages further apart than this are two clocks, not two looks
constexpr std::uint32_t SAME_AGE_MS = 500;

// The record as it stands now; it is written at the bot's update only, and an action can have ended an order since
struct Now
{
    BotMotionRules::MoveRecord record;
    BotMotionRules::Look look;
    bool runs = false;
};

Now Read(BotMotion::Store const& store, Player const& bot)
{
    Now now;
    now.record = store.record;
    now.look = BotMotion::LookAt(store, bot);
    BotMotionRules::Settle(now.record, now.look);
    now.runs = now.record.end == End::Runs && BotMotionRules::OwnRuns(now.record, now.look) &&
               !BotMotionRules::WasStopped(now.record);
    return now;
}

bool OwnMoves(Now const& now) { return now.runs && now.record.asked.owner == Owner::Layer; }

bool PathMoves(Store const& store, Now const& now)
{
    return now.runs && now.record.asked.owner == Owner::Action && store.pathOrder &&
           now.record.order == store.pathOrder;
}

// One row where a difference begins: the guess, both answers and every fact that tells its kind
void Tell(Store& store, Player& bot, Now const& now, Guess guess, std::uint32_t old, std::uint32_t record, bool differs,
          std::string_view more = {})
{
    bool& was = store.differs[static_cast<std::size_t>(guess)];
    bool const begins = differs && !was;
    was = differs;
    if (!differs && old && record)
        ++store.agreed[static_cast<std::size_t>(guess)];
    if (!begins)
        return;

    BotMotionRules::MoveRecord const& r = now.record;
    Movement::MoveSpline const& spline = *bot.movespline;
    float endOff = -1.0f;
    float turn = -1.0f;  // yards the running spline still leads: none for a turn in place
    if (!spline.Finalized())
    {
        G3D::Vector3 const end = spline.FinalDestination();
        endOff = std::hypot(end.x - r.asked.place.x, end.y - r.asked.place.y);
        turn = bot.GetExactDist2d(end.x, end.y);
    }
    bool const sameNumber = r.order && now.look.slot == r.order;
    std::string const text = Acore::StringFormat(
        "{} old={} new={} by={} src={} word={} end={} stop={} run={} slot={} ctl={} spl={}{} gen={} off={:.1f} "
        "left={:.1f} at={:.1f} n={}{}",
        WORDS[static_cast<std::size_t>(guess)], old, record, static_cast<std::uint32_t>(r.asked.owner),
        static_cast<std::uint32_t>(r.asked.source), static_cast<std::uint32_t>(r.asked.word),
        static_cast<std::uint32_t>(r.end), static_cast<std::uint32_t>(r.stopOwner), now.runs ? 1 : 0,
        sameNumber      ? "same"
        : now.look.slot ? "other"
                        : "none",
        now.look.controlled ? 1 : 0, now.look.splineRuns ? 1 : 0,
        r.order                       ? ""
        : now.look.spline == r.spline ? "same"
                                      : "other",
        static_cast<std::uint32_t>(bot.GetMotionMaster()->GetCurrentMovementGeneratorType()), endOff, turn,
        std::hypot(now.look.place.x - r.asked.place.x, now.look.place.y - r.asked.place.y), r.name.data(), more);
    EventLog::Emit(&bot, EventLog::EventType::Motion, text.c_str(), r.order,
                   r.atMs ? getMSTimeDiff(r.atMs, getMSTime()) : 0);
}

std::string_view FileOf(char const* path)
{
    std::string_view const file = path ? path : "none";
    std::size_t const slash = file.find_last_of("/\\");
    return file.substr(slash == std::string_view::npos ? 0 : slash + 1);
}

// How often both gave the same yes: a guess without one was not exercised
void Sum(PlayerbotAI const* botAI, Store& store, Player& bot)
{
    constexpr std::uint32_t SUM_MS = 5000;
    std::uint32_t const nowMs = getMSTime();
    ++store.looks;
    BotMotion::Store const& motion = *botAI->motion;
    if (std::size_t const word = static_cast<std::size_t>(motion.record.asked.word); word < store.words.size())
        ++store.words[word];
    store.aboard += motion.mover != bot.GetGUID().GetRawValue() ? 1 : 0;
    if (getMSTimeDiff(store.sumMs, nowMs) < SUM_MS)
        return;

    store.sumMs = nowMs;
    std::string text = "sum";
    for (std::size_t i = 0; i < WORDS.size(); ++i)
        text += Acore::StringFormat(" {}={}", WORDS[i], store.agreed[i]);
    text += Acore::StringFormat(" moves={} follows={} chases={} jumps={} aboard={}", store.words[0], store.words[1],
                                store.words[2], store.words[3], store.aboard);
    EventLog::Emit(&bot, EventLog::EventType::Motion, text.c_str(), 0, store.looks);
    store.agreed = {};
    store.words = {};
    store.aboard = 0;
    store.looks = 0;
}

Store* StoreOf(PlayerbotAI* botAI) { return botAI && botAI->motion ? &botAI->motion->compare : nullptr; }
}  // namespace

void Launched(PlayerbotAI* botAI)
{
    Steering::Store const* const layer = botAI->steering.get();
    Store* const store = StoreOf(botAI);
    if (store && layer && (layer->fightArmed || layer->place) && !layer->fightPathing)
        ++store->launches;
}

void ForgetPath(PlayerbotAI* botAI)
{
    if (Store* const store = StoreOf(botAI))
        store->pathOrder = 0;
}

void PathOrdered(PlayerbotAI* botAI)
{
    Store* const store = StoreOf(botAI);
    if (store && Read(*botAI->motion, *botAI->GetBot()).runs)
        store->pathOrder = botAI->motion->record.order;
}

void Asked(PlayerbotAI* botAI, std::source_location const& caller)
{
    if (Store* const store = StoreOf(botAI))
        store->asked = {caller.file_name(), caller.line(), getMSTime()};
}

void Stamped(PlayerbotAI* botAI, std::source_location const& caller)
{
    Store* const store = StoreOf(botAI);
    if (!store)
        return;

    ++store->stamps;
    store->stampFile = caller.file_name();
    store->stampLine = caller.line();
    store->stampMoved = !botAI->GetBot()->movespline->Finalized();
}

void AtStep(PlayerbotAI* botAI, Player& bot, bool own, bool path)
{
    Store* const store = StoreOf(botAI);
    if (!store)
        return;

    Now const now = Read(*botAI->motion, bot);
    bool const ownMoves = OwnMoves(now);
    bool const pathMoves = PathMoves(*store, now);
    Tell(*store, bot, now, Guess::Own, own, ownMoves, own != ownMoves);
    Tell(*store, bot, now, Guess::Path, path, pathMoves, path != pathMoves);
    Sum(botAI, *store, bot);
}

void AtFight(PlayerbotAI* botAI, Player& bot, Guesses const& guesses)
{
    Store* const store = StoreOf(botAI);
    if (!store)
        return;

    auto const [foreign, foreignMs, stopped, path, ordered, layerStopped] = guesses;
    std::uint32_t const nowMs = getMSTime();
    Now const now = Read(*botAI->motion, bot);
    // As WatchMoves asks: a generator, or a spline that is not the layer's; the record tells whose it is
    MotionMaster const& motion = *bot.GetMotionMaster();
    bool const generator = motion.GetCurrentMovementGeneratorType() != IDLE_MOTION_TYPE;
    bool const moves = generator || !bot.movespline->Finalized();
    bool const byRecord = moves && !PathMoves(*store, now) && (generator || !OwnMoves(now));
    Tell(*store, bot, now, Guess::Foreign, foreign, byRecord, foreign != byRecord);

    // The clock of the order that moves the bot now
    std::uint32_t const movedBy = !byRecord ? 0 : generator ? motion.GetRunningOrderNumber() : bot.movespline->GetId();
    if (movedBy != store->movedBy)
    {
        store->movedBy = movedBy;
        store->movedMs = nowMs;
    }
    std::uint32_t const age = byRecord ? getMSTimeDiff(store->movedMs, nowMs) : 0;
    std::uint32_t const apart = age > foreignMs ? age - foreignMs : foreignMs - age;
    Tell(*store, bot, now, Guess::Since, foreignMs, age, foreign && byRecord && apart > SAME_AGE_MS);

    // An end is looked at once: the layer's own order, or the path, ended off its end by nobody or by another owner
    BotMotionRules::MoveRecord const& r = now.record;
    bool const ended = r.end == End::Stopped || r.end == End::EndedShort;
    bool const fresh = ended && (r.order != store->endedOrder || r.spline != store->endedSpline);
    if (fresh)
    {
        store->endedOrder = r.order;
        store->endedSpline = r.spline;
    }
    bool const ours = r.asked.owner == Owner::Layer || (store->pathOrder && r.order == store->pathOrder);
    bool const byOther = fresh && ours && !(r.end == End::Stopped && r.stopOwner == Owner::Layer);
    std::string const by = stopped == byOther
                               ? std::string()
                               : Acore::StringFormat(" by=path{}order{}layer{} asked={}:{} {}ms", path ? 1 : 0,
                                                     ordered ? 1 : 0, layerStopped ? 1 : 0, FileOf(store->asked.file),
                                                     store->asked.line, getMSTimeDiff(store->asked.atMs, nowMs));
    Tell(*store, bot, now, Guess::Stopped, stopped, byOther, stopped != byOther, by);

    bool const stamped = store->stamps != 0;
    bool const launched = store->launches != 0;
    if (stamped != launched)
    {
        std::string const caller = stamped ? Acore::StringFormat(" moved={} from={}:{}", store->stampMoved ? 1 : 0,
                                                                 FileOf(store->stampFile), store->stampLine)
                                           : std::string();
        Tell(*store, bot, now, Guess::Raw, store->stamps, store->launches, true, caller);
    }
    else if (stamped)
        ++store->agreed[static_cast<std::size_t>(Guess::Raw)];
    // Each step's stamps stand for themselves
    store->differs[static_cast<std::size_t>(Guess::Raw)] = false;
    store->stamps = 0;
    store->launches = 0;
}

void HeldPlace(PlayerbotAI* botAI, Player& bot, float x, float y, bool held)
{
    Store* const store = StoreOf(botAI);
    if (!store)
        return;

    Now const now = Read(*botAI->motion, bot);
    BotMotionRules::Order const& asked = now.record.asked;
    bool const byRecord = now.runs && asked.owner == Owner::Action && BotMotionRules::HasPlace(asked.word) &&
                          std::hypot(asked.place.x - x, asked.place.y - y) <= CONTACT_DISTANCE &&
                          bot.GetExactDist2d(x, y) > CONTACT_DISTANCE;
    // The stamp that follows says that this order still has the bot: no new order is missing
    if (held && byRecord)
        Launched(botAI);
    Tell(*store, bot, now, Guess::Held, held, byRecord, held != byRecord);
}
}  // namespace MotionCompare
