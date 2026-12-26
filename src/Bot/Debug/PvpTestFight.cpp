/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PvpTestFight.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <limits>
#include <optional>
#include <set>

#include "AiFactory.h"
#include "ArenaCcSpells.h"
#include "CharacterCache.h"
#include "Chat.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "Group.h"
#include "Item.h"
#include "Log.h"
#include "MapMgr.h"
#include "MatchLog.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PvpTest.h"
#include "PvpTestConfig.h"
#include "PvpTestRoster.h"
#include "Random.h"
#include "RandomPlayerbotMgr.h"
#include "RpgNavMeshSnap.h"
#include "ScriptMgr.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "TemporarySummon.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "Timer.h"
#include "World.h"
#include "WorldPacket.h"
#include "WorldSession.h"

using namespace PvpTestUtil;

namespace
{
constexpr uint32 SpellDuel = 7266;
constexpr uint32 ArrivalTimeoutMs = 30000;    // from the teleport until every bot stands at the spot
constexpr uint32 ChallengeTimeoutMs = 10000;  // from the duel cast until both bots have a duel
constexpr uint32 AcceptFallbackMs = 3000;     // the challenged bot gets the accept packet if its AI has not sent it
constexpr size_t MaxPerSide = 5;
constexpr float SpawnHeight = 0.5f;     // above the ground, so nobody lands inside the terrain
constexpr float ArrivalRadius = 12.0f;  // yards from the bot's own spot that count as arrived
constexpr float GroundSlack = 3.0f;     // yards the ground may differ from the place's height, besides the slope
constexpr float MaxDuelGap = 8.0f;      // the duel spell's reach
constexpr float CreatureGap = 3.0f;     // yards behind the bot, away from the enemy
constexpr uint32 SpellPvpTrinket = 42292;
constexpr float BackRadius = 6.0f;  // yards from the saved position that count as back

constexpr char const* DuelUsage =
    "Usage: .playerbots pvptest duel <botA> <botB> [level=<n>|<lo>-<hi>] [at=<x,y,z,o,map>] [gap=<4-8>] [swap=0|1] "
    "[seed=<n>] [situation=<name>] [stateA=<state>] [stateB=<state>] [end=<rule>] [skillA=<1-99>] "
    "[tacticsA=<+name,-name>] [tuneA=<key>:<value>+..] [withoutA=<action>+kind:<kind>] [..B=] (a side may be "
    "alliance:1 or horde:1; "
    "state: hp:<%>+mana:<%>+cd:<spell>; end: gone:<s>[:a|b]+time:<s>)";
constexpr char const* BrawlUsage =
    "Usage: .playerbots pvptest brawl <bot,bot,...> vs <bot,bot,...> [level=<n>|<lo>-<hi>] [at=<x,y,z,o,map>] "
    "[gap=<4-80>] [swap=0|1] [seed=<n>] [situation=<name>] [stateA=<state>] [stateB2=<state>] [open=a|b|both] "
    "[end=<rule>] [skillA=<1-99>] [tacticsA=<+name,-name>] [tuneA=<key>:<value>+..] "
    "[withoutA=<action>+kind:<kind>] [..B=] "
    "(opposite factions; a side may be alliance:<n> or horde:<n>; state, for a side or its n-th bot: "
    "hp:<%>+mana:<%>+cd:<spell name or id, or trinket>+mob:<entry>/<%>; end: gone:<s>[:a|b]+time:<s>)";

std::string SideFaction(PvpTestSide const& side)
{
    if (!side.Members.empty())
    {
        if (CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(side.Members.front()))
            return Player::TeamIdForRace(entry->Race) == TEAM_ALLIANCE ? "alliance" : "horde";
    }

    return "alliance";
}

// Reads a roster of bot names into a side; the bots are random bots of the fight's levels
bool ResolveRoster(std::string const& spec, PvpTestLevels const& levels, PvpTestSide& side, std::string& error)
{
    side = PvpTestSide();
    for (std::string name : Split(spec, ','))
    {
        ObjectGuid const guid =
            normalizePlayerName(name) ? sCharacterCache->GetCharacterGuidByName(name) : ObjectGuid::Empty;
        if (guid.IsEmpty())
        {
            error = Acore::StringFormat("No character named '{}'", name);
            return false;
        }

        if (!CheckBot(guid, levels, error))
            return false;

        side.Members.push_back(guid);
        side.Names.push_back(sCharacterCache->GetCharacterCacheByGuid(guid)->Name);
        side.Label += side.Label.empty() ? side.Names.back() : "," + side.Names.back();
    }

    side.LoginRequested.assign(side.Members.size(), false);
    return !side.Members.empty();
}

// One "<key>=<value>" of a fight command; false with the reason in error
bool ParseFightOption(std::string const& token, PvpTestFightParams& params, std::string& error)
{
    size_t const equals = token.find('=');
    std::string const key = ToLower(token.substr(0, equals));
    std::string const value = token.substr(equals + 1);
    if (key == "level" && ParseLevels(value, params.Levels))
        return true;

    if (key == "at" && PvpTestFightRules::ParsePlace(value, params.Place))
    {
        params.PlaceGiven = true;
        return true;
    }

    if (key == "gap" && PvpTestFightRules::ParseGap(value, params.Gap))
        return true;

    if (key == "swap" && (value == "0" || value == "1"))
    {
        params.Swap = value == "1";
        return true;
    }

    if (key == "seed" && Acore::StringTo<uint32>(value))
    {
        params.Seed = *Acore::StringTo<uint32>(value);
        return true;
    }

    if (key == "situation" && PvpTestSituation::IsName(value))
    {
        params.Situation = value;
        return true;
    }

    PvpTestSituation::StateKey stateKey;
    if (PvpTestSituation::ParseStateKey(key, MaxPerSide, stateKey))
    {
        std::string stateError;
        if (PvpTestSituation::ParseStartState(value, params.States[stateKey.Side][stateKey.Member], stateError))
            return true;

        error = Acore::StringFormat("Bad option '{}': {}", token, stateError);
        return false;
    }

    if (key == "open" && params.Kind != "duel" && PvpTestSituation::ParseOpener(value, params.Opens))
        return true;

    if (key == "end" && PvpTestSituation::ParseEndRule(value, params.End))
        return true;

    std::string settingError;
    PvpTestSettings::Option const setting = PvpTestSettings::Parse(key, value, params.Settings, settingError);
    if (setting == PvpTestSettings::Option::Taken)
        return true;

    if ((key == "skilla" || key == "skillb") && !value.empty())
    {
        if (PvpTestSettings::ParseSkill(value, params.Settings[key == "skilla" ? 0 : 1].Skill, settingError))
            return true;
    }

    if (!settingError.empty())
    {
        error = Acore::StringFormat("Bad option '{}': {}", token, settingError);
        return false;
    }

    error = Acore::StringFormat("Bad option '{}'. {}", token, params.Kind == "duel" ? DuelUsage : BrawlUsage);
    return false;
}

// The states ask for bots, creatures and spells that exist
bool CheckStates(PvpTestFightParams const& params, std::array<size_t, 2> const& sizes, std::string& error)
{
    for (size_t side = 0; side < params.States.size(); ++side)
    {
        for (size_t member = 0; member < params.States[side].size(); ++member)
        {
            PvpTestSituation::StartState const& state = params.States[side][member];
            if (state.Empty())
                continue;

            std::string const name = Acore::StringFormat("state{}{}", side == 0 ? 'A' : 'B',
                                                         member ? std::to_string(member) : std::string());
            if (member > sizes[side])
            {
                error = Acore::StringFormat("{}: the side has {} bots", name, sizes[side]);
                return false;
            }

            if (state.Creature && params.Kind == "duel")
            {
                error = Acore::StringFormat("{}: a duel takes no creature", name);
                return false;
            }

            if (state.Creature && !sObjectMgr->GetCreatureTemplate(state.Creature))
            {
                error = Acore::StringFormat("{}: no creature {}", name, state.Creature);
                return false;
            }
        }
    }

    return true;
}

// An online bot a draw may take now: no real player, not in an instance, an arena or a flight
bool IsFreeForFight(ObjectGuid const& guid)
{
    Player* player = ObjectAccessor::FindConnectedPlayer(guid);
    if (!player)
        return true;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
    return botAI && !botAI->HasGameClientMaster() && player->IsInWorld() && !player->GetMap()->Instanceable() &&
           !player->IsInFlight() && !player->GetVehicle();
}

constexpr uint32 SPELL_SPIRIT_OF_REDEMPTION = 27827;

// Full health and mana, no cooldowns and nothing harmful left on it (damage over time, lock-outs): the start state of a
// fight and the state the bots are sent back in
void Restore(Player* player)
{
    player->RemoveAppliedAuras([](AuraApplication const* application)
                               { return !application->IsPositive() && !application->GetBase()->IsPassive(); });
    player->GetSpellHistory()->ResetAllCooldowns();
    player->SetFullHealth();
    if (player->GetMaxPower(POWER_MANA))
        player->SetPower(POWER_MANA, player->GetMaxPower(POWER_MANA));
}

// World PvP (WP.6): a fighter keeps today's attack on sight and its engaged rows are tagged pvptest, so the rules and
// the checks leave it out: the constraint row onsight, set once when the fight takes it and cleared at the tear-down.
// The world thread posts it; the bot's map thread takes it at its next AI update, whatever its strategy (a
// constraint-only order)
void SetOnSight(PlayerbotAI* botAI, bool on)
{
    TravelOrder order;
    order.postedMs = getMSTime();
    (on ? order.on : order.off) = TestConstraints::ONSIGHT;
    TravelOrders::Post(botAI, std::move(order));
}

// Points a brawler at an opponent the way AttackAction does, so the combat engine takes over. A creature is no
// prioritized target: that would hold the bot on it when an enemy player comes
void Aim(Player* player, Unit* target)
{
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
    if (!botAI)
        return;

    player->SetSelection(target->GetGUID());
    if (target->IsPlayer())
        botAI->GetAiObjectContext()->GetValue<GuidVector>("prioritized targets")->Set({target->GetGUID()});

    botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Set(target);
    botAI->ChangeEngine(BOT_STATE_COMBAT);
    player->Attack(target, PlayerbotAI::IsMelee(player));
}

class PvpTestFightUnitScript : public UnitScript
{
public:
    PvpTestFightUnitScript()
        : UnitScript("PvpTestFightUnitScript", true,
                     {UNITHOOK_ON_DAMAGE, UNITHOOK_ON_HEAL, UNITHOOK_ON_UNIT_DEATH, UNITHOOK_ON_AURA_APPLY}),
          _stats(PvpTestFightStats::Instance())
    {
    }

