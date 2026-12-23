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
#include "CellImpl.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "ItemTemplate.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

namespace EnemyPicture
{
namespace Rules = EnemyPictureRules;

namespace
{
constexpr float SEEN_YARDS = 60.0f;
constexpr uint32 TEACH_EVERY_MS = 1000;
constexpr uint32 KEEP_ANSWER_MS = 250;
constexpr float AROUND_YARDS = 40.0f;
constexpr uint32 AROUND_SEEN_MS = 10000;
constexpr float ON_ME_YARDS = 8.0f;      // the reach of the shorter of the fears around the caster
constexpr float TOTEM_YARDS = 30.0f;     // a totem's own reach
constexpr uint32 STANDS_AFTER_MS = 300;  // [E] the totem's press until it stands
constexpr char const* CLOCK_KEY = "EnemyPicture";

// On the enemy itself, for all who watch it: when a cast that only teaches how it fights was last noted, and the lock
// that runs, so that an interrupt that stopped nothing is not taken for a new one
struct Clock : public DataMap::Base
{
    uint32 damageMs = 0;
    uint32 healMs = 0;
    uint8 lockedSchools = 0;
    uint32 lockMs = 0;
    uint32 lockForMs = 0;
};

Rules::Enemy EnemyOf(Player const* enemy)
{
    return Rules::Enemy{enemy->GetGUID().GetRawValue(), enemy->getClass(), enemy->getRace(), enemy->GetLevel()};
}

Place PlaceOf(Player const* bot)
{
    Battleground const* const match = bot->GetBattleground();
    return Place{bot->GetMapId(), bot->GetInstanceId(), !match || match->GetStatus() == STATUS_IN_PROGRESS};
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
        *store = Store{};
        store->place = place;
    }
    return *store;
}

Rules::Record const* RecordOf(PlayerbotAI* botAI, Player const* enemy, uint32 nowMs)
{
    return Rules::Find(StoreOf(botAI).memory, enemy->GetGUID().GetRawValue(), nowMs);
}

Rules::Record& Note(PlayerbotAI* botAI, Player const* enemy, uint32 nowMs)
{
    Store& store = StoreOf(botAI);
    store.kindsOf.Clear();  // the kept answers are out of date
    store.aroundKnown = false;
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

// Calls note(record) for every hostile bot near `seen` that the server shows it to. Only bots found by the visit are
// written, all of them on this map thread
template <class NoteFn>
void ForSeers(Unit* seen, Player* enemy, uint32 nowMs, uint32 spellId, NoteFn const& note)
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
        if (!botAI || !Shown(seer, seen))
            continue;
        note(Note(botAI, enemy, nowMs));
        LOG_DEBUG("playerbots.picture", "Picture: {} saw {} of {} ({}) at {} ms", seer->GetName(), spellId,
                  enemy->GetName(), seen->IsPlayer() ? "itself" : "its pet", nowMs);
    }
}

// One perf row for the notes; the filters before them are too cheap to time
PerformanceData* PerfRow()
{
    return PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "EnemyPicture::Note") : nullptr;
}

bool Hides(uint8 tool) { return tool != Rules::NO_TOOL && (Rules::TOOLS[tool].kinds & Rules::Stealth); }

uint8 ToolOf(SpellInfo const* info) { return Rules::ToolOf(sSpellMgr->GetFirstSpellInChain(info->Id)); }

