/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ReleaseSpiritAction.h"

#include <limits>
#include <optional>

#include "Awareness.h"
#include "Battlefield.h"
#include "BattlefieldMgr.h"
#include "Battleground.h"
#include "CheckMountStateAction.h"
#include "Corpse.h"
#include "Event.h"
#include "EventLog.h"
#include "GameGraveyard.h"
#include "GridTerrainData.h"
#include "GroupPurposeMgr.h"
#include "Log.h"
#include "Map.h"
#include "NearestNpcsValue.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "PvpTest.h"
#include "QuestGroupConfig.h"
#include "RandomPlayerbotMgr.h"
#include "ReachRule.h"
#include "ServerFacade.h"
#include "SidePlan.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "TravelLegRules.h"
#include "Upkeep.h"
#include "WaveRules.h"
#include "World.h"
#include "WorldLog.h"

namespace
{
// The death decision row of a persistent bot (upkeep §3.14): the corpse run, its value the deaths in a row (awareness
// INTERFACE.md §3.5). From the row's third death the rule takes the healer's way (a real player's bot runs on), and
// SpiritHealerAction writes the row as the spirit healer revives the bot
void LogCorpseRun(PlayerbotAI* botAI, Player* bot)
{
    if (SidePlans::InMatch(bot) || !botAI->KeepsPossessions())
        return;

    uint32 const deaths = Awareness::DeathsInRow(botAI);
    if (deaths >= AwarenessRules::ROW_HEALER_AT && !botAI->HasGameClientMaster())
        return;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Death, "corpse_run", deaths <= 1 ? "first_run" : "retry",
                       static_cast<float>(deaths));
}

// A bot killed in the air lies on the floor below before the release makes its corpse (TravelLegs::BodyZ), as a
// player's body falls: the corpse, the ghost's way back and the revival at the corpse keep that spot
void LayBodyOnFloor(Player* bot)
{
    if (bot->GetTransport())
        return;
    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    float const z = bot->GetPositionZ();
    auto const [groundZ, waterZ] = CheckMountStateAction::FloorBelow(bot);
    float const bodyZ = TravelLegs::BodyZ(z, groundZ, waterZ);
    if (bodyZ == z)
        return;
    LOG_INFO("playerbots",
             "Bot {} <{}> killed {:.0f} yd above the floor in area {}: the body lies at ({:.0f}, {:.0f}, "
             "{:.0f})",
             bot->GetGUID().ToString(), bot->GetName(), z - bodyZ, bot->GetAreaId(), x, y, bodyZ);
    bot->UpdatePosition(x, y, bodyZ, bot->GetOrientation(), true);
}
}  // namespace

// ReleaseSpiritAction implementation
bool ReleaseSpiritAction::Execute(Event event)
{
    if (bot->IsAlive())
    {
        if (!bot->InBattleground())
        {
            botAI->TellMasterNoFacing(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "release_spirit_not_dead_wait", "I am not dead, will wait here", {}));
            // -follow in bg is overwriten each tick with +follow
            // +stay in bg causes stuttering effect as bot is cycled between +stay and +follow each tick
            botAI->ChangeStrategy("-follow,+stay", BOT_STATE_NON_COMBAT);
        }

        return false;
    }

    if (bot->GetCorpse() && bot->HasPlayerFlag(PLAYER_FLAGS_GHOST))
    {
        botAI->TellMasterNoFacing(PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "release_spirit_already_spirit", "I am already a spirit", {}));
        return false;
    }

    WorldPacket const& packet = event.getPacket();
    const std::string message = !packet.empty() && packet.GetOpcode() == CMSG_REPOP_REQUEST
        ? PlayerbotTextMgr::instance().GetBotTextOrDefault("release_spirit_releasing", "Releasing...", {})
        : PlayerbotTextMgr::instance().GetBotTextOrDefault("release_spirit_meet_graveyard", "Meet me at the graveyard", {});
    botAI->TellMasterNoFacing(message);

    IncrementDeathCount();
    LogCorpseRun(botAI, bot);
    if (Upkeep::Granted(bot, UpkeepKind::Repair))
    {
        bot->DurabilityRepairAll(false, 1.0f, false);
        Upkeep::Note(bot, UpkeepKind::Repair, "free_repair_release");
    }
    LogRelease("released");

    LayBodyOnFloor(bot);
    WorldPacket releasePacket(CMSG_REPOP_REQUEST);
    releasePacket << uint8(0);
    bot->GetSession()->HandleRepopRequestOpcode(releasePacket);

    return true;
}

