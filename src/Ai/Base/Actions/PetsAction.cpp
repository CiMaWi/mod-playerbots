/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PetsAction.h"
#include "AttackersValue.h"
#include "CharmInfo.h"
#include "Creature.h"
#include "CreatureAI.h"
#include "Pet.h"
#include "PetRules.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "WorldPvp.h"
#include "WorldSession.h"
#include <algorithm>
#include <array>
#include <vector>

namespace
{
enum PetSpells : uint32
{
    SPELL_PROWL_1 = 24450,
    SPELL_PROWL_2 = 24452,
    SPELL_PROWL_3 = 24453,
    SPELL_COWER = 1742,
    SPELL_GHOUL_LEAP = 47482,
    SPELL_SPELL_LOCK_1 = 19244,
    SPELL_SPELL_LOCK_2 = 19647,
    SPELL_DEVOUR_MAGIC_1 = 19505,
    SPELL_DEVOUR_MAGIC_2 = 19731,
    SPELL_DEVOUR_MAGIC_3 = 19734,
    SPELL_DEVOUR_MAGIC_4 = 19736,
    SPELL_DEVOUR_MAGIC_5 = 27276,
    SPELL_DEVOUR_MAGIC_6 = 27277,
    SPELL_DEVOUR_MAGIC_7 = 48011,
    SPELL_SPIRIT_WOLF_LEAP = 58867
};

constexpr std::array disabledPetSpells = {
    // Warlock bots cast these from their own triggers; autocast would burn the cooldown at random.
    SPELL_SPELL_LOCK_1, SPELL_SPELL_LOCK_2,
    SPELL_DEVOUR_MAGIC_1, SPELL_DEVOUR_MAGIC_2, SPELL_DEVOUR_MAGIC_3,
    SPELL_DEVOUR_MAGIC_4, SPELL_DEVOUR_MAGIC_5, SPELL_DEVOUR_MAGIC_6, SPELL_DEVOUR_MAGIC_7,
    // Prowl slows down the pet, causing it to fall behind and miss out on the fight.
    SPELL_PROWL_1, SPELL_PROWL_2, SPELL_PROWL_3,
    // Cower lowers the pet's damage and speed for reduced threat, which is not a good tradeoff.
    SPELL_COWER,
    // Leap jumps to the target ahead of the group, which can pull extra mobs or break positioning.
    SPELL_GHOUL_LEAP, SPELL_SPIRIT_WOLF_LEAP
};

// Most pet taunts (Growl, Torment, Suffering, Anguish) are flat threat. Twin Howl is a true taunt.
bool IsTaunt(SpellInfo const* spellInfo)
{
    if (spellInfo->HasAura(SPELL_AURA_MOD_TAUNT) || spellInfo->HasEffect(SPELL_EFFECT_ATTACK_ME))
        return true;

    for (SpellEffectInfo const& effect : spellInfo->GetEffects())
    {
        if (effect.Effect == SPELL_EFFECT_THREAT && effect.CalcValue() > 0)
            return true;
    }

    return false;
}

// A damage effect (school, weapon, normalized or percent weapon damage) at an area or on a chain (CF.307 (1))
bool IsAreaDamage(SpellInfo const* spellInfo)
{
    std::array<PetRules::EffectFacts, MAX_SPELL_EFFECTS> effects{};
    std::size_t i = 0;
    for (SpellEffectInfo const& effect : spellInfo->GetEffects())
    {
        if (i >= effects.size())
            break;
        PetRules::EffectFacts& facts = effects[i++];
        switch (effect.Effect)
        {
            case SPELL_EFFECT_SCHOOL_DAMAGE:
            case SPELL_EFFECT_WEAPON_DAMAGE:
            case SPELL_EFFECT_WEAPON_DAMAGE_NOSCHOOL:
            case SPELL_EFFECT_NORMALIZED_WEAPON_DMG:
            case SPELL_EFFECT_WEAPON_PERCENT_DAMAGE:
                facts.damage = true;
                break;
            default:
                break;
        }
        facts.area = effect.HasRadius() || effect.IsTargetingArea();
        facts.chainTargets = effect.ChainTarget;
    }
    return PetRules::IsAreaDamage(effects);
}

// The pet's autocast rule (CF.307 (1)): off for the disabled list; a taunt while an able tank fights (it pulls the
// enemy off the tank); an area damage while the bot's fight holds a unit under a breakable control (it breaks it);
// another focus spell while the pet's taunt needs the focus (KC.85)
bool ShouldAutocast(SpellInfo const* spellInfo, bool ableTank, bool held, bool focusShort)
{
    PetRules::AutocastFacts facts;
    facts.disabled =
        std::find(disabledPetSpells.begin(), disabledPetSpells.end(), spellInfo->Id) != disabledPetSpells.end();
    facts.taunt = IsTaunt(spellInfo);
    facts.ableTank = ableTank;
    facts.areaDamage = IsAreaDamage(spellInfo);
    facts.held = held;
    facts.costsFocus = spellInfo->PowerType == POWER_FOCUS && spellInfo->ManaCost > 0 && !facts.taunt;
    facts.focusShort = focusShort;
    return PetRules::Autocast(facts);
}

// The pet's taunt is on and its focus short (KC.85); the focus first, so the pet's few spells are read only below it
bool TauntNeedsFocus(Player* bot, bool ableTank)
{
    Pet* pet = bot->GetPet();
    if (ableTank || !pet || !pet->IsAlive() || pet->getPowerType() != POWER_FOCUS ||
        !PetRules::FocusShort(pet->GetPower(POWER_FOCUS)))
        return false;

    for (auto const& [spellId, petSpell] : pet->m_spells)
    {
        if (petSpell.state == PETSPELL_REMOVED)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (spellInfo && spellInfo->IsAutocastable() && IsTaunt(spellInfo))
            return true;
    }

    return false;
}

// The fight's held bit (CF.307 (1)): the attackers value asked as every reader asks it (its scan at most once a
// second), then the bit its scan stored; no fight, nothing held
bool HeldInFight(PlayerbotAI* botAI)
{
    if (!botAI->GetBot()->IsInCombat())
        return false;

    botAI->GetAiObjectContext()->GetValue<GuidVector>("attackers")->Get();
    bool held = false;
    bool freeBit = false;
    AttackersValue::StoredBits(botAI, held, freeBit);
    return held;
}

bool ToggleGuardianAutocast(Unit* guardian, bool ableTank, bool held, bool focusShort)
{
    CharmInfo* charmInfo = guardian->GetCharmInfo();
    if (!charmInfo)
        return false;

    bool toggled = false;
    for (uint8 i = 0; i < MAX_SPELL_CHARM; ++i)
    {
        CharmSpellInfo const* charmSpell = charmInfo->GetCharmSpell(i);
        ActiveStates const state = charmSpell->GetType();
        if (state != ACT_ENABLED && state != ACT_DISABLED)
            continue;

        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(charmSpell->GetAction());
        if (!spellInfo || !spellInfo->IsAutocastable())
            continue;

        bool const shouldApply = ShouldAutocast(spellInfo, ableTank, held, focusShort);
        if (shouldApply == (state == ACT_ENABLED))
            continue;

        // Guardians keep autocast in their charm spell slots, not in Pet::m_autospells.
        charmInfo->ToggleCreatureAutocast(spellInfo, shouldApply);
        charmInfo->SetSpellAutocast(spellInfo, shouldApply);
        toggled = true;
    }

    return toggled;
}

bool TogglePetAutocast(Pet* pet, bool ableTank, bool held, bool focusShort)
{
    // Drop autocast entries for spells the pet no longer knows, such as ranks left from setup at a lower level.
    std::erase_if(pet->m_autospells, [pet](uint32 autospellId) { return !pet->HasSpell(autospellId); });

    bool toggled = false;
    for (PetSpellMap::const_iterator itr = pet->m_spells.begin(); itr != pet->m_spells.end(); ++itr)
    {
        if (itr->second.state == PETSPELL_REMOVED)
            continue;

        uint32 spellId = itr->first;
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo || !spellInfo->IsAutocastable())
            continue;

        bool shouldApply = ShouldAutocast(spellInfo, ableTank, held, focusShort);
        bool isAutoCast =
            std::find(pet->m_autospells.begin(), pet->m_autospells.end(), spellId) != pet->m_autospells.end();
        if (shouldApply != isAutoCast)
        {
            pet->ToggleAutocast(spellInfo, shouldApply);
            // Pet::ToggleAutocast leaves the pet bar slot as is; update it so the resent bar is right.
            if (CharmInfo* charmInfo = pet->GetCharmInfo())
                charmInfo->SetSpellAutocast(spellInfo, shouldApply);
            toggled = true;
        }
    }

