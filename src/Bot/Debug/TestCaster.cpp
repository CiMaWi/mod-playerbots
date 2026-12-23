/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TestCaster.h"

#include <algorithm>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Chat.h"
#include "Creature.h"
#include "Log.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TemporarySummon.h"
#include "Timer.h"

namespace
{
constexpr uint32 CREATURE_LIFE_MS = 20 * MINUTE * IN_MILLISECONDS;
constexpr uint32 CREATURE_HEALTH = 50000000;
constexpr uint32 CREATURE_FACTION = 14;  // hostile to every player
constexpr float CREATURE_YARDS = 4.0f;
constexpr uint32 AURA_WAIT_MS = 3000;  // a missile's flight
constexpr uint32 END_SLACK_MS = 150;   // a cast that ends this short of its time ran out
constexpr uint32 MAX_CASTS = 1000;
constexpr uint32 MISSING_MS = 60 * IN_MILLISECONDS;  // a caster or target gone this long ends the order

struct Order
{
    uint32 creature = 0;  // the entry that casts; 0 the bot
    ObjectGuid target;
    uint32 spell = 0;
    uint32 breakMs = 0;
    uint32 againMs = 0;
    uint32 left = 0;
    // The step
    uint32 nextMs = 0;
    uint32 startMs = 0;
    uint32 castMs = 0;
    uint32 missingSinceMs = 0;
    bool casting = false;
};

struct Hit
{
    uint32 percent = 0;
    ObjectGuid enemy;
};

struct Watch
{
    ObjectGuid unit;
    ObjectGuid caster;
    uint32 spell = 0;
    uint32 sinceMs = 0;
    int32 leftMs = 0;
    bool on = false;
};

// A bot's orders. The posts are guarded by the lock, the rest is its map thread's alone
struct Bench
{
    std::vector<Order> newOrders;
    std::vector<Hit> newHits;
    bool stop = false;