    // A CC aura of an enemy landing on a counting bot (G0b). Fires for every aura of every unit: players only, then
    // the bot's counting flag. A stack refresh fires it again; CC auras do not stack, a refresh is a new application.
    void OnAuraApply(Unit* unit, Aura* aura) override
    {
        if (!unit->IsPlayer())
            return;

        PlayerbotAI* botAI = GET_PLAYERBOT_AI(unit->ToPlayer());
        if (!botAI || !botAI->IsPvpTestCounting())
            return;

        // VT6: the core counts a priest as dead from the form's start, and calls no death hook until its end
        if (aura->GetId() == SPELL_SPIRIT_OF_REDEMPTION)
            botAI->AddPvpTestDeath(true);

        Unit* caster = aura->GetCaster();
        if (!caster || caster == unit || !caster->IsHostileTo(unit))
            return;

        botAI->CountPvpTestReceivedCc(static_cast<uint32>(CcAuraGroup(aura)));
    }

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override { _stats.OnDamage(attacker, victim, damage); }

    void OnHeal(Unit* healer, Unit* receiver, uint32& gain) override { _stats.OnHeal(healer, receiver, gain); }

    // PlayerScript::OnPlayerPVPKill fires for player killers only; this one sees pets and ghouls
    void OnUnitDeath(Unit* unit, Unit* killer) override { _stats.OnUnitDeath(unit, killer); }

private:
    PvpTestFightStats& _stats;
};

class PvpTestFightPlayerScript : public PlayerScript
{
public:
    PvpTestFightPlayerScript()
        : PlayerScript("PvpTestFightPlayerScript",
                       {PLAYERHOOK_ON_PVP_KILL, PLAYERHOOK_ON_DUEL_END, PLAYERHOOK_ON_PLAYER_JUST_DIED}),
          _stats(PvpTestFightStats::Instance())
    {
    }

    void OnPlayerPVPKill(Player* killer, Player* killed) override { _stats.OnKill(killer, killed); }

    // VT6: arena and open-world matches alike. It comes from the victim's next update, so a death that ends a match
    // is added by AddPvpTestMissedDeath
    void OnPlayerJustDied(Player* player) override
    {
        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
            botAI->AddPvpTestDeath();
    }

    void OnPlayerDuelEnd(Player* winner, Player* loser, DuelCompleteType type) override
    {
        _stats.OnDuelEnd(winner, loser, static_cast<uint32>(type));
    }

private:
    PvpTestFightStats& _stats;
};
}  // namespace

void AddPvpTestFightScripts()
{
    new PvpTestFightUnitScript();
    new PvpTestFightPlayerScript();
}

// ---------------------------------------------------------------------------------------------------------------------
// Counters

PvpTestFightStats& PvpTestFightStats::Instance()
{
    static PvpTestFightStats instance;
    return instance;
}

// Hot path: one relaxed load per damage event while no fight runs; pets count for their owner
void PvpTestFightStats::OnDamage(Unit* attacker, Unit* victim, uint32 damage)
{
    if (!_table.Running() || !attacker || !victim)
        return;

    // The damage of a killing blow is more than the health that was left
    _table.AddDamage(attacker->GetCharmerOrOwnerOrSelf()->GetGUID().GetRawValue(), victim->GetGUID().GetRawValue(),
                     std::min(damage, static_cast<uint32>(victim->GetHealth())));
}

void PvpTestFightStats::OnHeal(Unit* healer, Unit* receiver, uint32 gain)
{
    if (!_table.Running() || !healer || !receiver)
        return;

    _table.AddHealing(healer->GetCharmerOrOwnerOrSelf()->GetGUID().GetRawValue(), receiver->GetGUID().GetRawValue(),
                      gain);
}

void PvpTestFightStats::OnKill(Player* killer, Player* killed)
{
    if (!_table.Running() || !killer || !killed)
        return;

    _table.AddKill(killer->GetGUID().GetRawValue(), killed->GetGUID().GetRawValue());
}

// A pet, ghoul or other guardian that kills a member counts for its owner (O(1): one owner lookup)
void PvpTestFightStats::OnUnitDeath(Unit* victim, Unit* killer)
{
    if (!_table.Running() || !victim || !killer || killer->IsPlayer() || !victim->IsPlayer())
        return;

    Unit* owner = killer->GetCharmerOrOwnerOrSelf();
    if (owner == killer || !owner->IsPlayer())
        return;

    _table.AddKill(owner->GetGUID().GetRawValue(), victim->GetGUID().GetRawValue());
}

void PvpTestFightStats::OnDuelEnd(Player* winner, Player* loser, uint32 type)
{
    if (!_table.Running() || !winner || !loser)
        return;

    _table.SetDuelEnd(winner->GetGUID().GetRawValue(), loser->GetGUID().GetRawValue(), type);
}

// ---------------------------------------------------------------------------------------------------------------------
// The job

