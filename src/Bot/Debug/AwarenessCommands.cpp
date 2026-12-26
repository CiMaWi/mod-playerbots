/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Awareness.h"
#include "AwarenessInternal.h"
#include "BotEvents.h"
#include "Chat.h"
#include "ChatHelper.h"
#include "CombatRecord.h"
#include "Creature.h"
#include "EventLogFormat.h"
#include "Group.h"
#include "Log.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "SpellAuraEffects.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "Tokenize.h"
#include "UpkeepRules.h"
#include "Util.h"
#include "WaypointMgr.h"
#include "WorldSession.h"

namespace Awareness
{
namespace
{
std::string NameOf(Player* bot, Seen const& unit)
{
    Unit* found = ObjectAccessor::GetUnit(*bot, ObjectGuid(unit.guid));
    return found ? found->GetName() : Acore::StringFormat("#{}", unit.entry);
}

std::string Whom(Seen const& unit)
{
    if (!unit.fightsGuid)
        return "nobody";
    if (unit.fightsIndex == AwarenessRules::THE_BOT)
        return "bot";
    if (unit.fightsIndex == AwarenessRules::NOT_IN_PICTURE)
        return "outside";
    return Acore::StringFormat("#{}", unit.fightsIndex);
}

std::string TotalsText()
{
    return Acore::StringFormat("fills {} full {} attacker-left-out {}", fills.load(std::memory_order_relaxed),
                               fillsFull.load(std::memory_order_relaxed),
                               fillsAttackerLeftOut.load(std::memory_order_relaxed));
}

// The whole listing of `aw look`: the header, one line per unit, the done line
std::vector<std::string> Listing(Player* bot, Store const& store)
{
    Picture const& picture = store.picture;
    AwarenessRules::Self const& self = picture.self;
    std::string const name = bot->GetName();
    std::vector<std::string> lines;
    lines.reserve(picture.count + 2);
    lines.push_back(Acore::StringFormat(
        "AW look {}: lvl {} {} ilvl {:.0f} hp {:.0f}% pw {:.0f}% at {:.1f} {:.1f} {:.1f} | units {} left out e{} a{} "
        "n{} dead skipped {} | built {} ago | fill {} us | totals {}",
        name, self.level, ChatHelper::FormatClass(self.playerClass), self.avgItemLevel, self.healthPct, self.powerPct,
        self.x, self.y, self.z, picture.count, picture.leftOut[SideIndex(Side::Enemy)],
        picture.leftOut[SideIndex(Side::Ally)], picture.leftOut[SideIndex(Side::Neither)], store.deadSkipped,
        getMSTimeDiff(picture.builtMs, getMSTime()), store.fillUs, TotalsText()));
    std::array<std::uint32_t, static_cast<std::size_t>(Side::Count)> sides{};
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        ++sides[SideIndex(unit.side)];
        // AW50a: a creature on a path, as the engine moves it now: its motion, spline and waypoint node (paused at
        // a node or turning; the listing only, not the picture)
        std::string motion;
        if (unit.busy == AwarenessRules::Busy::OnPath)
            if (Creature const* creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(unit.guid)))
            {
                Movement::MoveSpline const& spline = *creature->movespline;
                motion = Acore::StringFormat(
                    " | motion {} node {} spline {}",
                    int(creature->GetMotionMaster()->GetCurrentMovementGeneratorType()),
                    creature->GetCurrentWaypointID(),
                    spline.Finalized()
                        ? std::string("done")
                        : Acore::StringFormat("to {:.1f} {:.1f} left {} ms", spline.FinalDestination().x,
                                              spline.FinalDestination().y, spline.Duration() - spline.timePassed()));
            }
        lines.push_back(Acore::StringFormat(
            "AW unit {} {} | {} {} | {} | d{:+} {} | hp {:.0f}% | {:.1f} yd | reach {:.1f} | band {} | {} -> {} | "
            "{}{}{}{}",
            i, NameOf(bot, unit), AwarenessRules::Word(unit.side), AwarenessRules::Word(unit.kind),
            AwarenessRules::Word(unit.type), int(unit.levelDiff), AwarenessRules::Word(unit.rank), unit.healthPct,
            AwarenessRules::DistanceToDisc(unit, self.x, self.y), unit.reachYards,
            unit.bandYards >= AwarenessRules::NO_BAND_YARDS ? std::string("any")
                                                            : Acore::StringFormat("{:.1f}", unit.bandYards),
            AwarenessRules::Word(unit.busy), Whom(unit), unit.inSight ? "sight" : "no sight",
            unit.moveX != 0.0f || unit.moveY != 0.0f
                ? Acore::StringFormat(" | move {:.2f} {:.2f} at {:.1f} {:.1f}", unit.moveX, unit.moveY, unit.x, unit.y)
                : std::string(),
            unit.aheadCount ? Acore::StringFormat(" | ahead {} to {:.1f} {:.1f}", unit.aheadCount,
                                                  unit.aheadX[unit.aheadCount - 1], unit.aheadY[unit.aheadCount - 1])
                            : std::string(),
            motion));
    }
    lines.push_back(Acore::StringFormat("AW look done: {} units {} enemies {} allies {} neither {}", name,
                                        picture.count, sides[SideIndex(Side::Enemy)], sides[SideIndex(Side::Ally)],
                                        sides[SideIndex(Side::Neither)]));
    return lines;
}

// The bot's store after a Look, or null with the error sent when the bot is not in the world
Store* LookedUp(ChatHandler* handler, PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
    {
        handler->SendErrorMessage("AW: the bot is not in the world");
        return nullptr;
    }
    Look(botAI);
    return botAI->awareness.get();
}

std::string_view Trimmed(std::string_view text)
{
    while (!text.empty() && text.front() == ' ')
        text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ')
        text.remove_suffix(1);
    return text;
}

// The creature a test names: `<entry>` (the nearest of that entry), `guid:<counter>`, or a name (`_` for a space,
// the nearest of that name). Its slot, or NOT_IN_PICTURE
std::int16_t NamedCreature(Player* bot, Picture const& picture, std::string_view text)
{
    Optional<std::uint32_t> const entry = Acore::StringTo<std::uint32_t>(text);
    Optional<std::uint32_t> const counter =
        text.substr(0, 5) == "guid:" ? Acore::StringTo<std::uint32_t>(text.substr(5)) : Optional<std::uint32_t>();
    std::string name(text);
    std::replace(name.begin(), name.end(), '_', ' ');
    std::int16_t best = AwarenessRules::NOT_IN_PICTURE;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (unit.type != UnitType::Creature)
            continue;
        bool matches = false;
        if (entry)
            matches = unit.entry == *entry;
        else if (counter)
            matches = ObjectGuid(unit.guid).GetCounter() == *counter;
        else
            matches = StringEqualI(NameOf(bot, unit), name);
        if (matches && (best < 0 || AwarenessRules::Nearer(unit, picture.units[best], picture.self.x, picture.self.y)))
            best = static_cast<std::int16_t>(i);
    }
    return best;
}

// The unit `aw judge ... sides|target` names: a name first (`_` for a space; a player, a pet or a creature, the
// nearest of that name), else NamedCreature's `<entry>` or `guid:<counter>`, which name creatures only (a player's
// counter can equal a creature's). Its slot, or NOT_IN_PICTURE
std::int16_t PickUnit(Player* bot, Picture const& picture, std::string_view text)
{
    std::string name(text);
    std::replace(name.begin(), name.end(), '_', ' ');
    std::int16_t best = AwarenessRules::NOT_IN_PICTURE;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (StringEqualI(NameOf(bot, unit), name) &&
            (best < 0 || AwarenessRules::Nearer(unit, picture.units[best], picture.self.x, picture.self.y)))
            best = static_cast<std::int16_t>(i);
    }
    return best >= 0 ? best : NamedCreature(bot, picture, text);
}
}  // namespace

// A strength in thousandths as the rules' figure (2.500 for a player at its level and full health)
double Figure(std::uint32_t thousandths) { return static_cast<double>(thousandths) / 1000.0; }

