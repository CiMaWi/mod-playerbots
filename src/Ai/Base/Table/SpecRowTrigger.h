/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SPECROWTRIGGER_H
#define PLAYERBOTS_SPECROWTRIGGER_H

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "NamedObjectContext.h"
#include "Overlook.h"
#include "ResolveRules.h"
#include "SpecTable.h"
#include "Trigger.h"

class NeedCureTrigger;
class PartyMemberToDispel;
class PartyMemberToHeal;
class SpecTableStrategy;
class Unit;
template <class T>
class Value;

// A kind's rule in batch B (INTERFACE §3): a registered trigger taken from the context by name, or an instance the
// row owns, built with the row's spell or effect; neither for a kind without a rule. The one owner of a kind's "when"
namespace KindRule
{
struct Rule
{
    std::string registered;          // a registered trigger name (also a row's Instead)
    std::unique_ptr<Trigger> owned;  // built with the row's spell or effect
    bool missing = false;            // the kind needs a spell or effect and the row has none: never live
};

// spell: the row's effect, else the spell of its action ("" when the action casts none)
Rule Make(PlayerbotAI* botAI, spec::Row const& row, std::string const& spell, std::string const& cast = {});
// an Aoe row's rule on its own, for a row that asks whether another could be due
std::unique_ptr<Trigger> Area(PlayerbotAI* botAI, std::string const& spell, spec::Centre centre, uint32 count);
}  // namespace KindRule

// "spec row::<strategy>#<index>": one table row of the bot's combat engine (INTERFACE §6). Live in a tick when the row
// stands, its kind's rule (or Instead) holds and every `when` term holds, in that order
class SpecRowTrigger : public Trigger, public Qualified
{
public:
    SpecRowTrigger(PlayerbotAI* botAI) : Trigger(botAI, "spec row") {}

    using Qualified::Qualify;
    void Qualify(std::string const qual) override;
    std::string const& getName() override { return displayName; }
    bool IsActive() override;
    // The row is live in this tick, without counting it for the trace (another row's gate asks it, CF.153). A due row
    // whose consideration the bot overlooks (VS18b) is not: the next row goes
    bool Live();
    // A Form or Renewal row answers as its rule's class, so the force-rebuff cycle sees it
    bool IsBuffTrigger() override { return rule.owned && rule.owned->IsBuffTrigger(); }
    bool IsDebuffTrigger() override { return rule.owned && rule.owned->IsDebuffTrigger(); }

private:
    // Resolves the row when the combat engine was built anew or the table's standing changed; false when the row does
    // not stand in the bot's table
    bool Resolved();
    void Resolve();
    // The row stands, its rule and its terms hold: what a bot that overlooks nothing would see
    bool Due(uint32 now);
    // The bot does not see the row's consideration now (Overlook.h). Told in every check whether the row is due: what
    // newly came up makes the one draw of its kind
    bool Overlooks(bool due);
    bool RuleHolds(uint32 now);
    bool TermHolds(spec::Term const& term, uint32 now);
    // CF.153: a long heal yields while a relieve row of the table is live and the patient can wait; a self-heal also
    // to a stun at the bot's own attacker. A heal of the mildest tier yields to a strike along with the team's hold
    bool HealYields();
    // A relieve row whose pick is a stun at an attacker of the bot
    bool StunsAtBot();
    // CF.278: a Party Dispel row yields while a sibling Party Dispel row of the table is live and its pick ranks
    // strictly before this row's
    bool DispelYields();
    // KC.21 (a): the row is its family's choice (no earlier member eligible) and no other source passes its turn on
    bool FamilyTurn(uint32 now);
    // KC.21 (a): the row as a member another row asks: standing, terms, not blocked, not passed on; one answer per
    // stamp
    bool FamilyEligible(uint32 now);

    std::string strategyName;
    size_t index = 0;
    bool parsed = false;
    std::string displayName = "spec row";

    ResolveRules::Stamp seen;
    SpecTableStrategy* strategy = nullptr;
    spec::Row const* row = nullptr;
    // What the row stands for (OverlookRowRules::OfRow), whether that has newly come up, its spell (it comes up when
    // the spell is ready) and the last answer: due, but overlooked
    Overlook::Kind considers = Overlook::Kind::None;
    Overlook::Occasion occasion;
    Value<uint32>* considersSpell = nullptr;
    Action* rowAction = nullptr;
    bool overlooked = false;

    KindRule::Rule rule;
    spec::Gate gate = spec::Gate::None;
    // A Heal row's yield (CF.153): the table's relieve rows, the heal's spell id and the patient's pick (CF.270)
    std::vector<SpecRowTrigger*> relieveRows;
    Value<uint32>* healSpellId = nullptr;
    PartyMemberToHeal* patient = nullptr;
    // A Party Dispel row's yield (CF.278): its pick and the table's other Party Dispel rows
    PartyMemberToDispel* dispelPick = nullptr;
    std::vector<SpecRowTrigger*> dispelSiblings;
    bool askingSiblings = false;
    Trigger* shared = nullptr;
    // A Dispel row's claim read (CF.290): its rule trigger where that is a cure trigger, asked in every check
    NeedCureTrigger* claimRead = nullptr;
    spec::SharedAnswer* sharedAnswer = nullptr;
    bool ownedAnswer = false;
    // A Renewal row's exclusive family (KC.21, ExclusiveRowRules.h): its earlier members in table order, its size (0:
    // none), the rule's renewal trigger that holds the (b) facts, and the member answer of one time stamp
    std::vector<SpecRowTrigger*> familyBefore;
    size_t familySize = 0;
    Trigger* renewalRule = nullptr;
    uint32 eligibleAt = 0;
    bool eligibleKnown = false;
    bool eligible = false;

    std::array<std::string, spec::MAX_WHEN> termNames;
    std::array<Trigger*, spec::MAX_WHEN> termTriggers{};
    std::array<spec::SharedAnswer*, spec::MAX_WHEN> termAnswers{};
    Value<Unit*>* currentTarget = nullptr;
    Value<uint8>* combo = nullptr;
    Value<uint8>* attackers = nullptr;
    // The cast-at-me atom (KC.25): the row spell's id value and the schools its last read rank stops
    Value<uint32>* castAtMeSpell = nullptr;
    uint32 castAtMeId = 0;
    uint32 castAtMeSchools = 0;
};

// "spec role::<strategy>#<k>": the table's k-th role node (spec::RoleNodes) that an option adds, e.g. the healer's
// reach node of the cat's `offheal` (INTERFACE §6). Due while the option is on the combat engine (asked when the
// engine is rebuilt, which every strategy change does) and the role's own trigger holds
class SpecRoleTrigger : public Trigger, public Qualified
{
public:
    SpecRoleTrigger(PlayerbotAI* botAI) : Trigger(botAI, "spec role") {}

    using Qualified::Qualify;
    void Qualify(std::string const qual) override;
    std::string const& getName() override { return displayName; }
    bool IsActive() override;
    // The node's place among the table's role nodes (spec::RoleNodes)
    size_t Index() const { return index; }

private:
    void Resolve();

    std::string strategyName;
    size_t index = 0;
    bool parsed = false;
    std::string displayName = "spec role";

    uint32 resolvedBuild = 0;
    bool resolvedOnce = false;
    spec::RoleNodeEntry entry;
    bool optionOn = false;
    Trigger* inner = nullptr;
};

#endif
