/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EnemyPicture.h"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "AiObjectContext.h"
#include "ArenaInterruptSpells.h"
#include "Battleground.h"
#include "BotSkill.h"
#include "CellImpl.h"
#include "DispelRules.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Pace.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"
#include "WorldLog.h"

namespace EnemyPicture
{
namespace Rules = EnemyPictureRules;
namespace Habits = EnemyHabitRules;
using Habits::Habit;

namespace
{
constexpr float SEEN_YARDS = 60.0f;
constexpr uint32 TEACH_EVERY_MS = 1000;
constexpr uint32 KEEP_ANSWER_MS = 250;
constexpr uint32 BURST_SHOWN_MS = 6000;  // how long a big damage cooldown is news to answer [E]
constexpr float AROUND_YARDS = 40.0f;
constexpr uint32 AROUND_SEEN_MS = 10000;
constexpr float ON_ME_YARDS = 8.0f;      // the reach of the shorter of the fears around the caster
constexpr float TOTEM_YARDS = 30.0f;     // a totem's own reach
constexpr uint32 STANDS_AFTER_MS = 300;  // [E] the totem's press until it stands
constexpr float STRIKE_YARDS = 8.0f;     // a melee interrupt's reach, with the two players' own size
constexpr float KICK_YARDS = 25.0f;      // the shorter of the interrupts cast from afar
constexpr float CHASE_ARC = static_cast<float>(M_PI) / 2.0f;
constexpr int32 LONG_CAST_MS = 1000;  // a shorter one is over before anybody answers
constexpr uint32 THIS_FIGHT_MS = 60000;
constexpr uint32 MEDALLION = 42292;
constexpr uint32 LAY_ON_HANDS = 633;
constexpr uint32 LAST_STAND = 12975;
constexpr uint32 FORGET_EVERY_MS = 1000;
constexpr uint32 LOOK_EVERY_MS = 1000;
constexpr uint32 SAME_USE_MS = 2000;  // a cast and the start of its buff
constexpr char const* CLOCK_KEY = "EnemyPicture";

// What a player of some skill notices and expects (class matchups VM19) [E]
constexpr Choice NOTICES_OWN{"notices own enemy's cooldown", TACTIC_SCOPE_ALL, 0, 70, 97};
constexpr Choice NOTICES_OTHERS{"notices another enemy's cooldown", TACTIC_SCOPE_ALL, 0, 30, 83};
constexpr Choice NOTICES_LOADED{"notices a cooldown under load", TACTIC_SCOPE_ALL, 0, 70, 98};  // asked per burden
constexpr uint32 MAX_BURDENS = 3;
constexpr Choice EXPECTS_MEDALLION{"expects the medallion", TACTIC_SCOPE_ALL, 20, 100, 100};
constexpr Choice EXPECTS_TALENTS{"expects the usual talents", TACTIC_SCOPE_ALL, 40, 100, 100};

// On the enemy itself, for all who watch it: when a cast that only teaches how it fights was last noted, and the lock
// that runs, so that an interrupt that stopped nothing is not taken for a new one
struct Clock : public DataMap::Base
{
    uint32 damageMs = 0;
    uint32 healMs = 0;
    Rules::Locks locks;
};

Rules::Enemy EnemyOf(Player const* enemy)
{
    return Rules::Enemy{enemy->GetGUID().GetRawValue(), enemy->getClass(), enemy->getRace(), enemy->GetLevel(),
                        enemy->InArena()};
}

Place PlaceOf(Player const* bot)
{
    Battleground const* const match = bot->GetBattleground();
    return Place{bot->GetMapId(), bot->GetInstanceId(), !match || match->GetStatus() == STATUS_IN_PROGRESS};
}

// One use of one tool, the key of what the bot makes of it
uint64 OccasionOf(Player const* enemy, uint8 tool, uint32 nowMs)
{
    return enemy->GetGUID().GetRawValue() ^ (static_cast<uint64>(tool) << 56) ^ (static_cast<uint64>(nowMs) << 24);
}

Player* PlayerOf(Unit* enemy) { return enemy ? enemy->ToPlayer() : nullptr; }

// The bot's store, made at need, empty in a new place
Store& StoreOf(PlayerbotAI* botAI)
{
    std::unique_ptr<Store>& store = botAI->enemyPicture;
    if (!store)
        store = std::make_unique<Store>();
    Place const place = PlaceOf(botAI->GetBot());
    if (store->place != place)
    {
        Habits::Book const habits = store->habits;
        *store = Store{};
        store->place = place;
        store->habits = habits;
    }
    return *store;
}

// What the bot's skill lets it keep; a bot of full ability forgets nothing
void Forget(PlayerbotAI* botAI, Store& store, uint32 nowMs)
{
    store.forgotMs = nowMs;
    if (!botAI->GetBotSkill().Full())
    {
        Player* const bot = botAI->GetBot();
        Rules::Watcher const watcher{PlayerbotAI::IsCaster(bot) || PlayerbotAI::IsHeal(bot),
                                     bot->GetTarget().GetRawValue()};
        Rules::Forget(store.memory, MindOf(botAI), nowMs, watcher);
    }
}

void NoteShownTools(PlayerbotAI* botAI, uint32 nowMs);

Rules::Record const* RecordOf(PlayerbotAI* botAI, Player const* enemy, uint32 nowMs)
{
    Store& store = StoreOf(botAI);
    if (getMSTimeDiff(store.forgotMs, nowMs) >= FORGET_EVERY_MS)
        Forget(botAI, store, nowMs);
    if (getMSTimeDiff(store.shownMs, nowMs) >= LOOK_EVERY_MS)
    {
        store.shownMs = nowMs;
        NoteShownTools(botAI, nowMs);
    }
    return Rules::Find(store.memory, enemy->GetGUID().GetRawValue(), nowMs);
}

Rules::Record& Note(PlayerbotAI* botAI, Player const* enemy, uint32 nowMs)
{
    Store& store = StoreOf(botAI);
    store.kindsOf.Clear();  // the kept answers are out of date
    store.aroundKnown = false;
    store.burstKnown = false;
    return Rules::Touch(store.memory, EnemyOf(enemy), nowMs);
}

// The player behind a cast: itself, or the owner of a pet; a totem is no pet
Player* ActorOf(Unit* caster)
{
    if (!caster || caster->IsPlayer())
        return PlayerOf(caster);
    return caster->IsTotem() ? nullptr : caster->GetCharmerOrOwnerPlayerOrPlayerItself();
}

Unit* TargetOf(Unit* caster, Spell const* spell)
{
    return ObjectAccessor::GetUnit(*caster, spell->m_targets.GetUnitTargetGUID());
}

// In a fight between players: a running match, a duel, PvP combat, or a hostile cast at a player that opens it
bool InPvpFight(Player* actor, Unit* target)
{
    if (Battleground const* const match = actor->GetBattleground())
        return match->GetStatus() == STATUS_IN_PROGRESS;
    if (actor->duel || actor->GetCombatManager().HasPvPCombat())
        return true;
    Player* const victim = target ? target->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
    return victim && victim != actor && actor->IsHostileTo(victim);
}

// Calls each(bot) for every hostile bot near `seen` that the server shows it to. Only bots found by the visit are
// written, all of them on this map thread
template <class SeerFn>
void ForSeerBots(Unit* seen, Player* enemy, SeerFn const& each)
{
    std::vector<Player*> players;
    Acore::AnyPlayerInObjectRangeCheck check(seen, SEEN_YARDS, false);
    Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(seen, players, check);
    Cell::VisitObjects(seen, searcher, SEEN_YARDS);
    for (Player* const seer : players)
    {
        if (seer == enemy || !seer->IsHostileTo(enemy))
            continue;
        PlayerbotAI* const botAI = GET_PLAYERBOT_AI(seer);
        if (botAI && Shown(seer, seen))
            each(botAI);
    }
}

// What else asks for the bot's attention: further attackers, low health, a lost control
uint32 BurdensOf(Player const* bot)
{
    SkillReaction::Load load;
    load.Enemies = static_cast<uint8>(std::min<std::size_t>(bot->getAttackers().size(), 255));
    load.HealthPct = static_cast<uint8>(bot->GetHealthPct());
    load.LostControl = bot->HasUnitState(UNIT_STATE_CONTROLLED);
    return std::min(Pace::BurdensOf(load), MAX_BURDENS);
}

// How the bot has one use in mind: how wrong its clock, and for how long
Rules::Kept KeptOf(PlayerbotAI* botAI, Player const* enemy, uint8 tool, uint32 when)
{
    uint64 const self = botAI->GetBot()->GetGUID().GetRawValue();
    uint64 const use = SplitMix64(self ^ SplitMix64(OccasionOf(enemy, tool, when)));
    Rules::Draws const draws{static_cast<uint32>(use >> 32), static_cast<uint32>(SplitMix64(self) >> 32),
                             static_cast<uint32>(use)};
    return Rules::KeptOf(MindOf(botAI), Rules::TOOLS[tool], draws, BurdensOf(botAI->GetBot()) != 0);
}

// Whether the bot notices that an enemy spent a tool: always what hits itself, mostly that of one it fights, less of
// the others, and less of all under load. One draw per use, so what it missed stays missed unless a buff tells of it
bool Notices(PlayerbotAI* botAI, Player const* enemy, uint8 tool, bool hitsBot, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    if (!Rules::TOOLS[tool].longestS || hitsBot)
        return true;  // without a clock there is nothing to watch: it only learns that the enemy has it
    BotSkill const& skill = botAI->GetBotSkill();
    uint64 const occasion = OccasionOf(enemy, tool, nowMs);
    bool const mine = bot->GetTarget() == enemy->GetGUID() || enemy->GetTarget() == bot->GetGUID();
    if (!skill.Uses(mine ? NOTICES_OWN : NOTICES_OTHERS, occasion))
        return false;
    for (uint32 burden = BurdensOf(bot); burden; --burden)
        if (!skill.Uses(NOTICES_LOADED, SplitMix64(occasion + burden)))
            return false;
    return true;
}

void NoteTool(PlayerbotAI* botAI, Rules::Record& record, Player const* enemy, uint8 tool, bool hitsBot, uint32 nowMs)
{
    bool const notices = Notices(botAI, enemy, tool, hitsBot, nowMs);
    if (float const weight = Rules::WeightOf(Rules::TOOLS[tool]); weight >= Rules::WEIGHT_LOGGED)
    {
        bool const spent = Rules::OnCooldown(Rules::TOOLS[tool], Rules::UseOf(&record, tool), nowMs);
        bool const seen = Rules::TOOLS[tool].has == Rules::Has::Trained || record.known.test(tool);
        WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Picture, notices ? "noticed" : "missed",
                           spent  ? "spent"
                           : seen ? "ready"
                                  : "unseen",
                           weight, {}, Rules::TOOLS[tool].spell);
    }
    if (!notices)
        return;
    Rules::NoteTool(record, tool, nowMs, KeptOf(botAI, enemy, tool, nowMs));
}

uint8 ToolOf(SpellInfo const* info) { return Rules::ToolOf(sSpellMgr->GetFirstSpellInChain(info->Id)); }

// A buff the bot's target shows, of a tool whose use the bot did not see: it came late, or did not notice. The use was
// when the buff began
void NoteShownTools(PlayerbotAI* botAI, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    Player* const enemy = PlayerOf(botAI->GetUnit(bot->GetTarget()));
    if (!enemy || !enemy->IsHostileTo(bot) || !Shown(bot, enemy) || !InPvpFight(enemy, nullptr))
        return;
    Rules::Record const* const known = Rules::Find(StoreOf(botAI).memory, enemy->GetGUID().GetRawValue(), nowMs);
    for (auto const& [spellId, application] : enemy->GetAppliedAuras())
    {
        Aura const* const aura = application->GetBase();
        if (aura->GetDuration() <= 0 || aura->GetCasterGUID() != enemy->GetGUID() || !application->IsPositive())
            continue;
        uint8 const tool = ToolOf(aura->GetSpellInfo());
        if (tool == Rules::NO_TOOL || !Rules::TOOLS[tool].longestS)
            continue;
        uint32 const forMs = static_cast<uint32>(std::max(aura->GetMaxDuration() - aura->GetDuration(), 0));
        Rules::Use const* const use = Rules::UseOf(known, tool);
        if (use && Rules::Since(use->atMs, nowMs) <= forMs + SAME_USE_MS)
            continue;
        // one draw per buff: the time it began is the same at every look
        uint32 const began = static_cast<uint32>(aura->GetApplyTime());
        if (Notices(botAI, enemy, tool, false, began))
            Rules::NoteTool(Note(botAI, enemy, nowMs), tool, nowMs - forMs, KeptOf(botAI, enemy, tool, began));
    }
}

// The tool that a shown aura forbids first, for whether the bot notices it
uint8 ShutToolOf(uint32 aura)
{
    for (std::size_t i = 0; i < Rules::TOOLS.size(); ++i)
        if (Rules::Shuts(aura, Rules::TOOLS[i].spell))
            return static_cast<uint8>(i);
    return Rules::NO_TOOL;
}

// Calls note(botAI, record) for each of them
template <class NoteFn>
void ForSeers(Unit* seen, Player* enemy, uint32 nowMs, uint32 spellId, NoteFn const& note)
{
    ForSeerBots(seen, enemy,
                [&](PlayerbotAI* botAI)
                {
                    note(botAI, Note(botAI, enemy, nowMs));
                    Forget(botAI, StoreOf(botAI), nowMs);
                    LOG_DEBUG("playerbots.picture", "Picture: {} saw {} of {} ({}) at {} ms",
                              botAI->GetBot()->GetName(), spellId, enemy->GetName(),
                              seen->IsPlayer() ? "itself" : "its pet", nowMs);
                });
}

Habits::Player& HabitsOf(PlayerbotAI* botAI, Player const* enemy, uint32 nowMs)
{
    return Habits::Touch(StoreOf(botAI).habits, enemy->GetGUID().GetRawValue(), nowMs);
}

bool Helpless(Player const* player)
{
    return player->HasUnitState(UNIT_STATE_LOST_CONTROL) || player->HasUnitState(UNIT_STATE_STUNNED);
}

// One perf row for the notes; the filters before them are too cheap to time
PerformanceData* PerfRow()
{
    return PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "EnemyPicture::Note") : nullptr;
}