void ReleaseSpiritAction::IncrementDeathCount() const
{
    // BG deaths don't count, matching PlayerbotAI::DoNextAction.
    if (SidePlans::InMatch(bot))
        return;

    // Death Count to prevent skeleton piles
    Player* master = botAI->GetMaster();
    if (!master || GET_PLAYERBOT_AI(master))
    {
        uint32 deathCount = AI_VALUE(uint32, "death count");
        context->GetValue<uint32>("death count")->Set(deathCount + 1);
    }
}

void ReleaseSpiritAction::LogRelease(std::string const& releaseMsg) const
{
    const std::string teamPrefix = bot->GetTeamId() == TEAM_ALLIANCE ? "A" : "H";

    LOG_DEBUG("playerbots", "Bot {} {}:{} <{}> {}",
        bot->GetGUID().ToString().c_str(),
        teamPrefix,
        bot->GetLevel(),
        bot->GetName().c_str(),
        releaseMsg.c_str());
}

// AutoReleaseSpiritAction implementation
bool AutoReleaseSpiritAction::Execute(Event /*event*/)
{
    // AW33b: a body that gives up its self-resurrection (the self-rise rule's Release: its place did not clear)
    std::uint32_t bodySeconds = 0;
    if (bot->GetUInt32Value(PLAYER_SELF_RES_SPELL) && !bot->InBattleground() &&
        Awareness::SelfRise(botAI, &bodySeconds) == AwarenessRules::SelfRiseAct::Release)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Death, "self_release", "no_clear_point",
                           static_cast<float>(bodySeconds), {{"body_seconds", static_cast<float>(bodySeconds)}});
    IncrementDeathCount();
    LogCorpseRun(botAI, bot);
    if (Upkeep::Granted(bot, UpkeepKind::Repair))
    {
        bot->DurabilityRepairAll(false, 1.0f, false);
        Upkeep::Note(bot, UpkeepKind::Repair, "free_repair_release");
    }
    LogRelease("auto released");

    LayBodyOnFloor(bot);
    WorldPacket packet(CMSG_REPOP_REQUEST);
    packet << uint8(0);
    bot->GetSession()->HandleRepopRequestOpcode(packet);

    LogRelease("releases spirit");

    if (SidePlans::InMatch(bot))
    {
        return HandleBattlegroundSpiritHealer();
    }

    botAI->SetNextCheckDelay(1000);
    return true;
}

bool AutoReleaseSpiritAction::isUseful()
{
    if (!bot->isDead() || bot->InArena())
        return false;

    if (SidePlans::InMatch(bot))
        return ShouldDelayBattlegroundRelease();

    if (bot->HasPlayerFlag(PLAYER_FLAGS_GHOST))
        return false;

    // AW33b: a body that holds a self-resurrection waits while the self-rise rule says so (for its place to clear)
    if (bot->GetUInt32Value(PLAYER_SELF_RES_SPELL) && Awareness::SelfRise(botAI) == AwarenessRules::SelfRiseAct::Wait)
        return false;

    // A dead side of a harness fight is beaten: nobody runs back into it (asked last, it takes a lock)
    return ShouldAutoRelease() && !PvpTestMgr::HoldsForFight(bot->GetGUID());
}

