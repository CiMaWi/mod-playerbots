/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ControlWindow.h"

#include <algorithm>
#include <array>
#include <vector>

#include "ArenaCc.h"
#include "ArenaCcSpells.h"
#include "BotTactics.h"
#include "EnemyPicture.h"
#include "FocusState.h"
#include "Group.h"
#include "GroupIntentsBot.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TeamRead.h"
#include "Timer.h"
#include "Tune.h"

namespace
{
constexpr uint32 KEEP_MS = 4000;             // an open window lasts at least this long after its last reason
constexpr uint32 LONGEST_MS = 25000;         // and no longer than this
constexpr float TOOL_SLACK_YARDS = 6.0f;     // a control so far out of reach still counts for the opening
constexpr uint32 HELD_MS = 1500;             // a healer held for so long still is a reason

// How long the ready controls of the bot and its mates hold the healer, one after the other
uint32 ToolsMs(PlayerbotAI* botAI, Unit* healer, uint32 nowMs)
{
    std::array<uint32, CC_DR_GROUP_COUNT> groups{};
    auto const add = [&](Player* member)
    {
        PlayerbotAI* const ai = GET_PLAYERBOT_AI(member);
        if (!ai || !member->IsAlive() || !ai->GetTactics().TacticActive(TacticId::Cc))
            return;
        CcBotState const& state = ai->GetTactics().GetCcState();
        std::array<uint8, CC_DR_GROUP_COUNT> const levels = state.Memory.Levels(healer->GetGUID().GetRawValue(), nowMs);
        for (uint8 index = 0; index < CC_OPTION_COUNT; ++index)
        {
            CcOption const& option = CC_OPTIONS[index];
            CcSpellData const& spell = state.Spells[index];
            if (!(state.ReadyMask & CcOptionBit(index)) || !spell.Valid || spell.Group >= CC_DR_GROUP_COUNT ||
                !CcKindLosesControl(option.Kind) || !option.UsableOnPlayers ||
                (option.NeedsStealth && !member->HasStealthAura()) ||
                (option.NeedsTargetOutOfCombat && healer->IsInCombat()) ||
                !CcOptionReaches(option, spell, std::max(member->GetDistance(healer) - TOOL_SLACK_YARDS, 0.0f)))
                continue;

            uint8 const level = levels[spell.Group];
            uint32 ms = ExpectedMs(spell, level, true);
            // without a cooldown it goes twice
            SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[index]);
            SpellInfo const* const aura = sSpellMgr->GetSpellInfo(spell.AuraSpellId);
            if (!info || healer->IsImmunedToSpell(info) || (aura && healer->IsImmunedToSpell(aura)))
                continue;
            if (!info->RecoveryTime && !info->CategoryRecoveryTime)
                ms += ExpectedMs(spell, std::min<uint8>(level + 1, CC_DR_LEVEL_IMMUNE), true);
            groups[spell.Group] = std::max(groups[spell.Group], ms);
        }
    };
    Player* const bot = botAI->GetBot();
    add(bot);
    for (Player* const mate : ReachRule::MembersInReach(bot))
        if (mate != bot)
            add(mate);
    uint32 sum = 0;
    for (uint32 const ms : groups)
        sum += ms;
    return sum;
}

