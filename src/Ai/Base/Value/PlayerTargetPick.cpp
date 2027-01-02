/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PlayerTargetPick.h"

#include <algorithm>
#include <memory>
#include <span>
#include <string>

#include "AiFactory.h"
#include "Awareness.h"
#include "Battleground.h"
#include "BotSkill.h"
#include "CombatManager.h"
#include "CombatRecord.h"
#include "CombatTarget.h"
#include "EnemyPicture.h"
#include "FightListRules.h"
#include "Group.h"
#include "GroupClaimsBot.h"
#include "GroupIntentsBot.h"
#include "Judgement.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PvpTestCounters.h"
#include "PvpValues.h"
#include "ReachRule.h"
#include "RtiTargetValue.h"
#include "Spell.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "Steering.h"
#include "TargetValue.h"
#include "TeamRead.h"
#include "Timer.h"
#include "Tune.h"
#include "WorldLog.h"

namespace
{
using TargetPick::ENEMIES_MAX;
using TargetPick::Sight;
using TargetPick::State;
using TargetRules::Facts;

constexpr uint8 PLATE_LEVEL = 40;  // plate and mail are learned
constexpr uint32 FINISHED_KEEP_MS = 30000;

constexpr uint32 SPELL_WARSONG_FLAG = 23333;
constexpr uint32 SPELL_SILVERWING_FLAG = 23335;
constexpr uint32 SPELL_NETHERSTORM_FLAG = 34976;

// The enemy players of the bot's own fight in the open world, where "attackers" names none: from "fight list", without
// those who only fight a mate (whether to join them is world PvP's decision). A bot in no PvP combat asks nothing more
GuidVector OpenWorldPlayers(PlayerbotAI* botAI)
{
    GuidVector players;
    Player* const bot = botAI->GetBot();
    if (bot->GetMap()->Instanceable() || !bot->GetCombatManager().HasPvPCombat())
        return players;
    constexpr uint8 OWN = FightListRules::WHY_REF | FightListRules::WHY_ON_BOT | FightListRules::WHY_MINE;
    for (FightListRules::Entry const& entry :
         botAI->GetAiObjectContext()->GetValue<FightListRules::List>("fight list")->Get())
        if (entry.kind == FightListRules::UnitKind::Player && (entry.why & OWN))
            players.push_back(ObjectGuid(entry.guid));
    return players;
}

// Whether the enemy attacks the bot. In the open world a hostile act must show it: a player who fights a creature with
// the bot selected does not
bool AttacksBot(Player* bot, Unit* unit)
{
    if (bot->GetMap()->Instanceable())
        return unit->GetVictim() == bot || (unit->IsInCombat() && unit->GetTarget() == bot->GetGUID());
    uint64 const whom = Awareness::FightsWhom(bot, unit);
    return whom && (whom == bot->GetGUID().GetRawValue() || whom == bot->GetPetGUID().GetRawValue());
}

State& StateOf(PlayerbotAI* botAI)
{
    if (!botAI->targetPick)
        botAI->targetPick = std::make_unique<State>();
    return *botAI->targetPick;
}

// An aura a player sees on the enemy's frame: no talent, no hidden helper
bool Shown(AuraEffect const* effect)
{
    SpellInfo const* const info = effect->GetSpellInfo();
    return !effect->GetBase()->IsPassive() && !info->HasAttribute(SPELL_ATTR0_DO_NOT_DISPLAY) &&
           !info->HasAttribute(SPELL_ATTR1_NO_AURA_ICON);
}

// How a spec's damage splits into physical and spell damage, and the schools of the latter [E]
void ReadShares(PlayerbotAI* botAI, State& state, uint32 nowMs)
{
    if (state.sharesMs && getMSTimeDiff(state.sharesMs, nowMs) < TargetPick::SHARES_KEEP_MS)
        return;

    state.sharesMs = nowMs;
    Player* const bot = botAI->GetBot();
    uint8 const tab = AiFactory::GetPlayerSpecTab(bot);
    auto const set = [&state](float physical, uint32 magic)
    {
        state.physical = physical;
        state.magic = magic;
    };
    switch (bot->getClass())
    {
        case CLASS_WARRIOR:
            set(1.0f, 0);
            break;
        case CLASS_ROGUE:
            set(0.8f, SPELL_SCHOOL_MASK_NATURE);
            break;
        case CLASS_HUNTER:
            set(0.7f, SPELL_SCHOOL_MASK_ARCANE | SPELL_SCHOOL_MASK_NATURE);
            break;
        case CLASS_PALADIN:
            set(tab == PALADIN_TAB_HOLY ? 0.0f : 0.5f, SPELL_SCHOOL_MASK_HOLY);
            break;
        case CLASS_DEATH_KNIGHT:
            set(tab == DEATH_KNIGHT_TAB_BLOOD ? 0.7f : 0.5f, SPELL_SCHOOL_MASK_FROST | SPELL_SCHOOL_MASK_SHADOW);
            break;
        case CLASS_SHAMAN:
            set(tab == SHAMAN_TAB_ENHANCEMENT ? 0.6f : 0.0f,
                tab == SHAMAN_TAB_ENHANCEMENT ? uint32(SPELL_SCHOOL_MASK_NATURE)
                                              : uint32(SPELL_SCHOOL_MASK_NATURE | SPELL_SCHOOL_MASK_FIRE));
            break;
        case CLASS_DRUID:
            set(tab == DRUID_TAB_FERAL ? 1.0f : 0.0f, SPELL_SCHOOL_MASK_NATURE | SPELL_SCHOOL_MASK_ARCANE);
            break;
        case CLASS_MAGE:
            set(0.0f, tab == MAGE_TAB_ARCANE ? SPELL_SCHOOL_MASK_ARCANE
                      : tab == MAGE_TAB_FIRE ? SPELL_SCHOOL_MASK_FIRE
                                             : SPELL_SCHOOL_MASK_FROST);
            break;
        case CLASS_WARLOCK:
            set(0.0f, tab == WARLOCK_TAB_DESTRUCTION ? uint32(SPELL_SCHOOL_MASK_FIRE | SPELL_SCHOOL_MASK_SHADOW)
                                                     : uint32(SPELL_SCHOOL_MASK_SHADOW));
            break;
        case CLASS_PRIEST:
            set(0.0f, tab == PRIEST_TAB_SHADOW ? SPELL_SCHOOL_MASK_SHADOW : SPELL_SCHOOL_MASK_HOLY);
            break;
        default:
            set(1.0f, 0);
            break;
    }
}

// The share of damage in one of the schools that the unit's shown auras let through: 0 only when none of the schools
// passes, for a bot with two uses the other one
float PassesSchools(Unit const* unit, uint32 schools)
{
    uint32 immune = 0;
    for (AuraType const type : {SPELL_AURA_SCHOOL_IMMUNITY, SPELL_AURA_DAMAGE_IMMUNITY})
        for (AuraEffect const* effect : unit->GetAuraEffectsByType(type))
            if (Shown(effect))
                immune |= static_cast<uint32>(effect->GetMiscValue());

    uint32 const open = schools & ~immune;
    if (!open)
        return 0.0f;

    return unit->GetTotalAuraMultiplier(SPELL_AURA_MOD_DAMAGE_PERCENT_TAKEN, [open](AuraEffect const* effect)
                                        { return (effect->GetMiscValue() & open) == open && Shown(effect); });
}

// The largest shown value of a kind (schools 0: whatever its schools), sign -1 for one that lowers a chance
float ShownShare(Unit const* unit, AuraType type, uint32 schools, int32 sign)
{
    int32 most = 0;
    for (AuraEffect const* effect : unit->GetAuraEffectsByType(type))
        if ((!schools || (static_cast<uint32>(effect->GetMiscValue()) & schools)) && Shown(effect))
            most = std::max(most, sign * effect->GetAmount());
    return std::min(static_cast<float>(most) / 100.0f, 1.0f);
}

// The share of a spell's hits that shown auras turn away: a lower chance to hit, a reflection, a deflection
float SpellsTurnedAway(Unit const* unit, uint32 schools, bool front)
{
    return std::max({front ? ShownShare(unit, SPELL_AURA_DEFLECT_SPELLS, 0, 1) : 0.0f,
                     ShownShare(unit, SPELL_AURA_MOD_ATTACKER_SPELL_HIT_CHANCE, schools, -1),
                     ShownShare(unit, SPELL_AURA_REFLECT_SPELLS, 0, 1),
                     ShownShare(unit, SPELL_AURA_REFLECT_SPELLS_SCHOOL, schools, 1)});
}

// Shields that take up damage are not read: how much is left in one is not shown
float PassesOf(PlayerbotAI* botAI, State& state, Unit const* unit, uint32 nowMs)
{
    ReadShares(botAI, state, nowMs);
    Player* const bot = botAI->GetBot();
    bool const front = !unit->HasUnitState(UNIT_STATE_STUNNED) &&
                       (unit->HasInArc(static_cast<float>(M_PI), bot) || unit->HasIgnoreHitDirectionAura());
    float passes = 0.0f;
    if (state.physical > 0.0f)
    {
        float physical = PassesSchools(unit, SPELL_SCHOOL_MASK_NORMAL);
        // Nobody dodges or parries what comes from behind
        if (!PlayerbotAI::IsMelee(bot))
            physical *= 1.0f - std::max(front ? ShownShare(unit, SPELL_AURA_DEFLECT_SPELLS, 0, 1) : 0.0f,
                                        ShownShare(unit, SPELL_AURA_MOD_ATTACKER_RANGED_HIT_CHANCE, 0, -1));
        else if (front)
            physical *= (1.0f - ShownShare(unit, SPELL_AURA_MOD_DODGE_PERCENT, 0, 1)) *
                        (1.0f - ShownShare(unit, SPELL_AURA_MOD_PARRY_PERCENT, 0, 1));
        passes += state.physical * physical;
    }
    if (state.physical < 1.0f)
    {
        float magic = PassesSchools(unit, state.magic);
        magic *= 1.0f - SpellsTurnedAway(unit, state.magic, front);
        passes += (1.0f - state.physical) * magic;
    }
    return passes;
}

// The enemy's own frame: a shown heal over time, or the cast bar of a heal whose caster has the unit selected (whoever
// has no friend selected heals itself)
bool HealedNow(Unit* unit, std::span<Unit* const> enemies)
{
    for (AuraEffect const* effect : unit->GetAuraEffectsByType(SPELL_AURA_PERIODIC_HEAL))
        if (Shown(effect))
            return true;

    for (Unit* caster : enemies)
    {
        Spell const* spell = caster->GetCurrentSpell(CURRENT_GENERIC_SPELL);
        if (!spell)
            spell = caster->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
        if (!spell || !GroupClaims::IsHeal(spell->GetSpellInfo()))
            continue;
        ObjectGuid const selected = caster->GetTarget();
        bool const friendly = std::any_of(enemies.begin(), enemies.end(),
                                          [selected](Unit* enemy) { return enemy->GetGUID() == selected; });
        if (friendly ? selected == unit->GetGUID() : caster == unit)
            return true;
    }
    return false;
}

// What the enemy casts now, where it tells a healer from a damage dealer
TargetRules::Bar BarOf(Unit const* unit)
{
    Spell const* spell = unit->GetCurrentSpell(CURRENT_GENERIC_SPELL);
    if (!spell)
        spell = unit->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    if (!spell)
        return TargetRules::Bar::None;
    if (GroupClaims::IsHeal(spell->GetSpellInfo()))
        return TargetRules::Bar::Heal;
    return spell->GetSpellInfo()->HasEffect(SPELL_EFFECT_SCHOOL_DAMAGE) ? TargetRules::Bar::Damage
                                                                        : TargetRules::Bar::None;
}

bool LooksLikeHealer(Player const* player, Sight const& sight)
{
    TargetRules::HealerSigns signs;
    signs.heals = sight.heals;
    // A priest that deals damage shows it by its form
    signs.damages = player->getClass() == CLASS_PRIEST ? 0 : sight.damages;
    uint8 const playerClass = player->getClass();
    signs.healerClass = playerClass == CLASS_PRIEST || playerClass == CLASS_PALADIN || playerClass == CLASS_SHAMAN ||
                        playerClass == CLASS_DRUID;
    switch (player->GetShapeshiftForm())
    {
        case FORM_SHADOW:
        case FORM_MOONKIN:
        case FORM_CAT:
        case FORM_BEAR:
        case FORM_DIREBEAR:
            signs.damageForm = true;
            break;
        default:
            break;
    }
    signs.mana = static_cast<float>(player->GetMaxPower(POWER_MANA)) /
                 static_cast<float>(std::max<uint32>(player->GetCreateMana(), 1));
    return TargetRules::IsHealer(signs);
}

// What the enemy wears, as its class and shield show: nobody reads the armour of an enemy
float ArmourSeen(Player const* player)
{
    using TargetRules::Armour;
    Armour armour = Armour::Cloth;
    switch (player->getClass())
    {
        case CLASS_WARRIOR:
        case CLASS_PALADIN:
        case CLASS_DEATH_KNIGHT:
            armour = player->GetLevel() >= PLATE_LEVEL ? Armour::Plate : Armour::Mail;
            break;
        case CLASS_HUNTER:
        case CLASS_SHAMAN:
            armour = player->GetLevel() >= PLATE_LEVEL ? Armour::Mail : Armour::Leather;
            break;
        case CLASS_ROGUE:
            armour = Armour::Leather;
            break;
        case CLASS_DRUID:
            armour =
                player->IsInFeralForm() && player->GetShapeshiftForm() != FORM_CAT ? Armour::Plate : Armour::Leather;
            break;
        default:
            break;
    }
    return TargetRules::ArmourOf(armour, player->GetShield() != nullptr);
}

// What stands against the enemies of one reading
struct Sides
{
    float physical = 0.0f;       // the share of the damage that armour stops: half the bot's own, half its mates'
    float averageHealth = 0.0f;  // the enemies' whole health bars
};

Sides SidesOf(Player* bot, std::span<Unit* const> enemies)
{
    Sides sides;
    for (Unit const* enemy : enemies)
        sides.averageHealth += static_cast<float>(enemy->GetMaxHealth()) / static_cast<float>(enemies.size());

    uint32 dealers = 0;
    uint32 physical = 0;
    for (Player* member : ReachRule::MembersInReach(bot))
        if (member->IsAlive() && PlayerbotAI::IsDps(member))
        {
            ++dealers;
            physical += PlayerbotAI::IsCaster(member) ? 0 : 1;
        }
    float const own = PlayerbotAI::IsCaster(bot) ? 0.0f : 1.0f;
    sides.physical = dealers ? 0.5f * (own + static_cast<float>(physical) / static_cast<float>(dealers)) : own;
    return sides;
}

// The bot's slot for the unit; a new one takes an empty slot, else the one read longest ago, never the bot's own target
Sight& SightOf(State& state, ObjectGuid unit, uint32 nowMs)
{
    Sight* slot = nullptr;
    auto const age = [nowMs](Sight const& sight) { return sight.unit ? getMSTimeDiff(sight.readMs, nowMs) : ~0u; };
    for (Sight& sight : state.sights)
    {
        if (sight.unit == unit)
            return sight;
        if ((!sight.unit || sight.unit != state.target) && (!slot || age(sight) > age(*slot)))
            slot = &sight;
    }
    *slot = Sight{};
    slot->unit = unit;
    return *slot;
}

// Seconds until the player has the unit in its reach
float ReachSeconds(Player* bot, Unit* unit)
{
    float gap = 0.0f;
    if (PlayerbotAI::IsMelee(bot))
    {
        if (!bot->IsWithinMeleeRange(unit))
            gap = std::max(0.1f, bot->GetExactDist(unit) - bot->GetMeleeRange(unit));
    }
    else
        gap = std::max(0.0f, bot->GetDistance(unit) - sPlayerbotAIConfig.SpellDistance);
    return gap / std::max(1.0f, bot->GetSpeed(MOVE_RUN));
}

// What the group's icon asks for
ObjectGuid MarkOf(PlayerbotAI* botAI)
{
    Group* const group = botAI->GetBot()->GetGroup();
    if (!group)
        return ObjectGuid::Empty;
    int32 const index = RtiTargetValue::GetRtiIndex(botAI->GetAiObjectContext()->GetValue<std::string>("rti")->Get());
    return index >= 0 ? group->GetTargetIcon(index) : ObjectGuid::Empty;
}

// Whether an order asks for the unit
bool Ordered(PlayerbotAI* botAI, ObjectGuid unit)
{
    AiObjectContext* const context = botAI->GetAiObjectContext();
    if (context->GetValue<ObjectGuid>("ordered target")->Get() == unit)
        return true;
    GuidVector const first = context->GetValue<GuidVector>("prioritized targets")->Get();
    return std::find(first.begin(), first.end(), unit) != first.end();
}

// What CanAct asks, and no more. seen: the caller's list asked sight already
Facts ActFactsOf(PlayerbotAI* botAI, State& state, Unit* unit, bool seen, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    Facts facts;
    facts.unit = unit->GetGUID().GetRawValue();
    facts.reachS = ReachSeconds(bot, unit);
    facts.stuck = bot->HasUnitState(UNIT_STATE_ROOT) || botAI->HasStrategy("stay", botAI->GetState()) ||
                  Steering::CannotReach(botAI, unit->GetGUID());

    Sight& sight = SightOf(state, unit->GetGUID(), nowMs);
    sight.readMs = nowMs;
    if (seen || (bot->CanSeeOrDetect(unit) && Steering::SeesToAct(bot, unit)))
        sight.seenMs = nowMs;
    facts.unseenMs = sight.seenMs ? getMSTimeDiff(sight.seenMs, nowMs) : TargetRules::SIGHT_GRACE_MS + 1;

    facts.passes = PassesOf(botAI, state, unit, nowMs);
    return facts;
}

// Reads the mates and notes what each person among them fights now, for FactsOf with the same nowMs
GroupIntents::Seen ReadMates(PlayerbotAI* botAI, State& state, uint32 nowMs)
{
    GroupIntents::Seen mates = GroupIntents::Read(botAI);
    for (std::size_t i = 0; i < mates.count; ++i)
        if (GroupIntents::Seen::Mate const& mate = mates.mates[i]; mate.person)
            state.persons.Note(mate.person.GetRawValue(), mate.enemy.GetRawValue(), nowMs);
    return mates;
}

// How far the bot misjudges this enemy (Judgement.h), in the unit of the kind
float Misjudged(PlayerbotAI* botAI, Unit const* unit, Judgement::Kind kind, Tune::Key times, uint32 nowMs)
{
    BotSkill const& skill = botAI->GetBotSkill();
    if (skill.Full())
        return 0.0f;
    float const spread =
        Judgement::SpreadOf(kind, skill.GetAttribute(BotAttribute::Wisdom)) * Tune::Value(botAI, times, 1.0f);
    return Judgement::ErrorOf(botAI->GetBot()->GetGUID().GetRawValue(), unit->GetGUID().GetRawValue(), kind, spread,
                              nowMs);
}

Facts FactsOf(PlayerbotAI* botAI, State& state, Unit* unit, GroupIntents::Seen const& mates, Sides const& sides,
              std::span<Unit* const> enemies, bool seen, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    ObjectGuid const guid = unit->GetGUID();
    Facts facts = ActFactsOf(botAI, state, unit, seen, nowMs);
    facts.health = unit->GetHealthPct() / 100.0f;

    Sight& sight = SightOf(state, unit->GetGUID(), nowMs);
    if (sight.healReadMs != nowMs)
    {
        uint32 const since = sight.healReadMs ? getMSTimeDiff(sight.healReadMs, nowMs) : TargetPick::KEEP_MS;
        sight.healed = TargetRules::HealedShare(sight.healed, HealedNow(unit, enemies), since);
        sight.healReadMs = nowMs;
    }
    facts.healed = sight.healed;
    // No bot marks a player now: a mark in a group without a person is an old plan's and asks for nothing
    facts.human = Ordered(botAI, guid) || (mates.hasHuman && MarkOf(botAI) == guid);
    facts.human = state.persons.For(guid.GetRawValue(), nowMs) || facts.human;
    facts.mates = mates.MatesOn(guid);
    facts.burst = mates.BurstOn(guid) && CombatRecord::BigCooldownReady(bot);
    TargetRules::Bar const bar = BarOf(unit);
    sight.heals += bar == TargetRules::Bar::Heal ? 1 : 0;
    sight.damages += bar == TargetRules::Bar::Damage ? 1 : 0;
    if (sight.heals + sight.damages >= TargetRules::HEALER_READINGS)
    {
        sight.heals /= 2;
        sight.damages /= 2;
    }
    Player const* const player = unit->ToPlayer();
    facts.healer = player && LooksLikeHealer(player, sight);
    facts.immune = facts.healer && (EnemyPicture::KindsOf(botAI, unit).may & EnemyPictureRules::Immunity) != 0;
    facts.tough = TargetRules::ToughShare(static_cast<float>(unit->GetHealth()), sides.averageHealth,
                                          player ? ArmourSeen(player) : 0.0f, sides.physical);
    if (Group* const group = bot->GetGroup())
        facts.moon = group->GetTargetIcon(RtiTargetValue::moonIndex) == unit->GetGUID();
    facts.onBot = AttacksBot(bot, unit);
    // What a person asks for is not weighed by the bot's own opinion
    if (player && !facts.human)
        facts.extra += Misjudged(botAI, unit, Judgement::Kind::Enemy, Tune::Key::Judge, nowMs);
    return facts;
}

bool CarriesFlag(Unit const* unit)
{
    return unit->HasAura(SPELL_WARSONG_FLAG) || unit->HasAura(SPELL_SILVERWING_FLAG) ||
           unit->HasAura(SPELL_NETHERSTORM_FLAG);
}

// The carrier goes first while its own trigger holds and the bot can act on it; "attack enemy flag carrier" asks the
// same two (ActsOn), so the two never disagree. A bot already on a carrier stays with it. VB's objective term replaces
// this
bool CarrierFirst(PlayerbotAI* botAI, Unit* unit, bool current)
{
    Battleground const* const battleground = botAI->GetBot()->GetBattleground();
    if (!battleground || battleground->isArena() || !CarriesFlag(unit))
        return false;
    return current || (battleground->GetBgTypeID(true) == BATTLEGROUND_WS && CanRespondToWsgCarrier(botAI, unit));
}

struct Candidates
{
    std::vector<Unit*> players;  // the current target last
    bool creatures = false;      // at least one creature is left for today's pickers
    bool onBot = false;          // one of them attacks the bot or its pet
    bool wished = false;         // one of them is ordered or marked: it keeps its force (VG.3)
    int current = TargetRules::NONE;
    Unit* currentUnit = nullptr;
    ObjectGuid heldGuid;  // the living target the bot has, a creature too
};

// The enemy players this bot may choose from. The one place that names the list: "attackers", in the open world also
// the players of its own fight
Candidates PlayerTargets(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Candidates candidates;
    Unit* const current = context->GetValue<Unit*>("current target")->Get();
    // A player the attack door refuses is none, the bot would stand before it; only a held one may be out of sight
    if (current && current->IsPlayer() && !CombatTarget::DropsHeld(CombatTarget::InvalidCause(botAI, current), false))
        candidates.currentUnit = current;
    if (current && current->IsAlive())
        candidates.heldGuid = current->GetGUID();

    bool any = candidates.currentUnit != nullptr;
    GuidVector attackers = context->GetValue<GuidVector>("attackers")->Get();
    GuidVector const players = OpenWorldPlayers(botAI);
    attackers.insert(attackers.end(), players.begin(), players.end());
    std::vector<Unit*> units;
    for (ObjectGuid const guid : attackers)
    {
        Unit* const unit = botAI->GetUnit(guid);
        if (!unit || !unit->IsAlive() || !unit->IsInWorld())
            continue;
        any = any || unit->IsPlayer();
        if (std::find(units.begin(), units.end(), unit) == units.end())
            units.push_back(unit);
    }
    if (!any)
        return candidates;

    GuidSet const exclusions = GatherStrategyTargetExclusions(botAI, TargetValueExclusionType::DpsTarget);
    for (Unit* unit : units)
    {
        if (exclusions.count(unit->GetGUID()))
            continue;
        if (!unit->IsPlayer())
        {
            candidates.creatures = true;
            Unit const* const victim = unit->GetVictim();
            candidates.onBot = candidates.onBot || victim == bot || (victim && victim == bot->GetPet());
            candidates.wished =
                candidates.wished || Ordered(botAI, unit->GetGUID()) || MarkOf(botAI) == unit->GetGUID();
        }
        else if (unit != candidates.currentUnit)
            candidates.players.push_back(unit);
    }
    if (candidates.currentUnit && exclusions.count(candidates.currentUnit->GetGUID()))
        candidates.currentUnit = nullptr;

    std::size_t const room = ENEMIES_MAX - (candidates.currentUnit ? 1 : 0);
    if (candidates.players.size() > 1)
        std::sort(candidates.players.begin(), candidates.players.end(), [bot](Unit const* left, Unit const* right)
                  { return bot->GetExactDistSq(left) < bot->GetExactDistSq(right); });
    // The door is asked from the nearest on: it costs a sight check each
    std::size_t kept = 0;
    for (std::size_t i = 0; i < candidates.players.size() && kept < room; ++i)
        if (!CombatTarget::InvalidCause(botAI, candidates.players[i]))
            candidates.players[kept++] = candidates.players[i];
    candidates.players.resize(kept);
    if (candidates.currentUnit)
    {
        candidates.current = static_cast<int>(candidates.players.size());
        candidates.players.push_back(candidates.currentUnit);
    }
    return candidates;
}

// The bot is on a creature that is about to die, and the player who waits for that has not waited too long (open world)
bool Finishes(PlayerbotAI* botAI, State& state, Candidates const& candidates, uint32 nowMs)
{
    if (!candidates.creatures || !candidates.heldGuid || candidates.heldGuid.IsPlayer() ||
        botAI->GetBot()->GetMap()->Instanceable())
        return false;
    float const leftS = botAI->GetAiObjectContext()->GetValue<float>("estimated lifetime", "current target")->Get();
    if (leftS > TargetRules::FINISH_CREATURE_S)
        return false;
    // A creature that rises again keeps its guid
    if (state.finished != candidates.heldGuid || getMSTimeDiff(state.finishedMs, nowMs) > FINISHED_KEEP_MS)
    {
        state.finished = candidates.heldGuid;
        state.finishedMs = nowMs;
        if (WorldLog::Active())
            WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Target, "creature", "nearly_dead", leftS,
                               {}, candidates.heldGuid.GetEntry());
    }
    return TargetRules::FinishesCreature(leftS, getMSTimeDiff(state.finishedMs, nowMs));
}

