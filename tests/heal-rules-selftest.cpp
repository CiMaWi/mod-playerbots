/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the patient (src/Bot/Engine/HealRules.h, combat-foundation CF18a, CF.266 to CF.270): the tiers
// and the bump against an independent oracle, I-D15 as a property over generated member sets (the pick is the least
// member under the order, no member of a more urgent effective tier is passed over, inside one the smaller time to
// live wins, the order is antisymmetric and transitive, the pick does not depend on the members' order), the urgency
// the triggers compare, the yield's can-wait, the stop and its bound (a stopped target is Topped), the time to live
// and the damage window. Exit code 1 on a failed check.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#include "HealRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

using namespace HealRules;

Bars const BARS{};
constexpr std::uint32_t MAX = 1000;
float const NO_LOSS = ItemUse::NO_LOSS_SECONDS;

// A deterministic generator (xorshift), so a failure repeats
struct Gen
{
    std::uint64_t state{0x9E3779B97F4A7C15ull};

    std::uint32_t Next(std::uint32_t bound)
    {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<std::uint32_t>(state % bound);
    }

    bool Chance(std::uint32_t percent) { return Next(100) < percent; }
};

Member Make(std::uint64_t guid, std::uint32_t health, float ttl, bool carrier = false, bool pet = false,
            float distance = 0.0f, std::uint32_t incoming = 0)
{
    Member member;
    member.guid = guid;
    member.health = health;
    member.maxHealth = MAX;
    member.incoming = incoming;
    member.ttl = ttl;
    member.distance = distance;
    member.carrier = carrier;
    member.pet = pet;
    return member;
}

// The oracle, written apart from Classify: -1 no patient, else the effective tier as 0 (Critical) to 4 (Topped)
int OracleEff(Member const& m)
{
    if (!m.health || !m.maxHealth)
        return -1;
    double const p = std::min(100.0, 100.0 * (double(m.health) + double(m.incoming)) / double(m.maxHealth));
    if (p >= 100.0)
        return -1;
    std::array<double, 4> const bars = {BARS.critical, BARS.low, BARS.medium, BARS.almostFull};
    int tier = 0;
    for (double bar : bars)
        if (p >= bar)
            ++tier;
    if (m.pet)
        return p < BARS.medium ? std::min(tier + 1, 4) : -1;
    bool const danger = m.ttl < 6.0f || (m.carrier && p < BARS.medium);
    return danger ? std::max(tier - 1, 0) : tier;
}

int EffOf(Patient const& p) { return static_cast<int>(p.eff); }

void Tiers()
{
    Check(TierOf(24.9f, BARS) == Tier::Critical && TierOf(25.0f, BARS) == Tier::Low, "the Critical bar");
    Check(TierOf(44.9f, BARS) == Tier::Low && TierOf(45.0f, BARS) == Tier::Medium, "the Low bar");
    Check(TierOf(64.9f, BARS) == Tier::Medium && TierOf(65.0f, BARS) == Tier::AlmostFull, "the Medium bar");
    Check(TierOf(84.9f, BARS) == Tier::AlmostFull && TierOf(85.0f, BARS) == Tier::Topped, "the AlmostFull bar");
    Check(PredictedPct(600, 300, 1000) == 90.0f, "predicted health adds the heals under way");
    Check(PredictedPct(600, 900, 1000) == 100.0f, "predicted health is capped at 100");
    Check(!Classify(Make(1, 999, NO_LOSS, false, false, 0.0f, 1), BARS).found, "a member at 100 % predicted is none");
    Check(Classify(Make(1, 999, NO_LOSS), BARS).found, "a member just below 100 % is a patient");
    Check(!Classify(Make(1, 0, NO_LOSS), BARS).found, "a dead member is none");
    Member noMax = Make(1, 500, NO_LOSS);
    noMax.maxHealth = 0;
    Check(!Classify(noMax, BARS).found, "a member without a maximum is none");
    Check(!Classify(Make(1, 650, NO_LOSS, false, true), BARS).found, "a pet at Medium is none");
    Check(EffOf(Classify(Make(1, 640, NO_LOSS, false, true), BARS)) == 3, "a pet below Medium is one tier milder");
    Check(EffOf(Classify(Make(1, 100, 0.5f, false, true), BARS)) == 1, "a pet is never bumped");
    Check(EffOf(Classify(Make(1, 100, 0.5f, true, true), BARS)) == 1, "a pet carrier is never bumped");
}