    return toggled;
}
}  // namespace

bool TakesPetOrders(Guardian const* pet, Unit const* unit)
{
    return unit == pet ||
           (unit->GetEntry() == pet->GetEntry() && unit->HasUnitTypeMask(UNIT_MASK_CONTROLLABLE_GUARDIAN));
}

uint64 PetAutocastInputs(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    bool const ableTank = botAI->GetAiObjectContext()->GetValue<bool>("able tank")->Get();
    return PetRules::Inputs(bot->GetPetGUID().GetCounter(), ableTank, HeldInFight(botAI),
                            TauntNeedsFocus(bot, ableTank));
}

bool ApplyPetAutocast(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    bool const ableTank = botAI->GetAiObjectContext()->GetValue<bool>("able tank")->Get();
    bool const held = HeldInFight(botAI);
    bool const focusShort = TauntNeedsFocus(bot, ableTank);
    bool toggled = false;
    for (Unit* unit : bot->m_Controlled)
    {
        if (Pet* pet = unit->ToPet())
            toggled |= TogglePetAutocast(pet, ableTank, held, focusShort);
        else if (unit->HasUnitTypeMask(UNIT_MASK_CONTROLLABLE_GUARDIAN))
            toggled |= ToggleGuardianAutocast(unit, ableTank, held, focusShort);
    }

    Value<uint64>* const applied = botAI->GetAiObjectContext()->GetValue<uint64>("pet autocast inputs");
    uint64 const inputs = PetRules::Inputs(bot->GetPetGUID().GetCounter(), ableTank, held, focusShort);
    // The client only redraws the pet bar from SMSG_PET_SPELLS; a charm bar takes precedence, as in Unit::SetMinion.
    if (toggled && PetRules::ResendsBar(applied->Get(), inputs) && !bot->GetCharmGUID())
    {
        if (bot->GetPet())
            bot->PetSpellInitialize();
        else
            bot->CharmSpellInitialize();
    }

    applied->Set(inputs);
    return toggled;
}

