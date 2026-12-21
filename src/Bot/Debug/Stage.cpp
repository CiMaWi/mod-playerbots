/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "Stage.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "BotWatch.h"
#include "CellImpl.h"
#include "Chat.h"
#include "Creature.h"
#include "CreatureData.h"
#include "DBCStores.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Playerbots.h"
#include "StageFile.h"
#include "StringFormat.h"
#include "TemporarySummon.h"
#include "Timer.h"
#include "WorldLog.h"

std::atomic<bool> Stage::anyStage{false};

namespace
{
// The players that stage at once; each has its own phase bit. The world DB's spawns use bits 0-15 (and map 571's
// game objects 0x7FFFFFFF), so on maps 0, 1 and 530 only the 0xFFFFFFFF spawns share these bits
constexpr std::size_t SLOTS = 8;
constexpr uint32 FIRST_PHASE = 0x10000;
constexpr uint32 STAGE_PHASES = 0xFF0000;
static_assert(((FIRST_PHASE << SLOTS) - FIRST_PHASE) == STAGE_PHASES, "one phase bit per slot");
// A teleport that has not landed by then is given up
constexpr uint32 PLACE_TIMEOUT_MS = 30000;
// Landed: on the case's map, not teleporting, this near the place
constexpr float LAND_YARDS = 5.0f;
// A copy's backstop if no end, logout or stop removed it
constexpr uint32 COPY_BACKSTOP_MS = 30 * 60 * 1000;
// The readout's radius around the player (a case's creatures stand up to about 105 yd off) and the near ring
// for hostile creatures
constexpr float READOUT_YARDS = 150.0f;
constexpr float NEAR_YARDS = 30.0f;
// A mount for a case recorded mounted (Brown Horse, cast triggered: no riding skill asked)
constexpr uint32 SPELL_STAGE_MOUNT = 458;

enum class State
{
    Loaded,   // a list, no case staged
    Placing,  // teleported, waiting for the landing
    Held      // placed, the copies stand held
};

char const* StateName(State state)
{
    switch (state)
    {
        case State::Placing:
            return "placing";
        case State::Held:
            return "held";
        default:
            return "loaded";
    }
}

struct Staging
{
    std::string list;
    std::vector<StageFile::Case> cases;
    int index = -1;
    uint32 tryNumber = 0;
    State state = State::Loaded;
    uint32 placedAt = 0;
    std::vector<ObjectGuid> copies;
    uint32 skipped = 0;
    bool mountedByStage = false;
};

// Only the world thread touches the slots
struct Slot
{
    uint32 key = 0;
    std::unique_ptr<Staging> staging;
};

std::array<Slot, SLOTS> slots;

uint32 PhaseOf(Slot const& slot) { return FIRST_PHASE << static_cast<uint32>(&slot - slots.data()); }

Slot* SlotOf(uint32 key)
{
    auto const found = std::find_if(slots.begin(), slots.end(), [key](Slot const& s) { return s.key == key; });
    return found == slots.end() ? nullptr : &*found;
}

void UpdateAny()
{
    bool const any = std::any_of(slots.begin(), slots.end(), [](Slot const& s) { return s.key != 0; });
    Stage::anyStage.store(any, std::memory_order_relaxed);
}

constexpr char const* STAGE_USAGE =
    "STAGE: usage: .playerbots stage <character>|me load <list> [yes] | next | again | skip | end | status";

// <store>/stage: WorldLog::Dir() is <store>/<instance>/raw/<session> (as Scene's files)
std::filesystem::path StoreStageDir()
{
    std::filesystem::path session(WorldLog::Dir());
    if (!session.has_filename())
        session = session.parent_path();
    return session.parent_path().parent_path().parent_path() / "stage";
}

void Tell(Player* player, std::string const& text)
{
    LOG_INFO("playerbots", "{}", text);
    if (WorldSession* const session = player->GetSession())
        ChatHandler(session).SendSysMessage(text);
}

uint32 NormalPhase(Player* player)
{
    uint32 const byAuras = player->GetPhaseByAuras();
    return byAuras ? byAuras : uint32(PHASEMASK_NORMAL);
}

// The copies the player summoned are removed (they stand on its map: each case removes them before it teleports)
uint32 RemoveCopies(Staging& staging, Player* player)
{
    uint32 removed = 0;
    for (ObjectGuid const& guid : staging.copies)
    {
        Creature* const copy = player->IsInWorld() ? player->GetMap()->GetCreature(guid) : nullptr;
        if (!copy)
            continue;
        if (TempSummon* const summon = copy->ToTempSummon())
            summon->UnSummon();
        else
            copy->DespawnOrUnsummon();
        ++removed;
    }
    staging.copies.clear();
    return removed;
}

// The copy's level as recorded: its health scaled by the base stats of the two levels (keeps the rank's modifier);
// its damage stays the template level's
void SetCopyLevel(Creature* copy, uint32 level)
{
    uint8 const from = copy->GetLevel();
    if (!level || level == from)
        return;

    CreatureTemplate const* const info = copy->GetCreatureTemplate();
    CreatureBaseStats const* const before = sObjectMgr->GetCreatureBaseStats(from, info->unit_class);
    CreatureBaseStats const* const after = sObjectMgr->GetCreatureBaseStats(uint8(level), info->unit_class);
    copy->SetLevel(uint8(level));
    if (!before || !after)
        return;

    uint64 const base = std::max<uint32>(1, before->GenerateHealth(info));
    uint32 const health =
        std::max<uint32>(1, uint32(uint64(copy->GetCreateHealth()) * after->GenerateHealth(info) / base));
    copy->SetCreateHealth(health);
    copy->SetMaxHealth(health);
    copy->SetHealth(health);
    copy->SetStatFlatModifier(UNIT_MOD_HEALTH, BASE_VALUE, float(health));
}

void SummonCopies(Staging& staging, Player* player)
{
    StageFile::Case const& c = staging.cases[staging.index];
    staging.skipped = 0;
    for (StageFile::Unit const& unit : c.units)
    {
        // Summoned by the player, so born in its phase (Map::SummonCreature takes the summoner's)
        TempSummon* const copy = sObjectMgr->GetCreatureTemplate(unit.entry)
                                     ? player->SummonCreature(unit.entry, unit.x, unit.y, unit.z, unit.o,
                                                              TEMPSUMMON_TIMED_DESPAWN, COPY_BACKSTOP_MS)
                                     : nullptr;
        if (!copy)
        {
            ++staging.skipped;
            continue;
        }
        SetCopyLevel(copy, unit.level);
        copy->SetReactState(REACT_PASSIVE);
        copy->GetMotionMaster()->Clear();
        copy->GetMotionMaster()->MoveIdle();
        copy->SetControlled(true, UNIT_STATE_ROOT);
        staging.copies.push_back(copy->GetGUID());
    }
}

// The phase back and the copies gone; the slot is freed. A player in GM mode keeps GM's phase
uint32 EndStage(Slot& slot, Player* player)
{
    uint32 removed = 0;
    if (slot.staging && player)
    {
        removed = RemoveCopies(*slot.staging, player);
        if (!player->IsGameMaster())
            player->SetPhaseMask(NormalPhase(player), true);
        if (slot.staging->mountedByStage && player->IsMounted())
            player->RemoveAurasByType(SPELL_AURA_MOUNTED);
    }
    slot.staging.reset();
    slot.key = 0;
    UpdateAny();
    return removed;
}

// The case at staging.index: copies of the last one removed, out of combat, alive, the stage's phase, level, health,
// then the teleport; Update summons the copies once the player has landed
std::string StageCase(Slot& slot, Player* player)
{
    Staging& staging = *slot.staging;
    StageFile::Case const& c = staging.cases[staging.index];
    RemoveCopies(staging, player);
    player->CombatStop(true);
    if (!player->IsAlive())
    {
        player->ResurrectPlayer(1.0f);
        player->SpawnCorpseBones();
    }
    player->SetPhaseMask(PhaseOf(slot), true);
    if (player->GetLevel() != c.level)
    {
        player->GiveLevel(uint8(c.level));
        player->InitTalentForLevel();
        player->SetUInt32Value(PLAYER_XP, 0);
    }
    player->SetHealth(std::max<uint32>(1, uint32(uint64(player->GetMaxHealth()) * c.healthPct / 100)));
    if (!c.mounted && player->IsMounted())
        player->RemoveAurasByType(SPELL_AURA_MOUNTED);

    if (!player->TeleportTo(c.map, c.x, c.y, c.z, c.o))
    {
        staging.state = State::Loaded;
        return Acore::StringFormat("case {} {}: the teleport was refused", staging.index + 1, c.name);
    }
    staging.state = State::Placing;
    staging.placedAt = getMSTime();
    return Acore::StringFormat("case {}/{} {} try {}: level {} health {}%{}, {} copies follow the landing",
                               staging.index + 1, staging.cases.size(), c.name, staging.tryNumber, c.level, c.healthPct,
                               c.mounted ? " mounted" : "", c.units.size());
}

// Every creature in READOUT_YARDS, whatever its phase (the core's grid workers skip other phases). A copy is one the
// player summoned into a stage's phase: one left behind after an end is still counted, a creature a fixture summoned
// beside the player in the world's phase is not
struct Readout
{
    Player* player;
    uint32 copies = 0;
    uint32 copiesAlive = 0;
    uint32 copiesAtClient = 0;
    uint32 copiesHostile = 0;
    uint32 world = 0;
    uint32 worldInPhase = 0;
    uint32 worldAtClient = 0;
    uint32 worldFighting = 0;
    uint32 worldHostileNear = 0;