void Bump()
{
    Check(EffOf(Classify(Make(1, 500, 5.9f), BARS)) == 1, "under 6 s a Medium member is Low");
    Check(EffOf(Classify(Make(1, 500, 6.0f), BARS)) == 2, "at 6 s a Medium member stays Medium");
    Check(EffOf(Classify(Make(1, 900, 1.0f), BARS)) == 3, "under 6 s a Topped member is AlmostFull");
    Check(EffOf(Classify(Make(1, 200, 1.0f), BARS)) == 0, "a Critical member stays Critical");
    Check(EffOf(Classify(Make(1, 500, NO_LOSS, true), BARS)) == 1, "the carrier below Medium is bumped");
    Check(EffOf(Classify(Make(1, 700, NO_LOSS, true), BARS)) == 3, "the carrier at Medium or above is not");
    Check(EffOf(Classify(Make(1, 500, 1.0f, true), BARS)) == 1, "one bump at most");
    Patient const p = Classify(Make(1, 500, 3.0f), BARS);
    Check(p.tier == Tier::Medium && p.predicted == 50.0f && p.ttl == 3.0f, "the facts keep the tier, p and ttl");
}

void Order()
{
    // CF.273's first case: X at 44 % with an enemy on it (under 6 s), Y at 28 % with none: X first
    std::vector<Member> first = {Make(1, 440, 4.0f), Make(2, 280, NO_LOSS)};
    Check(Pick(first, BARS).guid == 1, "a Low member under 6 s goes before a Low member who can live");
    // inside one effective tier the one who dies first, whatever the predicted health
    std::vector<Member> tier = {Make(1, 400, 100.0f), Make(2, 500, 3.0f)};
    Check(Pick(tier, BARS).guid == 2, "inside a tier the smaller time to live wins over the lower health");
    std::vector<Member> urgent = {Make(1, 400, 10.0f), Make(2, 200, NO_LOSS)};
    Check(Pick(urgent, BARS).guid == 2, "a Critical member goes before a Low one who dies sooner");
    std::vector<Member> bumped = {Make(1, 300, 2.0f), Make(2, 200, NO_LOSS)};
    Check(Pick(bumped, BARS).guid == 1, "a Low member under 6 s is Critical: the one who dies first");
    std::vector<Member> health = {Make(1, 500, NO_LOSS), Make(2, 460, NO_LOSS)};
    Check(Pick(health, BARS).guid == 2, "equal ttl: the lower predicted health");
    std::vector<Member> near = {Make(1, 500, NO_LOSS, false, false, 30.0f), Make(2, 500, NO_LOSS, false, false, 5.0f)};
    Check(Pick(near, BARS).guid == 2, "equal ttl and health: the nearer");
    std::vector<Member> guid = {Make(7, 500, NO_LOSS), Make(3, 500, NO_LOSS)};
    Check(Pick(guid, BARS).guid == 3, "all equal: the smaller guid");
    std::vector<Member> seen = {Make(1, 400, NO_LOSS, false, false, 0.0f, 300), Make(2, 600, NO_LOSS)};
    Check(Pick(seen, BARS).guid == 2, "a member covered by a heal under way waits");
    std::vector<Member> none = {Make(1, 1000, NO_LOSS), Make(2, 900, NO_LOSS, false, false, 0.0f, 200)};
    Check(!Pick(none, BARS).found, "no patient: none found");
    Check(!Pick(std::span<Member const>(), BARS).found, "no member: none found");
}

std::uint32_t const HEALTHS[] = {1,   120, 249, 250, 251, 300, 449, 450, 451, 500,
                                 649, 650, 651, 800, 849, 850, 851, 900, 999, 1000};
float const TTLS[] = {0.5f, 3.0f, 5.99f, 6.0f, 6.01f, 10.0f, 30.0f, NO_LOSS};
float const DISTANCES[] = {0.0f, 5.0f, 5.0f, 30.0f};
std::uint32_t const INCOMING[] = {0, 0, 0, 100, 250, 600};

Member Random(Gen& gen, std::uint64_t guid)
{
    return Make(guid, HEALTHS[gen.Next(std::size(HEALTHS))], TTLS[gen.Next(std::size(TTLS))], gen.Chance(10),
                gen.Chance(15), DISTANCES[gen.Next(std::size(DISTANCES))], INCOMING[gen.Next(std::size(INCOMING))]);
}