namespace
{
// The slots of a list as ` #a,#b`, empty for none
std::string SlotsText(AwarenessRules::UnitList const& list)
{
    std::string text;
    for (std::uint8_t i = 0; i < list.size; ++i)
        text += Acore::StringFormat("{}#{}", i ? "," : " ", list.refs[i]);
    return text;
}

// The names in a list, sorted, comma separated, a space as `_`; `none` for empty
// `leavesOut`: which units to pass over
template <typename LeavesOut>
std::string NamesText(Player* bot, Picture const& picture, AwarenessRules::UnitList const& list,
                      LeavesOut const& leavesOut)
{
    std::vector<std::string> names;
    for (std::uint8_t i = 0; i < list.size; ++i)
    {
        std::int16_t const ref = list.refs[i];
        bool const inPicture = ref >= 0 && ref < picture.count;
        if (!inPicture || !leavesOut(picture.units[ref]))
            names.push_back(inPicture ? NameOf(bot, picture.units[ref]) : bot->GetName());
    }
    std::sort(names.begin(), names.end());
    std::string text;
    for (std::string const& name : names)
        text += (text.empty() ? "" : ",") + name;
    std::replace(text.begin(), text.end(), ' ', '_');
    return text.empty() ? "none" : text;
}

std::string NamesText(Player* bot, Picture const& picture, AwarenessRules::UnitList const& list)
{
    return NamesText(bot, picture, list, [](Seen const&) { return false; });
}

// The names to hold against what a test asks for in `lists` under `word` (`helpers=` or `enemies=`): without the pets
// and summons the test does not name, when it names their owner on that side or asks about him (`judged`)
std::string AskedNamesText(Player* bot, Picture const& picture, AwarenessRules::UnitList const& list,
                           std::uint64_t judged, std::string_view word, std::vector<std::string> const& lists)
{
    std::vector<std::string_view> asked;
    for (std::string const& text : lists)
        if (text.starts_with(word))
            asked = Acore::Tokenize(std::string_view(text).substr(word.size()), ',', false);
    auto const named = [&asked](std::string const& name)
    { return std::find(asked.begin(), asked.end(), name) != asked.end(); };
    auto const leavesOut = [&](Seen const& seen)
    {
        Unit* const unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(seen.guid));
        Player* const owner = unit && !unit->IsPlayer() ? unit->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        std::string name = unit ? unit->GetName() : "";
        std::replace(name.begin(), name.end(), ' ', '_');
        return owner && !named(name) && (owner->GetGUID().GetRawValue() == judged || named(owner->GetName()));
    };
    return std::string(word) + NamesText(bot, picture, list, leavesOut);
}

// Who would join the named target, as `aw look` and `aw check` print it
struct Join
{
    std::int16_t target = AwarenessRules::NOT_IN_PICTURE;
    AwarenessRules::UnitList joiners;
    std::string names;  // `<name> #<slot> <yd from the target>`, comma separated
    std::string line;   // `AW join <target> #<slot> entry <e> guid <counter> radius <yd> -> <n>: <names>`
};

Join JoinOf(Player* bot, Picture const& picture, std::string_view text)
{
    Join join;
    join.target = NamedCreature(bot, picture, text);
    if (join.target < 0)
    {
        join.line = Acore::StringFormat("AW join {}: not a creature in the picture", text);
        return join;
    }
    Seen const& target = picture.units[join.target];
    join.joiners = JoinersIn(bot, picture, join.target, AwarenessRules::CallReach::Chain);
    for (std::uint8_t i = 0; i < join.joiners.size; ++i)
    {
        Seen const& unit = picture.units[join.joiners.refs[i]];
        join.names += Acore::StringFormat("{}{} #{} {:.1f} yd", i ? ", " : "", NameOf(bot, unit), join.joiners.refs[i],
                                          AwarenessRules::PlanarDistance(unit.x, unit.y, target.x, target.y));
    }
    join.line = Acore::StringFormat("AW join {} #{} entry {} guid {} radius {:.1f} -> {}: {}", NameOf(bot, target),
                                    join.target, target.entry, ObjectGuid(target.guid).GetCounter(), AssistRadius(),
                                    join.joiners.size, join.names.empty() ? "nobody" : join.names);
    return join;
}

constexpr char const* CHECK_USAGE =
    "Usage: .playerbots aw check <bot> [enemies|allies|neither|group|guards|enemyplayers|sight|nosight=|>=<n>] "
    "[entries=<e1,e2..> spawns=|>=<n>] [target=<entry|guid:<counter>|name> [joins=|>=<n>]] [reach=<target>] "
    "[reached=<tenths of yd> [within=<yd>]] [busy=<entry>:<idle|path|evading|dead|fighting>] "
    "[fights=<entry>:<bot|player name>]";

// What a check asks for
struct CheckWants
{
    struct Count
    {
        std::string_view name;
        bool atLeast = false;
        std::uint32_t value = 0;
    };
    // busy=<entry>:<state> and fights=<entry>:<whom>
    struct Of
    {
        std::uint32_t entry = 0;
        std::string_view word;
    };
    std::vector<Count> counts;
    std::vector<std::uint32_t> entries;
    std::string_view target;
    std::string_view reach;
    Optional<std::uint32_t> reachedTenths;
    Optional<float> within;
    std::vector<Of> busy;
    std::vector<Of> fights;

    bool Has(std::string_view name) const
    {
        return std::any_of(counts.begin(), counts.end(), [name](Count const& c) { return c.name == name; });
    }
};

bool IsCountWord(std::string_view name)
{
    for (std::string_view const word :
         {"enemies", "allies", "neither", "group", "guards", "spawns", "joins", "sight", "nosight", "enemyplayers"})
        if (name == word)
            return true;
    return false;
}

bool IsBusyWord(std::string_view word)
{
    for (std::uint8_t busy = 0; busy < static_cast<std::uint8_t>(Busy::Count); ++busy)
        if (word == AwarenessRules::Word(static_cast<Busy>(busy)))
            return true;
    return false;
}

// One `<entry>:<word>` value
bool ParseOf(std::string_view value, CheckWants::Of& of)
{
    std::size_t const colon = value.find(':');
    if (colon == std::string_view::npos || colon + 1 >= value.size())
        return false;
    Optional<std::uint32_t> const entry = Acore::StringTo<std::uint32_t>(value.substr(0, colon));
    of.entry = entry.value_or(0);
    of.word = value.substr(colon + 1);
    return entry.has_value();
}

// The check's words; false for a malformed check, a fixture fault found before any look
bool ParseCheck(std::string_view rest, CheckWants& wants)
{
    std::string_view text = Trimmed(rest);
    if (text.empty())
        return false;
    while (!text.empty())
    {
        std::size_t const cut = text.find(' ');
        std::string_view const token = text.substr(0, cut);
        text = cut == std::string_view::npos ? std::string_view() : Trimmed(text.substr(cut));
        std::size_t const eq = token.find('=');
        if (eq == std::string_view::npos || eq == 0 || eq + 1 >= token.size())
            return false;
        bool const atLeast = token[eq - 1] == '>';
        std::string_view const name = token.substr(0, atLeast ? eq - 1 : eq);
        std::string_view const value = token.substr(eq + 1);
        if (IsCountWord(name))
        {
            Optional<std::uint32_t> const number = Acore::StringTo<std::uint32_t>(value);
            if (!number)
                return false;
            wants.counts.push_back({name, atLeast, *number});
            continue;
        }
        if (atLeast)
            return false;
        if (name == "entries")
        {
            for (std::string_view list = value; !list.empty();)
            {
                std::size_t const comma = list.find(',');
                Optional<std::uint32_t> const entry = Acore::StringTo<std::uint32_t>(list.substr(0, comma));
                if (!entry)
                    return false;
                wants.entries.push_back(*entry);
                list = comma == std::string_view::npos ? std::string_view() : list.substr(comma + 1);
            }
        }
        else if (name == "target")
            wants.target = value;
        else if (name == "reach")
            wants.reach = value;
        else if (name == "reached")
        {
            wants.reachedTenths = Acore::StringTo<std::uint32_t>(value);
            if (!wants.reachedTenths)
                return false;
        }
        else if (name == "within")
        {
            wants.within = Acore::StringTo<float>(value);
            if (!wants.within || *wants.within < 0.0f)
                return false;
        }
        else if (name == "busy" || name == "fights")
        {
            CheckWants::Of of;
            if (!ParseOf(value, of) || (name == "busy" && !IsBusyWord(of.word)))
                return false;
            (name == "busy" ? wants.busy : wants.fights).push_back(of);
        }
        else
            return false;
    }
    // entries= and spawns= come together, joins= needs its target, within= belongs to reached=
    bool const paired = wants.entries.empty() != wants.Has("spawns");
    return paired && (!wants.Has("joins") || !wants.target.empty()) && (!wants.within || wants.reachedTenths);
}
// The picture, rebuilt first when older than its age: FRESH_IN_FIGHT_MS in a fight, for a dead bot (a body or a
}  // namespace