bool AutoReleaseSpiritAction::HandleBattlegroundSpiritHealer()
{
    constexpr uint32_t RESURRECT_DELAY = 15;
    const time_t now = GetEpochTime().count();

    if ((now - m_bgGossipTime < RESURRECT_DELAY) &&
        bot->HasAura(SPELL_WAITING_FOR_RESURRECT))
    {
        return false;
    }

    float bgRange = 2000.0f;
    GuidVector npcs = NearestNpcsValue(botAI, bgRange);
    Unit* spiritHealer = nullptr;

    // Only a spirit guide raises in waves: in Wintergrasp the world's spirit healer stands beside it. A war's spirit
    // guides of both sides stand at every graveyard, but raise nobody at one that the enemy holds
    Battlefield* const war =
        bot->InBattleground() ? nullptr : sBattlefieldMgr->GetBattlefieldToZoneId(bot->GetZoneId());
    GraveyardStruct const* const own = war ? war->GetClosestGraveyard(bot) : nullptr;

    for (auto const& guid : npcs)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && unit->IsFriendlyTo(bot) && unit->IsSpiritGuide() &&
            (!own || unit->GetDistance2d(own->x, own->y) < BgSide::AT_GRAVEYARD_YARDS) &&
            (!spiritHealer || bot->GetDistance(unit) < bot->GetDistance(spiritHealer)))
            spiritHealer = unit;  // nearest: the list is not sorted
    }

    if (!spiritHealer)
    {
        Battleground* const bg = bot->GetBattleground();
        GraveyardStruct const* const yard = war ? own : bg ? bg->GetClosestGraveyard(bot) : nullptr;
        if (!yard || !BgSide::AsksGraveyardAgain(false, bot->IsBeingTeleported(), bot->GetDistance2d(yard->x, yard->y)))
            return false;

        bot->RepopAtGraveyard();
        RESET_AI_VALUE(WorldPosition, "current position");
        return true;
    }

    if (bot->GetDistance(spiritHealer) >= INTERACTION_DISTANCE)
    {
        // Bot needs to actually click spirit-healer in BG to get res timer going
        // and in IOC it's not within clicking range when they res in own base

        // Teleport to nearest friendly Spirit Healer when not currently in range of one.
        bot->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
        bot->TeleportTo(bot->GetMapId(), spiritHealer->GetPositionX(), spiritHealer->GetPositionY(), spiritHealer->GetPositionZ(), 0.f);
        RESET_AI_VALUE(bool, "combat::self target");
        RESET_AI_VALUE(WorldPosition, "current position");
    }
    else if (!IsSelfBot(bot))
    {
        m_bgGossipTime = now;
        WorldPacket packet(CMSG_GOSSIP_HELLO);
        packet << spiritHealer->GetGUID();
        bot->GetSession()->HandleGossipHelloOpcode(packet);
    }

    return true;
}

// GC6 (GR.24): the seconds since the group's last fight ended, as the dead bot saw it: 0 while a member within its
// reach fights, the maximum where it saw none. Only members within reach are read (ReachRule)
std::uint32_t AutoReleaseSpiritAction::SecondsSinceGroupFight()
{
    time_t const now = GetEpochTime().count();
    for (GroupReference* ref = bot->GetGroup()->GetFirstMember(); ref; ref = ref->next())
    {
        Player* member = ref->GetSource();
        if (member && member != bot && ReachRule::InReach(bot, member) && member->IsInCombat())
        {
            m_groupFightTime = now;
            return 0;
        }
    }

    if (!m_groupFightTime)
        return std::numeric_limits<std::uint32_t>::max();

    return static_cast<std::uint32_t>(std::max<time_t>(0, now - m_groupFightTime));
}

bool AutoReleaseSpiritAction::ShouldAutoRelease()
{
    if (!bot->GetGroup())
        return true;

    Player* groupLeader = botAI->GetGroupLeader();
    // Groups-2 U1: a random bot has no master, so in a person's group (a company) it waits as a person's bot does;
    // GC6: only for the company's raise bound, in a dungeon too
    std::uint32_t const sinceFight = SecondsSinceGroupFight();
    bool const waits = CompanyRules::WaitsForRaise(
        GroupPurposeMgr::WhoIs(bot), botAI->HasGameClientMaster(), GroupPurposeMgr::RosterOf(bot->GetGroup()),
        Awareness::SecondsSinceDeath(botAI), sinceFight, CompanyConfigStorage().raiseSeconds);
    if (CompanyRules::ReleasesNow(groupLeader, waits, true, false))
        return true;

    Player* const master = botAI->HasGameClientMaster() ? botAI->GetMaster() : nullptr;
    uint64 const besideWhom =
        CompanyRules::WaitsBeside(bot->GetGUID().GetRawValue(), groupLeader->GetGUID().GetRawValue(),
                                  master ? master->GetGUID().GetRawValue() : 0);
    // A random bot that leads: only the raise bound ends its wait
    if (!besideWhom)
        return false;

    bool const byLeader = besideWhom == groupLeader->GetGUID().GetRawValue();
    Player* const person = byLeader ? groupLeader : master;
    bool const sameMap = person->GetMapId() == bot->GetMapId();
    bool const beside = sameMap && bot->GetMap() && (bot->GetMap()->IsRaid() || bot->GetMap()->IsDungeon());
    // Of a master beyond the bot's reach only the map id is read
    bool const outOfSight =
        byLeader ? ServerFacade::instance().IsDistanceGreaterThan(AI_VALUE2(float, "distance", "group leader"),
                                                                  sPlayerbotAIConfig.SightDistance)
                 : !ReachRule::InReach(bot, person) || bot->GetExactDist(person) > sPlayerbotAIConfig.SightDistance;
    return CompanyRules::ReleasesNow(true, waits, beside, outOfSight);
}

