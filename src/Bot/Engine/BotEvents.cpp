/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BotEvents.h"

#include "Awareness.h"
#include "BotSkill.h"
#include "CastWatch.h"
#include "Creature.h"
#include "EnemyHarms.h"
#include "EnemyPicture.h"
#include "FoodActions.h"
#include "GameTime.h"
#include "Group.h"
#include "ItemUse.h"
#include "Live.h"
#include "LoadoutSwap.h"
#include "Log.h"
#include "NewRpgAction.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "ScriptMgr.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SurvivalWatch.h"
#include "ThreatManager.h"
#include "Timer.h"
#include "Unit.h"

// The server's hooks that note events on bots (BotEvents.h). Each runs on the map thread of the unit it is about and
// only sets bits on a bot (PlayerbotAI::Notify, atomic): the bot's own update turns them into a wake. A bot on
// another map (a group member) is only ever noted, never read. Item use and awareness also hear the casts here.
namespace
{
PlayerbotAI* BotOf(Unit const* unit)
{
    Player* const player = unit ? const_cast<Unit*>(unit)->ToPlayer() : nullptr;
    return player ? GET_PLAYERBOT_AI(player) : nullptr;
}

// The player a unit acts for: itself, or the owner of a pet, a totem, a guardian
PlayerbotAI* BotBehind(Unit const* unit)
{
    Player* const player = unit ? unit->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
    return player ? GET_PLAYERBOT_AI(player) : nullptr;
}

// The bots in the group of a player, the player left out, wherever they are
void NotifyGroup(Player const* player, uint32 events)
{
    Group const* const group = player->GetGroup();
    if (!group)
        return;
    for (GroupReference const* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (!member || member == player)
            continue;
        if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(member))
            botAI->Notify(events);
    }
}

// The same, but only those of its map that stand near enough to answer: a raid's others would look for nothing.
// withSelf: the player too
void NotifyGroupNear(Player const* player, WorldObject const* place, uint32 events, bool withSelf)
{
    auto const notify = [&](Player* member)
    {
        PlayerbotAI* const botAI = member && member->IsInMap(place) ? GET_PLAYERBOT_AI(member) : nullptr;
        if (botAI && member->IsWithinDist(place, sPlayerbotAIConfig.SpellDistance * 2))
            botAI->Notify(events);
    };
    if (withSelf)
        notify(const_cast<Player*>(player));
    Group const* const group = player->GetGroup();
    for (GroupReference const* ref = group ? group->GetFirstMember() : nullptr; ref; ref = ref->next())
        if (ref->GetSource() != player)
            notify(ref->GetSource());
}

// The bots a creature fights (its threat list; a pet's or a totem's owner too)
void NotifyThreatened(Unit const* creature, uint32 events)
{
    for (ThreatReference const* ref : creature->GetThreatMgr().GetUnsortedThreatList())
        if (PlayerbotAI* const botAI = BotBehind(ref->GetVictim()))
            botAI->Notify(events);
}

// Another unit's aura came onto a player: the bots of its group near it that can remove it. Bots of its own map only,
// so what they have cast before is read on their own thread
void NotifyDispellers(Player const* player, Aura const* aura)
{
    Group const* const group = player->GetGroup();
    uint32 const type = aura->GetSpellInfo()->Dispel;
    if (!group || type == DISPEL_NONE || type >= 32)
        return;

    // The hook runs at every refresh too, as at the ticks of a spell that puts its aura on again
    if (GameTime::GetGameTime().count() - aura->GetApplyTime() > 1)
        return;

    AuraApplication const* const application = aura->GetApplicationOfTarget(player->GetGUID());
    if (!application || application->IsPositive())
        return;

    for (GroupReference const* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        Player* const member = ref->GetSource();
        if (!member || member == player || !ReachRule::InReach(player, member) || !member->IsInMap(player))
            continue;

        PlayerbotAI* const botAI = GET_PLAYERBOT_AI(member);
        if (botAI && (botAI->GetBotSkill().Reactions().Dispels() & (1u << type)) &&
            member->IsWithinDist(player, sPlayerbotAIConfig.SpellDistance * 2))
            botAI->Notify(BotEvents::AllyAura);
    }
}