    void Visit(CreatureMapType& m)
    {
        for (CreatureMapType::iterator itr = m.begin(); itr != m.end(); ++itr)
        {
            Creature* const creature = itr->GetSource();
            float const distance = player->GetExactDist(creature);
            if (!creature->IsInWorld() || distance > READOUT_YARDS)
                continue;

            TempSummon const* const summon = creature->ToTempSummon();
            uint32 const phase = creature->GetPhaseMask();
            if (summon && summon->GetSummonerGUID() == player->GetGUID() && (phase & STAGE_PHASES) &&
                phase != uint32(PHASEMASK_ANYWHERE))
            {
                ++copies;
                copiesAlive += creature->IsAlive() ? 1 : 0;
                copiesAtClient += player->HaveAtClient(creature) ? 1 : 0;
                copiesHostile += creature->IsHostileTo(player) ? 1 : 0;
                continue;
            }
            ++world;
            worldInPhase += player->InSamePhase(creature) ? 1 : 0;
            worldAtClient += player->HaveAtClient(creature) ? 1 : 0;
            worldFighting += creature->GetVictim() == player || creature->IsInCombatWith(player) ? 1 : 0;
            worldHostileNear += distance <= NEAR_YARDS && creature->IsAlive() && creature->IsHostileTo(player) ? 1 : 0;
        }
    }