PvpTestFightJob::PvpTestFightJob(PvpTestFightParams const& params, PvpTestSide sideA, PvpTestSide sideB,
                                 ObjectGuid issuer)
    : _params(params), _sideA(std::move(sideA)), _sideB(std::move(sideB)), _issuer(issuer)
{
    _sideASize = _sideA.Members.size();
    for (PvpTestSide const* side : {&_sideA, &_sideB})
    {
        _members.insert(_members.end(), side->Members.begin(), side->Members.end());
        _names.insert(_names.end(), side->Names.begin(), side->Names.end());
    }

    _loginRequested.assign(_members.size(), false);
    _arrived.assign(_members.size(), false);
    _absentChecks.assign(_members.size(), 0);
    _origins.assign(_members.size(), Origin());
    _creatures.assign(_members.size(), ObjectGuid::Empty);

    // The record has every field from the start, so a failed or stopped fight is still a complete line
    _record.Kind = _params.Situation.empty() ? _params.Kind : "situation";
    _record.Id = _params.MatchId;
    MatchLog::Stamp(_record);
    _record.StartTime = PvpTestRecordWriter::IsoTimeNow();
    _record.ArenaType = 0;
    _record.Seed = _params.Seed;
    PvpTestFightRules::FightFacts& facts = _record.Fight.emplace();
    facts.Kind = _params.Kind;
    facts.At = _params.Place;
    facts.Gap = _params.Gap;
    facts.Swapped = _params.Swap;
    facts.Situation = _params.Situation;
    facts.Opens = PvpTestSituation::OpenerText(_params.Opens);
    facts.End = PvpTestSituation::EndRuleText(_params.End);
    _record.Rated = false;
    for (size_t index = 0; index < _record.Sides.size(); ++index)
    {
        PvpTestSide const& side = index == 0 ? _sideA : _sideB;
        PvpTestSideRecord& sideRecord = _record.Sides[index];
        sideRecord.Label = side.Label;
        sideRecord.Side = index == 0 ? 'A' : 'B';
        sideRecord.Faction = SideFaction(side);
        _forced[index].Resolve(_params.Settings[index], sideRecord);
        for (size_t member = 0; member < side.Members.size(); ++member)
        {
            PvpTestBotRecord bot;
            bot.Guid = side.Members[member].GetCounter();
            bot.Name = side.Names[member];
            if (CharacterCacheEntry const* entry = sCharacterCache->GetCharacterCacheByGuid(side.Members[member]))
            {
                bot.ClassId = entry->Class;
                bot.RaceId = entry->Race;
                bot.Level = entry->Level;
            }

            sideRecord.Bots.push_back(std::move(bot));
        }
    }

    EnterStage(Stage::Gather);
}

PvpTestFightJob::~PvpTestFightJob() { EndCounters(); }

void PvpTestFightJob::EndCounters()
{
    PvpTestFightStats::Instance().Table().End(_counters);
    _counters = PvpTestFightTable::NoFight;
}

char const* PvpTestFightJob::StageName(Stage stage)
{
    switch (stage)
    {
        case Stage::Gather:
            return "gather";
        case Stage::Fight:
            return "fight";
        case Stage::TearDown:
            return "tear-down";
        case Stage::Done:
            return "done";
    }

    return "unknown";
}

bool PvpTestFightJob::Resolve(PvpTestFightParams const& params, PvpTestSide& sideA, PvpTestSide& sideB,
                              std::string& error)
{
    bool const duel = params.Kind == "duel";
    if (!ResolveRoster(params.SideA, params.Levels, sideA, error) ||
        !ResolveRoster(params.SideB, params.Levels, sideB, error))
    {
        if (error.empty())
            error = "A side has no bot";

        return false;
    }

    if (duel && (sideA.Members.size() != 1 || sideB.Members.size() != 1))
    {
        error = "A duel is one bot against one bot";
        return false;
    }

    if (sideA.Members.size() > MaxPerSide || sideB.Members.size() > MaxPerSide)
    {
        error = Acore::StringFormat("A side has at most {} bots", MaxPerSide);
        return false;
    }

    std::set<ObjectGuid> distinct(sideA.Members.begin(), sideA.Members.end());
    distinct.insert(sideB.Members.begin(), sideB.Members.end());
    if (distinct.size() != sideA.Members.size() + sideB.Members.size())
    {
        error = "A bot is listed twice (the sides must not overlap)";
        return false;
    }

    // Only bots of opposing factions attack each other in the open world: same-faction bots can only duel
    if (!duel)
    {
        for (PvpTestSide const* side : {&sideA, &sideB})
        {
            std::set<TeamId> teams;
            for (ObjectGuid const& guid : side->Members)
                teams.insert(Player::TeamIdForRace(sCharacterCache->GetCharacterCacheByGuid(guid)->Race));

            if (teams.size() != 1)
            {
                error =
                    Acore::StringFormat("Side '{}' mixes factions; a brawl needs one faction per side", side->Label);
                return false;
            }
        }

        if (SideFaction(sideA) == SideFaction(sideB))
        {
            error = "A brawl needs opposite factions (bots of one faction are not hostile; use a duel)";
            return false;
        }
    }

    return true;
}

bool PvpTestFightJob::PrepareSpots(PvpTestFightParams& params, size_t sideASize, size_t sideBSize, std::string& error)
{
    PvpTestFightRules::Place const& place = params.Place;
    MapEntry const* entry = sMapStore.LookupEntry(place.Map);
    if (!entry || !entry->IsWorldMap() || !MapMgr::IsValidMapCoord(place.Map, place.X, place.Y, place.Z, place.O))
    {
        error = Acore::StringFormat("The fight place ({:.1f} {:.1f} {:.1f}, map {}) is not in the open world", place.X,
                                    place.Y, place.Z, place.Map);
        return false;
    }

    // Between two map updates, so the grid of the place may be made here
    Map* map = sMapMgr->CreateBaseMap(place.Map);
    float const slope = params.Gap / 2.0f;
    params.Spots.clear();
    for (size_t side = 0; side < 2; ++side)
    {
        size_t const count = side == 0 ? sideASize : sideBSize;
        for (size_t index = 0; index < count; ++index)
        {
            PvpTestFightRules::Place spot =
                PvpTestFightRules::MemberSpot(place, params.Gap, params.Swap ? 1 - side : side, index, count);
            // the first question loads the grid, with the navmesh the second one asks
            float ground = map->GetHeight(spot.X, spot.Y, spot.Z + slope + GroundSlack);
            float x = spot.X;
            float y = spot.Y;
            float z = spot.Z;
            NavMeshSnap::Result const mesh =
                NavMeshSnap::Nearest(map, x, y, z, PvpTestFightRules::FloorAcross, slope + GroundSlack);
            std::optional<float> floor;
            if (mesh == NavMeshSnap::Result::Found)
            {
                floor = z;
                // the floor under a roof or a tent, not its top
                ground = map->GetHeight(spot.X, spot.Y, z + PvpTestFightRules::FloorHeight);
            }

            char const* const fault = PvpTestFightRules::SpotFault(mesh != NavMeshSnap::Result::Unknown, floor, ground);
            if (fault && params.PlaceGiven)
            {
                error = Acore::StringFormat("Nobody can walk from {:.1f} {:.1f} on map {} (gap {:.0f}): {}", spot.X,
                                            spot.Y, place.Map, params.Gap, fault);
                return false;
            }

            if (ground > INVALID_HEIGHT && std::fabs(ground - place.Z) <= slope + GroundSlack)
                spot.Z = ground;
            else if (params.PlaceGiven)
            {
                error = Acore::StringFormat("No ground near height {:.1f} at {:.1f} {:.1f} on map {} (gap {:.0f})",
                                            place.Z, spot.X, spot.Y, place.Map, params.Gap);
                return false;
            }

            spot.Z += SpawnHeight;
            params.Spots.push_back(spot);
        }
    }

    return true;
}