// I-D15 over generated member sets
void Property()
{
    Gen gen;
    int wrongEff = 0;
    int wrongPick = 0;
    int passedOver = 0;
    int longerLives = 0;
    int notLeast = 0;
    int permuted = 0;
    int antisymmetric = 0;
    int transitive = 0;
    for (int round = 0; round < 20000; ++round)
    {
        std::size_t const count = 1 + gen.Next(8);
        std::vector<Member> members;
        for (std::size_t i = 0; i < count; ++i)
            members.push_back(Random(gen, 1 + gen.Next(1000) * 8 + i));  // unique guids, in no fixed order

        std::vector<Patient> patients;
        int bestEff = 5;
        for (Member const& m : members)
        {
            Patient const p = Classify(m, BARS);
            int const oracle = OracleEff(m);
            if (p.found != (oracle >= 0) || (p.found && EffOf(p) != oracle))
                ++wrongEff;
            if (oracle >= 0)
                bestEff = std::min(bestEff, oracle);
            if (p.found)
                patients.push_back(p);
        }

        Patient const pick = Pick(members, BARS);
        if (pick.found != (bestEff < 5))
            ++wrongPick;
        if (pick.found)
        {
            float bestTtl = NO_LOSS + 1.0f;
            for (Member const& m : members)
                if (OracleEff(m) == bestEff)
                    bestTtl = std::min(bestTtl, std::isnan(m.ttl) ? NO_LOSS : m.ttl);
            if (EffOf(pick) != bestEff)
                ++passedOver;
            else if (pick.ttl != bestTtl)
                ++longerLives;
            for (Patient const& q : patients)
                if (Before(q, pick))
                    ++notLeast;
        }

        std::vector<Member> turned(members.rbegin(), members.rend());
        std::rotate(turned.begin(), turned.begin() + gen.Next(static_cast<std::uint32_t>(turned.size())), turned.end());
        Patient const again = Pick(turned, BARS);
        if (again.found != pick.found || again.guid != pick.guid)
            ++permuted;

        for (Patient const& a : patients)
            for (Patient const& b : patients)
            {
                bool const ab = Before(a, b);
                bool const ba = Before(b, a);
                if ((a.guid == b.guid) ? (ab || ba) : (ab == ba))
                    ++antisymmetric;
                if (ab)
                    for (Patient const& c : patients)
                        if (Before(b, c) && !Before(a, c))
                            ++transitive;
            }
    }
    Check(!wrongEff, "the effective tier agrees with the oracle (" + std::to_string(wrongEff) + " wrong)");
    Check(!wrongPick, "a pick exactly when a member is a patient (" + std::to_string(wrongPick) + " wrong)");
    Check(!passedOver, "I-D15: no member passed over for a less urgent tier (" + std::to_string(passedOver) + ")");
    Check(!longerLives, "I-D15: inside a tier the one who dies first (" + std::to_string(longerLives) + ")");
    Check(!notLeast, "the pick is the least under the order (" + std::to_string(notLeast) + ")");
    Check(!permuted, "the pick does not depend on the members' order (" + std::to_string(permuted) + ")");
    Check(!antisymmetric, "the order is total and antisymmetric (" + std::to_string(antisymmetric) + ")");
    Check(!transitive, "the order is transitive (" + std::to_string(transitive) + ")");
}

// For every p and bump, `urgency < bar` holds for exactly the bars above the effective tier
void Urgencies()
{
    std::array<float, 4> const bars = {BARS.critical, BARS.low, BARS.medium, BARS.almostFull};
    int wrong = 0;
    int checked = 0;
    for (std::uint32_t health = 1; health < MAX; ++health)
        for (float ttl : {1.0f, NO_LOSS})
            for (bool carrier : {false, true})
                for (bool pet : {false, true})
                {
                    Member const m = Make(1, health, ttl, carrier, pet);
                    Patient const p = Classify(m, BARS);
                    if (!p.found)
                        continue;
                    int const eff = OracleEff(m);
                    for (int k = 0; k < 4; ++k)
                    {
                        ++checked;
                        if ((p.urgency < bars[k]) != (k >= eff))
                            ++wrong;
                    }
                }
    Check(checked > 10000 && !wrong, "urgency fires exactly the bars above the effective tier (" +
                                         std::to_string(wrong) + " of " + std::to_string(checked) + " wrong)");
    Check(Classify(Make(1, 700, 1.0f), BARS).urgency == 64.0f, "a bumped AlmostFull member reads as Medium");
    Check(Classify(Make(1, 300, NO_LOSS, false, true), BARS).urgency == 45.0f, "a Low pet reads as Medium");
    Check(Patient{}.urgency >= 100.0f, "no patient: no trigger");
}