bool AutoReleaseSpiritAction::ShouldDelayBattlegroundRelease() const
{
    // If the bot already is a spirit, reset release time and return true
    if (bot->HasPlayerFlag(PLAYER_FLAGS_GHOST))
    {
        botAI->bgReleaseAttemptTime = 0;
        return true;
    }

    time_t const now = GetEpochTime().count();
    if (botAI->bgReleaseAttemptTime == 0)
        botAI->bgReleaseAttemptTime = now;

    std::optional<Milliseconds> untilWave;
    if (Battleground const* const bg = bot->GetBattleground())
        untilWave = Milliseconds(static_cast<int64>(RESURRECTION_INTERVAL) - bg->GetLastResurrectTime());

    if (!BgSide::ReleasesNow(Seconds(now - botAI->bgReleaseAttemptTime), untilWave))
        return false;

    botAI->bgReleaseAttemptTime = 0;
    return true;
}

bool RepopAction::Execute(Event /*event*/)
{
    GraveyardStruct const* graveyard = GetGrave(
        AI_VALUE(uint32, "death count") > 10 ||
        CalculateDeadTime() > 30 * MINUTE
    );

    if (!graveyard)
        return false;

    // The sight rule: a persistent bot seen by a real player tries again later
    if (sRandomPlayerbotMgr.IsTeleportSeen(bot,
                                           WorldPosition(graveyard->Map, graveyard->x, graveyard->y, graveyard->z)))
        return false;

    PerformGraveyardTeleport(graveyard);
    return true;
}

bool RepopAction::isUseful() { return !SidePlans::InMatch(bot); }

int64 RepopAction::CalculateDeadTime() const
{
    if (Corpse* corpse = bot->GetCorpse())
        return TestConstraints::DeathAgeSeconds(GetEpochTime().count() - corpse->GetGhostTime(),
                                                botAI->testConstraints);

    return bot->isDead() ? 0 : 60 * MINUTE;
}

void RepopAction::PerformGraveyardTeleport(GraveyardStruct const* graveyard) const
{
    bot->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
    bot->TeleportTo(graveyard->Map, graveyard->x, graveyard->y, graveyard->z, 0.f);
    EventLog::Honesty(bot, EventLog::HonestyKind::Teleport, "repop_graveyard", graveyard->Map);
    RESET_AI_VALUE(bool, "combat::self target");
    RESET_AI_VALUE(WorldPosition, "current position");
}

// SelfResurrectAction implementation for Warlock's Soulstone Resurrection/Shaman's Reincarnation. AW33b: when the
// self-rise rule says Rise (Awareness::SelfRise); a ghost keeps the field but gave its self-resurrection up
bool SelfResurrectAction::Execute(Event /*event*/)
{
    if (isUseful() && Awareness::SelfRise(botAI) == AwarenessRules::SelfRiseAct::Rise)
    {
        Awareness::OrderSelfRise(botAI);
        WorldPacket packet(CMSG_SELF_RES);
        bot->GetSession()->HandleSelfResOpcode(packet);
        return true;
    }
    return false;
}
bool SelfResurrectAction::isUseful()
{
    return !bot->IsAlive() && !bot->HasPlayerFlag(PLAYER_FLAGS_GHOST) && bot->GetUInt32Value(PLAYER_SELF_RES_SPELL);
}