bool PvpTestFightJob::DrawFactions(PvpTestFightParams& params, std::set<ObjectGuid> const& inUse, std::string& error)
{
    std::set<ObjectGuid> taken(inUse);
    std::vector<ObjectGuid> pool;
    bool loaded = false;
    for (std::string* side : {&params.SideA, &params.SideB})
    {
        PvpTestFightRules::FactionAsk ask;
        if (!PvpTestFightRules::ParseFactionAsk(*side, MaxPerSide, ask))
            continue;  // names

        if (!loaded)
        {
            loaded = true;
            PvpTestLevels const levels = LevelsOrCap(params.Levels);
            if (QueryResult result = CharacterDatabase.Query(
                    "SELECT guid FROM characters WHERE level BETWEEN {} AND {} ORDER BY guid", levels.Min, levels.Max))
            {
                do
                    pool.push_back(ObjectGuid::Create<HighGuid::Player>((*result)[0].Get<uint32>()));
                while (result->NextRow());
            }
        }

        std::vector<ObjectGuid> free;
        std::string ignored;
        for (ObjectGuid const& guid : pool)
        {
            if (taken.count(guid) || !CheckBot(guid, params.Levels, ignored) || !IsFreeForFight(guid))
                continue;

            uint8 const race = sCharacterCache->GetCharacterCacheByGuid(guid)->Race;
            if ((Player::TeamIdForRace(race) == TEAM_ALLIANCE) == ask.Alliance)
                free.push_back(guid);
        }

        if (free.size() < ask.Count)
        {
            error = Acore::StringFormat("Side '{}': only {} free bots of level {}", *side, free.size(),
                                        LevelsText(LevelsOrCap(params.Levels)));
            return false;
        }

        PvpTestRoster::Shuffle(free, params.Seed);
        side->clear();
        for (size_t index = 0; index < ask.Count; ++index)
        {
            taken.insert(free[index]);
            *side += (side->empty() ? "" : ",") + sCharacterCache->GetCharacterCacheByGuid(free[index])->Name;
        }
    }

    return true;
}

void PvpTestFightJob::EnterStage(Stage stage)
{
    _stage = stage;
    _stageMs = 0;
    if (stage == Stage::TearDown && _counters != PvpTestFightTable::NoFight)
    {
        // The counters are read before another fight can take them
        if (!_result.FightMs)
            _result.FightMs = _totalMs - _fightStartMs;

        CaptureStats();
        EndCounters();
    }

    if (stage == Stage::TearDown)
        DespawnCreatures();

    LOG_INFO("playerbots", "PVPTEST {} {} vs {}: stage {}", _params.Kind, _sideA.Label, _sideB.Label, StageName(stage));
}

void PvpTestFightJob::Fail(std::string const& reason)
{
    _result.Outcome = "failed";
    _result.FailedStage = StageName(_stage);
    _result.Reason = reason;
    EnterStage(Stage::TearDown);
}

void PvpTestFightJob::Abort(std::string const& reason)
{
    if (_stage == Stage::Done || _stage == Stage::TearDown)
        return;

    _result.Outcome = "stopped";
    _result.FailedStage = StageName(_stage);
    _result.Reason = reason;
    EnterStage(Stage::TearDown);
}

void PvpTestFightJob::Update(uint32 diff)
{
    if (_stage == Stage::Done)
        return;

    _stageMs += diff;
    _totalMs += diff;
    _tickMs += diff;
    if (_stage == Stage::Fight && _phase == Phase::Active)
    {
        ++_fightTicks;
        _fightTickSumMs += diff;
        WatchOpening();
    }

    // A duel's countdown holds the start state on every world tick
    if (_tickMs < TickIntervalMs && (_stage != Stage::Fight || _phase != Phase::Challenge))
        return;

    _tickMs = 0;
    switch (_stage)
    {
        case Stage::Gather:
            UpdateGather();
            break;
        case Stage::Fight:
            if (_phase == Phase::Arrive)
                UpdateArrive();
            else if (_phase == Phase::Challenge)
                UpdateChallenge();
            else if (IsDuel())
                UpdateDuel();
            else
                UpdateBrawl();
            break;
        case Stage::TearDown:
            UpdateTearDown();
            break;
        default:
            break;
    }
}

// The pattern of PvpTestArenaJob::GatherMember: log in, out of battlegrounds and queues, alive, out of combat
bool PvpTestFightJob::GatherMember(size_t index)
{
    Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
    if (!player)
    {
        if (!_loginRequested[index])
        {
            // Asynchronous: the bot appears on a later tick
            _loginRequested[index] = true;
            sRandomPlayerbotMgr.AddPlayerBot(_members[index], 0);
        }

        return false;
    }

    if (!player->IsInWorld() || player->IsBeingTeleported())
        return false;

    PlayerbotAI* botAI = GET_PLAYERBOT_AI(player);
    if (!botAI)
    {
        Fail(Acore::StringFormat("{} is online without bot AI", _names[index]));
        return false;
    }

    if (botAI->HasGameClientMaster())
    {
        Fail(Acore::StringFormat("{} is with a real player", _names[index]));
        return false;
    }

    if (player->InBattleground())
    {
        player->LeaveBattleground();
        return false;
    }

    if (player->InBattlegroundQueue())
    {
        LeaveQueues(player);
        return false;
    }

    if (player->GetMap()->Instanceable())
    {
        Fail(Acore::StringFormat("{} is inside an instance (map {})", _names[index], player->GetMapId()));
        return false;
    }

    if (player->GetVehicle())
    {
        Fail(Acore::StringFormat("{} is on a vehicle", _names[index]));
        return false;
    }

    if (player->IsInFlight())
        return false;

    if (!player->IsAlive())
    {
        player->ResurrectPlayer(1.0f);
        player->SpawnCorpseBones();
        return false;
    }

    // As in an arena's gathering: a bot that fights a creature leaves that fight
    if (player->IsInCombat())
        player->CombatStopWithPets(true);

    return !player->IsInCombat();
}

void PvpTestFightJob::UpdateGather()
{
    std::vector<std::string> waiting;
    for (size_t index = 0; index < _members.size(); ++index)
    {
        if (!GatherMember(index))
            waiting.push_back(_names[index]);

        if (_stage != Stage::Gather)
            return;  // a member failed the job
    }

    if (!waiting.empty())
    {
        if (_stageMs >= GatherTimeoutMs)
        {
            std::string names;
            for (std::string const& name : waiting)
                names += names.empty() ? name : ", " + name;

            Fail(Acore::StringFormat("not ready after {} s: {}", GatherTimeoutMs / MsPerSecond, names));
        }

        return;
    }

    SaveOriginsAndTeleport();
}

// Saves where every bot stands, takes it out of its group (a follower would walk back to its leader) and sends it to
// its place at the fight spot
void PvpTestFightJob::SaveOriginsAndTeleport()
{
    EnterStage(Stage::Fight);
    _phase = Phase::Arrive;
    for (size_t index = 0; index < _members.size(); ++index)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr;
        if (!botAI)
        {
            Fail(Acore::StringFormat("{} went offline", _names[index]));
            return;
        }

        Origin& origin = _origins[index];
        origin.Saved = true;
        origin.MapId = player->GetMapId();
        origin.X = player->GetPositionX();
        origin.Y = player->GetPositionY();
        origin.Z = player->GetPositionZ();
        if (player->IsFlying() || player->IsFalling())
        {
            // Mounted in the air: remember the ground below, so the bot does not fall when it is sent back
            float const ground = player->GetMapHeight(origin.X, origin.Y, origin.Z);
            if (ground > INVALID_HEIGHT)
                origin.Z = ground + SpawnHeight;
        }

        origin.O = player->GetOrientation();
        origin.Pvp = player->IsPvP();
        LOG_INFO("playerbots", "PVPTEST {} {} vs {}: {} saved at map {} ({:.1f} {:.1f} {:.1f})", _params.Kind,
                 _sideA.Label, _sideB.Label, _names[index], origin.MapId, origin.X, origin.Y, origin.Z);
    }

    for (size_t index = 0; index < _members.size(); ++index)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        if (!player)
            continue;

        if (Group* group = player->GetGroup())
            group->RemoveMember(_members[index]);

        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
        {
            botAI->Reset();
            _forced[SideOf(index)].Post(botAI);
            // VT14: a side that is opened on keeps the open world's own rules until then
            if (PvpTestSituation::Opens(_params.Opens, SideOf(index)))
                SetOnSight(botAI, true);
        }

        player->RemoveAurasByType(SPELL_AURA_MOUNTED);
        PvpTestFightRules::Place const& spot = _params.Spots[index];
        player->TeleportTo(spot.Map, spot.X, spot.Y, spot.Z, spot.O);
    }
}