// Whether the bot leaves the player aside for the creatures on it: it could not come near him (open world)
bool LeftAside(PlayerbotAI* botAI, State& state, Facts const& facts, bool current, uint32 nowMs)
{
    if (botAI->GetBot()->GetMap()->Instanceable())
        return false;
    return TargetRules::OutOfReach(SightOf(state, ObjectGuid(facts.unit), nowMs).chase, facts.reachS, current, nowMs);
}

TargetRules::Weights WeightsOf(PlayerbotAI* botAI)
{
    TargetRules::Weights weights;
    weights.healer = Tune::Value(botAI, Tune::Key::TargetHealer, weights.healer);
    weights.current = Tune::Value(botAI, Tune::Key::TargetKeep, weights.current);
    if (!Tune::Value(botAI, Tune::Key::SetupTarget, botAI->GetBot()->InArena()))
        weights.setup = 0.0f;
    return weights;
}

// Arenas of two against two: the enemy the team's set-up names (VZ16), 0 none. Asked with the key off too, so that the
// match trace counts alike; without the hold (setup.hold) there is no set-up
uint64 SetupVictim(PlayerbotAI* botAI)
{
    if (!botAI->GetBot()->InArena() || !Tune::Value(botAI, Tune::Key::SetupHold, true))
        return 0;
    TeamRead::Setup const* const setup = TeamRead::SetupOf(botAI);
    return setup ? SetupRules::Named(setup->whom) : 0;
}