void Wait()
{
    Check(CanWait(Classify(Make(1, 500, NO_LOSS), BARS)), "a Medium patient can wait");
    Check(CanWait(Classify(Make(1, 800, NO_LOSS), BARS)), "an AlmostFull patient can wait");
    Check(!CanWait(Classify(Make(1, 500, 3.0f), BARS)), "a Medium patient under 6 s cannot wait");
    Check(!CanWait(Classify(Make(1, 500, NO_LOSS, true), BARS)), "the carrier below Medium cannot wait");
    Check(!CanWait(Classify(Make(1, 400, NO_LOSS), BARS)), "a Low patient cannot wait");
    Check(CanWait(Classify(Make(1, 300, NO_LOSS, false, true), BARS)), "a Low pet can wait");
    Check(CanWait(Patient{}), "no patient: the heal can wait");
}

StopInput Stop(std::uint32_t health, std::uint32_t maxHealth, std::uint32_t others, std::uint32_t own, float ttl,
               bool carrier = false, bool channel = false)
{
    StopInput in;
    in.health = health;
    in.maxHealth = maxHealth;
    in.othersIncoming = others;
    in.ownAmount = own;
    in.ttl = ttl;
    in.carrier = carrier;
    in.channel = channel;
    return in;
}

void Stops()
{
    Check(!StopHeal(Stop(9000, 10000, 0, 4000, NO_LOSS), BARS), "a need of exactly a quarter is no stop");
    Check(StopHeal(Stop(9000, 10000, 0, 4001, NO_LOSS), BARS), "a need below a quarter stops");
    Check(StopHeal(Stop(8000, 10000, 1000, 4001, NO_LOSS), BARS), "the others' heals lower the need");
    Check(!StopHeal(Stop(9000, 10000, 0, 4001, 5.9f), BARS), "no stop under 6 s");
    Check(StopHeal(Stop(9000, 10000, 0, 4001, 6.0f), BARS), "a stop at 6 s");
    Check(StopHeal(Stop(500, 1000, 0, 3000, NO_LOSS), BARS), "a big heal on a member who can live stops");
    Check(!StopHeal(Stop(500, 1000, 0, 3000, NO_LOSS, true), BARS), "no stop at the carrier below Medium");
    Check(StopHeal(Stop(10000, 10000, 0, 1000, 0.5f, true), BARS), "a full target always stops");
    Check(StopHeal(Stop(6000, 10000, 5000, 1000, 0.5f), BARS), "a target the others fill always stops");
    Check(!StopHeal(Stop(10000, 10000, 0, 1000, NO_LOSS, false, true), BARS), "a channel is never stopped");
    Check(!StopHeal(Stop(1000, 10000, 0, 100000, NO_LOSS, false, true), BARS), "a channel is never stopped (2)");

    // The bound over generated stops: a heal of at most 60 % of the maximum leaves a stopped target Topped, so no tier
    // row is due again; no stop under 6 s while the target needs something; a target that needs nothing stops
    Gen gen;
    int notTopped = 0;
    int inDanger = 0;
    int needless = 0;
    int stops = 0;
    for (int round = 0; round < 200000; ++round)
    {
        std::uint32_t const maxHealth = 1000 + gen.Next(60000);
        std::uint32_t const health = 1 + gen.Next(maxHealth);
        std::uint32_t const others = gen.Chance(50) ? 0 : gen.Next(maxHealth);
        std::uint32_t const own = 1 + gen.Next(maxHealth * 6 / 10);
        float const ttl = TTLS[gen.Next(std::size(TTLS))];
        bool const carrier = gen.Chance(20);
        StopInput const in = Stop(health, maxHealth, others, own, ttl, carrier);
        bool const stop = StopHeal(in, BARS);
        std::int64_t const need = std::int64_t(maxHealth) - health - others;
        if (need <= 0)
        {
            if (!stop)
                ++needless;
            continue;
        }
        if (!stop)
            continue;
        ++stops;
        if (ttl < 6.0f)
            ++inDanger;
        Member m;
        m.guid = 1;
        m.health = health;
        m.maxHealth = maxHealth;
        m.incoming = others;
        m.ttl = ttl;
        m.carrier = carrier;
        Patient const p = Classify(m, BARS);
        if (p.found && (p.eff != Tier::Topped || p.urgency < BARS.almostFull))
            ++notTopped;
    }
    Check(stops > 1000, "the generated stops reach the bound (" + std::to_string(stops) + ")");
    Check(!notTopped, "a stopped target is Topped (" + std::to_string(notTopped) + " not)");
    Check(!inDanger, "no stop under 6 s (" + std::to_string(inDanger) + ")");
    Check(!needless, "a target that needs nothing always stops (" + std::to_string(needless) + " not)");
}