// A player was held by an enemy's aura, or came free: the caster and its group near him hear of it (whom to leave
// alone, a control to follow, a step back that gains now)
void NotifyHeld(Player const* player, Aura const* aura)
{
    if (!aura->GetCasterGUID().IsPlayer())
        return;

    SpellInfo const* const info = aura->GetSpellInfo();
    if (!info->HasAura(SPELL_AURA_MOD_STUN) && !info->HasAura(SPELL_AURA_MOD_FEAR) &&
        !info->HasAura(SPELL_AURA_MOD_CONFUSE) && !info->HasAura(SPELL_AURA_MOD_ROOT))
        return;

    Player const* const caster = ObjectAccessor::GetPlayer(*player, aura->GetCasterGUID());
    if (caster && caster->IsHostileTo(player))
        NotifyGroupNear(caster, player, BotEvents::EnemyHeld, true);
}

// A buff came onto a player: the bots that attack it, which may take it away
void NotifyBuff(Player const* player, Aura const* aura)
{
    uint32 const type = aura->GetSpellInfo()->Dispel;
    if ((type != DISPEL_MAGIC && type != DISPEL_ENRAGE) || player->getAttackers().empty() ||
        GameTime::GetGameTime().count() - aura->GetApplyTime() > 1)
        return;

    AuraApplication const* const application = aura->GetApplicationOfTarget(player->GetGUID());
    if (!application || !application->IsPositive())
        return;

    for (Unit const* const attacker : player->getAttackers())
        if (PlayerbotAI* const botAI = BotOf(attacker))
            botAI->Notify(BotEvents::EnemyBuff);
}

// The game lets only one of the two auras stay on a unit: one scroll at a time, one buff of a kind (the stronger)
bool Excludes(SpellInfo const* came, uint32 lostId)
{
    SpellInfo const* const lost = sSpellMgr->GetSpellInfo(lostId);
    if (!came || !lost)
        return false;
    if (came->IsAuraExclusiveBySpecificWith(lost))
        return true;
    SpellGroupStackRule const rule = sSpellMgr->CheckSpellGroupStackRules(came, lost);
    return rule == SPELL_GROUP_STACK_RULE_EXCLUSIVE || rule == SPELL_GROUP_STACK_RULE_EXCLUSIVE_HIGHEST;
}

class BotEventsUnitScript : public UnitScript
{
public:
    BotEventsUnitScript()
        : UnitScript("BotEventsUnitScript", true,
                     {UNITHOOK_ON_DAMAGE, UNITHOOK_ON_AURA_APPLY, UNITHOOK_ON_AURA_REMOVE, UNITHOOK_ON_UNIT_DEATH,
                      UNITHOOK_ON_DAMAGE_TAKEN})
    {
    }

    // Before the damage is taken: the victim's health is the health before it
    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (!victim || !damage)
            return;

        // A rage user's rage comes with its hit
        if (attacker && attacker != victim && attacker->IsPlayer() && attacker->getPowerType() == POWER_RAGE)
            if (PlayerbotAI* const botAI = BotOf(attacker))
                botAI->Notify(BotEvents::Hit);