// The words after expect=, comma separated, each one of `known`
bool ParseExpect(std::string_view text, std::vector<std::string_view>& words,
                 std::vector<std::string_view> const& known)
{
    while (!text.empty())
    {
        std::size_t const comma = text.find(',');
        std::string_view const word = text.substr(0, comma);
        if (std::find(known.begin(), known.end(), word) == known.end())
            return false;
        words.push_back(word);
        text = comma == std::string_view::npos ? std::string_view() : text.substr(comma + 1);
    }
    return !words.empty();
}

// The words of a command, split on spaces
std::vector<std::string_view> Words(std::string_view text)
{
    std::vector<std::string_view> words;
    text = Trimmed(text);
    while (!text.empty())
    {
        std::size_t const space = text.find(' ');
        words.push_back(text.substr(0, space));
        text = space == std::string_view::npos ? std::string_view() : Trimmed(text.substr(space));
    }
    return words;
}

namespace
{
// AW55: `takeable` is the rise's one line at the bot's worth (AwarenessRules::TakeableAtRise)
std::string AnswerText(Player* bot, AwarenessRules::PointAnswer const& answer, double worth)
{
    std::string name = "none";
    if (answer.nearest)
    {
        Unit* nearest = ObjectAccessor::GetUnit(*bot, ObjectGuid(answer.nearest));
        name = Acore::StringFormat("{} guid {}", nearest ? nearest->GetName() : std::string("?"),
                                   ObjectGuid(answer.nearest).GetCounter());
    }
    return Acore::StringFormat(
        "{} reaching {} nearest {} clearance {:.1f} top d{:+} {} {} {} weight {:.3f} support {:.3f}",
        answer.clear ? "clear" : "reached", answer.reaching, name, answer.clearance, int(answer.topLevelDiff),
        AwarenessRules::Word(answer.topRank), answer.inView ? "inview" : "outview",
        AwarenessRules::TakeableAtRise(answer, worth) ? "takeable" : "untakeable", Figure(answer.weight),
        Figure(answer.support));
}

// The reply of `aw judge` and `aw safe`: the line, and with expect= the test's verdict line
void Reply(ChatHandler* handler, Player* bot, std::string const& line, std::vector<std::string_view> const& expect,
           std::vector<std::string_view> const& got)
{
    LOG_INFO("playerbots", "{}", line);
    if (expect.empty())
    {
        handler->SendSysMessage(line);
        return;
    }
    std::string missed;
    for (std::string_view const word : expect)
        if (std::find(got.begin(), got.end(), word) == got.end())
            missed += Acore::StringFormat("{}{}", missed.empty() ? "" : ",", word);
    std::string const reply =
        missed.empty() ? Acore::StringFormat("FIXTURE check {}: ok, {}", bot->GetName(), line)
                       : Acore::StringFormat("FIXTURE check {}: gap, want {}; {}", bot->GetName(), missed, line);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
}

constexpr char const* JUDGE_USAGE =
    "Usage: .playerbots aw judge <bot> point <x> <y> <z> | from <self|entry|guid:<counter>|name> "
    "<here|home|ahead <yd>|behind <yd>|toward <yd>|away <yd>> "
    "[expect=<clear|reached|inview|outview|takeable|untakeable|supported|unsupported,..>] | "
    "sides <self|name|entry|guid:<counter>> [helpers=<none|name,..>] [enemies=<none|name,..>] "
    "[expect=<holds|outweighed>] | "
    "target <name|entry|guid:<counter>> [expect=<take|leave|pull|none|strong|many|unknown|joins0,..>] | "
    "fight [expect=<stay|leave|none|judged|player|helped|instance|fled,..>]";
constexpr char const* SAFE_USAGE =
    "Usage: .playerbots aw safe <bot> <radius 0..46.5> [expect=<found|none|clear|reached,..>]";
// The search's largest radius: the centre and 6 rings fill CANDIDATES_MAX
constexpr float SAFE_RADIUS_MAX = 6.0f * AwarenessRules::RING_STEP_YARDS;
}  // namespace

// A test's point taken from a unit's place at the command (AW7b: a walking creature moves on between two console
// lines): `here`, a creature's `home`, or yards `ahead` or `behind` (the unit's facing; `ahead` along a path creature's
// route), `toward` or `away` (from the bot); the unit is `self` or a creature of the picture (NamedCreature's words).
// The point's z is the ground there
static Optional<Position> PointFrom(PlayerbotAI* botAI, Player* bot, std::vector<std::string_view> const& words,
                                    std::string& said)
{
    Unit* unit = bot;
    if (words[1] != "self")
    {
        Picture const& picture = Read(botAI, true);
        std::int16_t const slot = NamedCreature(bot, picture, words[1]);
        unit = slot < 0 ? nullptr : ObjectAccessor::GetUnit(*bot, ObjectGuid(picture.units[slot].guid));
        if (!unit)
            return {};
    }
    std::string_view const how = words[2];
    Optional<float> const yards = words.size() == 4 ? Acore::StringTo<float>(words[3]) : Optional<float>();
    float x = unit->GetPositionX();
    float y = unit->GetPositionY();
    float z = unit->GetPositionZ();
    if (how == "home" && words.size() == 3)
    {
        Creature const* creature = unit->ToCreature();
        if (!creature)
            return {};
        float o = 0.0f;
        creature->GetHomePosition(x, y, z, o);
    }
    else if (how == "here" && words.size() == 3)
    {
    }
    else if (yards && *yards >= 0.0f && *yards <= 200.0f &&
             (how == "ahead" || how == "behind" || how == "toward" || how == "away"))
    {
        float angle = unit->GetOrientation();
        if (how == "behind")
            angle += static_cast<float>(M_PI);
        else if (how == "toward")
            angle = unit->GetAbsoluteAngle(bot->GetPositionX(), bot->GetPositionY());
        else if (how == "away")
            angle = unit->GetAbsoluteAngle(bot->GetPositionX(), bot->GetPositionY()) + static_cast<float>(M_PI);
        // AW50: `ahead` of a creature on its waypoint path follows its route ahead (RouteAhead) and past the route's
        // end along its last leg: its facing leaves the path where the path turns (a patrol that walks back)
        AwarenessRules::Seen route;
        route.x = x;
        route.y = y;
        Creature* creature = unit->ToCreature();
        if (how == "ahead" && creature &&
            creature->GetMotionMaster()->GetCurrentMovementGeneratorType() == WAYPOINT_MOTION_TYPE)
            RouteAhead(creature, creature->movespline, route);
        float left = *yards;
        float fromX = x;
        float fromY = y;
        for (std::size_t i = 0; i < route.aheadCount && left > 0.0f; ++i)
        {
            float const step = AwarenessRules::PlanarDistance(fromX, fromY, route.aheadX[i], route.aheadY[i]);
            float const part = step > 0.0f ? std::min(1.0f, left / step) : 1.0f;
            angle = std::atan2(route.aheadY[i] - fromY, route.aheadX[i] - fromX);
            x = fromX + part * (route.aheadX[i] - fromX);
            y = fromY + part * (route.aheadY[i] - fromY);
            left -= step;
            fromX = route.aheadX[i];
            fromY = route.aheadY[i];
        }
        if (left > 0.0f)
        {
            x += left * std::cos(angle);
            y += left * std::sin(angle);
        }
        if (route.aheadCount)
            said = Acore::StringFormat(" along its route, {:.1f} yd straight",
                                       AwarenessRules::PlanarDistance(route.x, route.y, x, y));
        float const ground = bot->GetMap()->GetHeight(bot->GetPhaseMask(), x, y, z + AwarenessRules::WALK_Z_YARDS, true,
                                                      2.0f * AwarenessRules::WALK_Z_YARDS);
        if (ground > INVALID_HEIGHT)
            z = ground;
    }
    else
        return {};
    said = Acore::StringFormat("from {} guid {} {}{}{} ({}), ", unit->GetName(), unit->GetGUID().GetCounter(), how,
                               yards ? Acore::StringFormat(" {:.1f}", *yards) : std::string(), said,
                               unit->isMoving() ? "moving" : "still");
    return Position(x, y, z);
}

