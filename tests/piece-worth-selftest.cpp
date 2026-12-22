/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of a piece's worth and the gear compare that reads it (item-use WI22a, WI.17,
// src/Mgr/Item/PieceWorthRules.h). The compare is ItemUsageValue::BeatsWornScore restated with the default
// Playerbots.EquipUpgradeThreshold 1.1 as a constant (the real one reads the config). Recorded pieces as numbers:
// enchanted, gemmed with the bonus active or not, empty sockets, a candidate carrying its own enchant. One line per
// decision. Invariants over seeded random pieces: an unadorned piece scores as the template rule did before WI22a; an
// enchant never lowers a gemless piece; an enchant on the worn piece never turns keep into equip; an enchanted worn
// piece never loses to an unadorned candidate of the same template.
// Usage: piece-worth-selftest. Exit code 1 on a failed check.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "PieceWorthRules.h"

using PieceWorth::Parts;
using PieceWorth::Sockets;

namespace
{
constexpr float THRESHOLD = 1.1f;  // Playerbots.EquipUpgradeThreshold's default

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

bool Beats(float score, float worn) { return score > std::max(worn, 0.0f) * THRESHOLD; }

// The template rule before WI22a: stats and bonus, then 3 % per socket on a positive score
float TemplateScore(Sockets const& sockets, Parts const& parts)
{
    float const sum = parts.stats + parts.bonus;
    int n = 0;
    for (bool s : sockets.socket)
        n += s ? 1 : 0;
    return sum > 0.0f ? sum * (1.0f + 0.03f * n) : sum;
}

bool Decide(char const* name, float candidate, float worn, bool wantEquip)
{
    bool const equip = Beats(candidate, worn);
    std::printf("decision %-34s candidate %7.2f worn %7.2f -> %s\n", name, candidate, worn, equip ? "equip" : "keep");
    Check(equip == wantEquip, std::string(name) + (wantEquip ? " should equip" : " should keep"));
    return equip;
}

bool Near(float a, float b) { return std::fabs(a - b) <= 1e-4f * std::max(1.0f, std::fabs(b)); }

std::uint32_t seed = 20261221u;
float Uniform(float lo, float hi)
{
    seed = seed * 1664525u + 1013904223u;
    return lo + (hi - lo) * static_cast<float>(seed >> 8) / static_cast<float>(1u << 24);
}
}  // namespace

