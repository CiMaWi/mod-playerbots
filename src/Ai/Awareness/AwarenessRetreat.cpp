/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AwarenessRetreat.h"

#include <unordered_map>

#include "AiObjectContext.h"
#include "Awareness.h"
#include "FlightGateRules.h"
#include "GenericSpellActions.h"
#include "ItemUsable.h"
#include "LastMovementValue.h"
#include "MovementActions.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "SpecTableStrategy.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "TestConstraints.h"

namespace
{
// The engine's walk (AW.47): MoveTo is a MovementAction member
class FleeWalkAction : public MovementAction
{
public:
    explicit FleeWalkAction(PlayerbotAI* botAI) : MovementAction(botAI, "retreat walk") {}

    // The last move's memory would refuse the same point for seconds, so a walk that stopped short (a root, a stun)
    // could not be ordered again
    bool Walk(uint32 mapId, float x, float y, float z)
    {
        LastMovement& last = *context->GetValue<LastMovement&>("last movement");
        last.clear();
        return MoveTo(mapId, x, y, z, false, false, false, false, MovementPriority::MOVEMENT_FORCED);
    }
};
}  // namespace

bool Awareness::FleeWalk(PlayerbotAI* botAI, std::uint32_t mapId, float x, float y, float z)
{
    return FleeWalkAction(botAI).Walk(mapId, x, y, z);
}

void AwarenessRetreatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("fight lost", {NextAction("retreat", ACTION_EMERGENCY + 2.0f)}));
}

void AwarenessRetreatStrategy::InitMultipliers(std::vector<Multiplier*>& multipliers)
{
    multipliers.push_back(new AwarenessRetreatMultiplier(botAI));
}

bool Awareness::LeaveWaits(PlayerbotAI* botAI)
{
    AwarenessRules::FightAnswer const* answer = Awareness::FightJudgement(botAI);
    return answer && answer->verdict == AwarenessRules::FightVerdict::Leave && !Awareness::Fleeing(botAI) &&
           TestConstraints::Retreats(botAI->testConstraints) && !botAI->HasGameClientMaster() &&
           botAI->GetBot()->IsAlive();
}

bool FightLostTrigger::IsActive() { return Awareness::LeaveWaits(botAI); }

bool AwarenessRetreatAction::Execute([[maybe_unused]] Event event) { return Awareness::TakeFlight(botAI); }

struct AwarenessRetreatMultiplier::Lookup
{
    struct Rows
    {
        std::vector<AwarenessRules::FlightGateRow> rows;
        bool heals = false;   // a heal row: its pass reads the action's target
        bool onFoot = false;  // AS.48: its spell is not cast mounted, so a mounted flight does not ask it
    };

    spec::Row const* table = nullptr;  // the table built from, and its standing state's version
    uint32 version = 0;
    bool checked = false;  // checked against the bot's table in the flight under way
    std::unordered_map<std::string, Rows> byName;
};

namespace
{
// The one action for every fight item (ItemFightStrategy); the gate reads its offer's need, it has no row
constexpr char const* USE_ITEM_FIGHT = "use item fight";

// A row's spell has a cast time or is channelled, from the spell data in memory (no query)
bool HasCastTime(AiObjectContext* context, Player* bot, Action* action)
{
    CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action);
    if (!cast)
        return false;
    uint32 const spellId = context->GetValue<uint32>("spell id", cast->getSpell())->Get();
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    return info && (info->CalcCastTime(bot) > 0 || info->IsChanneled());
}

// A row's spell is refused to a mounted player (the core's cast check), from the spell data in memory (no query)
bool CastOnFootOnly(AiObjectContext* context, Action* action)
{
    CastSpellAction* const cast = dynamic_cast<CastSpellAction*>(action);
    if (!cast)
        return false;
    uint32 const spellId = context->GetValue<uint32>("spell id", cast->getSpell())->Get();
    SpellInfo const* const info = spellId ? sSpellMgr->GetSpellInfo(spellId) : nullptr;
    return info && !info->IsPassive() && !info->HasAttribute(SPELL_ATTR0_ALLOW_WHILE_MOUNTED);
}