// An interrupt that went off: the schools it locked on a player, noted by that player's enemies. The combat log names
// the interrupted spell to everybody near, so the lock is no secret
void NoteLock(Unit* caster, Unit* target, SpellInfo const* info, uint32 nowMs)
{
    Player* const locked = PlayerOf(target);
    if (!locked || !locked->IsInMap(caster) || info->GetDuration() <= 0)
        return;

    Clock& clock = *locked->CustomData.GetDefault<Clock>(CLOCK_KEY);
    uint8 const known = getMSTimeDiff(clock.lockMs, nowMs) < clock.lockForMs ? clock.lockedSchools : 0;
    uint8 schools = 0;
    for (uint32 i = SPELL_SCHOOL_HOLY; i < MAX_SPELL_SCHOOL; ++i)
        if (!(known & (1 << i)) && locked->GetSpellHistory()->IsSchoolLocked(static_cast<SpellSchoolMask>(1 << i)))
            schools |= 1 << i;
    if (!schools)
        return;

    uint32 const forMs = static_cast<uint32>(info->GetDuration());
    clock.lockedSchools = schools;
    clock.lockMs = nowMs;
    clock.lockForMs = forMs;
    PerfMonitorScope scope(PerfRow());
    ForSeers(locked, locked, nowMs, info->Id,
             [&](Rules::Record& record) { Rules::NoteLock(record, schools, forMs, nowMs); });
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
    return Shown(bot, enemy) ? Rules::Look{FormOf(enemy), WeaponOf(enemy)} : Rules::Look{};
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
        if (mate && mate != bot && mate->IsInWorld() && mate->IsInMap(bot) && mate->GetTarget() == enemy->GetGUID() &&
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
    if (!Hides(tool))
        return;

    uint32 const nowMs = getMSTime();
    PerfMonitorScope scope(PerfRow());
    ForSeers(caster, caster, nowMs, spell->GetSpellInfo()->Id,
             [&](Rules::Record& record) { Rules::NoteTool(record, tool, nowMs); });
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

    uint8 const tool = ToolOf(info);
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
    if (tool == Rules::NO_TOOL)
    {
        if (!heals && !damages)
            return;
        Clock& clock = *actor->CustomData.GetDefault<Clock>(CLOCK_KEY);
        uint32& lastMs = heals ? clock.healMs : clock.damageMs;
        if (getMSTimeDiff(lastMs, nowMs) < TEACH_EVERY_MS)
            return;
        lastMs = nowMs;
    }

    uint64 const receiver = (target ? target : caster)->GetGUID().GetRawValue();
    PerfMonitorScope scope(PerfRow());
    ForSeers(caster, actor, nowMs, info->Id,
             [&](Rules::Record& record)
             {
                 if (tool != Rules::NO_TOOL)
                     Rules::NoteTool(record, tool, nowMs);
                 if (heals)
                     Rules::NoteHeal(record, info->GetSchoolMask(), receiver, nowMs);
                 if (damages)
                     Rules::NoteDamage(record, info->GetSchoolMask());
             });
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

uint8 LockedSchools(PlayerbotAI* botAI, Unit* enemy)
{
    Player const* const player = PlayerOf(enemy);
    uint32 const nowMs = getMSTime();
    Rules::Record const* const record = player ? RecordOf(botAI, player, nowMs) : nullptr;
    return record ? Rules::LockedSchools(*record, nowMs) : 0;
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

bool ShownBurst(PlayerbotAI* botAI, Unit* enemy) { return Shown(botAI->GetBot(), enemy) && ShowsBurst(enemy); }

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
    for (Player* const enemy : ShownEnemies(botAI))
    {
        Rules::Record const* const record = RecordOf(botAI, enemy, nowMs);
        Rules::Kinds const kinds = Rules::KindsOf(EnemyOf(enemy), record, nowMs);
        Rules::Style const style = Rules::StyleOf(EnemyOf(enemy), LookOf(bot, enemy), record);
        crowd.may |= kinds.may;
        crowd.ready |= kinds.ready;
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
        }
    store.aroundKnown = true;
    store.aroundMs = nowMs;
    store.around = crowd;
    return crowd;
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
        Player* const victim = ObjectAccessor::GetPlayer(*bot, cast.target);
        if (victim && (victim == bot || bot->IsInSameGroupWith(victim)) && bot->IsWithinDistInMap(victim, TOTEM_YARDS))
            return true;
    }
    return false;
}
}  // namespace EnemyPicture