bool PetsAction::Execute(Event event)
{
    // Extract the command parameter from the event (e.g., "aggressive", "defensive", "attack", etc.)
    std::string param = event.getParam();
    if (param.empty() && !defaultCmd.empty())
        param = defaultCmd;

    if (param.empty())
    {
        // If no parameter is provided, show usage instructions and return.
        std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "pet_usage_error", "Usage: pet <aggressive|defensive|passive|stance|attack|follow|stay>", {});
        botAI->TellError(text);
        return false;
    }

    Player* bot = botAI->GetBot();

    // Collect all controlled pets and guardians, except totems, into the targets vector.
    std::vector<Creature*> targets;
    Pet* pet = bot->GetPet();
    if (pet)
        targets.push_back(pet);

    for (Unit::ControlSet::const_iterator itr = bot->m_Controlled.begin(); itr != bot->m_Controlled.end(); ++itr)
    {
        Creature* creature = dynamic_cast<Creature*>(*itr);
        if (!creature || (pet && creature == pet) || creature->IsTotem())
            continue;
        targets.push_back(creature);
    }

    // If no pets or guardians are found, notify and return.
    if (targets.empty())
    {
        std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "pet_no_pet_error", "You have no pet or guardian pet.", {});
        botAI->TellError(text);
        return false;
    }

    ReactStates react;
    std::string stanceText;

    // Handle stance commands: aggressive, defensive, or passive.
    if (param == "aggressive")
    {
        react = REACT_AGGRESSIVE;
        stanceText = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "pet_stance_aggressive", "aggressive", {});
    }
    else if (param == "defensive")
    {
        react = REACT_DEFENSIVE;
        stanceText = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "pet_stance_defensive", "defensive", {});
    }
    else if (param == "passive")
    {
        react = REACT_PASSIVE;
        stanceText = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "pet_stance_passive", "passive", {});
    }
    // The "stance" command simply reports the current stance of each pet/guardian.
    else if (param == "stance")
    {
        for (Creature* target : targets)
        {
            std::string type = target->IsPet() ?
                PlayerbotTextMgr::instance().GetBotTextOrDefault("pet_type_pet", "pet", {}) :
                PlayerbotTextMgr::instance().GetBotTextOrDefault("pet_type_guardian", "guardian", {});
            std::string name = target->GetName();
            std::string stance;
            switch (target->GetReactState())
            {
                case REACT_AGGRESSIVE:
                    stance = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                        "pet_stance_aggressive", "aggressive", {});
                    break;
                case REACT_DEFENSIVE:
                    stance = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                        "pet_stance_defensive", "defensive", {});
                    break;
                case REACT_PASSIVE:
                    stance = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                        "pet_stance_passive", "passive", {});
                    break;
                default:
                    stance = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                        "pet_stance_unknown", "unknown", {});
                    break;
            }
            std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "pet_stance_report", "Current stance of %type \"%name\": %stance.",
                {{"%type", type}, {"%name", name}, {"%stance", stance}});
            botAI->TellMaster(text);
        }
        return true;
    }
    // The "attack" command forces pets/guardians to attack the master's selected target.
    else if (param == "attack")
    {
        // Try to get the master's selected target.
        Player* master = botAI->GetMaster();
        Unit* targetUnit = nullptr;

        if (master)
        {
            ObjectGuid masterTargetGuid = master->GetTarget();
            if (!masterTargetGuid.IsEmpty())
                targetUnit = botAI->GetUnit(masterTargetGuid);
        }

        // If no valid target is selected, show an error and return.
        if (!targetUnit)
        {
            std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "pet_no_target_error", "No valid target selected by master.", {});
            botAI->TellError(text);
            return false;
        }
        if (!targetUnit->IsAlive())
        {
            std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "pet_target_dead_error", "Target is not alive.", {});
            botAI->TellError(text);
            return false;
        }
        if (!bot->IsValidAttackTarget(targetUnit))
        {
            std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "pet_invalid_target_error", "Target is not a valid attack target for the bot.", {});
            botAI->TellError(text);
            return false;
        }
        if (sPlayerbotAIConfig.IsPvpProhibited(bot->GetZoneId(), bot->GetAreaId()) &&
            (targetUnit->IsPlayer() || targetUnit->IsPet()) && (!bot->duel || bot->duel->Opponent != targetUnit))
        {
            std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "pet_pvp_prohibited_error", "I cannot command my pet to attack players in PvP prohibited areas.", {});
            botAI->TellError(text);
            return false;
        }

        bool didAttack = false;
        // For each controlled pet/guardian, command them to attack the selected target.
        for (Creature* petCreature : targets)
        {
            CharmInfo* charmInfo = petCreature->GetCharmInfo();
            if (!charmInfo)
                continue;

            petCreature->ClearUnitState(UNIT_STATE_FOLLOW);
            // Only command attack if not already attacking the target, or if not currently under command attack.
            if (petCreature->GetVictim() != targetUnit ||
                (petCreature->GetVictim() == targetUnit && !charmInfo->IsCommandAttack()))
            {
                if (petCreature->GetVictim())
                    petCreature->AttackStop();

                if (!petCreature->IsPlayer() && petCreature->ToCreature()->IsAIEnabled)
                {
                    // For AI-enabled creatures (NPC pets/guardians): issue attack command and set flags.
                    charmInfo->SetIsCommandAttack(true);
                    charmInfo->SetIsAtStay(false);
                    charmInfo->SetIsFollowing(false);
                    charmInfo->SetIsCommandFollow(false);
                    charmInfo->SetIsReturning(false);

                    petCreature->ToCreature()->AI()->AttackStart(targetUnit);

                    didAttack = true;
                }
                else  // For charmed player pets/guardians
                {
                    if (petCreature->GetVictim() && petCreature->GetVictim() != targetUnit)
                        petCreature->AttackStop();

                    charmInfo->SetIsCommandAttack(true);
                    charmInfo->SetIsAtStay(false);
                    charmInfo->SetIsFollowing(false);
                    charmInfo->SetIsCommandFollow(false);
                    charmInfo->SetIsReturning(false);

                    petCreature->Attack(targetUnit, true);
                    didAttack = true;
                }
            }
        }
        // Inform the master if the command succeeded or failed.
        if (didAttack && sPlayerbotAIConfig.PetChatCommandDebug == 1)
        {
            std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "pet_attack_success", "Pet commanded to attack your target.", {});
            botAI->TellMaster(text);
        }
        else if (!didAttack)
        {
            std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "pet_attack_failed", "Pet did not attack. (Already attacking or unable to attack target)", {});
            botAI->TellError(text);
        }
        return didAttack;
    }
    // The "follow" command makes all pets/guardians follow the bot.
    else if (param == "follow")
    {
        botAI->PetFollow();
        if (sPlayerbotAIConfig.PetChatCommandDebug == 1)
        {
            std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "pet_follow_success", "Pet commanded to follow.", {});
            botAI->TellMaster(text);
        }
        return true;
    }
    // The "stay" command causes all pets/guardians to stop and stay in place.
    else if (param == "stay")
    {
        for (Creature* target : targets)
        {
            // If not already in controlled motion, stop movement and set to idle.
            bool controlledMotion =
                target->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_CONTROLLED) != NULL_MOTION_TYPE;
            if (!controlledMotion)
            {
                target->StopMovingOnCurrentPos();
                target->GetMotionMaster()->Clear(false);
                target->GetMotionMaster()->MoveIdle();
            }

            if (CharmInfo* charmInfo = target->GetCharmInfo())
            {
                // Set charm/pet state flags for "stay".
                charmInfo->SetCommandState(COMMAND_STAY);
                charmInfo->SetIsCommandAttack(false);
                charmInfo->SetIsCommandFollow(false);
                charmInfo->SetIsFollowing(false);
                charmInfo->SetIsReturning(false);
                charmInfo->SetIsAtStay(!controlledMotion);
                charmInfo->SaveStayPosition(controlledMotion);
                if (target->ToPet())
                    target->ToPet()->ClearCastWhenWillAvailable();

                charmInfo->SetForcedSpell(0);
                charmInfo->SetForcedTargetGUID();
            }
        }
        if (sPlayerbotAIConfig.PetChatCommandDebug == 1)
        {
            std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "pet_stay_success", "Pet commanded to stay.", {});
            botAI->TellMaster(text);
        }
        return true;
    }
    // Unknown command: show usage instructions and return.
    else
    {
        std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "pet_unknown_command_error",
            "Unknown pet command: %param. "
            "Use: pet <aggressive|defensive|passive|stance|attack|follow|stay>",
            {{"%param", param}});
        botAI->TellError(text);
        return false;
    }

    // For stance commands, apply the chosen stance to all targets.
    for (Creature* target : targets)
    {
        target->SetReactState(react);
        CharmInfo* charmInfo = target->GetCharmInfo();
        if (charmInfo)
            charmInfo->SetPlayerReactState(react);
    }

    // Inform the master of the new stance if debug is enabled.
    if (sPlayerbotAIConfig.PetChatCommandDebug == 1)
    {
        std::string text = PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "pet_stance_set_success", "Pet stance set to %stance.",
            {{"%stance", stanceText}});
        botAI->TellMaster(text);
    }

    return true;
}

