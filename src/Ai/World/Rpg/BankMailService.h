/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BANKMAILSERVICE_H
#define _PLAYERBOT_BANKMAILSERVICE_H

#include "BankMailState.h"
#include "BankRules.h"
#include "Define.h"
#include "VisitLifecycle.h"

class Player;

// What reads or steps a bot's bank and mail state (BankMailState.h) with the rules or the game: the visit
// refusal, the errand test, the reset, the mail count and the watch's facts. Apart from the state so that
// NewRpgInfo.h holds the state without the bank and mail rules.
namespace BankMail
{
// One visit at a time per bot: why a visit of the kind may not start now, or nullptr
inline char const* VisitStartRefusal(BotBankMail const& state, VisitKind kind)
{
    return VisitStartRefusal(
        kind, state.visit.phase != VisitPhase::None ? std::optional<VisitKind>(state.visit.kind) : std::nullopt);
}

// What can start a trip without full bags (WB8b, asked at an errand's start): worth the bot saw or expects in its
// mail, or a kept item come due at the level. Unopened mail alone never pays a detour (WB.4), so it only joins trips. A
// seen worth that a visit left for want of room (the unspent record) waits for room or new mail, and a due list a bank
// visit could not move (EC43) for more room or more due (a deposit rise alone starts no trip, so it is not read here);
// freeSlots reads the bot's free general slots and runs only then
template <typename FreeSlots>
inline bool ErrandWaits(BotBankMail const& state, uint8 level, FreeSlots const& freeSlots)
{
    bool const seen = state.mail.seenCopper &&
                      !(state.unspent.mail.on &&
                        MailStands(state.unspent.mail, freeSlots(), state.mail.waiting, state.mail.expectedCopper));
    uint32 const due = DueAt(state.bank.kept, level).count;
    bool const bankDue =
        due && !(state.unspent.bank.on && BankStands(state.unspent.bank, freeSlots(), due, state.unspent.bank.deposit));
    return seen || state.mail.expectedCopper || bankDue;
}

// A far teleport or a PlayerbotAI::Reset(true) renews NewRpgInfo (RpgStatus::Reset keeps only the route
// requests). The bot's knowledge (waiting mail, seen worth, bank slots, kept items, greens bought to disenchant)
// survives it; a running visit was ended with its row just before (EndVisits), so nothing of it is left to keep.
inline BotBankMail AfterReset(BotBankMail const& before)
{
    BotBankMail after;
    after.mail = before.mail;
    after.bank = before.bank;
    after.failedCrafts = before.failedCrafts;
    after.unspent = before.unspent;
    after.triedRun = before.triedRun;
    after.disenchantBought = before.disenchantBought;
    after.guildBank = before.guildBank;
    after.lastSend = before.lastSend;
    after.unansweredOrder = before.unansweredOrder;
    after.goldOrderSent = before.goldOrderSent;
    return after;
}

// Mail list reads (Player::GetMails) happen only on the bot's own map thread inside its AI update or on the world
// thread; never on a planner worker, never for another bot from a map thread, and no Mail* is kept past the call.
uint16 CountWaitingMail(Player const* bot);
// The units waiting per item: every mail not deleted, expired or cash on delivery, delivered or not (a won lot is paid)
void ReadMailUnits(Player* bot, MailKnowledge& mail);
void RefreshMailKnowledge(Player* bot, MailKnowledge& mail);

// The watch's facts about a visit to a spot on mapId that started at startedMs
VisitWatchIn WatchInOf(Player const* bot, uint32 mapId, uint32 startedMs, uint32 limitMs);
}  // namespace BankMail

#endif