        Player const* const player = victim->ToPlayer();
        if (!player)
            return;
        bool const crosses = BotEvents::CrossesHealthBand(victim->GetHealth(), damage, victim->GetMaxHealth());
        if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(const_cast<Player*>(player)))
        {
            botAI->Notify(BotEvents::Damage);
            if (crosses)
                botAI->GetBotSkill().Reactions().NoteFall(getMSTime());
        }
        if (player->GetGroup() &&
            (crosses || BotEvents::CrossesHealthLine(victim->GetHealth(), damage, victim->GetMaxHealth())))
            NotifyGroupNear(player, player, BotEvents::AllyHurt, false);
    }

    // The hit as it was dealt, an absorbed one too: the time to live's measured loss (CF.267, VR2)
    void OnDamageTaken(Unit* /*attacker*/, Unit* victim, uint32 damage, uint32 absorbed, SpellSchoolMask schoolMask,
                       DamageEffectType /*damageType*/) override
    {
        if (Player* const player = victim ? victim->ToPlayer() : nullptr)
            Live::NoteDamage(player, damage, absorbed, (schoolMask & SPELL_SCHOOL_MASK_NORMAL) != 0);
        // OnDamage hears only of what is left of a hit
        if (!damage && absorbed)
            if (PlayerbotAI* const botAI = BotOf(victim))
                botAI->Notify(BotEvents::Damage);
    }

    void OnAuraApply(Unit* unit, Aura* aura) override
    {
        if (!unit || !aura || !unit->IsPlayer())
            return;
        if (PlayerbotAI* const botAI = BotOf(unit))
        {
            botAI->Notify(aura->GetCasterGUID() == unit->GetGUID() ? BotEvents::AuraOwn : BotEvents::AuraOn);
            if (botAI->botItems)
                botAI->botItems->buffEnds.Came(
                    aura->GetId(), aura->GetCasterGUID() != unit->GetGUID(), getMSTime(),
                    [aura](uint32 lost) { return Excludes(aura->GetSpellInfo(), lost); },
                    [aura]() -> uint64
                    {
                        Unit* const caster = aura->GetCaster();
                        Player* const owner = caster ? caster->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
                        return owner ? owner->GetGUID().GetRawValue() : 0;
                    });
        }
        EnemyPicture::OnAuraShown(unit->ToPlayer(), aura, false);
        NotifyBuff(unit->ToPlayer(), aura);
        if (aura->GetCasterGUID() != unit->GetGUID())
        {
            NotifyDispellers(unit->ToPlayer(), aura);
            NotifyHeld(unit->ToPlayer(), aura);
            EnemyPicture::OnStun(unit->ToPlayer(), aura);
        }
    }

    void OnAuraRemove(Unit* unit, AuraApplication* aurApp, AuraRemoveMode mode) override
    {
        if (!unit || !aurApp)
            return;
        Player* const player = unit->ToPlayer();
        if (player)
            EnemyPicture::OnAuraShown(player, aurApp->GetBase(), true);
        if (PlayerbotAI* const botAI = BotOf(unit); botAI && botAI->botItems)
            botAI->botItems->buffEnds.Gone(aurApp->GetBase()->GetId(), mode, getMSTime());
        if (mode == AURA_REMOVE_BY_DEATH)
            return;
        if (player)
            if (PlayerbotAI* const botAI = BotOf(unit))
            {
                botAI->Notify(BotEvents::AuraOff);
                botAI->GetBotSkill().NoteAuraEnd(aurApp->GetBase(), mode == AURA_REMOVE_BY_EXPIRE);
                RestToFullAction::NoteCut(botAI, player, aurApp, mode);
                Loadout::OnAuraEnded(player, aurApp->GetBase());  // a context swap waiting for its gear
            }

        // An aura a player had put on another unit: its caster on this map hears of its end
        Aura const* const aura = aurApp->GetBase();
        if (!aura || !aura->GetCasterGUID().IsPlayer() || aura->GetCasterGUID() == unit->GetGUID())
            return;
        if (PlayerbotAI* const botAI = BotOf(ObjectAccessor::GetUnit(*unit, aura->GetCasterGUID())))
            botAI->Notify(BotEvents::AuraGone);
        if (unit->IsPlayer())
            NotifyHeld(unit->ToPlayer(), aura);
    }

    // After the death: the dead unit's threat list is gone, so the killer and its group stand for who fought it (the
    // kill credit's hook in Playerbots.cpp notes the loot's recipients)
    void OnUnitDeath(Unit* unit, Unit* killer) override
    {
        if (!unit)
            return;

        EnemyHarms::OnUnitDeath(unit, killer);
        if (Player const* const player = unit->ToPlayer())
        {
            EnemyPicture::OnDeath(unit->ToPlayer());
            if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(const_cast<Player*>(player)))
            {
                botAI->Notify(BotEvents::Died);
                if (botAI->IsPvpTestCounting())
                    SurvivalWatch::Died(botAI);
            }
            NotifyGroup(player, BotEvents::AllyHurt);
        }

        Player const* const killerPlayer = killer ? killer->GetCharmerOrOwnerPlayerOrPlayerItself() : nullptr;
        if (!killerPlayer || killerPlayer == unit)
            return;
        if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(const_cast<Player*>(killerPlayer)))
            botAI->Notify(BotEvents::Kill);
        NotifyGroup(killerPlayer, BotEvents::Kill);
    }
};