int main()
{
    Sockets const none;
    Sockets threeEmpty;
    threeEmpty.socket = {true, true, true};
    Sockets threeFit = threeEmpty;
    threeFit.gem = {true, true, true};
    threeFit.gemsFit = true;
    Sockets threeMismatch = threeFit;
    threeMismatch.gemsFit = false;
    Sockets oneOfThree = threeEmpty;
    oneOfThree.gem = {true, false, false};

    // (a) an unadorned piece scores as the template rule did
    Parts plain;
    plain.stats = 40.0f;
    Check(Near(PieceWorth::ScoreOf(none, plain), 40.0f), "(a) plain piece = template");
    Parts socketed = plain;
    socketed.bonus = 4.0f;
    Check(Near(PieceWorth::ScoreOf(threeEmpty, socketed), TemplateScore(threeEmpty, socketed)),
          "(a) empty sockets keep the bonus and 3 % each");
    std::printf("piece plain %.2f, three empty sockets %.2f\n", PieceWorth::ScoreOf(none, plain),
                PieceWorth::ScoreOf(threeEmpty, socketed));

    // (b) enchanted worn piece, template-better candidate whose gain is below the enchant's: keep
    Parts enchanted = plain;
    enchanted.enchant = 20.0f;
    float const wornReal = PieceWorth::ScoreOf(none, enchanted);
    Parts better;
    better.stats = 52.0f;
    float const candidate = PieceWorth::ScoreOf(none, better);
    Decide("(b) enchanted worn, small upgrade", candidate, wornReal, false);
    Decide("(b) same pair as templates (old rule)", candidate, TemplateScore(none, plain), true);

    // (c) the same candidate over the unenchanted worn piece: equip
    Decide("(c) unenchanted worn, small upgrade", candidate, PieceWorth::ScoreOf(none, plain), true);

    // (d) gems with the bonus active count the bonus; mismatched gems do not
    Parts gemmed = socketed;
    gemmed.gems = {8.0f, 8.0f, 8.0f};
    float const fit = PieceWorth::ScoreOf(threeFit, gemmed);
    float const mismatch = PieceWorth::ScoreOf(threeMismatch, gemmed);
    Check(Near(fit, 40.0f + 24.0f + 4.0f), "(d) fitting gems: stats + gems + bonus, no flat factor");
    Check(Near(mismatch, 40.0f + 24.0f), "(d) mismatched gems: no bonus");
    Parts between;
    between.stats = 72.0f;
    float const betweenScore = PieceWorth::ScoreOf(none, between);
    Decide("(d) candidate between, bonus active", betweenScore, fit, false);
    Decide("(d) candidate between, bonus inactive", betweenScore, mismatch, true);

    // (e) an empty socket keeps the flat 3 %, a filled one does not
    Parts oneGem = socketed;
    oneGem.gems = {8.0f, 0.0f, 0.0f};
    float const partial = PieceWorth::ScoreOf(oneOfThree, oneGem);
    Check(Near(partial, (40.0f + 8.0f) * 1.06f), "(e) one gem of three, mismatched: no bonus, 3 % for two");
    std::printf("piece one gem of three %.2f (empty %.2f, fitting %.2f, mismatched %.2f)\n", partial,
                PieceWorth::ScoreOf(threeEmpty, socketed), fit, mismatch);

    // (f) a candidate carrying its own enchant and gems is valued as it is
    Parts ownEnchant = plain;
    ownEnchant.enchant = 20.0f;
    float const candidateAsItIs = PieceWorth::ScoreOf(none, ownEnchant);
    Check(Near(candidateAsItIs, 60.0f), "(f) candidate with its enchant");
    Decide("(f) enchanted candidate over its plain twin", candidateAsItIs, PieceWorth::ScoreOf(none, plain), true);

    // (g) better than both: equip
    Parts best;
    best.stats = 90.0f;
    Decide("(g) better than the enchanted worn", PieceWorth::ScoreOf(none, best), wornReal, true);
    Decide("(g) better than the gemmed worn", PieceWorth::ScoreOf(none, best), fit, true);

    // (h) invariants over seeded random pieces
    int const rounds = 2000;
    int invariantFails = 0;
    for (int r = 0; r < rounds; ++r)
    {
        Sockets s;
        for (std::size_t i = 0; i < PieceWorth::SOCKETS; ++i)
            s.socket[i] = Uniform(0.0f, 1.0f) < 0.4f;
        Parts p;
        p.stats = Uniform(-5.0f, 200.0f);
        p.bonus = Uniform(-10.0f, 10.0f);
        float const tmpl = TemplateScore(s, p);
        // an unadorned piece = the old template rule
        if (!Near(PieceWorth::ScoreOf(s, p), tmpl))
            ++invariantFails;
        // an enchant >= 0 never lowers a gemless piece
        Parts e = p;
        e.enchant = Uniform(0.0f, 60.0f);
        float const withEnchant = PieceWorth::ScoreOf(s, e);
        if (withEnchant + 1e-4f < tmpl)
            ++invariantFails;
        // an enchant on the worn piece never turns keep into equip of the same candidate
        float const cand = Uniform(-5.0f, 300.0f);
        if (!Beats(cand, tmpl) && Beats(cand, withEnchant))
            ++invariantFails;
        // the enchanted worn piece never loses to an unadorned candidate of the same template
        if (Beats(tmpl, withEnchant))
            ++invariantFails;
    }
    Check(invariantFails == 0, "(h) invariants over " + std::to_string(rounds) + " seeded pieces");
    std::printf("invariants: %d seeded pieces, %d failures\n", rounds, invariantFails);

    std::printf("piece-worth: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
