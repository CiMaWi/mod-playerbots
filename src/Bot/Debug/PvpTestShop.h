/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPTESTSHOP_H
#define _PLAYERBOT_PVPTESTSHOP_H

#include <array>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

#include "DatabaseEnvFwd.h"
#include "Define.h"
#include "LoadoutBuyPick.h"
#include "PvpCatalogue.h"

class Battleground;
class ChatHandler;
class Player;
class StatsWeightCalculator;

// The PvP gear shop of the test servers (an arena server, Ladder.Role 2, or a lab; never main): a loadout per ladder
// bot in memory (one item entry per equipment slot; no table), which GrantLadderSet puts into the bot's loadout store
// (set 1); the context swap wears that set in arenas and battlegrounds, nothing is created or destroyed for a match.
// World thread only (startup, the login hook, the GM commands, the grant, the buying), except the queue calls of the
// battleground hooks. Buying (Playerbots.PvpGear.Buy.Enable, always on with Playerbots.Ladder.Role = 2) changes the
// loadout in memory and raises the bot's spent total on that server; the bot's honor and arena points stay (WLO.15,
// LoadoutGrantRules::WalletOf). The items are PvpCatalogue's.
class PvpTestShop
{
public:
    using CatalogueItem = PvpCatalogue::CatalogueItem;
    static constexpr uint8 SlotCount = PvpCatalogue::SlotCount;
    static constexpr uint8 NoTier = PvpCatalogue::NoTier;

    struct LoadoutSlot
    {
        uint32 Item = 0;
        uint8 Tier = 0;
        uint32 Season = 0;
        uint32 BoughtAt = 0;  // Unix time; 0: given (season start, first login)
    };
    using Loadout = std::array<LoadoutSlot, SlotCount>;

    static PvpTestShop& Instance()
    {
        static PvpTestShop instance;
        return instance;
    }

    // Startup, after the catalogue's Load
    void Load();
    // World thread, bot login (after LoadoutStore::LoadFor): on a test server a ladder bot's loadout is granted into
    // the store's set 1 (EnsureLoadout first); nothing on main
    void OnBotLogin(Player* bot);
    // The stored loadout (a lab copy's: the template's, see PinLoadout), or nullptr
    Loadout const* Find(uint32 guid) const;
    // G0j-b lab copies (LabCopyMgr, world thread): the template's stored loadout in place of the copy's own, in
    // memory only (never written, never reloaded); false when the template has none
    bool PinLoadout(uint32 copyGuid, uint32 templateGuid);
    void UnpinLoadout(uint32 copyGuid) { _pinnedLoadouts.erase(copyGuid); }
    // World thread. H4 (a retired bot): drops its loadout, wallet and buy checks from memory
    void ForgetBot(uint32 guid);
    // World thread, loadouts WLO5b (fixture pvpset, test-only): the loadout the catalogue chooses for the bot at a tier
    // (the start of a tier name, case-insensitive; empty: the configured base tier), not stored; false when PvP gear
    // is off or no tier has that name. label gets the tier's name
    bool PreviewLoadout(Player* bot, std::string const& tier, Loadout& loadout, std::string& label) const;

    // Loadouts WLO7/WLO8: PvP gear loaded on an arena server (Ladder.Role 2) or a lab, never on main: a ladder bot's
    // PvP set is the loadout store's set 1, put there by GrantLadderSet (test-only) and worn by the context swap
    bool GrantsPvpSet() const;
    // World thread, test-only (LoadoutGrantRules): the bot's loadout into store set 1 (Loadout::GrantPvpSet) at its
    // login, each match entry, a purchase or a season reset; false when the gate stops it
    bool GrantLadderSet(Player* bot, char const* reason);
    // Map thread (the battleground entry hook): the match entry's grant, queued to the world thread before the
    // swap's converge; nothing where the ladder does not grant or for a bot that is not a ladder bot
    static void QueueGrant(Player* bot);
    // World thread: the bot's loadout in memory changed (a reset, a bought upgrade): set 1 follows it; true when the
    // grant ran
    bool OnLoadoutChanged(Player* bot);
    // World thread, every tick: the buy checks; returns at once when buying is off
    void Update(uint32 diff);

    // Buying (Playerbots.PvpGear.Buy.*): at the vendor prices (honor, arena points) and rating requirements, after a
    // rated arena match and on a slow timer, a few bots per world tick
    struct Wallet
    {
        uint32 Honor = 0;
        uint32 ArenaPoints = 0;
    };
    // Map thread (OnBattlegroundEnd): the players of a rated arena match get a buy check, queued to the world thread
    static void QueueMatchEnd(Battleground* bg);
    // World thread: the bots are checked before the timer's sweep
    void AddBuyChecks(std::vector<uint32> const& guids, bool matchEnd);