// At a flight's first ask: the bot's table, rebuilt only when it or its standing state changed
void CheckLookup(PlayerbotAI* botAI, AwarenessRetreatMultiplier::Lookup& lookup)
{
    lookup.checked = true;
    SpecTableStrategy* const strategy = SpecTableStrategy::Of(botAI);
    spec::TableView const* const view = strategy ? &strategy->Table() : nullptr;
    spec::Row const* const rows = view ? view->rows : nullptr;
    uint32 const version = strategy ? strategy->StandingVersion() : 0;
    if (rows == lookup.table && version == lookup.version)
        return;

    lookup.table = rows;
    lookup.version = version;
    lookup.byName.clear();
    if (!view)
        return;
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Player* const bot = botAI->GetBot();
    for (size_t i = 0; i < view->count; ++i)
    {
        spec::Row const& row = view->rows[i];
        // A tool cast first before a fight is due before it alone: its row makes the tool no attack in a flight
        if (spec::IsHoldFirst(row))
            continue;
        // keyed by the action's own name, which the gate is asked with: a snare action is named after its target
        // ("hamstring on snare target" for the row "hamstring"), AS12b
        std::string const name(row.action);
        Action* const action = context->GetAction(name);
        AwarenessRetreatMultiplier::Lookup::Rows& entry = lookup.byName[action ? action->getName() : name];
        entry.rows.push_back(
            AwarenessRules::FlightGateRow{row.kind, row.purpose, row.scope, HasCastTime(context, bot, action)});
        entry.heals = entry.heals || row.kind == spec::Kind::Heal;
        entry.onFoot = entry.onFoot || CastOnFootOnly(context, action);
    }
}

// The fight item's offer is a heal, a protection or speed (a healing potion, a healthstone, a speed item)
bool ItemHelpsFlight(PlayerbotAI* botAI)
{
    ItemUse::Offer const& offer = ItemUse::FightOffer(botAI);
    return offer.any && (offer.need == ItemUse::Need::Heal || offer.need == ItemUse::Need::Protect ||
                         offer.need == ItemUse::Need::Speed);
}
}  // namespace

AwarenessRetreatMultiplier::AwarenessRetreatMultiplier(PlayerbotAI* botAI)
    : Multiplier(botAI, "retreat"), lookup(std::make_unique<Lookup>())
{
}

AwarenessRetreatMultiplier::~AwarenessRetreatMultiplier() = default;

float AwarenessRetreatMultiplier::GetValue(Action* action)
{
    if (!Awareness::Fleeing(botAI))
    {
        lookup->checked = false;
        return 1.0f;
    }
    if (!action)
        return 0.0f;
    AwarenessRules::FleeMoments moments = Awareness::Moments(botAI);
    moments.fleeing = true;
    std::string const name = action->getName();
    if (name == USE_ITEM_FIGHT)
        return ItemHelpsFlight(botAI) ? 1.0f : 0.0f;
    if (!lookup->checked)
        CheckLookup(botAI, *lookup);
    auto const found = lookup->byName.find(name);
    if (found == lookup->byName.end())
        return 0.0f;
    // AS.48: a bot that flees mounted rides; its tools wait until it is off the mount (no code dismounts it)
    if (found->second.onFoot && botAI->GetBot()->IsMounted())
        return 0.0f;
    bool const healsBot = found->second.heals && action->GetTarget() == botAI->GetBot();
    return AwarenessRules::FlightNamePasses(moments, found->second.rows, healsBot) ? 1.0f : 0.0f;
}

bool FleeingTrigger::IsActive() { return Awareness::Moments(botAI).fleeing; }

bool FleeingInReachTrigger::IsActive() { return Awareness::Moments(botAI).inReach; }
