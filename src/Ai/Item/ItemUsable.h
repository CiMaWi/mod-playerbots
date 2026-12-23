/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ITEMUSABLE_H
#define _PLAYERBOT_ITEMUSABLE_H

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "CooldownRules.h"
#include "HealRules.h"
#include "ItemOfferRules.h"
#include "ItemSituation.h"
#include "ItemUsableRules.h"
#include "LiveRules.h"

class Player;
class PlayerbotAI;
class Unit;

namespace Live
{
struct Kept;
}

namespace Survival
{
struct Pick;
struct HeldBy;
struct Regroup;
struct Drinking;
struct Shelter;
}  // namespace Survival

// The bot's usable list and its situation (item use plan WI15a, INTERFACE 2.3): what the bot wears and carries that
// has a use effect, rebuilt when its bags, its gear or an enchantment change (PlayerScript hooks: a dirty mark, never
// per tick), and the small snapshot the fight's triggers take. Map thread of the bot only.
namespace ItemUse
{
// CF.205: the big spells whose big_cooldown rows a fight marks (no table has more)
constexpr std::size_t BIG_NOTED = 4;

// The per-bot cache (PlayerbotAI::botUsable, lazily); not saved
struct BotUsable
{
    std::vector<UsableEntry> entries;  // every use effect, worn pieces first (slot order), then the bags
    std::vector<UsableEntry>
        fight;               // the fight offer's list (FightListed: the free ones, the consumed of WI16's kinds)
    KindMask kinds{0};       // MaskOf(entries)
    KindMask fightKinds{0};  // MaskOf(fight)
    bool dirty{true};
    float thrift{0.0f};  // the bot's traits, read at the rebuild (BotTraitMgr's cache)
    float daring{0.0f};
    std::uint32_t earnCopperPerMinute{0};  // the bot's earning rate (CurrentRates), read at the rebuild
    float tripMinutes{0.0f};               // WI21e: the errand trip's minutes (CurrentRates), read at the rebuild
    HealthRing health;
    bool lastInFight{false};
    std::uint32_t sampledMs{0};
    Situation sample;
    Offer offer;  // the fight's offer over the fight list, made again after OFFER_MS, a use or a rebuild
    std::uint32_t offerMs{0};
    struct Blocked
    {
        std::uint32_t record{0};
        std::uint32_t entry{0};
        std::uint32_t untilMs{0};
        Cause cause{Cause::None};
    };
    std::vector<Blocked> blocked;  // offered entries Check refused lately: the offer skips them for BLOCK_MS
    // WI16: the item_spend rows: the fight (counted at its open, OnFightOpen) and per need the verdict last written
    // in it
    std::uint32_t fightSerial{0};
    std::uint32_t spendFight{0};
    std::array<std::uint8_t, NEED_COUNT> spendNoted{};  // 0: none yet, else spend bit 0x80 | reason + 1
    // WI21b: the item_group rows, as the item_spend ones: the fight and per need the group verdict last met in it
    std::uint32_t groupFight{0};
    std::array<std::uint8_t, NEED_COUNT> groupNoted{};  // 0: none yet, else GroupVerdict + 1
    // CF17a (CF.124): the fight's danger, own and group's, from the sample; made again after a second (DANGER_MS)
    FightDanger danger;
    std::uint32_t dangerMs{0};
    // CF17b (CF.202, CF.204, CF.205): the hard fights remembered (raw danger, stamped wherever a sample's danger is
    // made), the fight's ground (read once per fight) and the big_cooldown rows' verdicts per fight and spell
    CooldownRules::HardMemory hardMemory;
    std::uint32_t groundFight{0};
    bool groundRead{false};
    bool groundDeadly{false};
    std::uint32_t bigFight{0};
    std::array<std::uint32_t, BIG_NOTED> bigSpells{};
    std::array<std::uint8_t, BIG_NOTED> bigNoted{};  // as spendNoted: use bit 0x80 | reason + 1
    // PvP targets VG11: the team against players, as last read
    std::uint32_t teamMs{0};
    bool teamFights{false};
    CooldownRules::TeamFacts team;
    HealRules::DamageWindow damage;  // CF.267: the damage taken over the last seconds (BotEvents' OnDamageTaken)
    // PvP survival (VR1, VR2): the same with absorbs and schools, and the fight with players as the bot met it
    LiveRules::LossWindow loss;
    LiveRules::PlayerFight playerFight;
    std::shared_ptr<Live::Kept> liveKept;        // Live::Of's last readings
    std::shared_ptr<Survival::Pick> flightPick;  // Survival::PickFor's last answer
    std::shared_ptr<Survival::HeldBy> heldBy;    // what holds the bot, as Survival::BreaksFree judged it
    std::shared_ptr<Survival::Regroup> regroup;    // the bot closes up with its healer
    std::shared_ptr<Survival::Drinking> drinking;  // it drinks while the fight goes on
    std::shared_ptr<Survival::Shelter> shelter;    // it heals up out of sight
};

// The list, rebuilt first when it is dirty; empty for a player without an AI
std::span<UsableEntry const> UsableOf(Player* bot);
// The fight offer's part of the list (FightListed) and its kinds, the triggers' O(1) gate
std::span<UsableEntry const> FightUsableOf(Player* bot);
KindMask UsableKindsOf(Player* bot);
KindMask FightKindsOf(PlayerbotAI* botAI);
// WI18: the fight list holds a repair gadget (the out-of-combat repair trigger's gate; a scan of the short list)
bool FightHoldsRepair(PlayerbotAI* botAI);
// WI21e: the gear wants a repair (upkeep's rule: a broken piece, or the most worn below REPAIR_WANTED_PERCENT). O(19),
// the player's map thread
bool GearWantsRepair(Player* bot);
// CF.267: damage the bot's player takes (BotEvents' OnDamageTaken, the victim's map thread) into its windows; makes the
// cache. absorbed: what shields took of the hit, read in fights with players only (VR2)
void NoteDamageTaken(PlayerbotAI* botAI, std::uint32_t amount, std::uint32_t absorbed, bool physical);
// The damage the bot took a second over the window; 0 without the cache, which this never makes
float DamageTakenPerSecond(PlayerbotAI const* botAI);
// A unit's rank as the danger reads it: a player Player, a boss Boss, else its template's
Rank RankOfUnit(Unit* unit);
// The next UsableOf rebuilds and the next FightOffer is made again (after a use that changes a count or a cooldown)
void MarkUsableDirty(PlayerbotAI* botAI);
// The burst rule, its one definition (CF.203; the boost triggers, the big Damage rows and the sampler call it): a spell
// that is no big cooldown (CombatRecord::BigCooldown) is used freely, while a big one and spell id 0 (an item's or a
// racial's burst) ask CooldownRules.h: the big cooldown rule, against a player whether it is guarded or out of reach
// (holds: it is), for the team's haste in a fight with players the team. A big spell's verdict is a big_cooldown
// decision row
bool BurstsNow(PlayerbotAI* botAI, Unit* target, std::uint32_t spellId, bool* holds = nullptr);
// PvP targets VG10: the burst rule's last answer on this big damage cooldown was its use on an enemy player
bool BurstOnPlayer(PlayerbotAI* botAI, std::uint32_t spellId);
// CF.208: a fight opens (CombatTally::OnEnter, beside awareness's open): the bot's fight serial advances, so the
// ground, the hard-fight memory, the error's seed and the item_spend and big_cooldown marks are the fight's own. Never
// makes the cache (a bot without one has nothing keyed to an earlier fight)
void OnFightOpen(PlayerbotAI* botAI);
// The fight's offer (MakeOffer over the fight list and the sampled situation), shared by the triggers and the action
// of the "item fight" strategy; made at most once per OFFER_MS (ItemUsable.cpp), at once after a use or a rebuild.
// A consumed candidate's verdict is an item_spend decision row, once per fight and need, again when it changes
Offer const& FightOffer(PlayerbotAI* botAI);
// The fight list's entry the offer names (free or consumed), nullptr when it names none
UsableEntry const* OfferedEntry(PlayerbotAI* botAI, Offer const& offer);
// The fight's request for the offer's entry: a worn piece by its slot, a carried one by its entry; the offer's target
Request FightRequest(Player* bot, Offer const& offer, UsableEntry const& entry);
// Check refused the offered entry: the offer skips it for a while (a refusal that holds, as out of sight, must not
// keep the entries of the later needs from their turn) and is made again now
void BlockOffered(PlayerbotAI* botAI, UsableEntry const& entry, Cause cause);
// WI21b: a group item's reach now (GroupGain over the group's members within its radius, the sample's MAX_NEAR), for
// the buff picker's group long buffs at its read (at most once a BUFF_CHECK_MS); the bot's map thread
GroupReach GroupReachNow(Player* bot, UsableEntry const& entry);
// WI21b: a group item was used (its reach asked before the use): the item_group reached row follows REACHED_MS later,
// one timer on the bot's own event processor per use (nothing while the world log is off)
void FollowGroupUse(Player* bot, UsableEntry const& entry, std::uint32_t spellId, GroupReach const& asked);
// The situation now, from values the AI has; the ready flags of the entries whose kind a wanted need reads are
// refreshed. Two calls within one AI tick share the sample
Situation SampleSituation(PlayerbotAI* botAI);

// CF17a (CF.124, DE 3.1): how dangerous the bot's fight is, its own and its group's, sampled at most once a second
// from item use's sample for every bot that asks, whatever it carries; combat reads this and never recomputes it
FightDanger const& GetFightDanger(PlayerbotAI* botAI);
// AU22b: what GetFightDanger would return now without making a sample: the cached one while it is younger than a
// second, else none (fightS 0). Writes nothing
FightDanger FightDangerKnown(PlayerbotAI* botAI);
// AU22b (awareness §3.9): the burst rule's answer for the fight's leave, on FightDangerKnown: a fight not sampled yet
// is asked as the shortest hard fight the rule presses in, so only a guarded target holds
// (CooldownRules::DecideForLeave). Writes no big_cooldown row and stamps no memory
bool PressesForLeave(PlayerbotAI* botAI, Unit* target, std::uint32_t spellId);

// playerbots item usable / item spend: the bot's map thread, from its AI update while BotWork::ItemUsable is set:
// prints the list, the situation and the offer (`ITEM usable:`), then each weighed consumed candidate with its spend
// case and verdict (`ITEM spend:`) to the server log
void TakeUsablePrints(PlayerbotAI* botAI, Player* bot);
// The trinket spells the old trigger kept out: one spell both ON_EQUIP and ON_USE across trinket templates
bool MixedTriggerSpell(std::uint32_t spellId);
}  // namespace ItemUse

void AddItemUsableScripts();

#endif