// `helpers=` or `enemies=` with its names sorted as NamesText lists them
std::string SortedNames(std::string_view word)
{
    std::size_t const start = word.find('=') + 1;
    std::vector<std::string> names;
    for (std::string_view const name : Acore::Tokenize(word.substr(start), ',', false))
        names.emplace_back(name);
    std::sort(names.begin(), names.end());
    std::string text(word.substr(0, start));
    for (std::size_t i = 0; i < names.size(); ++i)
        text += (i ? "," : "") + names[i];
    return text;
}

// `aw judge <bot> sides|target <unit>`: the call's answer about the unit PickUnit names (`self` the bot), as a line.
// `lists`: the exact members the test wants, as SortedNames gives them; an unnamed pet of a named member is none
static bool JudgeUnitCommand(ChatHandler* handler, PlayerbotAI* botAI, Player* bot, std::string_view word, bool sides,
                             std::vector<std::string_view> expect, std::vector<std::string> const& lists)
{
    std::uint64_t guid = bot->GetGUID().GetRawValue();
    std::string name = bot->GetName();
    if (word != "self")
    {
        Picture const& picture = Read(botAI, true);
        std::int16_t const slot = PickUnit(bot, picture, word);
        if (slot < 0)
        {
            handler->SendErrorMessage(
                Acore::StringFormat("AW judge {}: error, no unit {} in the picture", bot->GetName(), std::string(word)),
                false);
            return false;
        }
        guid = picture.units[slot].guid;
        name = NameOf(bot, picture.units[slot]);
    }
    std::string text;
    std::vector<std::string_view> got;
    std::string helpers;
    std::string enemies;
    if (sides)
    {
        AwarenessRules::SidesAnswer const answer = JudgeSides(botAI, guid);
        text = Acore::StringFormat("{} ours {:.3f} theirs {:.3f} helpers {}{} enemies {}{}",
                                   answer.holds ? "holds" : "outweighed", Figure(answer.ours), Figure(answer.theirs),
                                   answer.helpers.size, SlotsText(answer.helpers), answer.enemies.size,
                                   SlotsText(answer.enemies));
        Picture const& judged = botAI->awareness->picture;
        text += Acore::StringFormat(" | helpers={} enemies={}", NamesText(bot, judged, answer.helpers),
                                    NamesText(bot, judged, answer.enemies));
        helpers = AskedNamesText(bot, judged, answer.helpers, guid, "helpers=", lists);
        enemies = AskedNamesText(bot, judged, answer.enemies, guid, "enemies=", lists);
        got = {answer.holds ? "holds" : "outweighed", helpers, enemies};
        expect.insert(expect.end(), lists.begin(), lists.end());
    }
    else
    {
        AwarenessRules::TargetAnswer const answer = JudgeTarget(botAI, guid, PullAsk::Now);
        bool const careful = CareStretch(botAI);
        text = Acore::StringFormat(
            "{} reason {} ours {:.3f} weight {:.3f} joins {}{} worth {:.2f} {}", AwarenessRules::Word(answer),
            AwarenessRules::Word(answer.reason), Figure(answer.ours), Figure(answer.weight), answer.joins.size,
            SlotsText(answer.joins), WorthHundredths(botAI) / 100.0f, careful ? "careful" : "plain");
        if (answer.planned)
            text += Acore::StringFormat(" {} from {:.1f} {:.1f} {:.1f} fought at {:.1f} {:.1f} {:.1f}",
                                        answer.points.shoots ? "shot" : "noticed", answer.points.openX,
                                        answer.points.openY, answer.points.openZ, answer.points.standX,
                                        answer.points.standY, answer.points.standZ);
        if (answer.asks)
            text += " asks for a pull";
        got = {AwarenessRules::Word(answer), AwarenessRules::Word(answer.reason), careful ? "careful" : "plain"};
        if (!answer.joins.size)
            got.push_back("joins0");
    }
    Store const& store = *botAI->awareness;
    for (std::string const& line : Listing(bot, store))
        LOG_INFO("playerbots", "{}", line);
    std::string const line = Acore::StringFormat("AW judge {}: {} {} guid {}: {} | built {} ms ago", bot->GetName(),
                                                 sides ? "sides" : "target", name, ObjectGuid(guid).GetCounter(), text,
                                                 getMSTimeDiff(store.picture.builtMs, getMSTime()));
    Reply(handler, bot, line, expect, got);
    return true;
}

