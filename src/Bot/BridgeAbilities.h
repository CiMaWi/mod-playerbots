/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BRIDGEABILITIES_H
#define PLAYERBOTS_BRIDGEABILITIES_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "BridgeBotState.h"
#include "BridgeIntentEffect.h"
#include "BridgeTexts.h"
#include "CompanyRules.h"

class PlayerbotAI;

// The abilities a conversation partner can ask a bot for, one row each: the acts Execute runs and the topics
// ReadBotStateTopic reads. A new verb is one Intent value and one row (with its check and effect) in
// BridgeAbilities.cpp; a new topic is one BotStateTopic value, one row below and its reader in BridgeBotState.cpp.
// A parameter has a kind and the Order field that carries it, at most one per field (OneParamPerField): a unit
// (Target or TargetName; its Filter says whom a name may mean), a place (PlaceName or Position), a quest (QuestId or
// QuestName; its Quests say among which quests: the bot's log, or the one a group member shared), an item or a spell
// (ItemName, SpellName: RunRow looks the name up among what the bot carries or knows and hands the row ActFacts::ItemId
// or SpellId), a choice (Choice, the index into its Choices; Icon and Shape are the older rows' own), a flag (Enabled)
// or a count (Count). A row taking a unit, quest, item or spell name lists UnknownName. A topic takes at most one
// parameter, of a name kind: its text is ReadBotStateTopic's argument and the topic's reader looks it up. A topic
// marked Lines answers in-world sentences, each item's text one (the record topics' form); every topic beyond the first
// fourteen does (TopicRowsValid). AbilityRows lists the catalogue's acts in order (mod-ollama-chat pairs them by
// position). Plain data and no game type, so a selftest or a module wire can read the table.
namespace PlayerbotBridge
{
enum class ParamKind : uint8_t
{
    Unit,
    Place,
    Item,
    Spell,
    Quest,
    Choice,  // One of the parameter's Choices
    Count
};

// The Order field that carries a parameter.
enum class OrderField : uint8_t
{
    Target,
    Icon,       // The index of the choice
    PlaceName,  // A known place's name or "x,y,z,map"
    QuestId,
    Shape,      // FormationShape: the index of the choice plus one
    ItemName,   // An item the bot carries, by name
    SpellName,  // A spell the bot knows, by name
    Choice,     // The index of the choice, for a row other than Mark and Formation
    Count,      // At least 1
};

// Whom a unit parameter's name may mean, among the units the bot perceives and its group. An enemy is a creature no
// player controls that is not friendly to the bot (hostile or neutral); a friend is a unit friendly to the bot, its
// group's members or the bot itself; a group member is one of the group's members; anyone is all of these.
enum class UnitFilter : uint8_t
{
    Anyone,
    Enemy,
    Friend,
    GroupMember
};

// Who must share a group before the row's own check: nobody, the bot (any group), or the partner (the bot's group).
enum class GroupRule : uint8_t
{
    None,
    BotGroup,
    PartnerInGroup
};

// When an applied order is done, for a caller that waits on it.
enum class Completion : uint8_t
{
    AtOnce,      // Done when applied
    Holds,       // A lasting setting or stance: done when applied, holds until the bot changes it (LC.36)
    Arrived,     // A move: done when the bot stops moving
    TargetGone,  // An attack: done when the target is dead or out of reach
    GoalEnds     // A planner goal: done when the goal ends
};

// Which quests a quest parameter's title or id may mean: the bot's log, or the quests of the group member that shared
// one with the bot (the core keeps only who shared: Player::GetDivider).
enum class QuestFrom : uint8_t
{
    Log,
    Shared,
    Aim  // groups-2 GR20 (group_aim): a quest of the log, a dungeon (groups-3 GC10, BridgeDungeonNames.h), or the word
         // questing (Acts::GROUP_AIM_QUESTING) or none: 0
};

struct ParamRow
{
    char const* Name;
    ParamKind Kind;
    OrderField Field;
    char const* Sentence;
    std::span<char const* const> Choices;
    UnitFilter Filter = UnitFilter::Anyone;  // A unit's; not in the catalogue
    QuestFrom Quests = QuestFrom::Log;       // A quest's; not in the catalogue
};

// At most one parameter per Order field, so a field never carries two parameters' values.
constexpr bool OneParamPerField(std::span<ParamRow const> params)
{
    for (std::size_t index = 0; index < params.size(); ++index)
        for (std::size_t other = index + 1; other < params.size(); ++other)
            if (params[index].Field == params[other].Field)
                return false;

    return true;
}

// A refusal's stable word (snake_case, for the wire and the world log) and the bot's in-world sentence.
struct RefusalText
{
    Refusal Code;
    char const* Word;
    char const* Sentence;
};

// What Execute read for one admitted order; defined in BridgeAbilities.cpp.
struct ActFacts;
using CheckFn = Refusal (*)(ActFacts const& act);
using EffectFn = Result (*)(ActFacts const& act, Refusal& why);

struct AbilityRow
{
    Intent Operation;
    // 1. The name (the wire's verb and the BridgeAct event's source word) and one sentence for the model.
    char const* Name;
    char const* Sentence;
    // 2. The parameters, in the wire's order.
    std::span<ParamRow const> Params;
    // 3. The plausibility check after the common one (CommonRefusals): the group rule, a unit parameter seen by the
    //    bot (else TargetNotVisible), then Check when there is one. Refusals lists every other reason the row gives
    //    a person; a bot as partner is refused before all of them (PartnerRefusal).
    GroupRule Group;
    Refusal GroupRefusal;
    CheckFn Check;
    std::span<Refusal const> Refusals;
    // 4. The effect: one playerbots action, setting or planner goal.
    EffectFn Effect;
    // 5. When it is done.
    Completion Done;
    // 6. How doing it reads in the bot's state; {name} stands for the parameter of that name.
    char const* StatePhrase;
    // 7. The selftest proves each row applies and gives each listed refusal. Each applied, failed or refused order
    //    writes one BridgeAct event to the world log: source word Name, id the Refusal (0 when none), amount the
    //    Result.
    // 8. Done in a battleground, and nowhere else; every other row is refused there.
    bool InBattleground = false;
};

// Null for a value outside the enum.
AbilityRow const* FindRow(Intent operation);
AbilityRow const* FindRow(std::string_view name);
// The rows the catalogue lists, in its order.
std::span<AbilityRow const> AbilityRows();

// The number of Intent values (BridgeAbilities.cpp checks that each has a row). A new verb is appended to Intent and
// given its row.
constexpr std::size_t IntentCount = static_cast<std::size_t>(Intent::GuildOrder) + 1;

// The refusals every row may give, in check order (Battleground, Travelling, Dead).
std::span<Refusal const> CommonRefusals();

// The word and sentence of a refusal; None's sentence is empty, and an unknown value reads as None.
RefusalText const& RefusalWords(Refusal reason);
// Groups-2 GR18: join_group's rule for a person into the bot's group of bots (CompanyRules::PersonJoins), its
// refusing term's word; None when the bot has no group or the group takes the person. World thread
Refusal PersonJoinWord(Player* bot, Player* person);
// Guilds WGU6c: join_guild's rule (GuildBook::JudgePersonAsk), its refusing term's word, and its effect: afterwards the
// bot is in the person's guild, or the person holds the invitation into the bot's. World thread
Refusal PersonGuildWord(Player* bot, Player* person);
Result PersonGuild(Player* bot, Player* person);
// Guilds WGU6g: guild_order's item by its name, among what the bot makes or gathers and the person's open orders; 0 for
// none. PersonOrderAct orders `units` of it from the bot, or cancels the person's order of it; None when done, else the
// refusing term's word. World thread
uint32_t PersonOrderItem(Player* bot, Player* person, std::string const& name);
Refusal PersonOrderAct(Player* bot, Player* person, uint32_t item, uint32_t units, bool cancel);
// Groups-2 GR20: group_aim's rule (CompanyRules::AimAsked) for the person and a quest of the bot's log (0: questing) or
// a dungeon's finder id (groups-3 GC10), its refusing term's word; None when the person may set that aim. World thread
Refusal PersonAimWord(Player* bot, Player* person, uint32_t questId, uint32_t dungeonId = 0);
// Groups-3 GC10: group_aim's effect on the bot's group, once PersonAimWord allows it. World thread
Result PersonAim(Player* bot, uint32_t questId, uint32_t dungeonId);
// Groups-3 GC10: the catalogue's dungeon a name means (DungeonOf): None with its finder id, UnknownName, or the refusal
// that names the wings it fits
Refusal DungeonNamed(std::string const& name, uint32_t& dungeonId);
// Groups-3 GC13: the person's word on the bot's wish or, in a dungeon party, on its run (wish_hold, wish_go), and who
// goes first there (lead_way; `person`: the person does); the refusing term's word, None when it may. World thread
Refusal PersonWishWord(Player* bot, CompanyRules::Word word);
Refusal PersonLeadWord(Player* bot, bool person);
// Their effects. World thread
Result PersonWish(Player* bot, CompanyRules::Word word, Refusal& why);
Result PersonLead(Player* bot, bool person, Refusal& why);
// Groups-2 GR20: follow's effect for a person of the bot's group, after the row's group checks: a random bot in a
// company keeps the person in follow reach, in another group a bridge goal to the person, never a master; an alt
// takes the person as master. World thread
Result PersonFollow(PlayerbotAI* ai, Player* person, Refusal& why);
// Groups-4 GD.1: a call ("follow", "come to me") to a waiting bot ends the wait
// (GoalApply::CallEndsStay); false: nothing changed, the call has its own rules. World thread or the bot's map thread
// Planner-10 PK2: in a company the freed bot waits for its share of a new group plan before it starts anything
bool CallWaiting(PlayerbotAI* ai, Player* person);
// Planner-10 PK2 (PK.3): whether a bot without a master takes "leave" from `person`: one in its own group, outside a
// battleground. World thread or the bot's map thread
bool TakesLeave(PlayerbotAI* ai, Player* person);
// Groups-3 GC25: for a bot holding a "wait here", ends it when the strategy is gone or GC.24's end has come
// (GoalApply::StayOver). One a chat command gave ends here only with the party's way out. The bot's own AI check
void EndStayIfOver(PlayerbotAI* ai);

bool Takes(AbilityRow const& row, OrderField field);
// The row's parameter carried in the field; null for none.
ParamRow const* ParamOf(AbilityRow const& row, OrderField field);

// A topic is a read: beyond an online bot (else ReadBotStateTopic answers false) it has no check and no refusal,
// changes nothing, is done at once, has no state phrase and writes no world-log event. BridgeBotState.h describes
// its items.
struct TopicRow
{
    BotStateTopic Topic;
    // 1. The name (the wire's topic word) and one sentence for the model.
    char const* Name;
    char const* Sentence;
    // 2. The argument, for a topic that takes one.
    std::span<ParamRow const> Params;
    // The most items the topic returns.
    std::size_t Limit;
    // Its items carry an in-world sentence in text; not in the catalogue.
    bool Lines = false;
};

constexpr bool IsNameKind(ParamKind kind)
{
    return kind == ParamKind::Unit || kind == ParamKind::Place || kind == ParamKind::Item || kind == ParamKind::Spell ||
           kind == ParamKind::Quest;
}

// A topic takes at most one parameter, a name, and one beyond the first fourteen (Known's) answers in lines.
constexpr bool TopicRowsValid(std::span<TopicRow const> rows)
{
    for (TopicRow const& row : rows)
        if (row.Params.size() > 1 || (row.Params.size() == 1 && !IsNameKind(row.Params[0].Kind)) ||
            (row.Topic > BotStateTopic::Known && !row.Lines))
            return false;

    return true;
}

inline constexpr ParamRow RouteParams[] = {
    {"place", ParamKind::Place, OrderField::PlaceName, BridgeTexts::Acts::ROUTE_PLACE, {}}};

inline constexpr ParamRow WhereParams[] = {
    {"name", ParamKind::Place, OrderField::PlaceName, BridgeTexts::Lookups::WHERE_NAME_SENTENCE, {}}};

inline constexpr ParamRow WhoParams[] = {
    {"name", ParamKind::Unit, OrderField::PlaceName, BridgeTexts::Lookups::WHO_NAME_SENTENCE, {}}};

inline constexpr ParamRow WhatParams[] = {
    {"name", ParamKind::Item, OrderField::PlaceName, BridgeTexts::Lookups::WHAT_NAME_SENTENCE, {}}};

inline constexpr ParamRow ZoneParams[] = {
    {"name", ParamKind::Place, OrderField::PlaceName, BridgeTexts::Lookups::ZONE_NAME_SENTENCE, {}}};

inline constexpr ParamRow RecipesParams[] = {
    {"name", ParamKind::Item, OrderField::PlaceName, BridgeTexts::Lookups::RECIPES_NAME_SENTENCE, {}}};

// The topics in the wire's order (BotStateTopic's).
inline constexpr TopicRow TopicTable[] = {{.Topic = BotStateTopic::Inventory,
                                           .Name = "inventory",
                                           .Sentence = BridgeTexts::Lookups::INVENTORY_SENTENCE,
                                           .Params = {},
                                           .Limit = BotStateTopicMaxItems},
                                          {.Topic = BotStateTopic::Quests,
                                           .Name = "quests",
                                           .Sentence = BridgeTexts::Lookups::QUESTS_SENTENCE,
                                           .Params = {},
                                           .Limit = BotStateTopicMaxItems},
                                          {.Topic = BotStateTopic::Cooldowns,
                                           .Name = "cooldowns",
                                           .Sentence = BridgeTexts::Lookups::COOLDOWNS_SENTENCE,
                                           .Params = {},
                                           .Limit = BotStateTopicMaxItems},
                                          {.Topic = BotStateTopic::Strategies,
                                           .Name = "strategies",
                                           .Sentence = BridgeTexts::Lookups::STRATEGIES_SENTENCE,
                                           .Params = {},
                                           .Limit = BotStateTopicMaxItems},
                                          {.Topic = BotStateTopic::Spells,
                                           .Name = "spells",
                                           .Sentence = BridgeTexts::Lookups::SPELLS_SENTENCE,
                                           .Params = {},
                                           .Limit = BotStateTopicMaxItems},
                                          {.Topic = BotStateTopic::Plan,
                                           .Name = "plan",
                                           .Sentence = BridgeTexts::Lookups::PLAN_SENTENCE,
                                           .Params = {},
                                           .Limit = 8},
                                          {.Topic = BotStateTopic::Options,
                                           .Name = "options",
                                           .Sentence = BridgeTexts::Lookups::OPTIONS_SENTENCE,
                                           .Params = {},
                                           .Limit = 5},
                                          {.Topic = BotStateTopic::Route,
                                           .Name = "route",
                                           .Sentence = BridgeTexts::Lookups::ROUTE_SENTENCE,
                                           .Params = RouteParams,
                                           .Limit = 12},
                                          {.Topic = BotStateTopic::QuestPlan,
                                           .Name = "quest_plan",
                                           .Sentence = BridgeTexts::Lookups::QUEST_PLAN_SENTENCE,
                                           .Params = {},
                                           .Limit = 12},
                                          {.Topic = BotStateTopic::Bags,
                                           .Name = "bags",
                                           .Sentence = BridgeTexts::Lookups::BAGS_SENTENCE,
                                           .Params = {},
                                           .Limit = 12},
                                          {.Topic = BotStateTopic::Places,
                                           .Name = "places",
                                           .Sentence = BridgeTexts::Lookups::PLACES_SENTENCE,
                                           .Params = {},
                                           .Limit = 24},
                                          {.Topic = BotStateTopic::History,
                                           .Name = "history",
                                           .Sentence = BridgeTexts::Lookups::HISTORY_SENTENCE,
                                           .Params = {},
                                           .Limit = 24,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Lately,
                                           .Name = "lately",
                                           .Sentence = BridgeTexts::Lookups::LATELY_SENTENCE,
                                           .Params = {},
                                           .Limit = 12,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Known,
                                           .Name = "known",
                                           .Sentence = BridgeTexts::Lookups::KNOWN_SENTENCE,
                                           .Params = {},
                                           .Limit = 12,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Needs,
                                           .Name = "needs",
                                           .Sentence = BridgeTexts::Lookups::NEEDS_SENTENCE,
                                           .Params = {},
                                           .Limit = 8,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Items,
                                           .Name = "items",
                                           .Sentence = BridgeTexts::Lookups::ITEMS_SENTENCE,
                                           .Params = {},
                                           .Limit = 12,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Where,
                                           .Name = "where",
                                           .Sentence = BridgeTexts::Lookups::WHERE_SENTENCE,
                                           .Params = WhereParams,
                                           .Limit = 3,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Who,
                                           .Name = "who",
                                           .Sentence = BridgeTexts::Lookups::WHO_SENTENCE,
                                           .Params = WhoParams,
                                           .Limit = 3,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::What,
                                           .Name = "what",
                                           .Sentence = BridgeTexts::Lookups::WHAT_SENTENCE,
                                           .Params = WhatParams,
                                           .Limit = 3,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Zone,
                                           .Name = "zone",
                                           .Sentence = BridgeTexts::Lookups::ZONE_SENTENCE,
                                           .Params = ZoneParams,
                                           .Limit = 3,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Mounts,
                                           .Name = "mounts",
                                           .Sentence = BridgeTexts::Lookups::MOUNTS_SENTENCE,
                                           .Params = {},
                                           .Limit = 6,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Recipes,
                                           .Name = "recipes",
                                           .Sentence = BridgeTexts::Lookups::RECIPES_SENTENCE,
                                           .Params = RecipesParams,
                                           .Limit = 4,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Professions,
                                           .Name = "professions",
                                           .Sentence = BridgeTexts::Lookups::PROFESSIONS_SENTENCE,
                                           .Params = {},
                                           .Limit = 8,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Auction,
                                           .Name = "auction",
                                           .Sentence = BridgeTexts::Lookups::AUCTION_SENTENCE,
                                           .Params = {},
                                           .Limit = 8,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Group,
                                           .Name = "group",
                                           .Sentence = BridgeTexts::Lookups::GROUP_SENTENCE,
                                           .Params = {},
                                           .Limit = 8,
                                           .Lines = true},
                                          {.Topic = BotStateTopic::Guild,
                                           .Name = "guild",
                                           .Sentence = BridgeTexts::Lookups::GUILD_SENTENCE,
                                           .Params = {},
                                           .Limit = 9,
                                           .Lines = true}};

constexpr bool TopicTableInOrder()
{
    for (std::size_t index = 0; index < std::size(TopicTable); ++index)
        if (static_cast<std::size_t>(TopicTable[index].Topic) != index)
            return false;

    return static_cast<std::size_t>(BotStateTopic::Guild) + 1 == std::size(TopicTable);
}
static_assert(TopicTableInOrder(), "one row per BotStateTopic, in the enum's order");
static_assert(TopicRowsValid(TopicTable), "a topic takes at most one parameter, a name; a new one answers lines");

// Null for a value outside the enum.
constexpr TopicRow const* FindTopic(BotStateTopic topic)
{
    std::size_t const index = static_cast<std::size_t>(topic);
    return index < std::size(TopicTable) ? &TopicTable[index] : nullptr;
}

constexpr TopicRow const* FindTopic(std::string_view name)
{
    for (TopicRow const& row : TopicTable)
        if (name == row.Name)
            return &row;

    return nullptr;
}

constexpr std::span<TopicRow const> TopicRows() { return TopicTable; }

// The catalogue: the table as plain values, for the module's wire and the bridge.
enum class AbilityKind : uint8_t
{
    Act,
    Topic
};

struct ParamData
{
    std::string Name;
    ParamKind Kind = ParamKind::Unit;
    std::string Sentence;
    std::vector<std::string> Choices;
};

struct RefusalData
{
    Refusal Code = Refusal::None;
    std::string Word;
    std::string Sentence;
};

// One row, its parts in the order of AbilityRow; a topic leaves 3 to 7 empty (Done AtOnce).
struct AbilityData
{
    AbilityKind Kind = AbilityKind::Act;
    std::string Name;
    std::string Sentence;
    std::vector<ParamData> Params;
    std::vector<RefusalData> Refusals;  // An act's: the common ones, then its own, in check order
    Completion Done = Completion::AtOnce;
    std::string StatePhrase;
    std::string Event;      // the BridgeAct word for an act (source word: Name)
    std::size_t Limit = 0;  // A topic's most items
};

// The acts in table order, then the topics in table order. Allocates: call it on a request, not per tick.
std::vector<AbilityData> Catalogue();

// The canonical text of a catalogue: the format line (CatalogueVersion), the steps line (MaxSteps, the most steps one
// order takes), then per row one line per part in AbilityData's order, the fields tab-separated and enums as words.
// CatalogueHash is its FNV-1a 64 (TextHash). Bump CatalogueVersion when the layout changes.
constexpr unsigned CatalogueVersion = 1;
// Every row's effect word. The bridge keeps nothing an act changes (LC.36), so the word is the same for all rows; the
// line stays because the hub's catalogue reader requires the key.
constexpr char const* EffectWord = "none";
std::string CatalogueText(std::vector<AbilityData> const& catalogue);
uint64_t CatalogueHash(std::vector<AbilityData> const& catalogue);
uint64_t TextHash(std::string_view text);

// The snake_case words of the catalogue's enums; empty for a value outside the enum.
char const* KindWord(AbilityKind kind);
char const* KindWord(ParamKind kind);
char const* CompletionWord(Completion done);
}  // namespace PlayerbotBridge

#endif