ReactStates DefaultPetReact(std::string* text)
{
    ReactStates react = REACT_DEFENSIVE;
    char const* name = "defensive (from config, fallback)";
    switch (sPlayerbotAIConfig.DefaultPetStance)
    {
        case 0:
            react = REACT_PASSIVE;
            name = "passive (from config)";
            break;
        case 1:
            name = "defensive (from config)";
            break;
        case 2:
            react = REACT_AGGRESSIVE;
            name = "aggressive (from config)";
            break;
        default:
            break;
    }
    if (text)
        *text = name;
    return react;
}

void NoteBotPet(Player* bot, ObjectGuid& petSeen)
{
    ObjectGuid const guid = bot->GetPetGUID();
    if (guid == petSeen)
        return;
    Pet* const pet = bot->GetPet();
    if (guid && !pet)
        return;  // not out yet: noted at the update that finds it
    petSeen = guid;
    if (!pet || pet->GetReactState() != REACT_PASSIVE)
        return;
    ReactStates const react = DefaultPetReact();
    if (react == REACT_PASSIVE || WorldPvp::PetStaysBack(GET_PLAYERBOT_AI(bot), react))
        return;
    pet->SetReactState(react);
    if (CharmInfo* charmInfo = pet->GetCharmInfo())
        charmInfo->SetPlayerReactState(react);
}