// `aw judge <bot> fight`: the open fight's stored judgement, read as AW17 will read it (no new judgement)
static void JudgeFightCommand(ChatHandler* handler, PlayerbotAI* botAI, Player* bot,
                              std::vector<std::string_view> const& expect)
{
    AwarenessRules::FightAnswer const* answer = FightJudgement(botAI);
    std::string line;
    std::vector<std::string_view> got;
    if (!answer)
    {
        line = Acore::StringFormat("AW judge {}: fight none", bot->GetName());
        got = {"none"};
    }
    else
    {
        Store const& store = *botAI->awareness;
        line = Acore::StringFormat(
            "AW judge {}: fight {} why {} scope {} stay_end {:.3f} leave_end {:.3f} theirs {:.3f} ours {:.3f} cost "
            "{:.3f} timer {} units {} judged_at {:.1f} worth {:.2f} | judged {} ms into the fight",
            bot->GetName(), AwarenessRules::Word(answer->verdict), AwarenessRules::Word(answer->why),
            AwarenessRules::Word(answer->scope), answer->stayEnd, answer->leaveEnd, Figure(answer->theirs),
            Figure(answer->ours), answer->cost, answer->timerSeconds, answer->chaserCount, store.fightJudgedPct,
            WorthHundredths(botAI) / 100.0f, getMSTimeDiff(store.fightStartMs, getMSTime()));
        // AT5a: whether the stored answer waits for a kill, and each judged enemy's states now (entry, acting, the
        // engine's signs, its movement generator, its health; `still` marks one judged as not acting)
        line += Acore::StringFormat(" | finishing {} target {} | enemies", answer->finishing ? 1 : 0,
                                    bot->GetVictim() ? bot->GetVictim()->GetEntry() : 0);
        for (std::uint8_t i = 0; i < answer->chaserCount; ++i)
        {
            Unit* unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(answer->chasers[i]));
            if (!unit)
                continue;
            std::uint16_t const states = StatesOf(bot, unit);
            std::string words;
            for (std::uint8_t s = 0; s < static_cast<std::uint8_t>(AwarenessRules::EnemyState::Count); ++s)
                if (states & (1u << s))
                    words += (words.empty() ? "" : "+") +
                             std::string(AwarenessRules::Word(static_cast<AwarenessRules::EnemyState>(s)));
            line += Acore::StringFormat(" {}:{}{}:{}:motion{}:{:.0f}%", unit->GetEntry(),
                                        AwarenessRules::Word(AwarenessRules::ActingOf(states)),
                                        (answer->still >> i) & 1u ? "(still)" : "", words.empty() ? "-" : words,
                                        static_cast<int>(unit->GetMotionMaster()->GetCurrentMovementGeneratorType()),
                                        unit->GetHealthPct());
        }
        got = {AwarenessRules::Word(answer->verdict), AwarenessRules::Word(answer->scope)};
    }
    Reply(handler, bot, line, expect, got);
}
bool HandleJudgeCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    std::vector<std::string_view> words = Words(rest);
    bool const bySides = !words.empty() && words[0] == "sides";
    bool const byTarget = !words.empty() && words[0] == "target";
    bool const byFight = !words.empty() && words[0] == "fight";
    std::vector<std::string_view> expect;
    bool expectOk = true;
    if (!words.empty() && words.back().substr(0, 7) == "expect=")
    {
        std::vector<std::string_view> const known =
            bySides ? std::vector<std::string_view>{"holds", "outweighed"}
            : byTarget
                ? std::vector<std::string_view>{"take", "leave", "pull", "none", "strong", "many", "unknown", "joins0"}
            : byFight ? std::vector<std::string_view>{"stay",   "leave",  "none",     "judged",
                                                      "player", "helped", "instance", "fled"}
                      : std::vector<std::string_view>{"clear",    "reached",    "inview",    "outview",
                                                      "takeable", "untakeable", "supported", "unsupported"};
        expectOk = ParseExpect(words.back().substr(7), expect, known);
        words.pop_back();
    }
    if (byFight)
    {
        if (!expectOk || words.size() != 1)
        {
            handler->SendErrorMessage(JUDGE_USAGE);
            return false;
        }
        Player* bot = botAI->GetBot();
        if (!bot || !bot->IsInWorld())
        {
            handler->SendErrorMessage("AW: the bot is not in the world");
            return false;
        }
        JudgeFightCommand(handler, botAI, bot, expect);
        return true;
    }
    if (bySides || byTarget)
    {
        std::vector<std::string> lists;
        while (bySides && words.size() > 2 &&
               (words.back().starts_with("helpers=") || words.back().starts_with("enemies=")))
        {
            lists.push_back(SortedNames(words.back()));
            words.pop_back();
        }
        if (!expectOk || words.size() != 2)
        {
            handler->SendErrorMessage(JUDGE_USAGE);
            return false;
        }
        Player* bot = botAI->GetBot();
        if (!bot || !bot->IsInWorld())
        {
            handler->SendErrorMessage("AW: the bot is not in the world");
            return false;
        }
        return JudgeUnitCommand(handler, botAI, bot, words[1], bySides, expect, lists);
    }
    bool const byPoint = words.size() == 4 && words[0] == "point";
    bool const byUnit = (words.size() == 3 || words.size() == 4) && words[0] == "from";
    Optional<float> const x = byPoint ? Acore::StringTo<float>(words[1]) : Optional<float>();
    Optional<float> const y = byPoint ? Acore::StringTo<float>(words[2]) : Optional<float>();
    Optional<float> const z = byPoint ? Acore::StringTo<float>(words[3]) : Optional<float>();
    if (!expectOk || (!byUnit && (!byPoint || !x || !y || !z)))
    {
        handler->SendErrorMessage(JUDGE_USAGE);
        return false;
    }
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
    {
        handler->SendErrorMessage("AW: the bot is not in the world");
        return false;
    }
    std::string said;
    Optional<Position> const taken = byUnit ? PointFrom(botAI, bot, words, said) : Optional<Position>();
    if (byUnit && !taken)
    {
        handler->SendErrorMessage(
            Acore::StringFormat(
                "AW judge {}: error, no point {} (the unit is not in the picture, or the word does not fit it)",
                bot->GetName(), std::string(rest)),
            false);
        return false;
    }
    Position const point = byUnit ? *taken : Position(*x, *y, *z);
    AwarenessRules::PointAnswer const answer = JudgePoint(botAI, point);
    Store const& store = *botAI->awareness;
    for (std::string const& line : Listing(bot, store))
        LOG_INFO("playerbots", "{}", line);
    std::string const line = Acore::StringFormat(
        "AW judge {}: {}point {:.1f} {:.1f} {:.1f}, {:.1f} yd from the bot: {} | built {} ms ago", bot->GetName(), said,
        point.GetPositionX(), point.GetPositionY(), point.GetPositionZ(),
        AwarenessRules::PlanarDistance(bot->GetPositionX(), bot->GetPositionY(), point.GetPositionX(),
                                       point.GetPositionY()),
        AnswerText(bot, answer, WorthNow(botAI)), getMSTimeDiff(store.picture.builtMs, getMSTime()));
    std::vector<std::string_view> got = {
        answer.clear ? "clear" : "reached", answer.inView ? "inview" : "outview",
        AwarenessRules::TakeableAtRise(answer, WorthNow(botAI)) ? "takeable" : "untakeable"};
    // supported: the allies standing by outweigh the units reaching the point; unsupported: none stands by
    if (answer.support > answer.weight)
        got.push_back("supported");
    if (!answer.support)
        got.push_back("unsupported");
    Reply(handler, bot, line, expect, got);
    return true;
}

bool HandleSafeCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    std::vector<std::string_view> const words = Words(rest);
    std::vector<std::string_view> expect;
    bool const sized = words.size() == 1 || words.size() == 2;
    Optional<float> const radius = sized ? Acore::StringTo<float>(words[0]) : Optional<float>();
    bool const expectOk =
        words.size() != 2 || (words[1].substr(0, 7) == "expect=" &&
                              ParseExpect(words[1].substr(7), expect, {"found", "none", "clear", "reached"}));
    if (!sized || !radius || *radius < 0.0f || *radius > SAFE_RADIUS_MAX || !expectOk)
    {
        handler->SendErrorMessage(SAFE_USAGE);
        return false;
    }
    Player* bot = botAI->GetBot();
    if (!bot || !bot->IsInWorld())
    {
        handler->SendErrorMessage("AW: the bot is not in the world");
        return false;
    }
    Position const centre(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    auto const started = std::chrono::steady_clock::now();
    AwarenessRules::SafePoint const safe = FindSafePoint(botAI, centre, *radius);
    auto const micros =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    Store const& store = *botAI->awareness;
    for (std::string const& line : Listing(bot, store))
        LOG_INFO("playerbots", "{}", line);
    std::string place = safe.outOfTests ? "none found (out of tests, the next call goes on)" : "none found";
    if (safe.found)
        place = Acore::StringFormat(
            "found #{} at {:.1f} {:.1f} {:.1f}, {:.1f} yd from the centre: {}", safe.index, safe.x, safe.y, safe.z,
            AwarenessRules::PlanarDistance(centre.GetPositionX(), centre.GetPositionY(), safe.x, safe.y),
            AnswerText(bot, safe.answer, WorthNow(botAI)));
    std::string const line =
        Acore::StringFormat("AW safe {}: radius {:.1f} centre {:.1f} {:.1f} {:.1f}: {} | unseen {} tests {} | {} us",
                            bot->GetName(), *radius, centre.GetPositionX(), centre.GetPositionY(),
                            centre.GetPositionZ(), place, safe.unseen, safe.tests, micros);
    std::vector<std::string_view> const got = {safe.found ? "found" : "none",
                                               safe.found && safe.clear ? "clear" : "reached"};
    Reply(handler, bot, line, expect, got);
    return true;
}