void Decide(PlayerbotAI* botAI, State& state, uint32 nowMs)
{
    state.players = false;
    state.answer = ObjectGuid::Empty;
    state.reason = TargetRules::Reason::Keep;
    state.margin = 0.0f;

    Candidates const candidates = PlayerTargets(botAI);
    if (candidates.players.empty())
        return;

    uint32 const changedMs = state.sinceMs ? getMSTimeDiff(state.sinceMs, nowMs) : TargetRules::HOLD_MS;
    // The step from a player to a creature or back has its own hold: changes among creatures do not renew it
    bool const held = state.crossedMs && getMSTimeDiff(state.crossedMs, nowMs) < TargetRules::STEP_HOLD_MS &&
                      candidates.heldGuid && state.target == candidates.heldGuid;
    bool const onCreature = held && !candidates.heldGuid.IsPlayer();

    std::array<Facts, ENEMIES_MAX> facts;
    std::size_t const count = std::min(candidates.players.size(), facts.size());
    GroupIntents::Seen const mates = ReadMates(botAI, state, nowMs);
    Sides const sides = SidesOf(botAI->GetBot(), candidates.players);
    // Beside creatures only the players are weighed for whom the bot leaves these aside
    std::array<Facts, ENEMIES_MAX> weighed;
    std::array<Unit*, ENEMIES_MAX> units;
    std::size_t weighedCount = 0;
    int weighedCurrent = TargetRules::NONE;
    for (std::size_t i = 0; i < count; ++i)
    {
        bool const current = static_cast<int>(i) == candidates.current;
        // The door has just asked the others' sight; the held one may be out of it
        facts[i] = FactsOf(botAI, state, candidates.players[i], mates, sides, candidates.players, !current, nowMs);
        bool const act = TargetRules::CanAct(facts[i]);
        if (act && CarrierFirst(botAI, candidates.players[i], current))
        {
            state.players = true;
            state.answer = candidates.players[i]->GetGUID();
            state.reason = current ? TargetRules::Reason::Keep : TargetRules::Reason::Better;
            return;
        }
        // An attack or a human's wish ends the hold on a creature, only the wish keeps the bot from finishing it
        // Without a creature on the bot a player is chased as long as it takes
        bool const aside = LeftAside(botAI, state, facts[i], current && candidates.onBot, nowMs) && !facts[i].human;
        bool const before =
            !aside && ((held && current && act) || (TargetRules::BeforeCreatures(facts[i], current) &&
                                                    (!onCreature || facts[i].onBot || facts[i].human) &&
                                                    (facts[i].human || !Finishes(botAI, state, candidates, nowMs))));
        if (candidates.creatures && !before)
            continue;
        if (current)
            weighedCurrent = static_cast<int>(weighedCount);
        units[weighedCount] = candidates.players[i];
        weighed[weighedCount++] = facts[i];
    }
    if (!weighedCount || (candidates.creatures && candidates.wished))
        return;

    TargetRules::WishBeforeTaste(std::span<Facts>(weighed.data(), weighedCount));
    TargetRules::NameForSetup(std::span<Facts>(weighed.data(), weighedCount), weighedCurrent, SetupVictim(botAI));
    bool const hadTarget = state.target && getMSTimeDiff(state.lastMs, nowMs) < TargetPick::COMMITMENT_GAP_MS;
    TargetRules::Choice const choice = TargetRules::Pick(std::span<Facts const>(weighed.data(), weighedCount),
                                                         weighedCurrent, hadTarget, changedMs, WeightsOf(botAI));
    state.players = true;
    state.answer = units[choice.index]->GetGUID();
    state.reason = choice.reason;
    state.margin = choice.margin;
}

