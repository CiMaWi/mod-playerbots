/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RacialsStrategy.h"

#include "Playerbots.h"

namespace
{
constexpr uint32 SPELL_ARCANE_TORRENT_ENERGY = 25046;
constexpr uint32 SPELL_ARCANE_TORRENT_MANA = 28730;
constexpr uint32 SPELL_WAR_STOMP = 20549;
constexpr uint32 SPELL_STONEFORM = 20594;
}  // namespace

RacialsStrategy::RacialsStrategy(PlayerbotAI* botAI) : Strategy(botAI)
{
    // No custom ActionNodeFactory needed
}

void RacialsStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    Player* bot = botAI->GetBot();

    if (bot->HasSpell(SPELL_ARCANE_TORRENT_MANA))
    {
        triggers.push_back(new TriggerNode("low mana", {NextAction("arcane torrent", ACTION_NORMAL + 5)}));
    }

    if (bot->HasSpell(SPELL_ARCANE_TORRENT_ENERGY))
    {
        triggers.push_back(new TriggerNode("low energy", {NextAction("arcane torrent", ACTION_NORMAL + 5)}));
    }

    if (bot->HasSpell(SPELL_WAR_STOMP))
    {
        triggers.push_back(new TriggerNode("medium aoe", {NextAction("war stomp", ACTION_NORMAL + 5)}));
    }

    if (bot->HasSpell(SPELL_STONEFORM))
    {
        triggers.push_back(new TriggerNode("poison disease bleed", {NextAction("stoneform", ACTION_DISPEL)}));
    }

    // Escape Artist, Every Man for Himself, Will of the Forsaken, Gift of the Naaru and Lifeblood are rows of every
    // class table (RaceRows.h, awareness AS12b, CF.192); so are Blood Fury and Berserking (race::RaceCooldownRows) and
    // the runic Arcane Torrent (the three death knight tables), the big cooldown rule's rows (CF17e, CF.218). What
    // stays here: the mana and energy Arcane Torrent (low mana, low energy), War Stomp (medium aoe) and Stoneform
    // (poison disease bleed). The trinkets are the "item fight" strategy (item use WI15b)
}