void Read(PlayerbotAI* botAI, CcWindow& window, uint32 mode, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    GroupIntents::Seen const mates = GroupIntents::Read(botAI);
    Unit* const own = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    auto const matesOn = [&](ObjectGuid guid) { return mates.MatesOn(guid) + (own && own->GetGUID() == guid ? 1u : 0u); };

    // The healer: the one held already, else the one with the fewest on it. The victim: whom the most fight, the
    // lowest of equals
    Unit* shutOut = nullptr;
    Unit* victim = nullptr;
    int bestHealer = 0;
    float bestVictim = 0.0f;
    uint32 shutOutLeftMs = 0;
    std::vector<Unit*> enemies;
    for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
        if (Unit* const unit = botAI->GetUnit(guid); unit && unit->IsPlayer() && unit->IsInMap(bot) && unit->IsAlive())
            enemies.push_back(unit);
    for (Unit* const unit : enemies)
    {
        if (EnemyPicture::StyleOf(botAI, unit) != EnemyPictureRules::Style::Healer)
            continue;
        uint32 leftMs = 0;
        uint32 elapsedMs = 0;
        uint8 group = 0;
        CcTeamControlAura(unit, bot, leftMs, elapsedMs, group);
        int const score = (window.ShutOut == unit->GetGUID() ? 3 : 0) + (leftMs ? 4 : 0) -
                          static_cast<int>(matesOn(unit->GetGUID()));
        if (!shutOut || score > bestHealer || (score == bestHealer && unit->GetGUID() < shutOut->GetGUID()))
        {
            shutOut = unit;
            bestHealer = score;
            shutOutLeftMs = leftMs;
        }
    }
    for (Unit* const unit : enemies)
    {
        if (unit == shutOut)
            continue;
        float const score = 30.0f * static_cast<float>(matesOn(unit->GetGUID())) - unit->GetHealthPct();
        if (!victim || score > bestVictim)
        {
            victim = unit;
            bestVictim = score;
        }
    }
    if (!shutOut || !victim)
    {
        window.OpenUntilMs = 0;
        return;
    }

    bool const fought = matesOn(victim->GetGUID()) > 0;
    bool const chance = (fought && (victim->GetHealthPct() <= Tune::Value(botAI, Tune::Key::CcLow, 50.0f) ||
                                    mates.BurstOn(victim->GetGUID()))) ||
                        shutOutLeftMs >= HELD_MS;
    if (mode == 1)
    {
        // Only while a control of the team really holds the healer, or takes over in time
        uint32 const need = Tune::Value(botAI, Tune::Key::CcTools, 3000u);
        bool const holds = shutOutLeftMs >= (window.Open() ? 300u : need);
        if (holds && !window.Open())
            window.OpenedMs = nowMs;
        window.OpenUntilMs = holds ? nowMs + 1000 : window.Open() && FocusBefore(nowMs, window.OpenUntilMs)
                                                        ? window.OpenUntilMs
                                                        : 0;
        window.Victim = victim->GetGUID();
        window.ShutOut = shutOut->GetGUID();
        return;
    }
    bool const open = window.Open() && FocusBefore(nowMs, window.OpenUntilMs);
    bool const reason = mode >= 3 || (chance && (!open || getMSTimeDiff(window.OpenedMs, nowMs) < LONGEST_MS)) ||
                        (mode >= 2 && !open &&
                         ToolsMs(botAI, shutOut, nowMs) >= Tune::Value(botAI, Tune::Key::CcTools, 12000u));
    if (reason)
    {
        if (!open)
            window.OpenedMs = nowMs;
        window.OpenUntilMs = nowMs + KEEP_MS;
    }
    else if (!open)
        window.OpenUntilMs = 0;
    window.Victim = victim->GetGUID();
    window.ShutOut = shutOut->GetGUID();
}
}  // namespace

namespace ControlWindow
{
CcWindow const& Of(PlayerbotAI* botAI)
{
    CcWindow& window = botAI->GetTactics().GetCcState().Window;
    uint32 const mode = Tune::Value(botAI, Tune::Key::CcWindow, 0u);
    if (!mode)
        return window;

    uint32 const nowMs = getMSTime();
    if (window.ReadUntilMs && FocusBefore(nowMs, window.ReadUntilMs))
        return window;

    window.ReadUntilMs = nowMs + CC_READY_REFRESH_MS;
    if (mode == 4)
    {
        // The arena team's reading
        TeamRead::Window const read = TeamRead::WindowOf(botAI);
        window.Victim = read.victim;
        window.ShutOut = read.shutOut;
        window.OpenedMs = nowMs - read.openMs;
        window.OpenUntilMs = read.open ? nowMs + KEEP_MS : 0;
        return window;
    }
    Player* const bot = botAI->GetBot();
    // A window that a mate called holds for all: they turn together
    if (!(window.Open() && FocusBefore(nowMs, window.OpenUntilMs)))
        for (Player* const mate : ReachRule::MembersInReach(bot))
        {
            PlayerbotAI* const ai = mate != bot ? GET_PLAYERBOT_AI(mate) : nullptr;
            if (!ai)
                continue;
            CcWindow const& called = ai->GetTactics().GetCcState().Window;
            if (called.Open() && FocusBefore(nowMs, called.OpenUntilMs))
            {
                window.Victim = called.Victim;
                window.ShutOut = called.ShutOut;
                window.OpenedMs = called.OpenedMs;
                window.OpenUntilMs = called.OpenUntilMs;
                break;
            }
        }
    Read(botAI, window, mode, nowMs);
    return window;
}

float Precious(CcBotState const& state, uint8 row)
{
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(state.KnownSpell[row]);
    if (!info)
        return 0.0f;
    float const cooldownMs = static_cast<float>(std::max(info->RecoveryTime, info->CategoryRecoveryTime));
    return std::min(cooldownMs / 60000.0f, 1.0f);
}
}  // namespace ControlWindow