    template <class NOT_INTERESTED>
    void Visit(GridRefMgr<NOT_INTERESTED>&)
    {
    }
};

std::string Status(Slot const* slot, Player* player)
{
    std::string stage = "none";
    std::size_t listed = 0;
    uint32 skipped = 0;
    if (slot && slot->staging)
    {
        Staging const& s = *slot->staging;
        bool const staged = s.index >= 0;
        listed = staged ? s.cases[s.index].units.size() : 0;
        skipped = s.skipped;
        stage = Acore::StringFormat("list {} case {}/{} {} try {} {}", s.list, s.index + 1, s.cases.size(),
                                    staged ? s.cases[s.index].name : "-", s.tryNumber, StateName(s.state));
    }

    Readout readout{player};
    Cell::VisitObjects(player, readout, READOUT_YARDS);
    return Acore::StringFormat(
        "{}; map {} pos {:.1f} {:.1f} {:.1f}; level {} health {:.0f}%; phase 0x{:X}; copies {}/{} alive {} at client "
        "{} "
        "hostile {} skipped {}; world in {:.0f} yd {}: in phase {}, at client {}, fighting {}, hostile in {:.0f} yd "
        "{}; combat {}",
        stage, player->GetMapId(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
        player->GetLevel(), player->GetHealthPct(), player->GetPhaseMask(), readout.copies, listed, readout.copiesAlive,
        readout.copiesAtClient, readout.copiesHostile, skipped, READOUT_YARDS, readout.world, readout.worldInPhase,
        readout.worldAtClient, readout.worldFighting, NEAR_YARDS, readout.worldHostileNear,
        player->IsInCombat() ? "yes" : "no");
}

std::string Load(Slot& slot, Player* player, std::string const& list, bool yes)
{
    if (!WorldLog::Active())
        return "WORLDLOG off: Playerbots.WorldLog.Dir was empty at startup, no store to read the list from";
    if (!StageFile::IsListName(list))
        return Acore::StringFormat("'{}' is no list name (a-z, 0-9, -)", list);

    std::filesystem::path const file = StoreStageDir() / (list + ".txt");
    std::ifstream in(file);
    if (!in)
        return Acore::StringFormat("no list file {} (node tools/awareness/scene.js stage {} writes it)", file.string(),
                                   list);
    StageFile::Parsed parsed = StageFile::Parse(in);
    if (!parsed.faults.empty())
        return Acore::StringFormat("{}: {} faults, the first {}", file.string(), parsed.faults.size(),
                                   parsed.faults.front());

    uint32 refused = 0;
    std::erase_if(parsed.cases,
                  [&refused, yes](StageFile::Case const& c)
                  {
                      MapEntry const* const entry = sMapStore.LookupEntry(c.map);
                      bool const out = !entry || (!yes && StageFile::NeedsYes(c.map, entry->Instanceable()));
                      refused += out ? 1 : 0;
                      return out;
                  });
    if (parsed.cases.empty())
        return Acore::StringFormat("{}: no case to stage ({} refused: an instance or Northrend needs yes)", list,
                                   refused);

    // A list loaded over a staged case ends that case first
    if (slot.staging)
        RemoveCopies(*slot.staging, player);
    if (!player->IsGameMaster())
        player->SetPhaseMask(NormalPhase(player), true);
    slot.staging = std::make_unique<Staging>();
    slot.staging->list = list;
    slot.staging->cases = std::move(parsed.cases);
    slot.key = player->GetGUID().GetCounter();
    UpdateAny();
    return Acore::StringFormat("list {}: {} cases ({} refused), the first {}; next stages it", list,
                               slot.staging->cases.size(), refused, slot.staging->cases.front().name);
}
}  // namespace

void Stage::Update()
{
    for (Slot& slot : slots)
    {
        if (!slot.key || !slot.staging)
            continue;

        // Not in the world while a far teleport or a login runs: its next tick
        Player* const player = ObjectAccessor::FindPlayer(ObjectGuid::Create<HighGuid::Player>(slot.key));
        if (!player)
            continue;

        Staging& staging = *slot.staging;
        if (player->IsGameMaster() || BotWatch::IsWatcher(player))
        {
            uint32 const removed = EndStage(slot, player);
            Tell(player, Acore::StringFormat("STAGE {}: ended, {} on ({} copies removed)", player->GetName(),
                                             player->IsGameMaster() ? "GM mode" : "the bot watch", removed));
            continue;
        }
        if (staging.state == State::Loaded)
            continue;

        // Anything else that set the phase (an aura) is undone: the world must stay out of sight
        uint32 const phase = PhaseOf(slot);
        if (player->GetPhaseMask() != phase)
            player->SetPhaseMask(phase, true);

        if (staging.state != State::Placing)
            continue;

        StageFile::Case const& c = staging.cases[staging.index];
        if (!player->IsBeingTeleported() && player->GetMapId() == c.map &&
            player->GetExactDist2d(c.x, c.y) <= LAND_YARDS)
        {
            if (c.mounted && !player->IsMounted())
            {
                player->CastSpell(player, SPELL_STAGE_MOUNT, true);
                staging.mountedByStage = player->IsMounted();
            }
            SummonCopies(staging, player);
            staging.state = State::Held;
            Tell(player, Acore::StringFormat("STAGE {}: case {} {} try {}: placed, {} copies held ({} skipped)",
                                             player->GetName(), staging.index + 1, c.name, staging.tryNumber,
                                             staging.copies.size(), staging.skipped));
        }
        else if (getMSTimeDiff(staging.placedAt, getMSTime()) > PLACE_TIMEOUT_MS)
        {
            staging.state = State::Loaded;
            Tell(player, Acore::StringFormat("STAGE {}: case {} {}: the teleport did not land in {} s; again tries it",
                                             player->GetName(), staging.index + 1, c.name, PLACE_TIMEOUT_MS / 1000));
        }
    }
}

void Stage::OnLogout(Player* player)
{
    Slot* const slot = SlotOf(player->GetGUID().GetCounter());
    if (!slot)
        return;

    uint32 const removed = EndStage(*slot, player);
    LOG_INFO("playerbots", "STAGE {}: logout, the stage ends ({} copies removed)", player->GetName(), removed);
}

bool Stage::HandleCommand(ChatHandler* handler, char const* args)
{
    std::istringstream in(args ? args : "");
    std::string who;
    std::string verb;
    std::string list;
    std::string yes;
    in >> who >> verb >> list >> yes;
    static std::array<std::string_view, 6> const verbs = {"load", "next", "again", "skip", "end", "status"};
    if (who.empty() || std::find(verbs.begin(), verbs.end(), verb) == verbs.end() || (verb == "load" && list.empty()))
    {
        handler->SendSysMessage(STAGE_USAGE);
        return true;
    }

    WorldSession* const session = handler->GetSession();
    Player* player = nullptr;
    if (who == "me")
        player = session ? session->GetPlayer() : nullptr;
    else
        player = normalizePlayerName(who) ? ObjectAccessor::FindPlayerByName(who) : nullptr;
    if (!player || !player->IsInWorld())
    {
        handler->PSendSysMessage("STAGE: no character {} in the world", who == "me" ? "of the console" : who);
        return true;
    }

    std::string const name = player->GetName();
    Slot* slot = SlotOf(player->GetGUID().GetCounter());
    if (verb == "status")
    {
        handler->PSendSysMessage("STAGE {}: {}", name, Status(slot, player));
        return true;
    }
    if (verb == "end")
    {
        if (!slot)
            handler->PSendSysMessage("STAGE {}: no stage", name);
        else
        {
            uint32 const removed = EndStage(*slot, player);
            handler->PSendSysMessage("STAGE {}: ended, {} copies removed, phase 0x{:X}", name, removed,
                                     player->GetPhaseMask());
        }
        return true;
    }

    // Refusals before anything changes: a bot's own AI moves it; GM mode and the watch see every phase
    if (GET_PLAYERBOT_AI(player))
    {
        handler->PSendSysMessage("STAGE {}: is a bot; the stage is for a player", name);
        return true;
    }
    if (player->IsGameMaster())
    {
        handler->PSendSysMessage("STAGE {}: GM mode is on and sees every phase; .gm off first", name);
        return true;
    }
    if (BotWatch::IsWatcher(player))
    {
        handler->PSendSysMessage(
            "STAGE {}: watches a bot (its copy is in the world's phase); .playerbots watch off first", name);
        return true;
    }

    if (verb == "load")
    {
        if (!slot)
        {
            auto const open = std::find_if(slots.begin(), slots.end(), [](Slot const& s) { return !s.key; });
            if (open == slots.end())
            {
                handler->PSendSysMessage("STAGE {}: {} players stage already, none more", name, SLOTS);
                return true;
            }
            slot = &*open;
        }
        handler->PSendSysMessage("STAGE {}: {}", name, Load(*slot, player, list, yes == "yes"));
        return true;
    }

    if (!slot || !slot->staging)
    {
        handler->PSendSysMessage("STAGE {}: no list; .playerbots stage {} load <list> first", name, name);
        return true;
    }
    Staging& staging = *slot->staging;
    if (verb == "again")
    {
        if (staging.index < 0)
        {
            handler->PSendSysMessage("STAGE {}: no case staged yet; next stages the first", name);
            return true;
        }
        ++staging.tryNumber;
    }
    else
    {
        // next goes on after a try, skip leaves the try (AU42 writes it as such)
        if (staging.index + 1 >= int(staging.cases.size()))
        {
            handler->PSendSysMessage("STAGE {}: the list's end ({} cases); again or end", name, staging.cases.size());
            return true;
        }
        ++staging.index;
        staging.tryNumber = 1;
    }
    handler->PSendSysMessage("STAGE {}: {}", name, StageCase(*slot, player));
    return true;
}