bool HandleFactsCommand(ChatHandler* handler, PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    if (!bot->IsInWorld())
        return false;
    enum Cause : std::size_t
    {
        CASTS_CREATURE,
        CASTS_PLAYER,
        HOME_PATH,
        HOME_WANDER,
        HOME_OTHER,
        REACH_NEUTRAL,  // a creature not hostile that fights the bot's side
        REACH_IMMUNE,   // a bot immune to creatures
        REACH_OTHER,
        BAND,
        SIDE_NEITHER,  // the picture's third side, an enemy to the steering layer
        SIDE_OTHER,
        CAUSES
    };
    constexpr std::array<char const*, CAUSES> NAMES = {"casts_creature", "casts_player",  "home_path",    "home_wander",
                                                       "home_other",     "reach_neutral", "reach_immune", "reach_other",
                                                       "band",           "side_neither",  "side_other"};
    std::array<std::uint32_t, CAUSES> counts{};
    std::array<std::string, CAUSES> examples;
    std::array<float, CAUSES> most{};
    std::uint32_t units = 0;
    auto compare = [&](Unit* unit)
    {
        if (unit == bot || !unit->IsInWorld() || !unit->IsAlive() || unit->GetZoneId() != bot->GetZoneId() ||
            !unit->InSamePhase(bot))
            return;
        ++units;
        Seen const seen = DescribeOne(bot, OwnStore(botAI), unit);
        SteeringRules::Unit const steer = Steering::DescribedForFacts(bot, unit);
        Creature const* const creature = unit->ToCreature();
        auto differ = [&](Cause cause, float ours, float theirs)
        {
            ++counts[cause];
            most[cause] = std::max(most[cause], std::fabs(ours - theirs));
            if (std::count(examples[cause].begin(), examples[cause].end(), ';') < 3)
                examples[cause] += Acore::StringFormat(" {}/{} {:.1f}:{:.1f};", unit->GetEntry(),
                                                       unit->GetGUID().GetCounter(), ours, theirs);
        };
        if (seen.casts != steer.attacksFromRange)
            differ(creature ? CASTS_CREATURE : CASTS_PLAYER, seen.casts, steer.attacksFromRange);
        float const home = std::hypot(seen.homeX - steer.homeX, seen.homeY - steer.homeY);
        if (home > 0.1f)
            differ(creature && creature->GetDefaultMovementType() == WAYPOINT_MOTION_TYPE ? HOME_PATH
                   : creature && creature->GetDefaultMovementType() == RANDOM_MOTION_TYPE ? HOME_WANDER
                                                                                          : HOME_OTHER,
                   home, 0.0f);
        if (std::fabs(seen.reachYards - steer.aggroReach) > 0.01f)
            differ(!unit->IsHostileTo(bot) ? REACH_NEUTRAL
                   : bot->IsImmuneToNPC()  ? REACH_IMMUNE
                                           : REACH_OTHER,
                   seen.reachYards, steer.aggroReach);
        if (std::fabs(seen.bandYards - steer.bandYards) > 0.01f)
            differ(BAND, seen.bandYards, steer.bandYards);
        if ((seen.side == Side::Ally) != (steer.side == SteeringRules::Side::Ally))
            differ(SIDE_OTHER, static_cast<float>(seen.side), static_cast<float>(steer.side));
        else if (seen.side == Side::Neither)
            differ(SIDE_NEITHER, static_cast<float>(seen.side), static_cast<float>(steer.side));
    };
    for (auto const& [spawn, creature] : bot->GetMap()->GetCreatureBySpawnIdStore())
        compare(creature);
    for (auto const& ref : bot->GetMap()->GetPlayers())
        if (Player* const player = ref.GetSource())
            compare(player);
    std::string line = Acore::StringFormat("AW facts {} zone {} units {}", bot->GetName(), bot->GetZoneId(), units);
    for (std::size_t i = 0; i < CAUSES; ++i)
        line += Acore::StringFormat(" {}={}", NAMES[i], counts[i]);
    for (std::size_t i = 0; i < CAUSES; ++i)
        if (counts[i])
            line += Acore::StringFormat(" | {} most {:.1f}:{}", NAMES[i], most[i], examples[i]);
    LOG_INFO("playerbots", "{}", line);
    handler->SendSysMessage(line);
    return true;
}

bool HandleLookCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    std::string_view const text = Trimmed(rest);
    std::string_view const target = text.substr(0, 7) == "target=" ? text.substr(7) : std::string_view();
    if (!text.empty() && (target.empty() || target.find(' ') != std::string_view::npos))
    {
        handler->SendErrorMessage("Usage: .playerbots aw look <bot> [target=<entry|guid:<counter>|name>]");
        return false;
    }
    Store const* store = LookedUp(handler, botAI);
    if (!store)
        return false;
    Player* bot = botAI->GetBot();
    for (std::string const& line : Listing(bot, *store))
        handler->SendSysMessage(line);
    if (!target.empty())
        handler->SendSysMessage(JoinOf(bot, store->picture, target).line);
    return true;
}

namespace
{
// A test's `aw check reach=<entry>` by bot guid: the reach the picture named for that creature and its entry, read by a
// later `reached=`. Commands run on the world thread
std::unordered_map<std::uint64_t, std::pair<float, std::uint32_t>> testReaches;
}  // namespace