class BotEventsSpellScript : public AllSpellScript
{
public:
    BotEventsSpellScript()
        : AllSpellScript("BotEventsSpellScript",
                         {ALLSPELLHOOK_ON_PREPARE, ALLSPELLHOOK_ON_CAST, ALLSPELLHOOK_ON_CAST_CANCEL})
    {
    }

    // A spell a unit begins of its own will (no triggered one): the bots a creature fights hear of it, and the bot a
    // hostile spell is aimed at; in a match every bot that sees a player's cast bar begin (CastWatch), which no
    // triggered spell has
    void OnSpellPrepare(Spell* spell, Unit* caster, SpellInfo const* /*spellInfo*/) override
    {
        if (!spell || !caster)
            return;

        // An instant spell is over by now
        if (spell->GetCastTime() > 0 && spell->getState() == SPELL_STATE_PREPARING)
            CastWatch::Began(spell, caster);

        if (spell->IsTriggered())
            return;

        // What the answers of the reaction trace led to (SkillStrategy.cpp), on the same clock
        if (caster->IsPlayer())
            LOG_TRACE("playerbots.reaction", "press bot {} spell {} unit {} cast {} now {}",
                      caster->GetGUID().GetCounter(), spell->GetSpellInfo()->Id,
                      spell->m_targets.GetUnitTargetGUID().GetRawValue(), spell->GetCastTime(), getMSTime());

        if (caster->IsCreature() && caster->IsInCombat() && !caster->GetCharmerOrOwnerPlayerOrPlayerItself())
        {
            NotifyThreatened(caster, BotEvents::EnemyCast);
            return;
        }

        Unit* const target = ObjectAccessor::GetUnit(*caster, spell->m_targets.GetUnitTargetGUID());
        if (!target || target == caster || !target->IsPlayer() || !caster->IsHostileTo(target))
            return;
        if (PlayerbotAI* const botAI = BotOf(target))
            botAI->Notify(BotEvents::EnemyCast);
    }

    // Item use, awareness, the enemy picture, the harms and the cast watch hear every cast, item use and the cast watch
    // every cancel, a quest object's use its opening spell (planner-5 PY23); a channel's bar begins with its cast
    void OnSpellCast(Spell* spell, Unit* caster, SpellInfo const* /*spellInfo*/, bool /*skipCheck*/) override
    {
        ItemUse::OnSpellCast(spell, caster);
        NewRpgDoQuestAction::NoteOpened(spell, caster);
        Awareness::OnSpellCast(spell, caster);
        if (spell && caster && spell->getState() == SPELL_STATE_CASTING && spell->GetSpellInfo()->IsChanneled())
            CastWatch::Began(spell, caster);
        EnemyPicture::OnSpellCast(spell, caster);
        EnemyHarms::OnSpellCast(spell, caster);
        if (spell && !spell->IsTriggered())
            if (PlayerbotAI* const botAI = BotOf(caster))
                botAI->GetBotSkill().NoteOwnCast();
    }

    void OnSpellCastCancel(Spell* spell, Unit* caster, SpellInfo const* /*spellInfo*/, bool /*bySelf*/) override
    {
        ItemUse::OnSpellCastCancel(spell, caster);
        if (spell && caster)
            CastWatch::Gone(spell, caster);
    }
};
}  // namespace

void AddBotEventScripts()
{
    new BotEventsUnitScript();
    new BotEventsSpellScript();
}