bool Hides(uint8 tool) { return tool != Rules::NO_TOOL && (Rules::TOOLS[tool].kinds & Rules::Stealth); }

// An interrupt that went off: the schools it locked on a player, noted by that player's enemies. The combat log names
// the interrupted spell to everybody near, so the lock is no secret
void NoteLock(Unit* caster, Unit* target, SpellInfo const* info, uint32 nowMs)
{
    Player* const locked = PlayerOf(target);
    if (!locked || !locked->IsInMap(caster) || info->GetDuration() <= 0)
        return;

    Clock& clock = *locked->CustomData.GetDefault<Clock>(CLOCK_KEY);
    uint8 const known = clock.locks.Running(nowMs);
    uint8 schools = 0;
    for (uint32 i = SPELL_SCHOOL_HOLY; i < MAX_SPELL_SCHOOL; ++i)
        if (!(known & (1 << i)) && locked->GetSpellHistory()->IsSchoolLocked(static_cast<SpellSchoolMask>(1 << i)))
            schools |= 1 << i;
    if (!schools)
        return;

    uint32 const forMs = static_cast<uint32>(info->GetDuration());
    clock.locks.Note(schools, forMs, nowMs);
    PerfMonitorScope scope(PerfRow());
    // The one it stopped knows who did not let its cast through (NoteLetThrough)
    Player* const actor = ActorOf(caster);
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(locked); botAI && actor && Shown(locked, caster))
        Habits::Note(HabitsOf(botAI, actor, nowMs), Habit::Interrupts, true);
    ForSeers(locked, locked, nowMs, info->Id,
             [&](PlayerbotAI*, Rules::Record& record) { Rules::NoteLock(record, schools, forMs, nowMs); });
}