void Live()
{
    Check(TimeToLive(1000, 100.0f, 50.0f) == 10.0f, "the measured loss when it is the larger");
    Check(TimeToLive(1000, 10.0f, 200.0f) == 5.0f, "never less than the enemies on the member");
    Check(TimeToLive(1000, 0.0f, 0.0f) == NO_LOSS, "no loss: NO_LOSS_SECONDS");
    Check(TimeToLive(1000, std::numeric_limits<float>::quiet_NaN(), 100.0f) == 10.0f, "a broken measure: expected");
    Check(TimeToLive(1, 0.0000001f, 0.0f) == NO_LOSS, "capped at NO_LOSS_SECONDS");
    Check(AttackerStrength(ItemUse::Rank::Normal, 60, 60) == 1.0f, "a normal enemy of the member's level is 1");
    Check(AttackerStrength(ItemUse::Rank::Elite, 60, 60) == ItemUse::RANK_STRENGTH[1], "an elite by its rank");
    Check(AttackerStrength(ItemUse::Rank::Normal, 61, 60) > 1.0f, "a higher enemy is stronger");
    Check(std::fabs(ExpectedLossPerSecond(1.0f, 4000) - 100.0f) < 0.001f,
          "a normal enemy takes the member in KILLED_SECONDS");
    Check(ExpectedLossPerSecond(-1.0f, 4000) == 0.0f, "no attacker, no loss");

    DamageWindow window;
    Check(window.Sum(0) == 0 && window.Sum(123456) == 0, "an empty window sums 0");
    window.Add(1000, 100);
    window.Add(1500, 50);
    window.Add(4999, 10);
    Check(window.Sum(4999) == 160, "the hits of the last seconds sum");
    Check(window.Sum(5999) == 160, "a hit 4 seconds back still counts");
    Check(window.Sum(6000) == 10, "a hit 5 seconds back no longer counts");
    window.Add(6000, 7);
    Check(window.Sum(6000) == 17, "a bucket is reused for a new second");
    Check(window.PerSecond(6000) == 17.0f / 5.0f, "the loss a second over the window");
    Check(window.Sum(500) == 0, "a clock before the hits counts none");
    Check(window.Sum(60000) == 0, "a long quiet empties the window");
}

// CF.324: the draw, the most urgent member skipped by sight alone, against the seen patient
void Draws()
{
    float const contact = 0.45f;
    Patient const patient = Classify(Make(1, 500, NO_LOSS, false, false, 10.0f), BARS);
    Patient const urgent = Classify(Make(2, 200, NO_LOSS, false, false, 12.0f), BARS);
    Patient const milder = Classify(Make(3, 800, NO_LOSS, false, false, 12.0f), BARS);
    Check(HealRules::Draws(true, urgent, patient, contact), "an unseen member before the patient draws");
    Check(!HealRules::Draws(true, milder, patient, contact), "an unseen member after the patient does not");
    Check(HealRules::Draws(true, milder, Patient{}, contact), "with no patient any unseen member draws");
    Check(!HealRules::Draws(true, Patient{}, patient, contact), "no unseen member, no draw");
    Check(!HealRules::Draws(true, Classify(Make(4, 100, NO_LOSS, false, true, 12.0f), BARS), patient, contact),
          "a pet or charmed unit never draws");
    Check(!HealRules::Draws(true, Classify(Make(5, 200, NO_LOSS, false, false, contact), BARS), patient, contact),
          "a member at contact does not draw");
    Check(
        HealRules::Draws(true, Classify(Make(6, 200, NO_LOSS, false, false, contact + 0.01f), BARS), patient, contact),
        "a member just beyond contact draws");
    Check(!HealRules::Draws(true, Classify(Make(7, 500, NO_LOSS, false, false, 12.0f), BARS), patient, contact),
          "an equal member farther than the patient comes after it");
    // KC32: out of a fight no heal reach walks
    Check(!HealRules::Draws(false, urgent, patient, contact), "out of a fight an unseen member does not draw");
    Check(!HealRules::Draws(false, urgent, Patient{}, contact), "nor with no patient");
}