// A turn from an enemy player to a creature in the open world. `on_bot`: that player attacks the bot, the bot could act
// on it and nobody asked for the creature, yet the pick named no player, which it should. `other`: the pick was not
// asked or named a player (a command, a script, a strategy's own creature)
void NoteCreature(PlayerbotAI* botAI, State& state, Unit* creature, uint32 nowMs)
{
    Player* const bot = botAI->GetBot();
    if (bot->GetMap()->Instanceable())
        return;
    char const* reason = "player_gone";
    Unit* const player = botAI->GetUnit(state.target);
    if (Ordered(botAI, creature->GetGUID()) || MarkOf(botAI) == creature->GetGUID())
        reason = "ordered";
    else if (player && player->IsAlive() && AttacksBot(bot, player) && !CombatTarget::InvalidCause(botAI, player))
    {
        Facts const facts = ActFactsOf(botAI, state, player, false, nowMs);
        if (TargetRules::CanAct(facts))
            reason = LeftAside(botAI, state, facts, false, nowMs) ? "out_of_reach"
                     : state.answered && !state.players           ? "on_bot"
                                                                  : "other";
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Target, "creature", reason, creature->GetHealthPct(),
                       {{"held", static_cast<float>(getMSTimeDiff(state.sinceMs, nowMs)) / 1000.0f}},
                       creature->GetEntry());
}
}  // namespace