Rules::Form FormOf(Player const* enemy)
{
    switch (enemy->GetShapeshiftForm())
    {
        case FORM_CAT:
        case FORM_BEAR:
        case FORM_DIREBEAR:
            return Rules::Form::Animal;
        case FORM_MOONKIN:
            return Rules::Form::Moonkin;
        case FORM_TREE:
            return Rules::Form::Tree;
        case FORM_SHADOW:
            return Rules::Form::Shadow;
        case FORM_TRAVEL:
        case FORM_AQUA:
        case FORM_FLIGHT:
        case FORM_FLIGHT_EPIC:
        case FORM_GHOSTWOLF:
            return Rules::Form::Travel;
        default:
            return Rules::Form::None;
    }
}

// The weapons its model shows
Rules::Weapon WeaponOf(Player const* enemy)
{
    auto const shown = [enemy](uint8 slot)
    { return sObjectMgr->GetItemTemplate(enemy->GetUInt32Value(PLAYER_VISIBLE_ITEM_1_ENTRYID + slot * 2)); };
    ItemTemplate const* const main = shown(EQUIPMENT_SLOT_MAINHAND);
    ItemTemplate const* const off = shown(EQUIPMENT_SLOT_OFFHAND);
    if (off && off->InventoryType == INVTYPE_SHIELD)
        return Rules::Weapon::Shield;
    if (off && off->Class == ITEM_CLASS_WEAPON)
        return Rules::Weapon::TwoWeapons;
    if (!main || main->Class != ITEM_CLASS_WEAPON)
        return Rules::Weapon::Unknown;
    if (main->SubClass == ITEM_SUBCLASS_WEAPON_STAFF)
        return Rules::Weapon::Staff;
    return main->InventoryType == INVTYPE_2HWEAPON ? Rules::Weapon::TwoHand : Rules::Weapon::OneHand;
}

// An enemy out of sight shows nothing: its style stands on what was seen
Rules::Look LookOf(Player* bot, Player* enemy)
{
    if (!Shown(bot, enemy))
        return {};
    return Rules::Look{FormOf(enemy), WeaponOf(enemy),
                       Rules::DeepMana(enemy->GetMaxPower(POWER_MANA), enemy->GetCreateMana())};
}

// The controls under which a player can still press a tool
uint32 UnderOf(uint32 spellId)
{
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    if (!info)
        return 0;
    Rules::Press press;
    press.spell = spellId;
    press.silenced = info->PreventionType != SPELL_PREVENTION_TYPE_SILENCE;
    press.stunned = info->HasAttribute(SPELL_ATTR5_ALLOW_WHILE_STUNNED);
    press.fleeing = info->HasAttribute(SPELL_ATTR5_ALLOW_WHILE_FLEEING);
    press.confused = info->HasAttribute(SPELL_ATTR5_ALLOW_WHILE_CONFUSED);
    press.purges = info->HasAttribute(SPELL_ATTR1_IMMUNITY_PURGES_EFFECT);
    for (SpellEffectInfo const& effect : info->GetEffects())
        if (effect.ApplyAuraName == SPELL_AURA_MECHANIC_IMMUNITY)
            press.immuneKinds |= Rules::KindOfMechanic(effect.MiscValue);
        else if (effect.ApplyAuraName == SPELL_AURA_SCHOOL_IMMUNITY)
            press.immuneSchools |= effect.MiscValue & SPELL_SCHOOL_MASK_ALL;
    return Rules::UnderOf(press);
}

// The enemy players of the fight that are shown near the bot
std::vector<Player*> ShownEnemies(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    std::vector<Player*> enemies;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
    {
        Player* const enemy = PlayerOf(botAI->GetUnit(guid));
        if (enemy && enemy->IsAlive() && bot->IsWithinDistInMap(enemy, AROUND_YARDS) && Shown(bot, enemy))
            enemies.push_back(enemy);
    }
    return enemies;
}

// Whether it shows a buff that keeps one of the mechanics off
template <typename... Mechanic>
bool ShowsImmunity(Player const* enemy, Mechanic... mechanics)
{
    for (AuraEffect const* effect : enemy->GetAuraEffectsByType(SPELL_AURA_MECHANIC_IMMUNITY))
        if (!effect->GetBase()->IsPassive() && ((effect->GetMiscValue() == static_cast<int32>(mechanics)) || ...))
            return true;
    // a mask: every loss of control and movement
    for (AuraEffect const* effect : enemy->GetAuraEffectsByType(SPELL_AURA_MECHANIC_IMMUNITY_MASK))
        if (!effect->GetBase()->IsPassive())
            return true;
    return false;
}