// The pick's pass over the members it skipped by sight alone (PartyMemberToHeal::Calculate)
Patient Unseen(std::vector<Patient> const& skipped, float contact)
{
    Patient kept;
    for (Patient const& patient : skipped)
        if (KeepsUnseen(patient, kept, contact))
            kept = patient;
    return kept;
}

// KC32: a pet, a charmed unit or a member at contact, which may not draw, hides no less urgent member who may
void Hidden()
{
    float const contact = 0.45f;
    Patient const pet = Classify(Make(1, 100, NO_LOSS, false, true, 12.0f), BARS);
    Patient const touched = Classify(Make(2, 100, NO_LOSS, false, false, contact), BARS);
    Patient const player = Classify(Make(3, 600, NO_LOSS, false, false, 12.0f), BARS);
    Check(pet.found && Before(pet, player) && Before(touched, player), "the pet and the member at contact come first");
    for (auto const& skipped : {std::vector<Patient>{pet, player}, std::vector<Patient>{player, pet}})
        Check(HealRules::Draws(true, Unseen(skipped, contact), Patient{}, contact) &&
                  Unseen(skipped, contact).guid == player.guid,
              "an urgent unseen pet does not hide a less urgent unseen player");
    for (auto const& skipped : {std::vector<Patient>{touched, player}, std::vector<Patient>{player, touched}})
        Check(Unseen(skipped, contact).guid == player.guid, "nor does an unseen member at contact");
    Check(!Unseen({pet, touched}, contact).found, "with nobody who may draw none is kept");

    // over generated sets: the draw is the least of those that may draw, when he comes before the patient
    Gen gen;
    bool same = true;
    int draws = 0;
    int hidden = 0;
    for (int round = 0; round < 20000; ++round)
    {
        std::vector<Patient> skipped;
        std::uint32_t const count = 1 + gen.Next(5);
        for (std::uint32_t i = 0; i < count; ++i)
        {
            Patient const patient =
                Classify(Make(10 + i, 1 + gen.Next(MAX), static_cast<float>(gen.Next(30)), false, gen.Chance(40),
                              gen.Chance(20) ? 0.0f : 1.0f + static_cast<float>(gen.Next(30))),
                         BARS);
            if (patient.found)
                skipped.push_back(patient);
        }
        Patient const seen =
            gen.Chance(30)
                ? Patient{}
                : Classify(Make(99, 1 + gen.Next(MAX), static_cast<float>(gen.Next(30)), false, false, 5.0f), BARS);
        std::vector<Patient> sorted = skipped;
        std::sort(sorted.begin(), sorted.end(), Before);
        auto const first = std::find_if(sorted.begin(), sorted.end(),
                                        [&](Patient const& p) { return !p.pet && p.distance > contact; });
        bool const expected = first != sorted.end() && (!seen.found || Before(*first, seen));
        Patient const kept = Unseen(skipped, contact);
        bool const drawn = HealRules::Draws(true, kept, seen, contact);
        same = same && drawn == expected && (!drawn || kept.guid == first->guid);
        draws += drawn;
        hidden += drawn && first != sorted.begin();
    }
    Check(same, "the draw is the most urgent unseen member who may draw, in every set");
    Check(draws > 1000 && hidden > 1000, "the sets hold draws, and draws behind a more urgent pet or touched member");
}

// KC32: a heal reach held back by its own running walk is no failed reach
void Walks()
{
    Check(ReachWalks(true, 5000, 5000, true), "its own last move runs: it walks");
    Check(!ReachWalks(true, 5000, 5000, false), "its own last move ended and the bot stands: refused");
    Check(!ReachWalks(true, 5000, 6000, true), "another action's move holds it back: refused");
    Check(!ReachWalks(true, 0, 0, true), "it never ordered a move: refused");
    Check(!ReachWalks(false, 5000, 5000, true), "refused for another cause while it moves: refused");
}
}  // namespace

int main()
{
    Tiers();
    Bump();
    Order();
    Property();
    Urgencies();
    Wait();
    Stops();
    Live();
    Draws();
    Hidden();
    Walks();
    std::cout << "heal-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