void PvpTestFightJob::UpdateArrive()
{
    std::vector<std::string> waiting;
    for (size_t index = 0; index < _members.size(); ++index)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        if (!player)
        {
            Fail(Acore::StringFormat("{} went offline", _names[index]));
            return;
        }

        bool const settled = player->IsInWorld() && !player->IsBeingTeleported();
        // Killed at the spot before the start: it rises and the others wait for it
        bool const died = settled && !player->IsAlive();
        if (died)
        {
            player->ResurrectPlayer(1.0f);
            player->SpawnCorpseBones();
        }

        PvpTestFightRules::Place const& spot = _params.Spots[index];
        bool const there = settled && !died && player->GetMapId() == spot.Map &&
                           player->GetExactDist2d(spot.X, spot.Y) < ArrivalRadius;
        _arrived[index] = there;
        if (!there)
            waiting.push_back(_names[index]);
    }

    if (!waiting.empty())
    {
        if (_stageMs >= ArrivalTimeoutMs)
        {
            std::string names;
            for (std::string const& name : waiting)
                names += names.empty() ? name : ", " + name;

            Fail(Acore::StringFormat("did not arrive at the fight spot after {} s: {}", ArrivalTimeoutMs / MsPerSecond,
                                     names));
        }

        return;
    }

    // At the spot: the area must allow the fight
    for (size_t index = 0; index < _members.size(); ++index)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(player->GetAreaId());
        if (sPlayerbotAIConfig.IsPvpProhibited(player->GetZoneId(), player->GetAreaId()))
        {
            Fail(Acore::StringFormat("the fight spot is in a PvP prohibited zone (zone {}, area {})",
                                     player->GetZoneId(), player->GetAreaId()));
            return;
        }

        if (IsDuel() && (!area || !(area->flags & AREA_FLAG_ALLOW_DUELS)))
        {
            Fail(Acore::StringFormat("the fight spot does not allow duels (zone {}, area {}, flags {:#x})",
                                     player->GetZoneId(), player->GetAreaId(), area ? area->flags : 0));
            return;
        }

        if (!IsDuel() && area && area->IsSanctuary())
        {
            Fail(Acore::StringFormat("the fight spot is a sanctuary (zone {}, area {})", player->GetZoneId(),
                                     player->GetAreaId()));
            return;
        }
    }

    // The same facts the arena records, taken while all bots are online
    for (size_t index = 0; index < _members.size(); ++index)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        size_t const side = SideOf(index);
        PvpTestBotRecord& bot = _record.Sides[side].Bots[index - (side == 0 ? 0 : _sideASize)];
        bot.ClassId = player->getClass();
        bot.RaceId = player->getRace();
        bot.Level = player->GetLevel();
        bot.Spec = AiFactory::GetPlayerSpecName(player);
        if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
        {
            bot.GearScore = botAI->GetEquipGearScore(player);
            // A forced skill may not be the bot's yet
            uint8 const forcedSkill = _forced[side].Skill();
            if (uint8 const skill = forcedSkill ? forcedSkill : botAI->GetPvpSkill())
                bot.Skill = skill;

            botAI->SetPvpTestCounting(true);
        }

        bot.Entered = true;
        PvpTestUtil::Restock(player);
        Restore(player);
        if (!IsDuel())
            player->UpdatePvP(true, true);
    }

    Player* first = ObjectAccessor::FindConnectedPlayer(_members.front());
    AreaTableEntry const* zone = sAreaTableStore.LookupEntry(first->GetZoneId());
    char const* const zoneName = zone ? zone->area_name[sWorld->GetDefaultDbcLocale()] : nullptr;
    _result.Map = zoneName ? zoneName : "";
    _record.Map = _result.Map;
    std::vector<uint64> guids;
    for (ObjectGuid const& guid : _members)
        guids.push_back(guid.GetRawValue());

    _counters = PvpTestFightStats::Instance().Table().Begin(guids, _sideASize);
    if (_counters == PvpTestFightTable::NoFight)
    {
        Fail("no counters are free for this fight");
        return;
    }

    _fightStartMs = _totalMs;
    LOG_INFO("playerbots", "PVPTEST {} {} vs {}: at the fight spot in {} (map {} {:.1f} {:.1f} {:.1f}), match {}",
             _params.Kind, _sideA.Label, _sideB.Label, _result.Map, _params.Place.Map, _params.Place.X, _params.Place.Y,
             _params.Place.Z, _params.MatchId);

    if (IsDuel())
    {
        // The challenge of Spell::EffectDuel; the challenged bot accepts through its duel strategy
        Player* challenger = ObjectAccessor::FindConnectedPlayer(_members[0]);
        Player* challenged = ObjectAccessor::FindConnectedPlayer(_members[_sideASize]);
        challenger->CastSpell(challenged, SpellDuel, true);
        _challengeMs = _stageMs;
        _phase = Phase::Challenge;
    }
    else if (ApplyStartStates())
    {
        _phase = Phase::Active;
        UpdateBrawl();
    }
}

PvpTestSituation::StartState PvpTestFightJob::StateOf(size_t index) const
{
    size_t const side = SideOf(index);
    size_t const member = index - (side == 0 ? 0 : _sideASize) + 1;
    return PvpTestSituation::Merge(_params.States[side][0], _params.States[side][member]);
}

// The bot's own spell by name or id, or the PvP trinket it wears, as if it had just been used
bool PvpTestFightJob::SpendCooldown(size_t index, Player* player, std::string const& name, uint32& spellId)
{
    uint32 itemId = 0;
    if (name == PvpTestSituation::TrinketWord)
    {
        for (uint8 const slot : {EQUIPMENT_SLOT_TRINKET1, EQUIPMENT_SLOT_TRINKET2})
        {
            Item const* item = player->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
            if (!item)
                continue;

            for (_Spell const& spell : item->GetTemplate()->Spells)
            {
                if (static_cast<uint32>(spell.SpellId) == SpellPvpTrinket)
                    itemId = item->GetEntry();
            }
        }

        spellId = itemId ? SpellPvpTrinket : 0;
    }
    else
    {
        if (Optional<uint32> const id = Acore::StringTo<uint32>(name))
            spellId = *id;
        else
            spellId = GET_PLAYERBOT_AI(player)->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get();

        if (spellId && !player->HasSpell(spellId))
            spellId = 0;
    }

    SpellInfo const* spellInfo = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    if (!spellInfo)
    {
        Fail(Acore::StringFormat("{} has no '{}' to spend", _names[index], name));
        return false;
    }

    player->GetSpellHistory()->StartCooldown(spellInfo, itemId);
    if (!player->GetSpellHistory()->HasCooldown(spellInfo, itemId))
    {
        Fail(Acore::StringFormat("'{}' of {} has no cooldown", name, _names[index]));
        return false;
    }

    return true;
}

// The creature stands behind the bot, hostile to everybody, and fights this bot alone
bool PvpTestFightJob::PutCreatureOn(size_t index, Player* player, PvpTestSituation::StartState const& state)
{
    PvpTestFightRules::Place const& spot = _params.Spots[index];
    float const x = spot.X - std::cos(spot.O) * CreatureGap;
    float const y = spot.Y - std::sin(spot.O) * CreatureGap;
    float const ground = player->GetMapHeight(x, y, spot.Z + GroundSlack);
    TempSummon* creature = player->SummonCreature(state.Creature, x, y, ground > INVALID_HEIGHT ? ground : spot.Z,
                                                  spot.O, TEMPSUMMON_MANUAL_DESPAWN);
    // Kept first: the tear-down takes it away whatever fails below
    if (creature)
        _creatures[index] = creature->GetGUID();

    if (!creature || !creature->IsAIEnabled)
    {
        Fail(Acore::StringFormat("creature {} could not be put on {}", state.Creature, _names[index]));
        return false;
    }

    creature->SetFaction(FACTION_MONSTER);
    creature->SetReactState(REACT_DEFENSIVE);
    creature->SetHealth(std::max<uint32>(1, creature->CountPctFromMaxHealth(state.CreatureHealth)));
    creature->EngageWithTarget(player);
    creature->AI()->AttackStart(player);
    Aim(player, creature);
    return true;
}