bool HandleCheckCommand(ChatHandler* handler, PlayerbotAI* botAI, std::string_view rest)
{
    // Parse first: a malformed check is a fixture fault, before any look
    CheckWants wants;
    if (!ParseCheck(rest, wants))
    {
        handler->SendErrorMessage(CHECK_USAGE);
        return false;
    }

    Store* store = LookedUp(handler, botAI);
    if (!store)
        return false;
    Player* bot = botAI->GetBot();
    // A check that counts spawns fills anew and collects the dead units' entries
    std::vector<std::uint32_t> dead;
    if (!wants.entries.empty())
        Fill(botAI, bot, *store, getMSTime(), &dead);
    for (std::string const& line : Listing(bot, *store))
        LOG_INFO("playerbots", "{}", line);

    Picture const& picture = store->picture;
    std::string matched;
    std::string gaps;
    auto const add = [&matched, &gaps](bool ok, std::string const& part)
    {
        std::string& into = ok ? matched : gaps;
        into += into.empty() ? part : "; " + part;
    };

    Join join;
    if (!wants.target.empty())
    {
        join = JoinOf(bot, picture, wants.target);
        LOG_INFO("playerbots", "{}", join.line);
        if (join.target < 0)
            add(false, Acore::StringFormat("target {} not a creature in the picture", wants.target));
        else if (!wants.Has("joins"))
            add(true, Acore::StringFormat("target {} joins {}", wants.target, join.joiners.size));
    }

    std::uint32_t enemies = 0;
    std::uint32_t allies = 0;
    std::uint32_t neither = 0;
    std::uint32_t group = 0;
    std::uint32_t guards = 0;
    std::uint32_t enemyPlayers = 0;
    std::uint32_t sight = 0;
    std::uint32_t entrySeen = 0;
    std::uint32_t entryDead = 0;
    auto const listed = [&wants](std::uint32_t entry)
    { return std::find(wants.entries.begin(), wants.entries.end(), entry) != wants.entries.end(); };
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        enemies += unit.side == Side::Enemy;
        allies += unit.side == Side::Ally;
        neither += unit.side == Side::Neither;
        group += unit.kind == Kind::Group;
        guards += unit.kind == Kind::Guard;
        enemyPlayers += unit.side == Side::Enemy && unit.type == UnitType::Player;
        sight += unit.inSight;
        entrySeen += unit.type == UnitType::Creature && listed(unit.entry);
    }
    for (std::uint32_t const entry : dead)
        entryDead += listed(entry);

    for (CheckWants::Count const& want : wants.counts)
    {
        std::uint32_t got = 0;
        if (want.name == "enemies")
            got = enemies;
        else if (want.name == "allies")
            got = allies;
        else if (want.name == "neither")
            got = neither;
        else if (want.name == "group")
            got = group;
        else if (want.name == "guards")
            got = guards;
        else if (want.name == "enemyplayers")
            got = enemyPlayers;
        else if (want.name == "sight")
            got = sight;
        else if (want.name == "nosight")
            got = picture.count - sight;
        else if (want.name == "joins")
            got = join.joiners.size;
        else
            got = entrySeen + entryDead;
        bool const ok =
            (want.atLeast ? got >= want.value : got == want.value) && (want.name != "joins" || join.target >= 0);
        std::string part =
            Acore::StringFormat("{} want {}{} got {}", want.name, want.atLeast ? ">=" : "", want.value, got);
        if (want.name == "spawns")
            part += Acore::StringFormat(" (seen {} dead {})", entrySeen, entryDead);
        else if (want.name == "joins" && !join.names.empty())
            part += Acore::StringFormat(" ({})", join.names);
        add(ok, part);
    }

    if (!wants.reach.empty())
    {
        std::int16_t const slot = NamedCreature(bot, picture, wants.reach);
        if (slot < 0)
            add(false, Acore::StringFormat("reach {} not a creature in the picture", wants.reach));
        else
        {
            Seen const& unit = picture.units[slot];
            testReaches[bot->GetGUID().GetRawValue()] = {unit.reachYards, unit.entry};
            add(true,
                Acore::StringFormat("reach {} #{} entry {} guid {} named {:.1f} yd at {:.1f} yd", NameOf(bot, unit),
                                    slot, unit.entry, ObjectGuid(unit.guid).GetCounter(), unit.reachYards,
                                    AwarenessRules::DistanceToDisc(unit, picture.self.x, picture.self.y)));
        }
    }
    if (wants.reachedTenths)
    {
        float const observed = static_cast<float>(*wants.reachedTenths) / 10.0f;
        float const bound = wants.within.value_or(REACH_BOUND_YARDS);
        auto const named = testReaches.find(bot->GetGUID().GetRawValue());
        if (named == testReaches.end() || named->second.first < 0.0f)
            add(false, Acore::StringFormat("reached {:.1f} yd: no reach named (reach= first)", observed));
        else
        {
            float const diff = observed - named->second.first;
            add(std::fabs(diff) <= bound,
                Acore::StringFormat("reached {:.1f} named {:.1f} (entry {}) diff {:+.1f} within {:.1f}", observed,
                                    named->second.first, named->second.second, diff, bound));
        }
    }

    for (CheckWants::Of const& want : wants.busy)
    {
        std::uint32_t of = 0;
        std::uint32_t got = 0;
        std::string states;
        for (std::size_t i = 0; i < picture.count; ++i)
        {
            Seen const& unit = picture.units[i];
            if (unit.type != UnitType::Creature || unit.entry != want.entry)
                continue;
            ++of;
            got += want.word == AwarenessRules::Word(unit.busy);
            states += Acore::StringFormat("{}{}", states.empty() ? "" : ",", AwarenessRules::Word(unit.busy));
        }
        add(got >= 1, Acore::StringFormat("busy {}:{} got {} of {} ({})", want.entry, want.word, got, of,
                                          states.empty() ? "none" : states));
    }

    for (CheckWants::Of const& want : wants.fights)
    {
        // The link must name the bot, or a unit of the picture that is this player
        bool const toBot = want.word == "bot";
        Player* const whom = toBot ? nullptr : ObjectAccessor::FindPlayerByName(std::string(want.word));
        std::uint64_t const whomGuid = whom ? whom->GetGUID().GetRawValue() : 0;
        std::uint32_t of = 0;
        std::uint32_t got = 0;
        std::string links;
        for (std::size_t i = 0; i < picture.count; ++i)
        {
            Seen const& unit = picture.units[i];
            if (unit.type != UnitType::Creature || unit.entry != want.entry)
                continue;
            ++of;
            bool const link =
                AwarenessRules::Fights(unit) &&
                (toBot ? unit.fightsIndex == AwarenessRules::THE_BOT
                       : unit.fightsIndex >= 0 && whomGuid && picture.units[unit.fightsIndex].guid == whomGuid);
            got += link;
            links += Acore::StringFormat("{}{}", links.empty() ? "" : ",", Whom(unit));
        }
        add(got >= 1,
            Acore::StringFormat("fights {}:{} got {} of {} (links {}{})", want.entry, want.word, got, of,
                                links.empty() ? "none" : links, toBot || whom ? "" : "; no such player online"));
    }

    std::string const tail = Acore::StringFormat(
        "units {} left out e{} a{} n{} dead {}", picture.count, picture.leftOut[SideIndex(Side::Enemy)],
        picture.leftOut[SideIndex(Side::Ally)], picture.leftOut[SideIndex(Side::Neither)], store->deadSkipped);
    std::string const reply = gaps.empty()
                                  ? Acore::StringFormat("FIXTURE check {}: ok, {}; {}", bot->GetName(), matched, tail)
                                  : Acore::StringFormat("FIXTURE check {}: gap, {}; matched {}; {}", bot->GetName(),
                                                        gaps, matched.empty() ? "none" : matched, tail);
    LOG_INFO("playerbots", "{}", reply);
    handler->SendSysMessage(reply);
    return true;
}

bool HandleStatsCommand(ChatHandler* handler)
{
    handler->PSendSysMessage("AW stats: reads {} {} fill_us {}", reads.load(std::memory_order_relaxed), TotalsText(),
                             fillMicros.load(std::memory_order_relaxed));
    return true;
}

namespace
{
// The table's side of a team, SIDE_COUNT for none
}  // namespace

char const* GroundWord(DangerRules::Ground ground)
{
    switch (ground)
    {
        case DangerRules::Ground::Quiet:
            return "quiet";
        case DangerRules::Ground::Passable:
            return "passable";
        case DangerRules::Ground::Deadly:
            return "deadly";
    }
    return "?";
}

namespace
{
std::string FactsText(DangerRules::CellFacts const& facts)
{
    std::string text;
    static constexpr std::array<char const*, DangerRules::RANK_COUNT> RANKS{"normal", "elite", "rare", "boss"};
    for (std::size_t r = 0; r < DangerRules::RANK_COUNT; ++r)
        if (facts.count[r])
            text += Acore::StringFormat("{}{} {} x{}", text.empty() ? "" : ", ", RANKS[r],
                                        static_cast<unsigned>(facts.level[r]), static_cast<unsigned>(facts.count[r]));
    if (facts.guards)
        text += text.empty() ? "guards" : ", guards";
    return text.empty() ? "none" : text;
}

constexpr char const* DANGER_USAGE =
    "Usage: .playerbots aw danger [<player>] | <bot> check [expect=<same|near|apart|close|away|path|full|dead,..>] | "
    "<map> <x> <y> <z> <alliance|horde> <level 1..255>";
// `aw danger` times GroundAt over this many calls: the PerfMonitor row's count is known and the reply gives the mean
constexpr int DANGER_TIMED_CALLS = 1000;
}  // namespace