TargetPick::Answer TargetPick::Pick(PlayerbotAI* botAI, GuidSet* exclusions)
{
    State* state = botAI->targetPick.get();
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const current = context->GetValue<Unit*>("current target")->Get();
    ObjectGuid const currentGuid = current ? current->GetGUID() : ObjectGuid::Empty;
    uint32 const nowMs = getMSTime();

    // Most fights hold no player: then nothing is made and nothing is read but the list
    GuidVector const attackers = context->GetValue<GuidVector>("attackers")->Get();
    bool const any = (current && current->IsPlayer()) ||
                     std::any_of(attackers.begin(), attackers.end(), [](ObjectGuid guid) { return guid.IsPlayer(); }) ||
                     !OpenWorldPlayers(botAI).empty();
    if (!any)
        return {};

    if (!state)
        state = &StateOf(botAI);

    Unit* unit = nullptr;
    bool const kept =
        state->answered && state->answerFor == currentGuid && getMSTimeDiff(state->answerMs, nowMs) < KEEP_MS;
    if (kept && state->answer)
        unit = botAI->GetUnit(state->answer);
    if (!kept || (state->answer && (!unit || !unit->IsAlive())))
    {
        Decide(botAI, *state, nowMs);
        state->answered = true;
        state->answerMs = nowMs;
        state->answerFor = currentGuid;
        unit = state->answer ? botAI->GetUnit(state->answer) : nullptr;
        if (current && currentGuid == state->target)
            state->lastMs = nowMs;
        if (current && current->IsPlayer() && botAI->GetBot()->IsInCombat())
            GroupIntents::WriteTarget(botAI, current);  // confirmed while the bot fights it
    }

    if (!state->players && exclusions)
        for (ObjectGuid const guid : attackers)
            if (guid.IsPlayer())
                exclusions->insert(guid);
    return {state->players, unit};
}