    std::vector<Order> orders;
    std::vector<Watch> watches;
    std::unordered_map<uint32, ObjectGuid> creatures;
};

std::mutex benchesLock;
std::unordered_map<ObjectGuid, std::shared_ptr<Bench>> benches;

std::shared_ptr<Bench> BenchOf(ObjectGuid bot)
{
    std::shared_ptr<Bench>& bench = benches[bot];
    if (!bench)
        bench = std::make_shared<Bench>();

    return bench;
}

Unit* CreatureOf(Bench& bench, Player* bot, uint32 entry)
{
    ObjectGuid& guid = bench.creatures[entry];
    if (Unit* const known = guid ? ObjectAccessor::GetUnit(*bot, guid) : nullptr)
        return known;

    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    bot->GetNearPoint(bot, x, y, z, bot->GetObjectSize(), CREATURE_YARDS, bot->GetOrientation());
    TempSummon* const creature = bot->SummonCreature(entry, x, y, z, bot->GetOrientation() + static_cast<float>(M_PI),
                                                     TEMPSUMMON_TIMED_DESPAWN, CREATURE_LIFE_MS);
    if (!creature)
        return nullptr;

    creature->SetReactState(REACT_PASSIVE);
    creature->SetFaction(CREATURE_FACTION);
    creature->SetLevel(bot->GetLevel());
    creature->SetMaxHealth(CREATURE_HEALTH);
    creature->SetHealth(CREATURE_HEALTH);
    creature->GetMotionMaster()->Clear();
    creature->GetMotionMaster()->MoveIdle();
    creature->SetControlled(true, UNIT_STATE_ROOT);
    guid = creature->GetGUID();
    return creature;
}

bool Runs(Unit const* caster, uint32 spellId)
{
    for (CurrentSpellTypes const type : {CURRENT_GENERIC_SPELL, CURRENT_CHANNELED_SPELL})
        if (Spell const* const spell = caster->GetCurrentSpell(type); spell && spell->GetSpellInfo()->Id == spellId)
            return true;

    return false;
}

// False once the order is over
bool StepCast(Bench& bench, Player* bot, Order& order, uint32 nowMs)
{
    Unit* caster = bot;
    if (order.creature)
        caster = CreatureOf(bench, bot, order.creature);

    Unit* target = nullptr;
    if (caster && order.target)
        target = ObjectAccessor::GetUnit(*bot, order.target);
    else if (caster)
        target = order.creature ? bot : ObjectAccessor::GetUnit(*bot, bot->GetTarget());

    if (!caster || !caster->IsAlive() || !target || !target->IsInWorld())
    {
        // Not there yet (a teleport, a group on its way), or for good
        order.casting = false;
        if (!order.missingSinceMs)
            order.missingSinceMs = std::max<uint32>(1, nowMs);

        if (nowMs - order.missingSinceMs < MISSING_MS)
            return true;

        LOG_INFO("playerbots", "TESTCAST {} spell {} over: no {}", bot->GetName(), order.spell,
                 caster && caster->IsAlive() ? "target" : "caster");
        return false;
    }

    order.missingSinceMs = 0;
    uint64 const casterGuid = caster->GetGUID().GetRawValue();
    if (order.casting)
    {
        uint32 const ranMs = nowMs - order.startMs;
        bool const breaks = order.breakMs && ranMs >= order.breakMs;
        if (Runs(caster, order.spell))
        {
            if (!breaks)
                return true;

            caster->InterruptNonMeleeSpells(false, order.spell);
        }

        bool const done = !breaks && ranMs + END_SLACK_MS >= order.castMs;
        LOG_INFO("playerbots", "TESTCAST gone caster {} target {} spell {} why {} after {} at {}", casterGuid,
                 target->GetGUID().GetRawValue(), order.spell, breaks ? "break" : (done ? "done" : "stopped"), ranMs,
                 nowMs);
        // One still running is watched on: the cast refreshes it
        bool const watched = std::any_of(bench.watches.begin(), bench.watches.end(), [&](Watch const& watch)
                                         { return watch.unit == target->GetGUID() && watch.spell == order.spell; });
        if (done && !watched)
            bench.watches.push_back({target->GetGUID(), caster->GetGUID(), order.spell, nowMs, 0, false});

        order.casting = false;
        order.nextMs = nowMs + order.againMs;
        if (--order.left == 0)
            return false;
    }

    if (order.nextMs && static_cast<int32>(nowMs - order.nextMs) < 0)
        return true;

    SpellInfo const* const info = sSpellMgr->GetSpellInfo(order.spell);
    if (order.creature)
    {
        caster->SetInCombatWith(target);
        target->SetInCombatWith(caster);
    }
    else if (caster->isMoving())
        caster->StopMoving();

    if (caster != target)
        caster->SetFacingToObject(target);

    constexpr TriggerCastFlags Flags = TriggerCastFlags(
        TRIGGERED_IGNORE_GCD | TRIGGERED_IGNORE_SPELL_AND_CATEGORY_CD | TRIGGERED_IGNORE_POWER_AND_REAGENT_COST |
        TRIGGERED_IGNORE_SHAPESHIFT | TRIGGERED_IGNORE_CASTER_AURASTATE | TRIGGERED_IGNORE_EQUIPPED_ITEM_REQUIREMENT);
    SpellCastResult const result = caster->CastSpell(target, info, Flags);
    if (result != SPELL_CAST_OK)
    {
        // Out of sight, silenced, another cast: again in a while
        LOG_INFO("playerbots", "TESTCAST refused caster {} spell {} result {} at {}", casterGuid, order.spell,
                 static_cast<uint32>(result), nowMs);
        order.nextMs = nowMs + std::max<uint32>(order.againMs, 500);
        return --order.left != 0;
    }

    Spell const* const spell = caster->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    order.startMs = nowMs;
    order.castMs = spell && spell->GetSpellInfo()->Id == order.spell
                       ? static_cast<uint32>(std::max(0, spell->GetCastTime()))
                       : (info->IsChanneled() ? static_cast<uint32>(std::max(0, info->GetDuration())) : 0);
    order.casting = true;
    LOG_INFO("playerbots", "TESTCAST start caster {} target {} spell {} cast {} at {}", casterGuid,
             target->GetGUID().GetRawValue(), order.spell, order.castMs, nowMs);
    return true;
}

// False once there is nothing more to see
bool StepWatch(Player* bot, Watch& watch, uint32 nowMs)
{
    Unit* const unit = ObjectAccessor::GetUnit(*bot, watch.unit);
    Aura const* const aura = unit ? unit->GetAura(watch.spell, watch.caster) : nullptr;
    if (!watch.on)
    {
        if (!aura)
            return nowMs - watch.sinceMs < AURA_WAIT_MS;

        watch.on = true;
        LOG_INFO("playerbots", "TESTCAST aura target {} spell {} on at {}", watch.unit.GetRawValue(), watch.spell,
                 nowMs);
    }

    if (aura)
    {
        watch.leftMs = aura->GetDuration();
        return true;
    }

    LOG_INFO("playerbots", "TESTCAST aura target {} spell {} off left {} at {}", watch.unit.GetRawValue(), watch.spell,
             watch.leftMs, nowMs);
    return false;
}

void Hurt(Bench& bench, Player* bot, Hit const& hit, uint32 nowMs)
{
    Unit* enemy = hit.enemy ? ObjectAccessor::GetUnit(*bot, hit.enemy) : nullptr;
    if (!hit.enemy)
    {
        for (auto const& [entry, guid] : bench.creatures)
            if (!enemy)
                enemy = ObjectAccessor::GetUnit(*bot, guid);

        if (!enemy && !bot->getAttackers().empty())
            enemy = *bot->getAttackers().begin();
    }

    if (!enemy || !bot->IsAlive())
    {
        LOG_INFO("playerbots", "TESTCAST hurt {} refused: no enemy", bot->GetName());
        return;
    }

    uint32 const amount = std::min<uint32>(CalculatePct(bot->GetMaxHealth(), hit.percent), bot->GetHealth() - 1);
    Unit::DealDamage(enemy, bot, amount);
    LOG_INFO("playerbots", "TESTCAST hurt {} by {} amount {} health {:.0f} at {}", bot->GetGUID().GetRawValue(),
             enemy->GetGUID().GetRawValue(), amount, bot->GetHealthPct(), nowMs);
}

Player* FindBot(ChatHandler* handler, std::string const& name)
{
    Player* const bot = ObjectAccessor::FindPlayerByName(name, true);
    if (bot && GET_PLAYERBOT_AI(bot))
        return bot;

    handler->SendErrorMessage("TESTCAST: '{}' is not an online bot", name);
    return nullptr;
}

// The named player's guid, empty for "-"; false when nobody has the name
bool FindUnit(ChatHandler* handler, std::string const& name, ObjectGuid& guid)
{
    if (name.empty() || name == "-")
        return true;

    Player const* const player = ObjectAccessor::FindPlayerByName(name, true);
    if (!player)
    {
        handler->SendErrorMessage("TESTCAST: no player '{}' online", name);
        return false;
    }

    guid = player->GetGUID();
    return true;
}
}  // namespace