constexpr uint32 FEAR_WARD = 6346;
constexpr uint32 CLOAK_OF_SHADOWS = 31224;
constexpr uint32 ANTI_MAGIC_SHELL = 48707;

bool StopsFear(Player const* enemy)
{
    return ShowsImmunity(enemy, MECHANIC_FEAR) || enemy->HasAura(FEAR_WARD) || enemy->HasAura(CLOAK_OF_SHADOWS) ||
           enemy->HasAura(ANTI_MAGIC_SHELL) || enemy->HasUnitState(UNIT_STATE_LOST_CONTROL);
}

bool ShowsBurst(Unit const* unit)
{
    for (Rules::ToolRow const& row : Rules::TOOLS)
        if (row.kinds & Rules::Burst)
            for (uint32 rank = row.spell; rank; rank = sSpellMgr->GetNextSpellInChain(rank))
                if (unit->HasAura(rank))
                    return true;
    return false;
}

// Whether a mate with a big damage buff has the enemy selected: its health falls faster than its mana could
bool MateBurstsOn(Player* bot, Player const* enemy)
{
    Group* const group = bot->GetGroup();
    if (!group)
        return false;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const mate = ref->GetSource();
        if (mate && mate != bot && ReachRule::InReach(bot, mate) && mate->GetTarget() == enemy->GetGUID() &&
            ShowsBurst(mate))
            return true;
    }
    return false;
}

Rules::Mover MoverOf(PlayerbotAI* botAI, Unit* target)
{
    Player* const bot = botAI->GetBot();
    Player* const player = PlayerOf(target);
    if (!player)
        return {};
    // the cheap answers first: most of the time one of them ends it
    Rules::Mover mover;
    mover.slowed = player->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED) || player->HasRootAura() ||
                   player->HasUnitState(UNIT_STATE_STUNNED);
    if (mover.slowed || !Shown(bot, player))
        return mover;
    mover.style = StyleOf(botAI, player);
    mover.onBot = player->GetTarget() == bot->GetGUID();
    mover.moving = player->isMoving();
    mover.sheds = Sheds(botAI, player);
    mover.yards = bot->GetExactDist(player);
    return mover;
}

bool Silenced(Player const* player) { return player->HasUnitFlag(UNIT_FLAG_SILENCED | UNIT_FLAG_PACIFIED); }

// What ends a stun and can be pressed in it
bool EndsStun(uint32 toolSpell)
{
    switch (toolSpell)
    {
        case MEDALLION:
        case 59752:  // Every Man for Himself
        case 45438:  // Ice Block
        case 642:    // Divine Shield
        case 1953:   // Blink
            return true;
        default:
            return false;
    }
}

// Whether the enemy may have a tool ready, by all the bot saw of it, also the uses that it has forgotten since: they
// tell what the enemy could do, for its habits, and not for a choice in the fight. `wanted` picks among the rows
template <class RowFn>
bool MayHaveReady(PlayerbotAI* botAI, Player const* enemy, uint32 nowMs, RowFn const& wanted)
{
    Rules::Record const* const record = RecordOf(botAI, enemy, nowMs);
    for (std::size_t i = 0; i < Rules::TOOLS.size(); ++i)
    {
        Rules::ToolRow const& row = Rules::TOOLS[i];
        if (!wanted(row) || !Rules::Fits(row, EnemyOf(enemy)))
            continue;
        if (row.has == Rules::Has::Chosen && (!record || !record->known.test(i)))
            continue;
        if (record && Rules::HeldBack(*record, static_cast<uint8>(i), true, nowMs).earliestMs)
            continue;
        Rules::Use const* const use = Rules::UseOf(record, static_cast<uint8>(i));
        if (!use || use->state == Rules::UseState::Reset || use->state == Rules::UseState::MayBeReset ||
            Rules::Since(use->atMs, nowMs) >= row.shortestS * Rules::MS)
            return true;
    }
    return false;
}

// An interrupt that locks a school and nothing else: what stops a cast by a stun or a silence is used for more
bool OnlyInterrupts(Rules::ToolRow const& row)
{
    return (row.kinds & Rules::Interrupt) && !(row.kinds & (Rules::Stun | Rules::Silence));
}

// What a cast that just went off tells of how its caster plays
void NoteHabits(Player* actor, Unit* target, uint8 tool, uint32 nowMs)
{
    uint32 const kinds = Rules::TOOLS[tool].kinds;
    uint32 const spell = Rules::TOOLS[tool].spell;
    bool const breaks = EndsStun(spell);
    // One that heals leaves no sight of the health it was pressed at; one on a mate says nothing of the caster's own
    bool const defends = (kinds & (Rules::Defence | Rules::Immunity)) && (!target || target == actor) &&
                         spell != LAY_ON_HANDS && spell != LAST_STAND;
    if (!breaks && !defends)
        return;
    ForSeerBots(actor, actor,
                [&](PlayerbotAI* botAI)
                {
                    Habits::Player& player = HabitsOf(botAI, actor, nowMs);
                    if (breaks)
                        Habits::NoteBreak(player, nowMs);
                    if (defends)
                        Habits::Note(player, Habit::DefendsEarly, actor->GetHealthPct() >= Habits::EARLY_HEALTH);
                });
}

// A bot's own cast ended: the enemies who had it as target, could reach it and may have had an interrupt let it through
void NoteLetThrough(PlayerbotAI* botAI, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    for (Player* const enemy : ShownEnemies(botAI))
    {
        if (enemy->GetTarget() != bot->GetGUID() || Helpless(enemy) || Silenced(enemy) ||
            enemy->HasUnitState(UNIT_STATE_CASTING))
            continue;
        float const reach = StyleOf(botAI, enemy) == Rules::Style::Melee ? STRIKE_YARDS : KICK_YARDS;
        if (bot->GetExactDist(enemy) <= reach && enemy->HasInArc(static_cast<float>(M_PI), bot) &&
            bot->IsWithinLOSInMap(enemy) && MayHaveReady(botAI, enemy, nowMs, OnlyInterrupts))
            Habits::Note(HabitsOf(botAI, enemy, nowMs), Habit::Interrupts, false);
    }
}

// At a bot's own casts, once a second: a melee enemy that has the bot as its target and cannot strike it comes after
// it, or does not
void WatchChase(PlayerbotAI* botAI, Player* enemy, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    if (enemy->GetTarget() != bot->GetGUID() || bot->GetExactDist(enemy) <= STRIKE_YARDS || Helpless(enemy) ||
        enemy->HasRootAura() || StyleOf(botAI, enemy) != Rules::Style::Melee)
        return;
    Habits::NoteChase(HabitsOf(botAI, enemy, nowMs), enemy->isMoving() && enemy->HasInArc(CHASE_ARC, bot), nowMs);
}