void TargetPick::Order(PlayerbotAI* botAI, std::vector<Unit*>& enemies)
{
    if (enemies.empty())
        return;

    State& state = StateOf(botAI);
    uint32 const nowMs = getMSTime();
    Player* const bot = botAI->GetBot();
    std::sort(enemies.begin(), enemies.end(), [bot](Unit const* left, Unit const* right)
              { return bot->GetExactDistSq(left) < bot->GetExactDistSq(right); });

    // The nearest are weighed, farther ones keep their place behind them
    std::size_t const count = std::min(enemies.size(), ENEMIES_MAX);
    std::vector<Facts> facts;
    facts.reserve(count);
    std::span<Unit* const> const nearby(enemies.data(), count);
    GroupIntents::Seen const mates = ReadMates(botAI, state, nowMs);
    Sides const sides = SidesOf(bot, nearby);
    for (Unit* unit : nearby)
        facts.push_back(FactsOf(botAI, state, unit, mates, sides, nearby, false, nowMs));
    TargetRules::WishBeforeTaste(facts);
    std::vector<std::pair<Facts, Unit*>> weighed;
    weighed.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
        weighed.emplace_back(facts[i], enemies[i]);
    TargetRules::Weights const weights = WeightsOf(botAI);
    std::sort(weighed.begin(), weighed.end(), [&weights](auto const& left, auto const& right)
              { return TargetRules::Before(left.first, false, right.first, false, weights); });
    for (std::size_t i = 0; i < count; ++i)
        enemies[i] = weighed[i].second;
    // Whom the attack door refuses goes behind: the bot would stand before it. Asked only until one passes
    auto const open = std::find_if(enemies.begin(), enemies.begin() + count,
                                   [botAI](Unit* unit) { return !CombatTarget::InvalidCause(botAI, unit); });
    if (open != enemies.begin() + count)
        std::rotate(enemies.begin(), open, open + 1);
    state.ordered.fill(ObjectGuid::Empty);
    for (std::size_t i = 0; i < count; ++i)
        state.ordered[i] = enemies[i]->GetGUID();
    state.orderedMs = nowMs;
}