    static bool HandleStatusCommand(ChatHandler* handler, char const* args);
    static bool HandleResetCommand(ChatHandler* handler, char const* args);
    static bool HandleShowCommand(ChatHandler* handler, char const* args);
    // CanEquipNewItem on the loadouts of up to N online ladder bots (a check only; nothing is equipped); with "all"
    // also on a preview loadout (not stored) of the other random bots at the maximum level
    static bool HandleCheckCommand(ChatHandler* handler, char const* args);
    // The equip probe's verdicts (its InventoryResult needs the game); the catalogue's rules are checked offline
    static bool HandleSelftestCommand(ChatHandler* handler, char const* args);
    // Tier and item level by rating band, purchases, currency and income of the online ladder bots
    static bool HandleStatsCommand(ChatHandler* handler, char const* args);
    // Tests: adds honor and arena points to one online ladder bot or to all
    static bool HandleGrantCommand(ChatHandler* handler, char const* args);

private:
    struct Pick
    {
        CatalogueItem const* Item = nullptr;
        float Score = 0.0f;
    };
    struct PurchaseRecord
    {
        std::string Bot;
        uint8 Slot = 0;
        uint32 Old = 0;
        uint32 Entry = 0;
        uint8 Tier = 0;
        uint32 Honor = 0;
        uint32 ArenaPoints = 0;
        uint32 Rating = 0;
        uint32 At = 0;
    };

    PvpTestShop() = default;
    // A ladder bot without a loadout in memory gets one while it wears its PvE set: the base tier with the catalogue
    // items of its stored PvP set (store set 1) laid over it (LoadoutGrantRules::StoredSlotsOf)
    void EnsureLoadout(Player* bot);
    // The best usable item of the groups in groupMask for the slot in the lowest tier from minTier up that has one
    // (ccBreak 1: only the PvP trinket, -1: no PvP trinket; maxRating: leaves out items that need a higher rating)
    Pick Best(Player* bot, StatsWeightCalculator& calc, uint32 groupMask, uint8 slot, uint8 minTier,
              std::vector<uint32> const& exclude, int8 ccBreak, uint32 maxRating = UINT32_MAX) const;
    // Best plus the final CanEquipNewItem check: a candidate it rejects for good is left out and the next one taken.
    // maxRating: the bot's rating; a slot nothing fits at that rating takes the pick without the limit (logged)
    Pick BestEquippable(Player* bot, StatsWeightCalculator& calc, uint32 groupMask, uint8 slot, uint8 minTier,
                        std::vector<uint32> exclude, int8 ccBreak, uint32 maxRating) const;
    Loadout BuildLoadout(Player* bot, uint8 tier, uint32 season, uint32& filled) const;
    void UpdateBuys(uint32 diff);
    // World thread: what the bot buys next, the pick main buys by (Loadout::PicksFor), without what it cannot equip
    static std::vector<LoadoutRules::BuyChoice> PicksOf(Player* bot, Loadout const& loadout, Wallet const& wallet);
    uint32 CheckBuys(uint32 guid);
    // The currency seen at the last check; a rise since then is income (grants and purchases move the mark)
    void NoteWallet(uint32 guid, Wallet const& now, bool countIncome);
    static uint32 MissingSlots(Loadout const& loadout);

    uint8 _baseTier = 0;  // the login builds; a reset with a tier word changes it until the restart
    uint32 _season = 1;
    std::unordered_map<uint32, Loadout> _loadouts;  // memory only (loadouts WLO8)
    // Lab copies' loadouts, by the copy's guid (world thread)
    std::unordered_map<uint32, Loadout> _pinnedLoadouts;
    // Buying (world thread)
    std::vector<uint32> _buyPending;  // the bots of rated matches that ended
    std::vector<uint32> _buySweep;    // the timer's pass over the online ladder bots
    uint32 _buyTimer = 0;
    uint32 _buyStart = 0;  // Unix time of the load
    uint64 _purchases = 0;
    uint64 _queuedChecks = 0;    // Checks queued by grants and rated match ends
    uint64 _ratedMatchEnds = 0;  // Rated arena matches that queued their players
    uint64 _matchEndPlayers = 0;
    uint64 _timerChecks = 0;
    uint64 _spentHonor = 0;
    uint64 _spentArenaPoints = 0;
    uint64 _incomeHonor = 0;
    uint64 _incomeArenaPoints = 0;
    std::unordered_map<uint32, Wallet> _wallets;
    std::deque<PurchaseRecord> _recent;
};

#endif