void WatchChasers(PlayerbotAI* botAI, uint32 nowMs)
{
    uint32& lastMs = StoreOf(botAI).chaseMs;
    if (getMSTimeDiff(lastMs, nowMs) < Habits::WATCH_EVERY_MS)
        return;
    lastMs = nowMs;
    for (Player* const enemy : ShownEnemies(botAI))
        WatchChase(botAI, enemy, nowMs);
}
}  // namespace

bool Shown(Player* bot, Unit* enemy)
{
    return bot && enemy && enemy->IsInWorld() && bot->IsWithinDistInMap(enemy, bot->GetVisibilityRange()) &&
           bot->CanSeeOrDetect(enemy);
}

void OnSpellGo(Player* caster, Spell const* spell)
{
    if (!caster || !spell || spell->IsTriggered() || !InPvpFight(caster, nullptr))
        return;
    uint8 const tool = ToolOf(spell->GetSpellInfo());
    uint32 const nowMs = getMSTime();
    if (!Hides(tool))
        return;

    PerfMonitorScope scope(PerfRow());
    ForSeers(caster, caster, nowMs, spell->GetSpellInfo()->Id,
             [&](PlayerbotAI* botAI, Rules::Record& record) { NoteTool(botAI, record, caster, tool, false, nowMs); });
}

void OnSpellCast(Spell const* spell, Unit* caster)
{
    if (!caster || !spell || spell->IsAutoRepeat())
        return;
    // A triggered cast is no choice of its caster, but a charge's interrupt locks by one
    SpellInfo const* const info = spell->GetSpellInfo();
    bool const interrupts = info->HasEffect(SPELL_EFFECT_INTERRUPT_CAST);
    if (spell->IsTriggered() && !interrupts)
        return;
    Player* const actor = ActorOf(caster);
    if (!actor || !actor->IsInMap(caster))
        return;
    Unit* const target = TargetOf(caster, spell);
    if (!InPvpFight(actor, target))
        return;

    uint32 const nowMs = getMSTime();
    if (interrupts)
        NoteLock(caster, target, info, nowMs);
    if (spell->IsTriggered())
        return;

    if (PlayerbotAI* const botAI = caster == actor ? GET_PLAYERBOT_AI(actor) : nullptr)
    {
        if (spell->GetCastTime() >= LONG_CAST_MS && info->PreventionType == SPELL_PREVENTION_TYPE_SILENCE &&
            (info->InterruptFlags & SPELL_INTERRUPT_FLAG_INTERRUPT))
            NoteLetThrough(botAI, nowMs);
        WatchChasers(botAI, nowMs);
    }

    uint8 const tool = ToolOf(info);
    if (tool != Rules::NO_TOOL && caster == actor)
        NoteHabits(actor, target, tool, nowMs);
    if (Hides(tool))
        return;  // noted before it hid its caster

    // A pet's cast is a tool of its owner; how the owner fights is learned from its own casts alone
    bool heals = false;
    bool damages = false;
    if (caster == actor)
    {
        ArenaInterrupt::SpellFacts const facts = InterruptSpellFactsOf(info);
        heals = facts.Heals && info->IsPositive();
        damages = facts.Damages && !info->IsPositive();
    }
    // The spells of a talent tree tell the rest of it
    uint8 const tree = caster == actor ? Rules::TreeOf(sSpellMgr->GetFirstSpellInChain(info->Id)) : 0;
    if (tool == Rules::NO_TOOL && !heals && !damages && !tree)
        return;
    if (tool == Rules::NO_TOOL && (heals || damages))
    {
        Clock& clock = *actor->CustomData.GetDefault<Clock>(CLOCK_KEY);
        uint32& lastMs = heals ? clock.healMs : clock.damageMs;
        if (getMSTimeDiff(lastMs, nowMs) < TEACH_EVERY_MS)
        {
            heals = damages = false;
            if (!tree)
                return;
        }
        else
            lastMs = nowMs;
    }

    uint64 const receiver = (target ? target : caster)->GetGUID().GetRawValue();
    PerfMonitorScope scope(PerfRow());
    ForSeers(caster, actor, nowMs, info->Id,
             [&](PlayerbotAI* botAI, Rules::Record& record)
             {
                 if (tool != Rules::NO_TOOL)
                 {
                     // The cast is done: what an area spell put on the bot is there
                     Player const* const bot = botAI->GetBot();
                     bool const hitsBot = target == bot || bot->HasAura(info->Id, caster->GetGUID());
                     NoteTool(botAI, record, actor, tool, hitsBot, nowMs);
                 }
                 if (tree)
                     record.tree = tree;
                 if (heals)
                     Rules::NoteHeal(record, info->GetSchoolMask(), receiver, nowMs);
                 if (damages)
                     Rules::NoteDamage(record, info->GetSchoolMask());
             });
}

void OnAuraShown(Player* wearer, Aura const* aura, bool ends)
{
    uint32 const spellId = aura->GetId();
    bool const shuts = Rules::ShutterOf(spellId) < Rules::SHUTTERS.size();
    if ((!shuts && !(ends && Rules::StartsAtEnd(spellId))) || !wearer->IsInWorld() || !InPvpFight(wearer, nullptr))
        return;
    uint32 const nowMs = getMSTime();
    uint32 const forMs = ends ? 0 : static_cast<uint32>(std::max(aura->GetDuration(), 0));
    PerfMonitorScope scope(PerfRow());
    ForSeers(wearer, wearer, nowMs, spellId,
             [&](PlayerbotAI* botAI, Rules::Record& record)
             {
                 if (!shuts)
                     Rules::NoteEnd(record, Rules::ToolOf(spellId), nowMs);
                 else if (ends || Notices(botAI, wearer, ShutToolOf(spellId), false, nowMs))
                     Rules::NoteShut(record, spellId, forMs, nowMs);
             });
}

void OnStun(Player* victim, Aura const* aura)
{
    // One that ends by damage tells nothing: nobody spends an answer on it, and its end is not seen here
    if (!aura->HasEffectType(SPELL_AURA_MOD_STUN) || aura->GetDuration() <= 0 ||
        (aura->GetSpellInfo()->AuraInterruptFlags & AURA_INTERRUPT_FLAG_TAKE_DAMAGE))
        return;
    Unit* const caster = aura->GetCaster();
    Player* const actor = ActorOf(caster);
    if (!actor || actor == victim || !victim->IsInMap(caster) || !victim->IsHostileTo(actor) ||
        !InPvpFight(actor, victim))
        return;
    uint32 const nowMs = getMSTime();
    uint32 const forMs = static_cast<uint32>(aura->GetDuration());
    ForSeerBots(victim, victim,
                [&](PlayerbotAI* botAI)
                {
                    // It has an answer, as far as the bot knows: one of its class or race, or the medallion, which
                    // any player may wear until it is seen spent
                    bool const answer = MayHaveReady(botAI, victim, nowMs,
                                                     [](Rules::ToolRow const& row) { return EndsStun(row.spell); });
                    Rules::Record const* const record = RecordOf(botAI, victim, nowMs);
                    bool const unseen = !record || !record->known.test(Rules::ToolOf(MEDALLION));
                    Habits::NoteStun(HabitsOf(botAI, victim, nowMs), forMs, answer || unseen, nowMs);
                });
}