bool TogglePetSpellAutoCastAction::Execute(Event /*event*/)
{
    bool const toggled = ApplyPetAutocast(botAI);

    // Debug message if pet spells have been toggled and debug is enabled
    if (toggled && sPlayerbotAIConfig.PetChatCommandDebug == 1)
        botAI->TellMaster("Pet autocast spells have been toggled.");

    return toggled;
}

bool PetAttackAction::Execute(Event /*event*/)
{
    Guardian* pet = bot->GetGuardianPet();
    if (!pet)
        return false;

    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;

    if (!bot->IsValidAttackTarget(target))
        return false;

    // CF.307 (3): no pet is sent with a stale area autocast
    ApplyPetAutocast(botAI);

    // CF.306 (1): the pet bar's Attack, as a player's click (CF.90's path). The core checks pacify, a valid target and
    // CanCreatureAttack, sets the command attack and clears stay, follow and returning; a master's chat order is the
    // same click. It reaches every unit of the pet's kind; one already on the target keeps its swing. Copied first: an
    // attack may change the bot's controlled units
    std::vector<Guardian*> ordered;
    for (Unit* unit : bot->m_Controlled)
        if (TakesPetOrders(pet, unit))
            ordered.push_back(static_cast<Guardian*>(unit));

    bool attacks = false;
    for (Guardian* unit : ordered)
    {
        if (!unit->IsInWorld() || !unit->IsAlive() || !unit->GetCharmInfo() || unit->GetVictim() == target ||
            unit->GetReactState() == REACT_PASSIVE)
            continue;
        bot->GetSession()->HandlePetActionHelper(unit, unit->GetGUID(), COMMAND_ATTACK, ACT_COMMAND, target->GetGUID());
        attacks |= unit->GetVictim() == target;
    }
    if (attacks)
        context->GetValue<PetRules::SentOrder>("pet attack order")
            ->Set({target->GetGUID().GetRawValue(), pet->GetGUID().GetRawValue()});
    return attacks;
}

