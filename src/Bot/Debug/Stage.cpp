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
#include "GameObject.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "Playerbots.h"
#include "Scene.h"
#include "StageFile.h"
#include "StringFormat.h"
#include "TemporarySummon.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldPacket.h"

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
// A copy's and the marker's backstop if no end, logout or stop removed them
constexpr uint32 COPY_BACKSTOP_MS = 30 * 60 * 1000;
constexpr uint32 MARKER_BACKSTOP_S = 30 * 60;
// The goal's marker (Beacon Torch, a plain object) and the cue's interval: a minimap ping and a line with yards and
// direction
constexpr uint32 MARKER_ENTRY = 176093;
constexpr uint32 CUE_MS = 5000;
// The readout's radius around the player (a case's creatures stand up to about 105 yd off) and the near ring
// for hostile creatures; a copy this far from where it was placed has moved
constexpr float READOUT_YARDS = 150.0f;
constexpr float NEAR_YARDS = 30.0f;
constexpr float MOVED_YARDS = 0.5f;
// A mount for a case recorded mounted (Brown Horse, cast triggered: no riding skill asked)
constexpr uint32 SPELL_STAGE_MOUNT = 458;

enum class State
{
    Loaded,   // a list, no case staged
    Placing,  // teleported, waiting for the landing
    Held,     // placed, the copies stand held until the first step
    Running,  // the try runs: the copies follow their record, the player is recorded
    Ended     // the try ended (goal, done, death); next, again, skip or end go on
};

char const* StateName(State state)
{
    switch (state)
    {
        case State::Placing:
            return "placing";
        case State::Held:
            return "held";
        case State::Running:
            return "running";
        case State::Ended:
            return "ended";
        default:
            return "loaded";
    }
}

// A copy of a recorded creature: its unit line, its react state before the hold, where it was placed and its next
// track point; `noticed` once it has the player as victim or fights it (its AI leads then), `own` once its record
// ended (it wanders by its radius)
struct Copy
{
    ObjectGuid guid;
    std::size_t unit = 0;
    ReactStates react = REACT_AGGRESSIVE;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    std::size_t next = 0;
    bool noticed = false;
    bool own = false;
};

struct Staging
{
    std::string list;
    std::vector<StageFile::Case> cases;
    int index = -1;
    uint32 tryNumber = 0;
    State state = State::Loaded;
    uint32 placedAt = 0;
    // The placed case's map and instance, where its copies and marker stand
    uint32 mapId = 0;
    uint32 instanceId = 0;
    uint32 heldAt = 0;
    uint32 releasedAt = 0;
    uint32 cueAt = 0;
    // Where the player stood when the copies were placed: the first step is measured from here
    float fromX = 0.0f;
    float fromY = 0.0f;
    std::vector<Copy> copies;
    ObjectGuid marker;
    uint32 skipped = 0;
    bool mountedByStage = false;
    bool recording = false;
    StageFile::End lastEnd = StageFile::End::None;
};