void OnDeath(Player* dead)
{
    if (!dead->IsInWorld() || (!dead->InBattleground() && !dead->HasPlayerFlag(PLAYER_FLAGS_IN_PVP)))
        return;
    uint32 const nowMs = getMSTime();
    auto const defends = [](Rules::ToolRow const& row)
    { return (row.kinds & (Rules::Defence | Rules::Immunity)) != 0; };
    ForSeerBots(dead, dead,
                [&](PlayerbotAI* botAI)
                {
                    Habits::Player& player = HabitsOf(botAI, dead, nowMs);
                    if (Habits::Stunned(player, nowMs))
                        return;  // it had no choice at the end
                    // One pressed in this fight: it does not hold them, whatever else it had
                    bool pressed = false;
                    if (Rules::Record const* const record = RecordOf(botAI, dead, nowMs))
                        for (Rules::Use const& use : record->uses)
                            pressed = pressed || (use.tool != Rules::NO_TOOL && defends(Rules::TOOLS[use.tool]) &&
                                                  Rules::Since(use.atMs, nowMs) < THIS_FIGHT_MS);
                    if (pressed || MayHaveReady(botAI, dead, nowMs, defends))
                        Habits::Note(player, Habit::HoldsDefence, !pressed);
                });
}

Habits::Moments MomentsOf(PlayerbotAI* botAI, Unit* enemy, Habit habit)
{
    Player const* const player = PlayerOf(enemy);
    if (!player)
        return {};
    Store& store = StoreOf(botAI);
    // A stun nobody has asked about since it ran out
    for (Habits::Player& page : store.habits.players)
        if (page.guid == player->GetGUID().GetRawValue())
        {
            Habits::Settle(page, getMSTime());
            return page.habits[static_cast<std::size_t>(habit)];
        }
    return {};
}

Habits::Tendency TendencyOf(PlayerbotAI* botAI, Unit* enemy, Habit habit)
{
    Player const* const player = PlayerOf(enemy);
    return player ? Habits::TendencyOf(MomentsOf(botAI, enemy, habit), Habits::UsualPct(player->getClass(), habit))
                  : Habits::Tendency::AsAnybody;
}

Rules::Kinds KindsOf(PlayerbotAI* botAI, Unit* enemy)
{
    Player const* const player = PlayerOf(enemy);
    if (!player)
        return {};
    uint32 const nowMs = getMSTime();
    Store& store = StoreOf(botAI);
    if (store.kindsOf != player->GetGUID() || getMSTimeDiff(store.kindsMs, nowMs) >= KEEP_ANSWER_MS)
    {
        store.kinds = Rules::KindsOf(EnemyOf(player), RecordOf(botAI, player, nowMs), nowMs);
        store.kindsOf = player->GetGUID();
        store.kindsMs = nowMs;
    }
    return store.kinds;
}

Rules::Back BackOf(PlayerbotAI* botAI, Unit* enemy, uint32 kind)
{
    Player const* const player = PlayerOf(enemy);
    uint32 const nowMs = getMSTime();
    Rules::Record const* const record = player ? RecordOf(botAI, player, nowMs) : nullptr;
    return record ? Rules::BackOf(*record, kind, nowMs) : Rules::Back{};
}

Rules::Mind MindOf(PlayerbotAI* botAI)
{
    BotSkill const& skill = botAI->GetBotSkill();
    return Rules::MindOf(skill.Full() ? 0 : skill.GetAttribute(BotAttribute::Focus));
}

Rules::UnderMasks const& UnderMasks()
{
    static Rules::UnderMasks const masks = []
    {
        Rules::UnderMasks made{};
        for (std::size_t i = 0; i < made.size(); ++i)
            made[i] = UnderOf(Rules::TOOLS[i].spell);
        return made;
    }();
    return masks;
}

uint32 ImmuneTo(PlayerbotAI* botAI, Unit* enemy)
{
    if (!Shown(botAI->GetBot(), enemy))
        return 0;
    uint32 kinds = enemy->HasAura(FEAR_WARD) ? Rules::Fear : 0;
    for (AuraEffect const* effect : enemy->GetAuraEffectsByType(SPELL_AURA_MECHANIC_IMMUNITY))
        if (!effect->GetBase()->IsPassive())
            kinds |= Rules::KindOfMechanic(effect->GetMiscValue());
    // a mask: every loss of control and movement
    for (AuraEffect const* effect : enemy->GetAuraEffectsByType(SPELL_AURA_MECHANIC_IMMUNITY_MASK))
        if (!effect->GetBase()->IsPassive())
            kinds |= Rules::LOSS_OF_CONTROL | Rules::Root | Rules::Snare;
    // Ice Block keeps off the schools by two effects
    uint32 schools = 0;
    for (AuraEffect const* effect : enemy->GetAuraEffectsByType(SPELL_AURA_SCHOOL_IMMUNITY))
        if (!effect->GetBase()->IsPassive())
            schools |= effect->GetMiscValue() & SPELL_SCHOOL_MASK_ALL;
    if (schools == SPELL_SCHOOL_MASK_ALL)
        kinds |=
            Rules::LOSS_OF_CONTROL | Rules::Silence | Rules::Interrupt | Rules::Root | Rules::Snare | Rules::Disarm;
    else if ((schools & SPELL_SCHOOL_MASK_MAGIC) == SPELL_SCHOOL_MASK_MAGIC || enemy->HasAura(CLOAK_OF_SHADOWS) ||
             enemy->HasAura(ANTI_MAGIC_SHELL))
        kinds |= Rules::Fear;  // those of players are spells
    return kinds;
}

Rules::Foresight Foresee(PlayerbotAI* botAI, Unit* enemy, Rules::Ask const& ask)
{
    Player* const player = PlayerOf(enemy);
    if (!player)
        return {};
    uint32 const nowMs = getMSTime();
    BotSkill const& skill = botAI->GetBotSkill();
    uint64 const occasion = player->GetGUID().GetRawValue();
    Rules::Expects const expects{skill.Uses(EXPECTS_MEDALLION, occasion), skill.Uses(EXPECTS_TALENTS, occasion)};
    return Rules::Foresee(EnemyOf(player), LookOf(botAI->GetBot(), player), RecordOf(botAI, player, nowMs), ask,
                          UnderMasks(), expects, nowMs);
}

Rules::Style StyleOf(PlayerbotAI* botAI, Unit* enemy)
{
    Player* const player = PlayerOf(enemy);
    if (!player)
        return Rules::Style::Unknown;
    return Rules::StyleOf(EnemyOf(player), LookOf(botAI->GetBot(), player), RecordOf(botAI, player, getMSTime()));
}