namespace TestCaster
{
bool HandleCastCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string name;
    std::string spellWord;
    std::string targetName;
    in >> name >> spellWord;
    Order order;
    size_t const slash = name.find('/');
    if (slash != std::string::npos)
    {
        order.creature = static_cast<uint32>(std::atoi(name.c_str() + slash + 1));
        name.erase(slash);
        if (!sObjectMgr->GetCreatureTemplate(order.creature))
        {
            handler->SendErrorMessage("TESTCAST: no creature entry {}", order.creature);
            return false;
        }
    }

    bool const stop = spellWord == "stop";
    order.spell = static_cast<uint32>(std::atoi(spellWord.c_str()));
    if (!stop && (!(in >> targetName >> order.breakMs >> order.againMs) || !sSpellMgr->GetSpellInfo(order.spell)))
    {
        handler->SendErrorMessage(
            "Usage: playerbots testcast <bot>[/<creature entry>] <spell> <target|-> <breakMs|0> <againMs> [n] | "
            "<bot> stop");
        return false;
    }

    if (!(in >> order.left))
        order.left = 1;

    order.left = std::clamp<uint32>(order.left, 1, MAX_CASTS);
    Player* const bot = FindBot(handler, name);
    if (!bot || !FindUnit(handler, targetName, order.target))
        return false;

    {
        std::lock_guard<std::mutex> guard(benchesLock);
        std::shared_ptr<Bench> const bench = BenchOf(bot->GetGUID());
        if (stop)
            bench->stop = true;
        else
            bench->newOrders.push_back(order);
    }

    GET_PLAYERBOT_AI(bot)->AddWork(BotWork::TestCast);
    handler->PSendSysMessage("TESTCAST: {} {}", name, stop ? "stops" : "casts");
    return true;
}

bool HandleHurtCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string name;
    std::string enemyName;
    Hit hit;
    if (!(in >> name >> hit.percent) || !hit.percent || hit.percent > 100)
    {
        handler->SendErrorMessage("Usage: playerbots testhurt <bot> <percent> [<enemy>|-]");
        return false;
    }

    in >> enemyName;
    Player* const bot = FindBot(handler, name);
    if (!bot || !FindUnit(handler, enemyName, hit.enemy))
        return false;

    {
        std::lock_guard<std::mutex> guard(benchesLock);
        BenchOf(bot->GetGUID())->newHits.push_back(hit);
    }

    GET_PLAYERBOT_AI(bot)->AddWork(BotWork::TestCast);
    handler->PSendSysMessage("TESTCAST: {} is hurt", name);
    return true;
}

void Update(PlayerbotAI* botAI, Player* bot)
{
    if (!bot->IsInWorld() || bot->IsBeingTeleported())
        return;

    std::shared_ptr<Bench> bench;
    std::vector<Hit> hits;
    bool stop = false;
    {
        std::lock_guard<std::mutex> guard(benchesLock);
        bench = BenchOf(bot->GetGUID());
        std::move(bench->newOrders.begin(), bench->newOrders.end(), std::back_inserter(bench->orders));
        bench->newOrders.clear();
        hits.swap(bench->newHits);
        stop = std::exchange(bench->stop, false);
    }

    uint32 const nowMs = getMSTime();
    if (stop)
    {
        bench->orders.clear();
        bench->watches.clear();
        for (auto const& [entry, guid] : bench->creatures)
            if (Creature* const creature = ObjectAccessor::GetCreature(*bot, guid))
                creature->DespawnOrUnsummon();

        bench->creatures.clear();
    }

    std::erase_if(bench->orders, [&](Order& order) { return !StepCast(*bench, bot, order, nowMs); });
    std::erase_if(bench->watches, [&](Watch& watch) { return !StepWatch(bot, watch, nowMs); });
    for (Hit const& hit : hits)
        Hurt(*bench, bot, hit, nowMs);

    if (!bench->orders.empty() || !bench->watches.empty())
        return;

    // Under the lock, so a post meanwhile keeps its bit
    std::lock_guard<std::mutex> guard(benchesLock);
    if (bench->newOrders.empty() && bench->newHits.empty() && !bench->stop)
        botAI->EndWork(BotWork::TestCast);
}
}  // namespace TestCaster