bool PvpTestFightJob::ApplyStartStates()
{
    _statesSet = true;
    std::vector<PvpTestFightRules::StartFact>& facts = _record.Fight->Start;
    facts.assign(_members.size(), PvpTestFightRules::StartFact());
    for (size_t index = 0; index < _members.size(); ++index)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        if (!player || !GET_PLAYERBOT_AI(player))
        {
            Fail(Acore::StringFormat("{} went offline", _names[index]));
            return false;
        }

        // Full health and mana, no cooldowns; the state goes on top
        Restore(player);
        PvpTestSituation::StartState const state = StateOf(index);
        PvpTestFightRules::StartFact& fact = facts[index];
        fact.Guid = player->GetGUID().GetCounter();
        for (std::string const& name : state.Cooldowns)
        {
            uint32 spellId = 0;
            if (!SpendCooldown(index, player, name, spellId))
                return false;

            fact.Cooldowns.push_back(spellId);
        }

        if (state.Creature && !PutCreatureOn(index, player, state))
            return false;
    }

    HoldShares();

    // Read back, so the record shows what the game made of it
    for (size_t index = 0; index < _members.size(); ++index)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        PvpTestFightRules::StartFact& fact = facts[index];
        fact.Health = player->GetHealthPct();
        if (player->GetMaxPower(POWER_MANA))
            fact.Mana = player->GetPowerPct(POWER_MANA);

        if (Creature* creature = ObjectAccessor::GetCreature(*player, _creatures[index]))
        {
            fact.Creature = creature->GetEntry();
            fact.CreatureHealth = creature->GetHealthPct();
            fact.CreatureOnBot = creature->GetVictim() == player;
        }
    }

    return true;
}

void PvpTestFightJob::HoldShares()
{
    for (size_t index = 0; index < _members.size(); ++index)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        if (!player || !player->IsAlive())
            continue;

        PvpTestSituation::StartState const state = StateOf(index);
        if (state.Health)
            player->SetHealth(std::max<uint32>(1, player->CountPctFromMaxHealth(*state.Health)));

        if (state.Mana && player->GetMaxPower(POWER_MANA))
            player->SetPower(POWER_MANA, CalculatePct(player->GetMaxPower(POWER_MANA), *state.Mana));
    }
}

void PvpTestFightJob::DespawnCreatures()
{
    Map* map = sMapMgr->FindBaseNonInstanceMap(_params.Place.Map);
    for (ObjectGuid& guid : _creatures)
    {
        if (Creature* creature = map && !guid.IsEmpty() ? map->GetCreature(guid) : nullptr)
            creature->DespawnOrUnsummon();

        guid.Clear();
    }
}

// The first hit between the sides, for the record: read on every world tick
void PvpTestFightJob::WatchOpening()
{
    PvpTestFightRules::FightFacts& facts = *_record.Fight;
    if (!facts.OpenedBy.empty())
        return;

    int const side = PvpTestFightStats::Instance().Table().FirstHit(_counters);
    if (side < 0)
        return;

    facts.OpenedBy = side == 0 ? "A" : "B";
    facts.OpenedMs = _totalMs - _fightStartMs;
}

void PvpTestFightJob::UpdateChallenge()
{
    Player* challenger = ObjectAccessor::FindConnectedPlayer(_members[0]);
    Player* challenged = ObjectAccessor::FindConnectedPlayer(_members[_sideASize]);
    if (!challenger || !challenged)
    {
        Fail("a duelist went offline");
        return;
    }

    bool const timedOut = _stageMs - _challengeMs >= ChallengeTimeoutMs;
    if (challenger->duel && challenged->duel)
    {
        _duelSeen = true;
        DuelState const state = challenged->duel->State;
        if (state == DUEL_STATE_CHALLENGED)
        {
            if (timedOut)
            {
                Fail(Acore::StringFormat("the duel was not accepted within {} s", ChallengeTimeoutMs / MsPerSecond));
                return;
            }

            if (!_acceptSent && _stageMs - _challengeMs >= AcceptFallbackMs)
            {
                // What AcceptDuelAction sends, for a bot whose AI has not accepted in time
                _acceptSent = true;
                WorldPacket packet(CMSG_DUEL_ACCEPTED, 8);
                packet << challenged->GetGuidValue(PLAYER_DUEL_ARBITER);
                challenged->GetSession()->HandleDuelAcceptedOpcode(packet);
                LOG_INFO("playerbots", "PVPTEST duel {} vs {}: {} had not accepted after {} s, accept sent",
                         _sideA.Label, _sideB.Label, challenged->GetName(), AcceptFallbackMs / MsPerSecond);
            }

            return;
        }

        if (state == DUEL_STATE_COUNTDOWN)
        {
            // Accepted; the fight starts when the 3 s countdown of the core ends. Until then the bots stay as they are
            // to start
            if (!_statesSet)
                ApplyStartStates();
            else
                HoldShares();

            return;
        }

        _phase = Phase::Active;
        _duelStarted = true;
        _fightStartMs = _totalMs;
        LOG_INFO("playerbots", "PVPTEST duel {} vs {}: the duel starts", _sideA.Label, _sideB.Label);
        return;
    }

    if (_duelSeen || PvpTestFightStats::Instance().Table().GetDuelEnd(_counters).Seen)
    {
        // The duel is gone again (declined, cancelled or already over): UpdateDuel reads how it ended
        _phase = Phase::Active;
        _fightStartMs = _totalMs;
        return;
    }

    if (timedOut)
        Fail(Acore::StringFormat("no duel was created within {} s", ChallengeTimeoutMs / MsPerSecond));
}

void PvpTestFightJob::SetWinner(size_t winnerSide, std::string const& reason)
{
    _result.Outcome = "winner";
    _result.Winner = winnerSide == 0 ? _sideA.Label : _sideB.Label;
    _result.WinnerSide = winnerSide == 0 ? "A" : "B";
    _result.Reason = reason;
}

// Nobody won: a draw for the statistics
void PvpTestFightJob::SetDraw(std::string const& endedBy, std::string const& reason)
{
    _result.Outcome = "draw";
    _result.Reason = reason;
    _record.Fight->EndedBy = endedBy;
}

bool PvpTestFightJob::EndByRule()
{
    uint32 const fightMs = _totalMs - _fightStartMs;
    if (fightMs >= sPlayerbotAIConfig.PvpTest.TimeoutSeconds * MsPerSecond)
    {
        SetDraw("limit", Acore::StringFormat("no winner after {} s, ended as a draw",
                                             sPlayerbotAIConfig.PvpTest.TimeoutSeconds));
        _result.Outcome = "timeout";
        return true;
    }

    if (PvpTestSituation::TimeOver(_params.End, fightMs))
    {
        SetDraw("time", Acore::StringFormat("the fight's {} s are over", _params.End.TimeMs / MsPerSecond));
        return true;
    }

    if (!_params.End.GoneMs || !_met)
        return false;

    std::vector<Player*> players;
    for (ObjectGuid const& guid : _members)
        players.push_back(ObjectAccessor::FindConnectedPlayer(guid));

    std::vector<PvpTestSituation::Sight> sights;
    for (size_t index = 0; index < players.size(); ++index)
    {
        PvpTestSituation::Sight sight;
        sight.Side = SideOf(index);
        Player const* player = players[index];
        sight.Alive = player && player->IsInWorld() && player->IsAlive();
        for (size_t other = 0; sight.Alive && !sight.Seen && other < players.size(); ++other)
        {
            Player const* enemy = players[other];
            sight.Seen = SideOf(other) != sight.Side && enemy && enemy->IsInWorld() && enemy->IsAlive() &&
                         enemy->GetMap() == player->GetMap() && enemy->CanSeeOrDetect(player, false, true) &&
                         enemy->IsWithinLOSInMap(player);
        }

        sights.push_back(sight);
    }

    size_t const gone = _sight.Look(_params.End, sights, fightMs);
    if (gone == PvpTestSituation::SightWatch::Nobody)
        return false;

    SetDraw("gone",
            Acore::StringFormat("{} was out of sight for {} s", _names[gone], _params.End.GoneMs / MsPerSecond));
    return true;
}

void PvpTestFightJob::EndFight()
{
    _result.FightMs = _totalMs - _fightStartMs;
    EnterStage(Stage::TearDown);
}