bool TargetPick::ActsOn(PlayerbotAI* botAI, Unit* unit)
{
    return TargetRules::CanAct(ActFactsOf(botAI, StateOf(botAI), unit, false, getMSTime()));
}

TargetPick::Press TargetPick::PressOn(PlayerbotAI* botAI, Unit* unit)
{
    State& state = StateOf(botAI);
    uint32 const nowMs = getMSTime();
    if (state.pressFor == unit->GetGUID() && getMSTimeDiff(state.pressMs, nowMs) < KEEP_MS)
        return state.press;

    Facts const facts = ActFactsOf(botAI, state, unit, false, nowMs);
    state.pressFor = unit->GetGUID();
    state.pressMs = nowMs;
    state.press.passes = facts.passes;
    state.press.reachS = facts.reachS;
    // An enemy in the bot's own reach is there for everyone to see; how far away another is, is the bot's own guess
    bool const inReach = TargetRules::InReach(facts);
    bool const isNear =
        inReach || facts.reachS + Misjudged(botAI, unit, Judgement::Kind::Reach, Tune::Key::JudgeBig, nowMs) <=
                       TargetRules::NEAR_S;
    state.press.reaches = TargetRules::Seen(facts) && isNear && (inReach || !facts.stuck);
    return state.press;
}