uint8 HurtsOf(PlayerbotAI* botAI, Unit* enemy)
{
    Player* const player = PlayerOf(enemy);
    if (!player)
        return 0;
    return Rules::HurtsOf(EnemyOf(player), LookOf(botAI->GetBot(), player), RecordOf(botAI, player, getMSTime()));
}

ShownBurst& BurstOn(PlayerbotAI* botAI)
{
    uint32 const nowMs = getMSTime();
    Store& store = StoreOf(botAI);
    if (store.burstKnown && getMSTimeDiff(store.burstMs, nowMs) < KEEP_ANSWER_MS)
        return store.burst;

    Player* const bot = botAI->GetBot();
    ShownBurst latest;
    for (Player* const enemy : ShownEnemies(botAI))
    {
        if (enemy->GetTarget() != bot->GetGUID())
            continue;
        Rules::Record const* const record = RecordOf(botAI, enemy, nowMs);
        Rules::Use const* const use = Rules::BurstWithin(record, nowMs, BURST_SHOWN_MS);
        if (!use || (latest.enemy && Rules::Since(use->atMs, nowMs) >= Rules::Since(latest.atMs, nowMs)))
            continue;
        latest = {enemy->GetGUID(), use->atMs, Rules::HurtsOf(EnemyOf(enemy), LookOf(bot, enemy), record), 0};
    }
    if (latest.enemy == store.burst.enemy && latest.atMs == store.burst.atMs)
        latest.answeredBy = store.burst.answeredBy;
    store.burst = latest;
    store.burstMs = nowMs;
    store.burstKnown = true;
    return store.burst;
}

bool KickedWithin(PlayerbotAI* botAI, Player const* enemy, uint32 windowMs)
{
    uint32 const nowMs = getMSTime();
    return enemy && Rules::KickedWithin(RecordOf(botAI, enemy, nowMs), nowMs, windowMs);
}

uint8 LockedSchools(PlayerbotAI* botAI, Unit* enemy)
{
    Player const* const player = PlayerOf(enemy);
    uint32 const nowMs = getMSTime();
    Rules::Record const* const record = player ? RecordOf(botAI, player, nowMs) : nullptr;
    return record ? Rules::LockedSchools(*record, nowMs) : 0;
}

uint32 OwnLockMs(Player const* bot, uint8 schools)
{
    Clock const* const clock = schools ? bot->CustomData.Get<Clock>(CLOCK_KEY) : nullptr;
    if (!clock)
        return 0;
    // The core's answer goes first: a lock a talent shortened, or one that was taken off, is over before its clock
    for (uint32 i = SPELL_SCHOOL_NORMAL; i < MAX_SPELL_SCHOOL; ++i)
        if ((schools & (1 << i)) && !bot->GetSpellHistory()->IsSchoolLocked(static_cast<SpellSchoolMask>(1 << i)))
            return 0;
    return clock->locks.LeftOfAll(schools, getMSTime());
}

Heals HealsSeen(PlayerbotAI* botAI, Unit* enemy)
{
    Player const* const player = PlayerOf(enemy);
    uint32 const nowMs = getMSTime();
    Rules::Record const* const record = player ? RecordOf(botAI, player, nowMs) : nullptr;
    if (!record || !record->healReceiver)
        return {};
    return Heals{record->healedFriend, true, Rules::Since(record->healMs, nowMs), ObjectGuid(record->healReceiver)};
}

Cast RunningCast(PlayerbotAI* botAI, Unit* enemy)
{
    InterruptBar bar;
    if (!Shown(botAI->GetBot(), enemy) || !ReadInterruptBar(enemy, bar))
        return {};
    return Cast{bar.Info, bar.CastMs, bar.ElapsedMs, bar.Cast->m_targets.GetUnitTargetGUID()};
}

bool TurnsAway(PlayerbotAI* botAI, Unit* enemy, SpellInfo const* info)
{
    constexpr uint32 ANTI_MAGIC_SHELL = 48707;

    Player* const bot = botAI->GetBot();
    Player* const player = PlayerOf(enemy);
    bool const magic = info && info->DmgClass == SPELL_DAMAGE_CLASS_MAGIC;
    if (!player || (!magic && (!info || info->DmgClass != SPELL_DAMAGE_CLASS_RANGED)) || info->IsPositive() ||
        info->HasAttribute(SPELL_ATTR0_NO_IMMUNITIES) || bot->IsFriendlyTo(player) || !Shown(bot, player))
        return false;

    // The reaction is drawn by the second the shield went up, so that every check gets the same one
    auto const seen = [&](Aura const* aura)
    {
        if (!aura || aura->IsPassive() || aura->GetMaxDuration() <= 0)
            return false;
        BotSkill& skill = botAI->GetBotSkill();
        uint32 const ageMs = static_cast<uint32>(std::max(aura->GetMaxDuration() - aura->GetDuration(), 0));
        return skill.Full() || ageMs >= skill.Reactions().DrawMs(
                                            {SkillReaction::Kind::Aura, player->GetGUID().GetRawValue(),
                                             aura->GetSpellInfo()->Id, static_cast<uint32>(aura->GetApplyTime()), 0});
    };
    uint32 const schools = info->GetSchoolMask();
    auto const shows = [&](AuraType type, bool bySchool, int32 sign)
    {
        for (AuraEffect const* effect : player->GetAuraEffectsByType(type))
            if (sign * effect->GetAmount() >= Rules::SHIELD_SHARE_PCT &&
                (!bySchool || (static_cast<uint32>(effect->GetMiscValue()) & schools)) && seen(effect->GetBase()))
                return true;
        return false;
    };

    uint8 shields = 0;
    if (shows(SPELL_AURA_DEFLECT_SPELLS, false, 1))
        shields |= Rules::Deflects;
    if (magic)
    {
        if (shows(SPELL_AURA_REFLECT_SPELLS, false, 1) || shows(SPELL_AURA_REFLECT_SPELLS_SCHOOL, true, 1))
            shields |= Rules::Reflects;
        if (shows(SPELL_AURA_MOD_ATTACKER_SPELL_HIT_CHANCE, true, -1))
            shields |= Rules::Repels;
        if (seen(player->GetAura(ANTI_MAGIC_SHELL)))
            shields |= Rules::Soaks;
    }
    if (!shields)
        return false;
    bool const behind = !player->HasInArc(static_cast<float>(M_PI), bot) || player->HasUnitState(UNIT_STATE_STUNNED);
    // as Spell::m_canReflect
    bool const straight = info->IsAffectingArea() || info->HasAttribute(SPELL_ATTR0_IS_ABILITY) ||
                          info->HasAttribute(SPELL_ATTR1_NO_REFLECTION);
    bool const sure = info->HasAttribute(SPELL_ATTR3_ALWAYS_HIT) || info->HasAttribute(SPELL_ATTR7_NO_ATTACK_MISS);
    bool const strips = info->HasEffect(SPELL_EFFECT_DISPEL) || info->HasEffect(SPELL_EFFECT_STEAL_BENEFICIAL_BUFF) ||
                        info->HasEffect(SPELL_EFFECT_INTERRUPT_CAST);
    return Rules::TurnsAway(shields, {magic, straight, behind, sure, strips});
}