void PvpTestFightJob::UpdateDuel()
{
    PvpTestFightTable::DuelEnd const end = PvpTestFightStats::Instance().Table().GetDuelEnd(_counters);
    if (end.Seen)
    {
        if (end.Type == DUEL_INTERRUPTED && !_duelStarted)
        {
            _result.Outcome = "ended";
            _result.Reason = "the duel was declined or cancelled before it started";
        }
        else if (end.Type == DUEL_INTERRUPTED)
        {
            _result.Outcome = "draw";
            _result.Reason = "the duel was interrupted";
        }
        else
            SetWinner(SideOf(end.Winner), end.Type == DUEL_FLED ? "the loser left the duel area" : "");

        _record.Fight->EndedBy = "duel";
        EndFight();
        return;
    }

    Player* challenger = ObjectAccessor::FindConnectedPlayer(_members[0]);
    Player* challenged = ObjectAccessor::FindConnectedPlayer(_members[_sideASize]);
    if (!challenger || !challenged)
    {
        Fail("a duelist went offline");
        return;
    }

    if (!challenger->duel && !challenged->duel)
    {
        _result.Outcome = "ended";
        _result.Reason = "the duel ended without a result";
        EndFight();
        return;
    }

    _met = true;
    if (EndByRule())
    {
        challenger->DuelComplete(DUEL_INTERRUPTED);
        EndFight();
    }
}

bool PvpTestFightJob::AllPresent()
{
    bool all = true;
    for (size_t index = 0; index < _members.size(); ++index)
    {
        Player const* const player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        switch (PvpTestRecordRules::CheckPresence(player && player->IsInWorld(), _absentChecks[index]))
        {
            case PvpTestRecordRules::Presence::Gone:
                _result.FightMs = _totalMs - _fightStartMs;
                Fail(Acore::StringFormat("{} left the world during the fight", _names[index]));
                return false;
            case PvpTestRecordRules::Presence::Away:
                all = false;
                break;
            case PvpTestRecordRules::Presence::There:
                break;
        }
    }

    return all;
}

// Ends when one side has nobody left alive; the survivors are pointed at living opponents
void PvpTestFightJob::UpdateBrawl()
{
    if (!AllPresent())
        return;

    std::array<std::vector<std::pair<size_t, Player*>>, 2> living;
    for (size_t index = 0; index < _members.size(); ++index)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        if (player && player->IsInWorld() && player->IsAlive())
            living[SideOf(index)].emplace_back(index, player);
    }

    if (living[0].empty() || living[1].empty())
    {
        if (living[0].empty() && living[1].empty())
        {
            _result.Outcome = "draw";
            _result.Reason = "nobody was left alive";
        }
        else
            SetWinner(living[0].empty() ? 1 : 0, "");

        _record.Fight->EndedBy = "dead";
        EndFight();
        return;
    }

    if (!_met && std::any_of(living[0].begin(), living[0].end(),
                             [&living](std::pair<size_t, Player*> const& one)
                             {
                                 return std::any_of(living[1].begin(), living[1].end(),
                                                    [&one](std::pair<size_t, Player*> const& other)
                                                    { return one.second->IsInCombatWith(other.second); });
                             }))
    {
        // VT14: a side that was opened on is a forced fighter from now on, too
        _met = true;
        for (size_t side = 0; side < living.size(); ++side)
        {
            if (PvpTestSituation::Opens(_params.Opens, side))
                continue;

            for (std::pair<size_t, Player*> const& brawler : living[side])
            {
                if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(brawler.second))
                    SetOnSight(botAI, true);
            }
        }
    }

    if (EndByRule())
    {
        EndFight();
        return;
    }

    for (size_t side = 0; side < living.size(); ++side)
    {
        // VT14: whom a side that was opened on fights is its own decision, before and after
        if (!PvpTestSituation::Opens(_params.Opens, side))
            continue;

        std::vector<std::pair<size_t, Player*>> const& enemies = living[1 - side];
        for (std::pair<size_t, Player*> const& brawler : living[side])
        {
            Unit* victim = brawler.second->GetVictim();
            bool const aimed =
                victim && std::any_of(enemies.begin(), enemies.end(), [victim](std::pair<size_t, Player*> const& enemy)
                                      { return enemy.second == victim; });
            if (!aimed)
                Aim(brawler.second, enemies[brawler.first % enemies.size()].second);
        }
    }
}

// The counters of the fight into the record: damage and healing done to or for the other bots, killing blows and
// deaths from the PvP kills, one entry per bot
void PvpTestFightJob::CaptureStats()
{
    for (size_t index = 0; index < _members.size(); ++index)
    {
        size_t const side = SideOf(index);
        PvpTestBotRecord& bot = _record.Sides[side].Bots[index - (side == 0 ? 0 : _sideASize)];
        PvpTestFightTable::Totals const totals = PvpTestFightStats::Instance().Table().Get(_counters, index);
        bot.Damage = totals.Damage;
        bot.Healing = totals.Healing;
        bot.KillingBlows = totals.KillingBlows;
        bot.Deaths = totals.Deaths;

        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        if (PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr)
        {
            // A kill of this tick may not have reached the death hook yet
            botAI->AddPvpTestMissedDeath(totals.Deaths);
            PvpTestCounterBlock const& counters = botAI->GetPvpTestCounters();
            bot.Casts = counters.Executed;
            bot.Cc = counters.Cc;
            bot.Tactics = counters.Tactics;
            PvpTestTakeEndFacts(bot, counters, _totalMs - _fightStartMs);
            PvpTestReadEndState(bot, player);
        }
    }
}

// Every bot that was saved is revived if need be, restored, taken out of combat and sent back to where it was
void PvpTestFightJob::UpdateTearDown()
{
    bool pending = false;
    for (size_t index = 0; index < _members.size(); ++index)
    {
        Origin& origin = _origins[index];
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        if (!player || !origin.Saved || origin.Back)
            continue;

        if (!player->IsInWorld() || player->IsBeingTeleported())
        {
            pending = true;
            continue;
        }

        if (!origin.SentBack)
        {
            if (player->duel)
                player->DuelComplete(DUEL_INTERRUPTED);

            if (!player->IsAlive())
            {
                // The next tick sends it back
                player->ResurrectPlayer(1.0f);
                player->SpawnCorpseBones();
                pending = true;
                continue;
            }

            player->CombatStop(true);
            Restore(player);
            player->UpdatePvP(origin.Pvp, true);
            if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
            {
                botAI->Reset();
                botAI->ResetStrategies(!sRandomPlayerbotMgr.IsRandomBot(player));
            }

            if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
                SetOnSight(botAI, false);
            player->TeleportTo(origin.MapId, origin.X, origin.Y, origin.Z, origin.O);
            origin.SentBack = true;
            pending = true;
            continue;
        }

        if (player->GetMapId() == origin.MapId && player->GetExactDist(origin.X, origin.Y, origin.Z) < BackRadius)
            origin.Back = true;
        else
            pending = true;
    }

    if (pending && _stageMs < TearDownTimeoutMs)
        return;

    FinishTearDown(pending);
}

void PvpTestFightJob::FinishTearDown(bool timedOut)
{
    for (ObjectGuid const& guid : _members)
    {
        Player* player = ObjectAccessor::FindConnectedPlayer(guid);
        if (PlayerbotAI* botAI = player ? GET_PLAYERBOT_AI(player) : nullptr)
            botAI->SetPvpTestCounting(false);
    }

    _forced[0].Release(_sideA.Members);
    _forced[1].Release(_sideB.Members);

    for (size_t index = 0; index < _members.size(); ++index)
    {
        Origin const& origin = _origins[index];
        Player* player = ObjectAccessor::FindConnectedPlayer(_members[index]);
        if (!origin.Saved)
            continue;

        if (!player)
        {
            LOG_INFO("playerbots", "PVPTEST {} {} vs {}: {} is offline, not sent back", _params.Kind, _sideA.Label,
                     _sideB.Label, _names[index]);
            continue;
        }

        // A bot the tear-down did not get to (it timed out) loses its row here; the row is not saved with the bot
        if (!origin.SentBack)
            if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(player))
                SetOnSight(botAI, false);

        bool const sameMap = player->GetMapId() == origin.MapId;
        LOG_INFO("playerbots", "PVPTEST {} {} vs {}: {} back on map {} ({}), {:.1f} yards from where it was",
                 _params.Kind, _sideA.Label, _sideB.Label, _names[index], player->GetMapId(),
                 origin.Back ? "back" : "NOT back",
                 sameMap ? player->GetExactDist(origin.X, origin.Y, origin.Z) : -1.0f);
    }

    if (timedOut)
        _result.Reason += Acore::StringFormat("{}tear-down timed out after {} s", _result.Reason.empty() ? "" : "; ",
                                              TearDownTimeoutMs / MsPerSecond);

    if (_result.Outcome.empty())
        _result.Outcome = "ended";

    _result.TotalMs = _totalMs;
    EnterStage(Stage::Done);
}