void TargetPick::NoteTarget(PlayerbotAI* botAI, Unit* target)
{
    if (!target || (!botAI->targetPick && !target->IsPlayer()))
        return;

    GroupIntents::WriteTarget(botAI, target->IsPlayer() ? target : nullptr);
    State& state = StateOf(botAI);
    ObjectGuid const guid = target->GetGUID();
    uint32 const nowMs = getMSTime();
    // The same enemy after a pause is a new fight
    bool const fresh = !state.target || getMSTimeDiff(state.lastMs, nowMs) >= COMMITMENT_GAP_MS;
    if (state.target == guid && !fresh)
        return;

    // The last player left, also across a creature in between
    if (guid.IsPlayer() && state.left == guid && getMSTimeDiff(state.leftMs, nowMs) < RETURN_MS)
        botAI->CountTactic(TacticCounter::TargetReturns);
    if (state.target.IsPlayer() && !fresh)
    {
        state.left = state.target;
        state.leftMs = nowMs;
        if (!target->IsPlayer() && WorldLog::Active())
            NoteCreature(botAI, state, target, nowMs);
    }

    uint32 const heldMs = fresh ? 0 : getMSTimeDiff(state.sinceMs, nowMs);
    bool const picked = state.answered && state.answer == guid;
    // "enemy player target" is weighed by the same rule outside the pick
    bool const ordered = !picked && getMSTimeDiff(state.orderedMs, nowMs) < RETURN_MS &&
                         std::find(state.ordered.begin(), state.ordered.end(), guid) != state.ordered.end();
    if (fresh)
        state.crossedMs = 0;
    else if (state.target.IsPlayer() != guid.IsPlayer())
        state.crossedMs = nowMs;
    state.target = guid;
    state.sinceMs = nowMs;
    state.lastMs = nowMs;
    state.answered = false;
    if (!target->IsPlayer() || !WorldLog::Active())
        return;

    // One row for each enemy player the bot turns to; "other": neither the pick nor its order chose it (a script)
    TargetRules::Reason const taken = fresh ? TargetRules::Reason::First : TargetRules::Reason::Gone;
    char const* reason = "other";
    if (picked)
        reason = TargetRules::ReasonName(state.reason);
    else if (ordered)
        reason = TargetRules::ReasonName(taken);
    WorldLog::Decision(botAI->GetBot(), WorldLogFormat::DecisionKind::Target, "pvp", reason,
                       picked ? state.margin : 0.0f,
                       {{"held", static_cast<float>(heldMs) / 1000.0f},
                        {"health", target->GetHealthPct()},
                        {"dist", botAI->GetBot()->GetDistance(target)}},
                       guid.GetCounter());
}

void TargetPick::Sample(PlayerbotAI* botAI, uint32 nowMs)
{
    Unit* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    if (!target || !target->IsPlayer() || !target->IsAlive())
    {
        if (botAI->targetPick)
            botAI->targetPick->sampleMs = 0;
        return;
    }

    State& state = StateOf(botAI);
    uint32 const last = state.sampleMs;
    if (last && getMSTimeDiff(last, nowMs) < KEEP_MS)
        return;
    state.sampleMs = nowMs;
    if (!last)
        return;

    // The enemies' cast bars come from the list the tactics share
    std::vector<Unit*> enemies{target};
    for (ObjectGuid const guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
        if (Unit* const unit = botAI->GetUnit(guid))
            if (unit != target)
                enemies.push_back(unit);

    uint32 const passedMs = getMSTimeDiff(last, nowMs);
    Facts const facts = FactsOf(botAI, state, target, {}, {}, enemies, false, nowMs);
    if (!TargetRules::Seen(facts) || (facts.stuck && !TargetRules::InReach(facts)))
        botAI->CountTactic(TacticCounter::TargetIdleMs, passedMs);
    if (facts.passes <= 0.5f)
        botAI->CountTactic(TacticCounter::TargetGuardedMs, passedMs);
    if (facts.healed > 0.5f)
        botAI->CountTactic(TacticCounter::TargetHealedMs, passedMs);
}