// Only the world thread changes the slots; the death hook reads a key while no command or world tick runs (a map
// update) and marks `died`, which the next world tick takes
struct Slot
{
    uint32 key = 0;
    std::unique_ptr<Staging> staging;
    std::atomic<bool> died{false};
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
    "STAGE: usage: .playerbots stage <character>|me load <list> [yes] | next | again | "
    "skip | done | end | status";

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

// The case's map (world thread, no map updates run): the copies stay there when the player leaves it
Map* CaseMap(Staging const& staging)
{
    return staging.copies.empty() && !staging.marker ? nullptr : sMapMgr->FindMap(staging.mapId, staging.instanceId);
}

// The copies and the marker are removed on the case's map, wherever the player stands now
uint32 RemoveCopies(Staging& staging, Player* player)
{
    uint32 removed = 0;
    Map* const map = CaseMap(staging);
    for (Copy const& each : staging.copies)
    {
        Creature* const copy = map ? map->GetCreature(each.guid) : nullptr;
        if (!copy)
            continue;
        if (TempSummon* const summon = copy->ToTempSummon())
            summon->UnSummon();
        else
            copy->DespawnOrUnsummon();
        ++removed;
    }
    if (GameObject* const marker = map && staging.marker ? map->GetGameObject(staging.marker) : nullptr)
    {
        if (marker->GetOwnerGUID() == player->GetGUID())
            player->RemoveGameObject(marker, true);
        else
            marker->DespawnOrUnsummon();
    }
    staging.copies.clear();
    staging.marker.Clear();
    return removed;
}

// A placed try (held or running) ends: its recording written to the stage's tries, its line appended to the list's
// results; then the state is ended
void FinishTry(Staging& staging, Player* player, StageFile::End end)
{
    if (staging.state != State::Held && staging.state != State::Running)
        return;

    StageFile::Case const& c = staging.cases[staging.index];
    uint32 const now = getMSTime();
    StageFile::Result result;
    result.list = staging.list;
    result.caseName = c.name;
    result.tryNumber = staging.tryNumber;
    result.end = end;
    result.firstMoveMs =
        staging.state == State::Running ? int64(getMSTimeDiff(staging.heldAt, staging.releasedAt)) : int64(-1);
    result.ms = getMSTimeDiff(staging.heldAt, now);
    result.source = c.source;
    result.tMs = c.tMs;

    std::filesystem::path const dir = StoreStageDir();
    std::string written = "no step, not recorded";
    if (staging.recording)
    {
        std::filesystem::path const file =
            dir / "tries" / SceneFormat::SafeName(c.name) /
            StageFile::TryFileName(WorldLog::NowMs(), staging.list, c.name, staging.tryNumber);
        if (Scene::StopPlayer(player, file.string(), written))
            result.file = file.generic_string();
        staging.recording = false;
    }

    // One short line per try, appended on the world thread as the list itself was read (a command's pace)
    std::ofstream results(dir / (staging.list + "-results.jsonl"), std::ios::app | std::ios::binary);
    results << StageFile::ResultLine(result) << '\n';

    staging.lastEnd = end;
    staging.state = State::Ended;
    Tell(player,
         Acore::StringFormat("STAGE {}: case {} {} try {}: {} after {:.1f} s{}; {}", player->GetName(),
                             staging.index + 1, c.name, staging.tryNumber, StageFile::EndWord(end), result.ms / 1000.0,
                             result.firstMoveMs < 0
                                 ? std::string(", no step")
                                 : Acore::StringFormat(", first step after {:.1f} s", result.firstMoveMs / 1000.0),
                             written));
}

// The try ends and nothing of it goes on: copies and marker gone, out of combat
uint32 CloseTry(Staging& staging, Player* player, StageFile::End end)
{
    FinishTry(staging, player, end);
    uint32 const removed = RemoveCopies(staging, player);
    player->CombatStop(true);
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

// The player has landed: the copies, held, and the goal's marker; the place it stands is the first step's reference
void PlaceCopies(Staging& staging, Player* player)
{
    StageFile::Case const& c = staging.cases[staging.index];
    staging.skipped = 0;
    for (std::size_t i = 0; i < c.units.size(); ++i)
    {
        StageFile::Unit const& unit = c.units[i];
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
        bool const home = unit.homeX != 0.0f || unit.homeY != 0.0f;
        copy->SetHomePosition(home ? unit.homeX : unit.x, home ? unit.homeY : unit.y, home ? unit.homeZ : unit.z,
                              unit.o);
        Copy held;
        held.guid = copy->GetGUID();
        held.unit = i;
        held.react = copy->GetReactState();
        held.x = unit.x;
        held.y = unit.y;
        held.z = unit.z;
        copy->SetReactState(REACT_PASSIVE);
        copy->GetMotionMaster()->Clear();
        copy->GetMotionMaster()->MoveIdle();
        copy->SetControlled(true, UNIT_STATE_ROOT);
        staging.copies.push_back(held);
    }
    if (c.hasGoal)
        if (GameObject* const marker = player->SummonGameObject(MARKER_ENTRY, c.goalX, c.goalY, c.goalZ, 0.0f, 0.0f,
                                                                0.0f, 0.0f, 0.0f, MARKER_BACKSTOP_S))
            staging.marker = marker->GetGUID();

    staging.mapId = player->GetMapId();
    staging.instanceId = player->GetInstanceId();
    staging.fromX = player->GetPositionX();
    staging.fromY = player->GetPositionY();
    staging.heldAt = getMSTime();
    staging.cueAt = staging.heldAt;
    staging.state = State::Held;
}

// The first step: the copies go (their react state back, unrooted) and the player's recording starts
void Release(Staging& staging, Player* player)
{
    staging.state = State::Running;
    staging.releasedAt = getMSTime();
    std::string const why = Scene::StartPlayer(player);
    staging.recording = why.empty();
    if (!why.empty())
        Tell(player, Acore::StringFormat("STAGE {}: the try is not recorded: {}", player->GetName(), why));

    Map* const map = player->GetMap();
    for (Copy const& each : staging.copies)
        if (Creature* const copy = map->GetCreature(each.guid))
        {
            copy->SetControlled(false, UNIT_STATE_ROOT);
            copy->SetReactState(each.react);
            copy->GetMotionMaster()->Clear();
            copy->GetMotionMaster()->MoveIdle();
        }
}

// Each copy follows its recorded places at their pace until it notices the player or the case's record ends; then
// its own AI (the fight it started, or a wander by its radius)
void Drive(Staging& staging, Player* player)
{
    StageFile::Case const& c = staging.cases[staging.index];
    uint32 const elapsed = getMSTimeDiff(staging.releasedAt, getMSTime());
    uint32 const recordEnd = StageFile::RecordEndMs(c);
    Map* const map = player->GetMap();
    for (Copy& each : staging.copies)
    {
        if (each.noticed || each.own)
            continue;
        Creature* const copy = map->GetCreature(each.guid);
        if (!copy || !copy->IsAlive())
            continue;
        if (copy->GetVictim() == player || copy->IsInCombatWith(player))
        {
            each.noticed = true;
            continue;
        }

        StageFile::Unit const& unit = c.units[each.unit];
        std::size_t const past = StageFile::DuePast(unit.track, each.next, elapsed);
        if (past > each.next)
        {
            StageFile::TrackPoint const& to = unit.track[past - 1];
            StageFile::TrackPoint const from =
                past >= 2 ? unit.track[past - 2] : StageFile::TrackPoint{0, unit.x, unit.y, unit.z};
            copy->GetMotionMaster()->MovePoint(0, to.x, to.y, to.z, FORCED_MOVEMENT_NONE,
                                               StageFile::Pace(from.x, from.y, from.z, from.dtMs, to));
            each.next = past;
        }
        if (each.next >= unit.track.size() && elapsed >= recordEnd)
        {
            each.own = true;
            if (unit.wander > 0.0f)
                copy->GetMotionMaster()->MoveRandom(unit.wander);
        }
    }
}

// Every CUE_MS: a minimap ping at the goal and a line with its yards and direction
void Cue(Staging& staging, Player* player)
{
    StageFile::Case const& c = staging.cases[staging.index];
    uint32 const now = getMSTime();
    if (!c.hasGoal || getMSTimeDiff(staging.cueAt, now) < CUE_MS)
        return;
    staging.cueAt = now;

    WorldPacket ping(MSG_MINIMAP_PING, 8 + 4 + 4);
    ping << player->GetGUID();
    ping << c.goalX;
    ping << c.goalY;
    player->SendDirectMessage(&ping);
    if (WorldSession* const session = player->GetSession())
        ChatHandler(session).PSendSysMessage(
            "STAGE: the goal {:.0f} yd {}",
            StageFile::Flat(player->GetPositionX(), player->GetPositionY(), c.goalX, c.goalY),
            StageFile::Compass(player->GetPositionX(), player->GetPositionY(), c.goalX, c.goalY));
}

// The stage ends: its try (if one was placed) with `how`, the copies gone, the phase back, the stage's mount off; the
// slot is freed. A player in GM mode keeps GM's phase
uint32 EndStage(Slot& slot, Player* player, StageFile::End how)
{
    uint32 removed = 0;
    if (slot.staging && player)
    {
        removed = CloseTry(*slot.staging, player, how);
        if (!player->IsGameMaster())
            player->SetPhaseMask(NormalPhase(player), true);
        if (slot.staging->mountedByStage && player->IsMounted())
            player->RemoveAurasByType(SPELL_AURA_MOUNTED);
    }
    slot.staging.reset();
    slot.key = 0;
    slot.died.store(false, std::memory_order_relaxed);
    UpdateAny();
    return removed;
}

// The case at staging.index (the command closed the last try): nothing of it left, out of combat, alive, the stage's
// phase, level, health, then the teleport; Update places the copies once the player has landed. A refused teleport
// gives the world's phase back
std::string StageCase(Slot& slot, Player* player)
{
    Staging& staging = *slot.staging;
    StageFile::Case const& c = staging.cases[staging.index];
    CloseTry(staging, player, StageFile::End::Skip);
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
        player->SetPhaseMask(NormalPhase(player), true);
        return Acore::StringFormat("case {} {}: the teleport was refused", staging.index + 1, c.name);
    }
    staging.state = State::Placing;
    staging.placedAt = getMSTime();
    return Acore::StringFormat("case {}/{} {} try {}: level {} health {}%{}, {} copies follow the landing",
                               staging.index + 1, staging.cases.size(), c.name, staging.tryNumber, c.level, c.healthPct,
                               c.mounted ? " mounted" : "", c.units.size());
}

// Every creature and the stage's markers in READOUT_YARDS, whatever their phase (the core's grid workers skip other
// phases). A copy is one the player summoned into a stage's phase: one left behind after an end is still counted, a
// creature a fixture summoned beside the player in the world's phase is not
struct Readout
{
    Player* player;
    uint32 copies = 0;
    uint32 copiesAlive = 0;
    uint32 copiesAtClient = 0;
    uint32 copiesHostile = 0;
    uint32 markers = 0;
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