bool HandleDangerCommand(ChatHandler* handler, std::string_view rest)
{
    std::vector<std::string_view> words = Words(rest);
    std::vector<std::string_view> expect;
    if (!words.empty() && words.back().substr(0, 7) == "expect=")
    {
        if (!ParseExpect(words.back().substr(7), expect,
                         {"same", "near", "apart", "close", "away", "path", "full", "dead"}))
        {
            handler->SendErrorMessage(DANGER_USAGE);
            return false;
        }
        words.pop_back();
    }
    bool const check = words.size() == 2 && words[1] == "check";
    if (!expect.empty() && !check)
    {
        handler->SendErrorMessage(DANGER_USAGE);
        return false;
    }
    if (check)
        words.pop_back();
    PlayerbotAI* botAI = nullptr;
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    std::uint32_t level = 0;
    TeamId side = TEAM_NEUTRAL;
    DangerRules::Condition now = DangerRules::SICK;
    std::string who = "place";
    bool const place = words.size() == 6;
    if (place)
    {
        Optional<std::uint32_t> const map = Acore::StringTo<std::uint32_t>(words[0]);
        Optional<float> const px = Acore::StringTo<float>(words[1]);
        Optional<float> const py = Acore::StringTo<float>(words[2]);
        Optional<float> const pz = Acore::StringTo<float>(words[3]);
        Optional<std::uint32_t> const lvl = Acore::StringTo<std::uint32_t>(words[5]);
        side = words[4] == "alliance" || words[4] == "0" ? TEAM_ALLIANCE
               : words[4] == "horde" || words[4] == "1"  ? TEAM_HORDE
                                                         : TEAM_NEUTRAL;
        if (!map || !px || !py || !pz || !lvl || *lvl < 1 || *lvl > 255 || side == TEAM_NEUTRAL)
        {
            handler->SendErrorMessage(DANGER_USAGE);
            return false;
        }
        mapId = *map;
        x = *px;
        y = *py;
        z = *pz;
        level = *lvl;
    }
    else if (words.size() <= 1)
    {
        WorldSession* session = handler->GetSession();
        if (!words.empty() && session && session->GetSecurity() < SEC_GAMEMASTER)
        {
            handler->SendErrorMessage("AW danger: naming a player is for game masters (it shows where that player is)");
            return false;
        }
        Player* player = words.empty() ? handler->getSelectedPlayerOrSelf()
                                       : ObjectAccessor::FindPlayerByName(std::string(words[0]));
        botAI = player && check ? GET_PLAYERBOT_AI(player) : nullptr;
        if (!player || !player->IsInWorld() || (check && !botAI))
        {
            handler->SendErrorMessage(DANGER_USAGE);
            return false;
        }
        mapId = player->GetMapId();
        x = player->GetPositionX();
        y = player->GetPositionY();
        z = player->GetPositionZ();
        level = player->GetLevel();
        side = player->GetTeamId();
        now.healthPct = static_cast<std::uint8_t>(std::clamp(std::lround(player->GetHealthPct()), 0L, 100L));
        now.sick = player->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
        who = player->GetName();
    }
    else
    {
        handler->SendErrorMessage(DANGER_USAGE);
        return false;
    }

    std::uint8_t const botLevel = static_cast<std::uint8_t>(level);
    DangerRules::Known const* known = DangerRules::Published();
    DangerRules::PlaceReading const reading = DangerRules::ReadPlace(known, mapId, x, y, z, SideIndex(side));
    std::string layers;
    for (std::uint8_t i = 0; i < reading.layerCount; ++i)
    {
        DangerRules::Layer const& layer = reading.layers[i];
        bool const read = i >= reading.read.firstRead && i < reading.read.firstRead + reading.read.readCount;
        layers += Acore::StringFormat("{}{} {}..{}{}", layers.empty() ? "" : ", ", i, layer.zLo, layer.zHi,
                                      read ? " read" : "");
    }
    auto const started = std::chrono::steady_clock::now();
    for (int call = 0; call < DANGER_TIMED_CALLS; ++call)
        GroundAt(mapId, x, y, z, botLevel, side);
    double const nanos = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - started).count() /
                         DANGER_TIMED_CALLS;
    DangerRules::CellFacts const& facts = reading.read.facts;
    std::string const asIs =
        place ? Acore::StringFormat("sick {}", GroundWord(DangerRules::JudgeGround(facts, botLevel, now)))
              : Acore::StringFormat("now {} (health {} %, sick {})",
                                    GroundWord(DangerRules::JudgeGround(facts, botLevel, now)),
                                    static_cast<unsigned>(now.healthPct), now.sick ? 1 : 0);
    std::string const cell = reading.cell ? Acore::StringFormat("cell {} {}", reading.cx, reading.cy) : "no cell";
    std::string const line = Acore::StringFormat(
        "AW danger {}: map {} {} z {:.1f} {} level {} | build {} | layers {} of {}{}{} | facts {} | deadlyBelow {} "
        "passableBelow {} | healthy {}, {} | ground {:.0f} ns per call over {} calls",
        who, mapId, cell, z,
        side == TEAM_ALLIANCE ? "alliance"
        : side == TEAM_HORDE  ? "horde"
                              : "neutral",
        level, known ? known->build : "none", static_cast<unsigned>(reading.read.readCount),
        static_cast<unsigned>(reading.layerCount), layers.empty() ? "" : ": ", layers, FactsText(facts),
        static_cast<unsigned>(DangerRules::DeadlyBelow(facts)),
        static_cast<unsigned>(DangerRules::PassableBelow(facts)),
        GroundWord(DangerRules::JudgeGround(facts, botLevel, DangerRules::HEALTHY)), asIs, nanos, DANGER_TIMED_CALLS);
    if (!check)
    {
        LOG_INFO("playerbots", "{}", line);
        handler->SendSysMessage(line);
        return true;
    }

    // The check: the same place judged by the picture's facts, both for the bot healthy (scenario aw-danger)
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    // A patrol's way: the engine's waypoint path of a creature walking one, read by guid (no grid visit)
    std::array<bool, AwarenessRules::PICTURE_SIZE> pathReaches{};
    std::vector<float> points;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (unit.type != UnitType::Creature || unit.side != Side::Enemy)
            continue;
        Creature* creature = ObjectAccessor::GetCreature(*bot, ObjectGuid(unit.guid));
        if (!creature || creature->GetMotionMaster()->GetCurrentMovementGeneratorType() != WAYPOINT_MOTION_TYPE)
            continue;
        WaypointPath const* path = sWaypointMgr->GetPath(creature->GetWaypointPath());
        if (!path)
            continue;
        points.clear();
        for (WaypointNode const& node : path->Nodes)
            points.insert(points.end(), {node.X, node.Y, node.Z});
        pathReaches[i] = DangerRules::PathReaches(points, reading.cx, reading.cy, z);
    }
    DangerRules::PictureFacts const seen = DangerRules::FactsOfPicture(picture, reading.cx, reading.cy, z, pathReaches);
    DangerRules::Ground const byFacts = DangerRules::JudgeGround(facts, botLevel, DangerRules::HEALTHY);
    DangerRules::Ground const byPicture = DangerRules::JudgeGround(seen.facts, botLevel, DangerRules::HEALTHY);
    DangerRules::Agreement const agreement = DangerRules::Agree(byFacts, byPicture);
    std::string units;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        int const how = DangerRules::PictureCounts(unit, reading.cx, reading.cy, z, pathReaches[i]);
        if (!how)
            continue;
        units += Acore::StringFormat(
            "{}#{} lvl {} {} home {:.0f} yd dz {:+.0f}{}{}", units.empty() ? "" : ", ", unit.entry,
            std::clamp(int(picture.self.level) + int(unit.levelDiff), 1, 255), AwarenessRules::Word(unit.rank),
            DangerRules::SquareDistance(reading.cx, reading.cy, unit.homeX, unit.homeY), unit.homeZ - z,
            how == 2   ? " place"
            : how == 3 ? " path"
                       : "",
            unit.guard ? " guard" : "");
    }
    LOG_INFO("playerbots", "AW danger units {}: {}", who, units.empty() ? "none" : units);
    std::uint16_t const enemiesLeftOut = picture.leftOut[SideIndex(Side::Enemy)];
    std::uint32_t const dead = botAI->awareness ? botAI->awareness->deadSkipped : 0;
    static constexpr std::array<std::string_view, 3> AGREEMENTS{"same", "near", "apart"};
    std::vector<std::string_view> got{AGREEMENTS[static_cast<std::size_t>(agreement)]};
    if (agreement != DangerRules::Agreement::Apart)
        got.push_back("close");
    if (seen.byPlace)
        got.push_back("away");
    if (seen.byPath)
        got.push_back("path");
    if (enemiesLeftOut)
        got.push_back("full");
    if (dead)
        got.push_back("dead");
    std::string const checkLine = Acore::StringFormat(
        "AW danger check {}: facts {} picture {}: {} | picture facts {} by home {} by place {} by path {} | units {} "
        "left out e{} dead {} || {}",
        who, GroundWord(byFacts), GroundWord(byPicture), AGREEMENTS[static_cast<std::size_t>(agreement)],
        FactsText(seen.facts), static_cast<unsigned>(seen.byHome), static_cast<unsigned>(seen.byPlace),
        static_cast<unsigned>(seen.byPath), picture.count, enemiesLeftOut, dead, line);
    Reply(handler, bot, checkLine, expect, got);
    return true;
}
}  // namespace Awareness
