/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_EARNRECORD_H
#define _PLAYERBOT_EARNRECORD_H

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <system_error>

#include "ItemWorthRules.h"

// A bot's income record across logins (economy EC4, EC.7): the row the store keeps per bot (EarnFeed.cpp,
// playerbots_bot_earning) and the rules that classify the money the hook sees. Game-free:
// tests/earn-record-selftest.cpp proves them.
namespace WorldTravel::Earn
{
// The record's closed windows (copper and online minutes, each weighed by its age) and the open window: its copper and
// the milliseconds it has run. Offline time is in neither: a login goes on from where the logout left
struct Row
{
    float recordCopper = 0.0f;
    float recordMinutes = 0.0f;
    float windowCopper = 0.0f;
    uint32_t windowMs = 0;
};

inline Row RowOf(SlotMeasure const& measure, uint32_t nowMs)
{
    Row row;
    row.recordCopper = measure.IncomeCopper;
    row.recordMinutes = measure.IncomeMinutes;
    row.windowCopper = measure.IncomeWindowCopper;
    row.windowMs = measure.IncomeStarted ? nowMs - measure.IncomeStartMs : 0;
    return row;
}

// The stored record into a login's measure: its clock goes on at the stored window's age (nowMs from a wrapping clock)
inline void Restore(SlotMeasure& measure, Row const& row, uint32_t nowMs)
{
    measure.IncomeStarted = true;
    measure.IncomeStartMs = nowMs - row.windowMs;
    measure.IncomeWindowCopper = row.windowCopper;
    measure.IncomeCopper = row.recordCopper;
    measure.IncomeMinutes = row.recordMinutes;
    measure.HasIncome = row.recordMinutes > 0.0f;
}

// The row's source word: own (a window closed in this login), stored (the login read a record that holds a window) or
// band (no record yet: the band's e)
constexpr std::string_view SOURCE_OWN = "own";
constexpr std::string_view SOURCE_STORED = "stored";
constexpr std::string_view SOURCE_BAND = "band";

// MailAuctionAnswers (AuctionHouseMgr.h): the seller's mail of a sold auction carries its money after the cut
constexpr uint32_t AUCTION_ANSWER_SUCCESSFUL = 2;

// The answer of an auction mail's subject, as the core writes it: <item>:<random property>:<answer>:<auction>:<count>
inline std::optional<uint32_t> AuctionAnswerOf(std::string_view subject)
{
    std::size_t const first = subject.find(':');
    if (first == std::string_view::npos)
        return std::nullopt;
    std::size_t const second = subject.find(':', first + 1);
    if (second == std::string_view::npos)
        return std::nullopt;
    std::size_t const end = subject.find(':', second + 1);
    std::string_view const token = subject.substr(second + 1, end == std::string_view::npos ? end : end - second - 1);
    if (token.empty())
        return std::nullopt;
    uint32_t answer = 0;
    for (char const c : token)
    {
        if (c < '0' || c > '9')
            return std::nullopt;
        answer = answer * 10 + static_cast<uint32_t>(c - '0');
    }
    return answer;
}

// The number in the field at `index` (from 0) of an auction mail's subject or body, fields divided by ':'
inline std::optional<uint32_t> MailField(std::string_view text, std::size_t index)
{
    for (; index; --index)
    {
        std::size_t const end = text.find(':');
        if (end == std::string_view::npos)
            return std::nullopt;
        text.remove_prefix(end + 1);
    }
    text = text.substr(0, text.find(':'));
    uint32_t value = 0;
    auto const read = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || read.ec != std::errc{} || read.ptr != text.data() + text.size())
        return std::nullopt;
    return value;
}

// What an auction sold, from its seller's mail (economy EC36b): the subject names the item and the units, the body
// (<buyer>:<bid>:<buyout>:<deposit>:<cut>:..) the deposit, which comes back with the money and is no income
struct Sold
{
    uint32_t item = 0;
    uint32_t units = 0;
    uint32_t copper = 0;
};

inline std::optional<Sold> SoldOf(std::string_view subject, std::string_view body, uint32_t money)
{
    constexpr std::size_t ITEM_FIELD = 0;
    constexpr std::size_t UNITS_FIELD = 4;
    constexpr std::size_t DEPOSIT_FIELD = 3;
    std::optional<uint32_t> const item = MailField(subject, ITEM_FIELD);
    std::optional<uint32_t> const units = MailField(subject, UNITS_FIELD);
    if (AuctionAnswerOf(subject) != AUCTION_ANSWER_SUCCESSFUL || !item || !*item || !units || !*units)
        return std::nullopt;
    uint32_t const deposit = MailField(body, DEPOSIT_FIELD).value_or(0);
    return Sold{*item, *units, money > deposit ? money - deposit : 0};
}

// A mail whose money is an auction sale's: an auction mail answered successful
inline bool SaleMail(bool auctionMail, std::string_view subject)
{
    return auctionMail && AuctionAnswerOf(subject) == AUCTION_ANSWER_SUCCESSFUL;
}

// The copper of a money change the record counts (EC.7): all of it unless its source only returns or grants money
// (EventLog::CountsAsIncome of its source word), a noted sale's mail money once, else none
inline uint32_t IncomeOf(SlotMeasure& measure, bool incomeSource, uint32_t copper)
{
    return incomeSource || TakeSale(measure, copper) ? copper : 0;
}
}  // namespace WorldTravel::Earn

#endif