PvpTestMatchRecord PvpTestFightJob::BuildRecord() const
{
    PvpTestMatchRecord record = _record;
    record.Outcome = _result.Outcome;
    record.Winner = _result.Winner;
    record.WinnerSide = _result.WinnerSide;
    record.Reason = _result.Reason;
    record.FailedStage = _result.FailedStage;
    record.FightMs = _result.FightMs;
    record.TickMs = PvpTestRecordRules::MeanTickMs(_fightTickSumMs, _fightTicks);
    record.TotalMs = _result.TotalMs ? _result.TotalMs : _totalMs;
    if (record.Outcome.empty())
    {
        // Only reached for a job dropped by the server shutdown
        bool const unfinished = _stage != Stage::Done;
        record.Outcome = unfinished ? "stopped" : "ended";
        if (unfinished)
        {
            record.FailedStage = StageName(_stage);
            record.Reason = "server shutdown";
        }
    }

    return record;
}

std::string PvpTestFightJob::Describe() const
{
    char const* phase = "";
    if (_stage == Stage::Fight)
        phase = _phase == Phase::Arrive ? " (arriving)" : _phase == Phase::Challenge ? " (challenge)" : " (fighting)";

    return Acore::StringFormat("PVPTEST {} {} vs {}: stage {}{} for {} s, total {}, map {}, match {}", _params.Kind,
                               _sideA.Label, _sideB.Label, StageName(_stage), phase, _stageMs / MsPerSecond,
                               FormatDuration(_totalMs), _result.Map.empty() ? "(not there yet)" : _result.Map,
                               _params.MatchId);
}

std::string PvpTestFightJob::ResultLine() const
{
    std::string const head = Acore::StringFormat("PVPTEST {} {} vs {}: ", _params.Kind, _sideA.Label, _sideB.Label);
    std::string const tail =
        Acore::StringFormat(", map {}, match {}", _result.Map.empty() ? "-" : _result.Map, _params.MatchId);
    std::string const reason = _result.Reason.empty() ? "" : " (" + _result.Reason + ")";
    if (_result.Outcome == "failed" || _result.Outcome == "stopped")
        return head + _result.Outcome + " in stage " + _result.FailedStage + reason + tail;

    std::string const durations = Acore::StringFormat(" after {} of fighting (total {})",
                                                      FormatDuration(_result.FightMs), FormatDuration(_result.TotalMs));
    if (_result.Outcome == "winner")
        return head + "Winner: " + _result.Winner + durations + reason + tail;

    return head + _result.Outcome + durations + reason + tail;
}

// ---------------------------------------------------------------------------------------------------------------------
// Manager side: reports and commands

void PvpTestMgr::ReportFight(PvpTestFightJob const& job)
{
    _lastResult = job.ResultLine();
    _lastMembers = job.AllMembers();
    PvpTestRecordWriter::Instance().Write(job.BuildRecord());
    LOG_INFO("playerbots", "{}", _lastResult);
    if (Player* issuer = ObjectAccessor::FindConnectedPlayer(job.GetIssuer()))
        ChatHandler(issuer->GetSession()).SendSysMessage(_lastResult);
}

bool PvpTestMgr::HandleFightCommand(ChatHandler* handler, PvpTestFightParams& params)
{
    PvpTestMgr& manager = Instance();
    if (manager._fightJobs.size() >= PvpTestFightTable::MaxFights)
        return CommandFail(handler, Acore::StringFormat("{} pvptest fights run already", manager._fightJobs.size()));

    if (params.Kind == "duel" && params.Gap > MaxDuelGap)
        return CommandFail(handler, Acore::StringFormat("A duel's gap is at most {:.0f} yards", MaxDuelGap));

    if (!params.PlaceGiven)
    {
        PvpTestConfig const& config = sPlayerbotAIConfig.PvpTest;
        params.Place = {config.FightMap, config.FightX, config.FightY, config.FightZ, config.FightO};
    }

    for (std::unique_ptr<PvpTestFightJob> const& job : manager._fightJobs)
    {
        if (PvpTestFightRules::PlacesTooClose(params.Place, job->GetParams().Place))
            return CommandFail(handler,
                               Acore::StringFormat("Fight {} is within {:.0f} yards of this place (at=)",
                                                   job->GetParams().MatchId, PvpTestFightRules::MinPlaceDistance));
    }

    std::set<ObjectGuid> const inUse = manager.MembersInUse();
    if (!params.Seed)
        params.Seed = urand(1, std::numeric_limits<int32>::max());

    std::string error;
    PvpTestSide sideA;
    PvpTestSide sideB;
    if (!PvpTestFightJob::DrawFactions(params, inUse, error) ||
        !PvpTestFightJob::Resolve(params, sideA, sideB, error) ||
        !CheckStates(params, {sideA.Members.size(), sideB.Members.size()}, error) ||
        !PvpTestFightJob::PrepareSpots(params, sideA.Members.size(), sideB.Members.size(), error))
        return CommandFail(handler, error);

    for (PvpTestSide const* side : {&sideA, &sideB})
    {
        for (ObjectGuid const& guid : side->Members)
        {
            if (inUse.count(guid))
                return CommandFail(handler, "A bot of this fight is in another pvptest job already");
        }
    }

    params.MatchId = Acore::StringFormat("f-{}-{}-{}", params.Kind, GetEpochTime().count(), ++manager._singleCounter);
    WorldSession* session = handler->GetSession();
    ObjectGuid const issuer = session && session->GetPlayer() ? session->GetPlayer()->GetGUID() : ObjectGuid::Empty;
    std::unique_ptr<PvpTestFightJob> job =
        std::make_unique<PvpTestFightJob>(params, std::move(sideA), std::move(sideB), issuer);
    handler->PSendSysMessage("{} (the result follows in the log as PVPTEST and in .playerbots pvptest status)",
                             job->Describe());
    HoldFighters(job->AllMembers(), true);
    manager._fightJobs.push_back(std::move(job));
    return true;
}

bool PvpTestMgr::HandleDuelCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestFightParams params;
    params.Kind = "duel";
    std::string error;
    std::vector<std::string> sides;
    for (std::string const& token : Tokenize(args ? args : ""))
    {
        if (token.find('=') == std::string::npos)
            sides.push_back(token);
        else if (!ParseFightOption(token, params, error))
            return CommandFail(handler, error);
    }

    if (sides.size() != 2)
        return CommandFail(handler, DuelUsage);

    params.SideA = sides[0];
    params.SideB = sides[1];
    return HandleFightCommand(handler, params);
}

bool PvpTestMgr::HandleBrawlCommand(ChatHandler* handler, char const* args)
{
    if (!CheckEnabled(handler))
        return false;

    PvpTestFightParams params;
    params.Kind = "brawl";
    std::string error;
    bool versus = false;
    for (std::string const& token : Tokenize(args ? args : ""))
    {
        if (ToLower(token) == "vs" && !versus)
        {
            versus = true;
            continue;
        }

        if (token.find('=') != std::string::npos)
        {
            if (!ParseFightOption(token, params, error))
                return CommandFail(handler, error);

            continue;
        }

        std::string& side = versus ? params.SideB : params.SideA;
        side += side.empty() ? token : "," + token;
    }

    if (!versus || params.SideA.empty() || params.SideB.empty())
        return CommandFail(handler, BrawlUsage);

    return HandleFightCommand(handler, params);
}