bool Sheds(PlayerbotAI* botAI, Unit* enemy)
{
    Player* const player = PlayerOf(enemy);
    if (!player || !Shown(botAI->GetBot(), player))
        return false;
    Rules::Form const form = FormOf(player);
    if (player->getClass() == CLASS_DRUID && (form == Rules::Form::Animal || form == Rules::Form::Travel))
        return true;
    return ShowsImmunity(player, MECHANIC_SNARE, MECHANIC_ROOT);
}

Crowd Around(PlayerbotAI* botAI)
{
    if (botAI->GetTacticContext() == TacticContext::Pve)
        return {};
    uint32 const nowMs = getMSTime();
    Store& store = StoreOf(botAI);
    if (store.aroundKnown && getMSTimeDiff(store.aroundMs, nowMs) < KEEP_ANSWER_MS)
        return store.around;

    Player* const bot = botAI->GetBot();
    Crowd crowd;
    std::vector<Player*> const shown = ShownEnemies(botAI);
    for (Player* const enemy : shown)
    {
        Rules::Record const* const record = RecordOf(botAI, enemy, nowMs);
        Rules::Kinds const kinds = Rules::KindsOf(EnemyOf(enemy), record, nowMs);
        Rules::Style const style = Rules::StyleOf(EnemyOf(enemy), LookOf(bot, enemy), record);
        crowd.may |= kinds.may;
        crowd.ready |= kinds.ready;
        crowd.healers = crowd.healers || style == Rules::Style::Healer;
        crowd.casters = crowd.casters || style == Rules::Style::Healer || style == Rules::Style::Ranged;
        // an area around the caster adds no combat reach for a player
        if (enemy->GetTarget() == bot->GetGUID() && bot->GetExactDist(enemy) <= ON_ME_YARDS && !StopsFear(enemy))
            crowd.fearableOnMe |= Rules::StyleBit(style);
    }
    for (Rules::Record const& record : store.memory.records)
        if (record.enemy.guid && Rules::Since(record.seenMs, nowMs) < AROUND_SEEN_MS)
        {
            Rules::Kinds const kinds = Rules::KindsOf(record.enemy, &record, nowMs);
            crowd.may |= kinds.may;
            crowd.ready |= kinds.ready;
            // a shown one was judged by its look above
            bool const judged = std::any_of(shown.begin(), shown.end(), [&record](Player const* enemy)
                                            { return enemy->GetGUID().GetRawValue() == record.enemy.guid; });
            crowd.healers = crowd.healers ||
                            (!judged && Rules::StyleOf(record.enemy, Rules::Look{}, &record) == Rules::Style::Healer);
        }
    store.aroundKnown = true;
    store.aroundMs = nowMs;
    store.around = crowd;
    return crowd;
}

bool HealerMet(PlayerbotAI* botAI)
{
    if (Around(botAI).healers)
        return true;
    Rules::Memory const& memory = StoreOf(botAI).memory;
    return std::any_of(
        memory.records.begin(), memory.records.end(), [](Rules::Record const& record)
        { return record.enemy.guid && Rules::StyleOf(record.enemy, Rules::Look{}, &record) == Rules::Style::Healer; });
}

bool ToSnare(PlayerbotAI* botAI, Unit* target) { return Rules::ToSnare(MoverOf(botAI, target)); }

bool ToCatch(PlayerbotAI* botAI, Unit* target) { return Rules::ToCatch(MoverOf(botAI, target)); }

bool ToDrain(PlayerbotAI* botAI, Unit* target)
{
    Player* const player = PlayerOf(target);
    return player && Shown(botAI->GetBot(), player) &&
           Rules::ToDrain(StyleOf(botAI, player), player->GetHealthPct(), player->GetPowerPct(POWER_MANA)) &&
           !MateBurstsOn(botAI->GetBot(), player);
}

bool ToWeaken(PlayerbotAI* botAI, Unit* target)
{
    Player* const player = PlayerOf(target);
    return player && Shown(botAI->GetBot(), player) &&
           Rules::ToWeaken(Around(botAI).healers, player->GetMaxNegativeAuraModifier(SPELL_AURA_MOD_HEALING_PCT));
}

bool LivesByCasts(PlayerbotAI* botAI, Unit* target)
{
    Player* const player = PlayerOf(target);
    return player && player->GetHealthPct() >= Rules::KILL_HEALTH &&
           Rules::LivesByCasts(StyleOf(botAI, player), HurtsOf(botAI, player)) &&
           !MateBurstsOn(botAI->GetBot(), player);
}

bool FearReaches(PlayerbotAI* botAI, uint32 spellId)
{
    if (botAI->GetTacticContext() == TacticContext::Pve)
        return true;
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!info || !info->Effects[EFFECT_0].HasRadius())
        return false;
    Player* const bot = botAI->GetBot();
    float const yards = info->Effects[EFFECT_0].CalcRadius(bot);
    std::vector<Player*> const enemies = ShownEnemies(botAI);
    if (std::any_of(enemies.begin(), enemies.end(), [bot, yards](Player const* enemy)
                    { return bot->GetExactDist(enemy) <= yards && !StopsFear(enemy); }))
        return true;
    // A creature on the bot counts where players fight too; a player's pet alone is not worth the fear
    Unit::AttackerSet const& attackers = bot->getAttackers();
    return std::any_of(
        attackers.begin(), attackers.end(), [bot, yards](Unit const* attacker)
        { return !attacker->GetCharmerOrOwnerPlayerOrPlayerItself() && bot->GetExactDist(attacker) <= yards; });
}

bool CastToGround(PlayerbotAI* botAI)
{
    if (!Around(botAI).casters)
        return false;
    Player* const bot = botAI->GetBot();
    for (Player* const enemy : ShownEnemies(botAI))
    {
        Cast const cast = RunningCast(botAI, enemy);
        if (!cast.info || cast.info->IsChanneled() || cast.info->IsPositive() || cast.info->IsAffectingArea() ||
            cast.info->DmgClass != SPELL_DAMAGE_CLASS_MAGIC || cast.info->HasAttribute(SPELL_ATTR1_NO_REDIRECTION) ||
            cast.castMs < cast.elapsedMs + STANDS_AFTER_MS)
            continue;
        if (std::ranges::none_of(cast.info->Effects,
                                 [](SpellEffectInfo const& effect) {
                                     return DispelRules::IsControl(effect.ApplyAuraName) ||
                                            effect.ApplyAuraName == SPELL_AURA_MOD_PACIFY_SILENCE;
                                 }))
            continue;
        Player* const victim = ObjectAccessor::GetPlayer(*bot, cast.target);
        if (victim && (victim == bot || bot->IsInSameGroupWith(victim)) && bot->IsWithinDistInMap(victim, TOTEM_YARDS))
            return true;
    }
    return false;
}
}  // namespace EnemyPicture