bool SetPetStanceAction::Execute(Event /*event*/)
{
    // Prepare a list to hold all controlled pet and guardian creatures
    std::vector<Creature*> targets;

    // Add the bot's main pet (if it exists) to the target list
    Pet* pet = bot->GetPet();
    if (pet)
        targets.push_back(pet);

    // Loop through all units controlled by the bot (could be pets, guardians, etc.)
    for (Unit::ControlSet::const_iterator itr = bot->m_Controlled.begin(); itr != bot->m_Controlled.end(); ++itr)
    {
        // Only add creatures (skip players, vehicles, etc.), and avoid adding the main pet twice
        Creature* creature = dynamic_cast<Creature*>(*itr);
        if (!creature || (pet && creature == pet))
            continue;
        targets.push_back(creature);
    }

    // If there are no controlled pets or guardians, notify the player and exit
    if (targets.empty())
    {
        botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault(
            "pet_no_pet_error", "You have no pet or guardian pet.", {}));
        return false;
    }

    // The default pet stance from the configuration
    std::string stanceText;
    ReactStates react = DefaultPetReact(&stanceText);
    // A bot that left its fight in the open world keeps its pet passive until the fight is over
    if (WorldPvp::PetStaysBack(botAI, react))
    {
        react = REACT_PASSIVE;
        stanceText = "passive (the bot left its fight)";
    }

    // Apply the stance to all target creatures (pets/guardians)
    for (Creature* target : targets)
    {
        target->SetReactState(react);
        CharmInfo* charmInfo = target->GetCharmInfo();
        // If the creature has a CharmInfo, set the player-visible stance as well
        if (charmInfo)
            charmInfo->SetPlayerReactState(react);
    }

    // If debug is enabled in config, inform the master of the new stance
    if (sPlayerbotAIConfig.PetChatCommandDebug == 1)
        botAI->TellMaster("Pet stance set to " + stanceText + " (applied to all pets/guardians).");

    return true;
}