    void Visit(GameObjectMapType& m)
    {
        for (GameObjectMapType::iterator itr = m.begin(); itr != m.end(); ++itr)
        {
            GameObject* const go = itr->GetSource();
            uint32 const phase = go->GetPhaseMask();
            markers += go->IsInWorld() && go->GetEntry() == MARKER_ENTRY && (phase & STAGE_PHASES) &&
                               phase != uint32(PHASEMASK_ANYWHERE) && player->GetExactDist(go) <= READOUT_YARDS
                           ? 1
                           : 0;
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
    uint32 moved = 0;
    uint32 noticed = 0;
    if (slot && slot->staging)
    {
        Staging const& s = *slot->staging;
        bool const staged = s.index >= 0;
        listed = staged ? s.cases[s.index].units.size() : 0;
        skipped = s.skipped;
        stage = Acore::StringFormat("list {} case {}/{} {} try {} {} last {}", s.list, s.index + 1, s.cases.size(),
                                    staged ? s.cases[s.index].name : "-", s.tryNumber, StateName(s.state),
                                    StageFile::EndWord(s.lastEnd));
        Map* const map = CaseMap(s);
        for (Copy const& each : s.copies)
        {
            noticed += each.noticed ? 1 : 0;
            if (Creature const* const copy = map ? map->GetCreature(each.guid) : nullptr)
                moved += copy->GetExactDist(each.x, each.y, each.z) > MOVED_YARDS ? 1 : 0;
        }
    }

    Readout readout{player};
    Cell::VisitObjects(player, readout, READOUT_YARDS);
    return Acore::StringFormat(
        "{}; map {} pos {:.1f} {:.1f} {:.1f}; level {} health {:.0f}%; phase 0x{:X}; copies {}/{} alive {} at client "
        "{} hostile {} skipped {} moved {} noticed {} markers {}; world in {:.0f} yd {}: in phase {}, at client {}, "
        "fighting {}, hostile in {:.0f} yd {}; combat {} alive {}",
        stage, player->GetMapId(), player->GetPositionX(), player->GetPositionY(), player->GetPositionZ(),
        player->GetLevel(), player->GetHealthPct(), player->GetPhaseMask(), readout.copies, listed, readout.copiesAlive,
        readout.copiesAtClient, readout.copiesHostile, skipped, moved, noticed, readout.markers, READOUT_YARDS,
        readout.world, readout.worldInPhase, readout.worldAtClient, readout.worldFighting, NEAR_YARDS,
        readout.worldHostileNear, player->IsInCombat() ? "yes" : "no", player->IsAlive() ? "yes" : "no");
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

    // A list loaded over a staged case ends that case first, as `end` would (its try, copies, mount, phase)
    if (slot.staging)
    {
        CloseTry(*slot.staging, player, StageFile::End::Skip);
        if (slot.staging->mountedByStage && player->IsMounted())
            player->RemoveAurasByType(SPELL_AURA_MOUNTED);
    }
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

// The placing state: the copies placed once the player has landed; a teleport that never landed gives the world's
// phase back
void UpdatePlacing(Slot& slot, Player* player)
{
    Staging& staging = *slot.staging;
    StageFile::Case const& c = staging.cases[staging.index];
    if (!player->IsBeingTeleported() && player->GetMapId() == c.map && player->GetExactDist2d(c.x, c.y) <= LAND_YARDS)
    {
        if (c.mounted && !player->IsMounted())
        {
            player->CastSpell(player, SPELL_STAGE_MOUNT, true);
            staging.mountedByStage = player->IsMounted();
        }
        PlaceCopies(staging, player);
        Tell(player, Acore::StringFormat("STAGE {}: case {} {} try {}: placed, {} copies held ({} skipped); the first "
                                         "step lets them go",
                                         player->GetName(), staging.index + 1, c.name, staging.tryNumber,
                                         staging.copies.size(), staging.skipped));
    }
    else if (getMSTimeDiff(staging.placedAt, getMSTime()) > PLACE_TIMEOUT_MS)
    {
        staging.state = State::Loaded;
        player->SetPhaseMask(NormalPhase(player), true);
        Tell(player, Acore::StringFormat("STAGE {}: case {} {}: the teleport did not land in {} s; again tries it",
                                         player->GetName(), staging.index + 1, c.name, PLACE_TIMEOUT_MS / 1000));
    }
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
        // A death since the last tick (the hook), even when the player is alive again by now
        bool const died = slot.died.exchange(false, std::memory_order_relaxed) || !player->IsAlive();
        if (player->IsGameMaster() || BotWatch::IsWatcher(player))
        {
            bool const gm = player->IsGameMaster();
            uint32 const removed = EndStage(slot, player, StageFile::End::Skip);
            Tell(player, Acore::StringFormat("STAGE {}: ended, {} on ({} copies removed)", player->GetName(),
                                             gm ? "GM mode" : "the bot watch", removed));
            continue;
        }
        if (staging.state == State::Loaded)
            continue;

        // A placed case whose player left its map or instance (hearth, teleport, summon, battleground) ends: its
        // copies are removed on the case's map and the new map keeps the world's phase
        if (staging.state != State::Placing &&
            StageFile::LeftCase(staging.mapId, staging.instanceId, player->GetMapId(), player->GetInstanceId()))
        {
            uint32 const removed = EndStage(slot, player, StageFile::End::Skip);
            Tell(player, Acore::StringFormat("STAGE {}: left the case's map, the stage ends ({} copies removed)",
                                             player->GetName(), removed));
            continue;
        }

        // Anything else that set the phase (an aura) is undone: the world must stay out of sight
        uint32 const phase = PhaseOf(slot);
        if (player->GetPhaseMask() != phase)
            player->SetPhaseMask(phase, true);

        if (staging.state == State::Placing)
        {
            UpdatePlacing(slot, player);
            continue;
        }

        // Death: the try is written with its frame at death, then the player revived on the spot at full health (no
        // ghost run; the next tick comes before a human can release), the stage's phase kept
        if (StageFile::TickEnd(!died, false) == StageFile::End::Died)
        {
            // The frame at death, taken here before the try is written: the death hook's frame did not reach a
            // staged kill's file (AU42's run), and the revival below comes before a later one could
            Scene::SamplePlayer(player, true);
            CloseTry(staging, player, StageFile::End::Died);
            if (!player->IsAlive())
            {
                player->ResurrectPlayer(1.0f);
                player->SpawnCorpseBones();
            }
            player->SetPhaseMask(phase, true);
            staging.state = State::Ended;
            Tell(player, Acore::StringFormat("STAGE {}: died, revived on the spot; next, again, skip or end",
                                             player->GetName()));
            continue;
        }

        if (staging.state == State::Held)
        {
            if (StageFile::Released(staging.fromX, staging.fromY, player->GetPositionX(), player->GetPositionY()))
                Release(staging, player);
            else
                Cue(staging, player);
            continue;
        }
        if (staging.state != State::Running)
            continue;

        StageFile::Case const& c = staging.cases[staging.index];
        StageFile::End const end =
            StageFile::TickEnd(true, StageFile::Arrived(c, player->GetPositionX(), player->GetPositionY()));
        if (end != StageFile::End::None)
        {
            CloseTry(staging, player, end);
            continue;
        }
        Drive(staging, player);
        Cue(staging, player);
    }
}

void Stage::OnDied(Player* player)
{
    if (Slot* const slot = SlotOf(player->GetGUID().GetCounter()))
        slot->died.store(true, std::memory_order_relaxed);
}

void Stage::OnLogout(Player* player)
{
    Slot* const slot = SlotOf(player->GetGUID().GetCounter());
    if (!slot)
        return;

    uint32 const removed = EndStage(*slot, player, StageFile::End::Logout);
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
    static std::array<std::string_view, 7> const verbs = {"load", "next", "again", "skip", "done", "end", "status"};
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
            uint32 const removed = EndStage(*slot, player, StageFile::End::Skip);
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
    if (verb == "done")
    {
        if (staging.state != State::Held && staging.state != State::Running)
            handler->PSendSysMessage("STAGE {}: no try runs ({})", name, StateName(staging.state));
        else
        {
            CloseTry(staging, player, StageFile::End::Done);
            handler->PSendSysMessage("STAGE {}: done; next, again, skip or end", name);
        }
        return true;
    }
    if (verb == "again")
    {
        if (staging.index < 0)
        {
            handler->PSendSysMessage("STAGE {}: no case staged yet; next stages the first", name);
            return true;
        }
        // A try still placed is written as skip, under its own case and number
        CloseTry(staging, player, StageFile::End::Skip);
        ++staging.tryNumber;
    }
    else
    {
        // next goes on after a try, skip leaves the try; a try still placed is written as skip by either
        if (staging.index + 1 >= int(staging.cases.size()))
        {
            handler->PSendSysMessage("STAGE {}: the list's end ({} cases); again or end", name, staging.cases.size());
            return true;
        }
        CloseTry(staging, player, StageFile::End::Skip);
        ++staging.index;
        staging.tryNumber = 1;
    }
    handler->PSendSysMessage("STAGE {}: {}", name, StageCase(*slot, player));
    return true;
}
