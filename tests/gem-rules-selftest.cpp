/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the gem rule (item-use WI22c, WI.15, src/Mgr/Item/GemRules.h). (a) Recorded pieces by class and
// role: gem scores from per-spec stat weights, one line per pick. (b) The factory's old pick (ApplyEnchantAndGemsNew
// before WI22c: best gem per socket, x2 for a colour under 2 while a meta is worn, x1.2 on a matching socket, a
// jewelcrafter count local to the pass) restated and compared on the recorded pieces: every difference is listed with
// its reason, and the new pick is never worth less than a valid old one. (c) Edge cases. (d) Invariants over seeded
// random pieces, bodies and gem sets, checked against the core's own tests restated here: a changed socket fits; a
// meta that is on stays on; caps and unique-equipped hold with the worn gems; every changed socket adds value; a bonus
// is taken only when it gains; the pick equals a brute force over every candidate. Exit code 1 on a failed check.
// Usage: gem-rules-selftest [seed] [draws]
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "GemRules.h"

using GemRules::Body;
using GemRules::Condition;
using GemRules::Counts;
using GemRules::Gem;
using GemRules::Gems;
using GemRules::Pick;
using GemRules::Piece;

namespace
{
constexpr std::size_t S = GemRules::SOCKETS;
constexpr std::uint8_t META = 1, RED = 2, YELLOW = 4, BLUE = 8;
constexpr std::uint32_t JC_CATEGORY = 2;  // the jewelcrafter's gems, 3 worn at most
constexpr std::uint32_t JC_MAX = 3;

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

// ---- the core's tests, restated independently of GemRules.h ----

// Player::EnchantmentFitsRequirements on the counts
bool CoreActive(Gem const& gem, Counts const& counts)
{
    if (!gem.conditionId)
        return true;
    bool activate = true;
    for (GemRules::ConditionRow const& row : gem.condition)
    {
        if (!row.colour)
            continue;
        std::uint32_t const cur = counts[row.colour - 1];
        std::uint32_t const cmp = row.compareColour ? counts[row.compareColour - 1] : row.value;
        if (row.comparator == 2)
            activate = activate && cur < cmp;
        else if (row.comparator == 3)
            activate = activate && cur > cmp;
        else if (row.comparator == 5)
            activate = activate && cur >= cmp;
    }
    return activate;
}

Counts CoreCounts(Body const& body, Gems const& gems)
{
    Counts counts = body.counts;
    for (Gem const& g : gems)
        for (std::size_t b = 0; b < 4; ++b)
            if (g.entry && (g.colour & (1u << b)))
                ++counts[b];
    return counts;
}

// WorldSession::HandleSocketOpcode's socket test
bool CoreFits(Piece const& piece, std::size_t i, Gem const& gem)
{
    if (!piece.socket[i] && !piece.prismatic[i])
        return false;
    if (piece.socket[i] == META && gem.colour != META)
        return false;
    if (piece.socket[i] != META && gem.colour == META)
        return false;
    return true;
}

// Why a change of the piece to `after` would break a rule; empty when it keeps them all
std::string Breach(Piece const& piece, Gems const& after, Body const& body)
{
    for (std::size_t i = 0; i < S; ++i)
    {
        if (after[i].entry == piece.gem[i].entry)
            continue;
        Gem const& g = after[i];
        if (!g.entry)
            return "a gem removed";
        if (!CoreFits(piece, i, g))
            return piece.socket[i] == META ? "normal gem in a meta socket" : "socket refuses the gem";
        if (g.unique)
        {
            for (std::uint32_t u : body.uniques)
                if (u == g.entry)
                    return "unique gem worn elsewhere";
            for (std::size_t j = 0; j < S; ++j)
                if (j != i && after[j].entry == g.entry)
                    return "unique gem twice in the piece";
        }
        if (g.limitCategory)
        {
            std::uint32_t n = 0;
            for (GemRules::LimitCount const& l : body.limits)
                if (l.category == g.limitCategory)
                    n += l.count;
            for (Gem const& o : after)
                if (o.entry && o.limitCategory == g.limitCategory)
                    ++n;
            if (n > g.limitMax)
                return "over the jewelcrafter cap with the worn gems";
        }
    }
    Counts const before = CoreCounts(body, piece.gem);
    Counts const now = CoreCounts(body, after);
    for (Gem const& m : body.metas)
        if (CoreActive(m, before) && !CoreActive(m, now))
            return "a worn meta turned off";
    for (std::size_t i = 0; i < S; ++i)
        if (after[i].entry == piece.gem[i].entry && piece.gem[i].entry && CoreActive(piece.gem[i], before) &&
            !CoreActive(piece.gem[i], now))
            return "the piece's meta turned off";
    return "";
}

Gems After(Piece const& piece, std::vector<Gem> const& cands, Pick const& pick)
{
    Gems after = piece.gem;
    for (std::size_t i = 0; i < S; ++i)
        if (pick.choice[i] >= 0)
            after[i] = cands[pick.choice[i]];
    return after;
}

int Changes(Piece const& piece, Gems const& after)
{
    int n = 0;
    for (std::size_t i = 0; i < S; ++i)
        n += after[i].entry != piece.gem[i].entry ? 1 : 0;
    return n;
}

float KeyOf(Piece const& piece, Gems const& after, Body const& body)
{
    return GemRules::ValueOf(piece, after, body) - GemRules::SCORE_EPSILON * static_cast<float>(Changes(piece, after));
}

// Every assignment over every candidate, no shortlist: the best key a valid change reaches (the piece as it is
// otherwise)
Gems BruteForce(Piece const& piece, Body const& body, std::vector<Gem> const& cands)
{
    std::array<std::vector<int>, S> options;
    for (std::size_t i = 0; i < S; ++i)
    {
        options[i].push_back(-1);
        for (int c = 0; c < static_cast<int>(cands.size()); ++c)
            if (CoreFits(piece, i, cands[c]) && cands[c].entry != piece.gem[i].entry)
                options[i].push_back(c);
    }
    Gems best = piece.gem;
    float bestKey = GemRules::ValueOf(piece, piece.gem, body);
    for (int a : options[0])
        for (int b : options[1])
            for (int c : options[2])
            {
                Gems after = piece.gem;
                int const choice[S] = {a, b, c};
                for (std::size_t i = 0; i < S; ++i)
                    if (choice[i] >= 0)
                        after[i] = cands[choice[i]];
                if (!Breach(piece, after, body).empty())
                    continue;
                float const key = KeyOf(piece, after, body);
                if (key > bestKey)
                {
                    bestKey = key;
                    best = after;
                }
            }
    return best;
}

// ---- the factory's old pick, restated (PlayerbotFactory::ApplyEnchantAndGemsNew before WI22c) ----
Gems OldPick(Piece const& piece, Body const& body, std::vector<Gem> const& cands, bool proxy = true)
{
    Gems gems = piece.gem;
    Counts counts = CoreCounts(body, gems);
    int jewelers = 0;
    for (std::size_t i = 0; i < S; ++i)
    {
        std::uint8_t const socketColor = piece.socket[i];
        if (!socketColor && !piece.prismatic[i])
            continue;
        int chosen = -1;
        float bestScore = -1.0f;
        for (int c = 0; c < static_cast<int>(cands.size()); ++c)
        {
            Gem const& g = cands[c];
            bool const jc = g.limitCategory == JC_CATEGORY;
            if (jc && jewelers >= 3)
                continue;
            if ((socketColor & g.colour) == 0 && g.colour == 1)
                continue;
            float score = g.score;
            if (proxy && counts[0] != 0)
                for (std::size_t k = 1; k < 4; ++k)
                    if (counts[k] < 2u && (g.colour & (1u << k)))
                    {
                        score *= 2;
                        break;
                    }
            if (socketColor & g.colour)
                score *= 1.2f;
            if (score > bestScore)
            {
                chosen = c;
                bestScore = score;
            }
        }
        if (chosen < 0)
            continue;
        gems[i] = cands[chosen];
        counts = CoreCounts(body, gems);
        if (cands[chosen].limitCategory == JC_CATEGORY)
            ++jewelers;
    }
    return gems;
}

bool SameGems(Gems const& a, Gems const& b)
{
    for (std::size_t i = 0; i < S; ++i)
        if (a[i].entry != b[i].entry)
            return false;
    return true;
}

// ---- recorded cases: stats, specs, gems ----
enum Stat
{
    STR,
    AGI,
    AP,
    SP,
    HIT,
    CRIT,
    HASTE,
    STA,
    SPI,
    DEF,
    INT,
    MP5,
    STATS
};
using Stats = std::array<float, STATS>;

struct GemDef
{
    char const* name;
    std::uint8_t colour;
    Stats stats;
    std::uint32_t limitCategory;
    bool unique;
    std::uint32_t conditionId;
    Condition condition;
};

Condition Rows(std::vector<GemRules::ConditionRow> const& rows)
{
    Condition c{};
    for (std::size_t i = 0; i < rows.size() && i < c.size(); ++i)
        c[i] = rows[i];
    return c;
}

Stats St(std::map<Stat, float> const& m)
{
    Stats s{};
    for (auto const& [k, v] : m)
        s[k] = v;
    return s;
}

// Meta conditions as test numbers (colours 1 meta .. 4 blue)
Condition const ONE_OF_EACH = Rows({{2, 5, 0, 1}, {3, 5, 0, 1}, {4, 5, 0, 1}});
Condition const TWO_BLUE = Rows({{4, 5, 0, 2}});
Condition const MORE_RED_THAN_BLUE = Rows({{2, 3, 4, 0}});
Condition const TWO_EACH = Rows({{2, 5, 0, 2}, {3, 5, 0, 2}, {4, 5, 0, 2}});

std::vector<GemDef> const GEMS = {
    {"bold str20", RED, St({{STR, 20}}), 0, false, 0, {}},
    {"delicate agi20", RED, St({{AGI, 20}}), 0, false, 0, {}},
    {"runed sp23", RED, St({{SP, 23}}), 0, false, 0, {}},
    {"bright ap40", RED, St({{AP, 40}}), 0, false, 0, {}},
    {"rigid hit20", YELLOW, St({{HIT, 20}}), 0, false, 0, {}},
    {"smooth crit20", YELLOW, St({{CRIT, 20}}), 0, false, 0, {}},
    {"quick haste20", YELLOW, St({{HASTE, 20}}), 0, false, 0, {}},
    {"brilliant int20", YELLOW, St({{INT, 20}}), 0, false, 0, {}},
    {"solid sta30", BLUE, St({{STA, 30}}), 0, false, 0, {}},
    {"sparkling spi20", BLUE, St({{SPI, 20}}), 0, false, 0, {}},
    {"lustrous mp5 8", BLUE, St({{MP5, 8}}), 0, false, 0, {}},
    {"inscribed str10 crit10", RED | YELLOW, St({{STR, 10}, {CRIT, 10}}), 0, false, 0, {}},
    {"glinting agi10 hit10", RED | YELLOW, St({{AGI, 10}, {HIT, 10}}), 0, false, 0, {}},
    {"reckless sp12 haste10", RED | YELLOW, St({{SP, 12}, {HASTE, 10}}), 0, false, 0, {}},
    {"sovereign str10 sta15", RED | BLUE, St({{STR, 10}, {STA, 15}}), 0, false, 0, {}},
    {"shifting agi10 sta15", RED | BLUE, St({{AGI, 10}, {STA, 15}}), 0, false, 0, {}},
    {"purified sp12 spi10", RED | BLUE, St({{SP, 12}, {SPI, 10}}), 0, false, 0, {}},
    {"glowing sp12 sta15", RED | BLUE, St({{SP, 12}, {STA, 15}}), 0, false, 0, {}},
    {"enduring def10 sta15", YELLOW | BLUE, St({{DEF, 10}, {STA, 15}}), 0, false, 0, {}},
    {"vivid hit10 sta15", YELLOW | BLUE, St({{HIT, 10}, {STA, 15}}), 0, false, 0, {}},
    {"dazzling int10 mp5 4", YELLOW | BLUE, St({{INT, 10}, {MP5, 4}}), 0, false, 0, {}},
    {"tear all10", RED | YELLOW | BLUE, St({{STR, 10}, {AGI, 10}, {STA, 10}, {INT, 10}, {SPI, 10}}), 0, true, 0, {}},
    {"jc bold str34", RED, St({{STR, 34}}), JC_CATEGORY, false, 0, {}},
    {"jc delicate agi34", RED, St({{AGI, 34}}), JC_CATEGORY, false, 0, {}},
    {"jc runed sp39", RED, St({{SP, 39}}), JC_CATEGORY, false, 0, {}},
    {"jc solid sta51", BLUE, St({{STA, 51}}), JC_CATEGORY, false, 0, {}},
    {"meta agi21 (1 of each)", META, St({{AGI, 21}, {CRIT, 12}}), 0, false, 101, ONE_OF_EACH},
    {"meta crit33 (2 blue)", META, St({{CRIT, 33}}), 0, false, 102, TWO_BLUE},
    {"meta sta32 (more red than blue)", META, St({{STA, 32}, {DEF, 8}}), 0, false, 103, MORE_RED_THAN_BLUE},
    {"meta sp25 (2 of each)", META, St({{SP, 25}, {INT, 10}}), 0, false, 104, TWO_EACH},
};

struct Spec
{
    char const* name;
    Stats weights;
};

std::vector<Spec> const SPECS = {
    {"warrior arms", St({{STR, 2.2f}, {AGI, 0.8f}, {AP, 1.0f}, {HIT, 1.8f}, {CRIT, 1.6f}, {HASTE, 0.8f}, {STA, 0.1f}})},
    {"warrior prot", St({{STR, 0.8f}, {AGI, 0.6f}, {HIT, 0.5f}, {STA, 1.5f}, {DEF, 1.8f}, {CRIT, 0.2f}})},
    {"hunter", St({{AGI, 2.0f}, {AP, 1.0f}, {HIT, 1.7f}, {CRIT, 1.3f}, {HASTE, 0.9f}, {INT, 0.3f}})},
    {"mage fire", St({{SP, 1.0f}, {HIT, 1.1f}, {CRIT, 0.8f}, {HASTE, 0.9f}, {INT, 0.4f}, {SPI, 0.1f}})},
    {"priest holy", St({{SP, 1.0f}, {CRIT, 0.5f}, {HASTE, 0.7f}, {INT, 0.6f}, {SPI, 0.8f}, {MP5, 1.6f}})},
    {"rogue", St({{AGI, 1.9f}, {AP, 1.0f}, {HIT, 1.8f}, {CRIT, 1.2f}, {HASTE, 1.3f}, {STR, 0.5f}})},
    {"druid feral", St({{AGI, 1.6f}, {STR, 1.4f}, {AP, 0.9f}, {HIT, 1.2f}, {CRIT, 1.0f}, {STA, 0.6f}})},
    {"druid balance", St({{SP, 1.0f}, {HIT, 1.2f}, {CRIT, 0.7f}, {HASTE, 0.8f}, {INT, 0.4f}, {SPI, 0.4f}})},
};

float Weigh(Stats const& w, Stats const& s)
{
    float v = 0.0f;
    for (std::size_t k = 0; k < STATS; ++k)
        v += w[k] * s[k];
    return v;
}

std::vector<Gem> CandidatesFor(Spec const& spec)
{
    std::vector<Gem> out;
    for (std::size_t n = 0; n < GEMS.size(); ++n)
    {
        GemDef const& d = GEMS[n];
        Gem g;
        g.entry = 1000 + static_cast<std::uint32_t>(n);
        g.enchant = 3000 + static_cast<std::uint32_t>(n);
        g.colour = d.colour;
        g.score = Weigh(spec.weights, d.stats);
        g.limitCategory = d.limitCategory;
        g.limitMax = d.limitCategory ? JC_MAX : 0;
        g.unique = d.unique;
        g.conditionId = d.conditionId;
        g.condition = d.condition;
        out.push_back(g);
    }
    return out;
}

char const* NameOf(Gem const& g)
{
    if (!g.entry)
        return "-";
    if (g.entry >= 1000 && g.entry < 1000 + GEMS.size())
        return GEMS[g.entry - 1000].name;
    return "gem";
}

std::string SocketsText(Piece const& p)
{
    std::string s;
    for (std::size_t i = 0; i < S; ++i)
    {
        char c = p.prismatic[i] ? 'P' : '.';
        if (p.socket[i] == META)
            c = 'M';
        else if (p.socket[i] == RED)
            c = 'R';
        else if (p.socket[i] == YELLOW)
            c = 'Y';
        else if (p.socket[i] == BLUE)
            c = 'B';
        s += c;
    }
    return s;
}

std::string GemsText(Gems const& g)
{
    std::string s;
    for (std::size_t i = 0; i < S; ++i)
        if (g[i].entry)
            s += std::string(s.empty() ? "" : " | ") + NameOf(g[i]);
    return s.empty() ? "nothing" : s;
}

struct Recorded
{
    char const* piece;
    std::array<std::uint8_t, S> socket;
    std::array<bool, S> prismatic;
    float stats;
    Stats bonus;
    Counts worn;           // colours on the other pieces
    int wornMeta;          // index into GEMS of a meta worn elsewhere, -1 none
    std::uint32_t wornJc;  // jewelcrafter gems on the other pieces
};

int factorySame = 0;
int factoryDiffer = 0;
std::map<std::string, int> differReasons;

// Why the old pick differs from the new one
std::string ReasonOf(Piece const& piece, Body const& body, std::vector<Gem> const& cands, Gems const& oldGems,
                     Gems const& newGems)
{
    std::string const breach = Breach(piece, oldGems, body);
    if (!breach.empty())
        return breach;
    for (std::size_t i = 0; i < S; ++i)
        if (piece.socket[i] == META && oldGems[i].entry != newGems[i].entry)
            return "the meta's real condition, not the best meta by score";
    if (body.counts[0] && !SameGems(OldPick(piece, body, cands, false), oldGems))
        return "the meta's real condition, not the 2-of-a-colour proxy";
    if (GemRules::ValueOf(piece, newGems, body) > GemRules::ValueOf(piece, oldGems, body))
        return "the socket bonus and meta shares scored as they are, not x1.2";
    return "equal value";
}

void RecordedCase(Spec const& spec, Recorded const& r)
{
    std::vector<Gem> const cands = CandidatesFor(spec);
    Piece piece;
    piece.socket = r.socket;
    piece.prismatic = r.prismatic;
    piece.stats = r.stats;
    piece.bonus = Weigh(spec.weights, r.bonus);
    Body body;
    body.counts = r.worn;
    if (r.wornMeta >= 0)
    {
        Gem const meta = cands[r.wornMeta];
        GemRules::Wear(body, meta);
    }
    for (std::uint32_t n = 0; n < r.wornJc; ++n)
        body.limits.push_back({JC_CATEGORY, 1});

    Pick const pick = GemRules::Choose(piece, body, cands);
    Gems const after = After(piece, cands, pick);
    Gems const oldGems = OldPick(piece, body, cands);
    std::printf("pick %-14s %-10s %s -> %s, gain %.2f\n", spec.name, r.piece, SocketsText(piece).c_str(),
                GemsText(after).c_str(), pick.gain);
    Check(Breach(piece, after, body).empty(), std::string(spec.name) + " " + r.piece + " pick keeps the rules");
    Check(std::fabs(KeyOf(piece, after, body) - KeyOf(piece, BruteForce(piece, body, cands), body)) < 1e-3f,
          std::string(spec.name) + " " + r.piece + " pick is the brute force's");
    if (SameGems(after, oldGems))
    {
        ++factorySame;
        return;
    }
    ++factoryDiffer;
    std::string const reason = ReasonOf(piece, body, cands, oldGems, after);
    ++differReasons[reason];
    std::printf("  factory before: %s (%s)\n", GemsText(oldGems).c_str(), reason.c_str());
    if (Breach(piece, oldGems, body).empty())
        Check(GemRules::ValueOf(piece, after, body) >= GemRules::ValueOf(piece, oldGems, body) - 0.01f,
              std::string(spec.name) + " " + r.piece + " new pick worth at least the old one");
    Check(reason != "equal value", std::string(spec.name) + " " + r.piece + " differs for a named reason");
}

// ---- random draws ----
struct Draw
{
    Piece piece;
    Body body;
    std::vector<Gem> cands;
};

Condition RandomCondition(std::mt19937& rng)
{
    Condition c{};
    int const rows = 1 + static_cast<int>(rng() % 3);
    std::uint8_t const comparators[] = {2, 3, 5, 5};
    for (int i = 0; i < rows; ++i)
    {
        c[i].colour = static_cast<std::uint8_t>(2 + rng() % 3);
        c[i].comparator = comparators[rng() % 4];
        if (rng() % 3 == 0)
            c[i].compareColour = static_cast<std::uint8_t>(2 + rng() % 3);
        else
            c[i].value = rng() % 4;
    }
    return c;
}

Gem RandomGem(std::mt19937& rng, std::uint32_t entry, bool meta)
{
    std::uint8_t const colours[] = {RED, YELLOW, BLUE, RED | YELLOW, RED | BLUE, YELLOW | BLUE, RED | YELLOW | BLUE};
    std::uniform_real_distribution<float> score(-3.0f, 40.0f);
    Gem g;
    g.entry = entry;
    g.enchant = entry + 5000;
    g.score = score(rng);
    if (meta)
    {
        g.colour = META;
        g.conditionId = 100 + rng() % 6;
        std::mt19937 conditionRng(g.conditionId);  // one condition per id, as the DBC has
        g.condition = RandomCondition(conditionRng);
        return g;
    }
    g.colour = colours[rng() % 7];
    if (rng() % 6 == 0)
    {
        g.limitCategory = JC_CATEGORY;
        g.limitMax = JC_MAX;
    }
    g.unique = rng() % 8 == 0;
    return g;
}

Draw RandomDraw(std::mt19937& rng)
{
    Draw d;
    std::uniform_real_distribution<float> stats(-20.0f, 250.0f);
    std::uniform_real_distribution<float> bonus(0.0f, 20.0f);
    std::uint8_t const socketColours[] = {0, RED, YELLOW, BLUE, META};
    bool meta = false;
    for (std::size_t i = 0; i < S; ++i)
    {
        std::uint8_t c = socketColours[rng() % 5];
        if (c == META && meta)
            c = RED;
        meta = meta || c == META;
        d.piece.socket[i] = c;
    }
    for (std::size_t i = 0; i < S; ++i)
        if (!d.piece.socket[i])
        {
            d.piece.prismatic[i] = rng() % 2 == 0;
            break;
        }
    d.piece.stats = stats(rng);
    d.piece.bonus = bonus(rng);

    int const nCands = 3 + static_cast<int>(rng() % 22);
    std::uint32_t entry = 1;
    for (int n = 0; n < nCands; ++n)
        d.cands.push_back(RandomGem(rng, entry++, rng() % 5 == 0));
    // A unique candidate sometimes shares an entry with a worn or held gem
    for (std::size_t i = 0; i < S; ++i)
        if ((d.piece.socket[i] || d.piece.prismatic[i]) && rng() % 2 == 0)
        {
            Gem g =
                rng() % 3 == 0 ? d.cands[rng() % d.cands.size()] : RandomGem(rng, entry++, d.piece.socket[i] == META);
            if (CoreFits(d.piece, i, g) || rng() % 4 == 0)
                d.piece.gem[i] = g;
        }

    for (std::size_t b = 1; b < 4; ++b)
        d.body.counts[b] = rng() % 5;
    for (int m = 0, n = static_cast<int>(rng() % 3); m < n; ++m)
        GemRules::Wear(d.body, RandomGem(rng, entry++, true));
    for (std::uint32_t n = 0, worn = rng() % 4; n < worn; ++n)
        d.body.limits.push_back({JC_CATEGORY, 1});
    for (Gem const& g : d.cands)
        if (g.unique && rng() % 4 == 0)
            d.body.uniques.push_back(g.entry);

    // Every other draw has a stat with a goal over the set (arena ladder VL24)
    if (rng() % 2)
    {
        float const room = static_cast<float>(rng() % 90);
        d.body.goalPoints = static_cast<float>(rng() % 100);
        auto const give = [room](Gem& g)
        {
            if (!g.entry || g.colour == META || g.entry % 3)
                return;
            g.goalPoints = static_cast<float>(5 + g.entry * 7 % 21);
            g.goalWorth = 1.25f;
            g.goalRoom = room;
            g.score += g.goalPoints * g.goalWorth;
        };
        for (Gem& g : d.cands)
            give(g);
        for (Gem& g : d.piece.gem)
            give(g);
    }
    return d;
}

int drawFailures = 0;

void DrawCheck(bool ok, std::uint32_t draw, char const* what)
{
    if (ok)
        return;
    ++drawFailures;
    if (drawFailures <= 10)
        std::printf("FAIL: draw %u: %s\n", draw, what);
}
}  // namespace

int main(int argc, char** argv)
{
    std::uint32_t const seed = argc > 1 ? static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)) : 2212u;
    std::uint32_t const draws = argc > 2 ? static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10)) : 3000u;

    // (a) and (b): recorded pieces by class and role, old factory pick beside the new one
    std::array<bool, S> const noPrism{};
    std::array<bool, S> const prismThird{false, false, true};
    std::vector<Recorded> const pieces = {
        {"chest RYB", {RED, YELLOW, BLUE}, noPrism, 120.0f, St({{STA, 9}}), {0, 2, 1, 1}, -1, 0},
        {"legs RRY", {RED, RED, YELLOW}, noPrism, 140.0f, St({{CRIT, 6}}), {0, 1, 1, 1}, -1, 0},
        {"bracer R", {RED, 0, 0}, noPrism, 50.0f, St({{STA, 3}}), {0, 0, 0, 0}, -1, 0},
        {"belt Y+buckle", {YELLOW, 0, 0}, {false, true, false}, 70.0f, St({{HIT, 4}}), {0, 1, 1, 0}, -1, 0},
        {"head M B", {META, BLUE, 0}, noPrism, 130.0f, St({{STA, 6}}), {0, 2, 1, 1}, -1, 0},
        {"gloves RY", {RED, YELLOW, 0}, noPrism, 80.0f, St({{STR, 4}}), {1, 3, 1, 0}, 26, 0},
        {"shoulder BY", {BLUE, YELLOW, 0}, noPrism, 90.0f, St({{SP, 5}}), {1, 2, 2, 1}, 27, 3},
        {"boots YB+prism", {YELLOW, BLUE, 0}, prismThird, 75.0f, St({{AGI, 4}}), {0, 0, 0, 0}, -1, 1},
    };
    for (Spec const& spec : SPECS)
        for (Recorded const& r : pieces)
            RecordedCase(spec, r);
    std::printf("factory-compare: %d recorded, %d same as the old pick, %d differ\n", factorySame + factoryDiffer,
                factorySame, factoryDiffer);
    for (auto const& [reason, n] : differReasons)
        std::printf("  differ %3d: %s\n", n, reason.c_str());

    // (g) a stat with a goal over the set (arena ladder VL24): the gems fill what the gear lacks and stop there
    for (float const room : {0.0f, 25.0f, 60.0f, 1000.0f})
    {
        Gem plain;
        plain.entry = 1;
        plain.colour = BLUE;
        plain.score = 20.0f;
        Gem goal = plain;
        goal.entry = 2;
        goal.goalPoints = 25.0f;
        goal.goalWorth = 1.25f;
        goal.goalRoom = room;
        goal.score = goal.goalPoints * goal.goalWorth;
        std::vector<GemRules::SetPiece> set(4);
        for (GemRules::SetPiece& at : set)
        {
            at.piece.socket = {BLUE, BLUE, 0};
            at.candidates = {plain, goal};
        }
        auto const nothing = [](std::size_t, GemRules::Pick const&) {};
        GemRules::GemSet(set, [](std::size_t) {}, nothing);
        int taken = 0;
        for (GemRules::SetPiece const& at : set)
            for (Gem const& g : at.piece.gem)
                taken += g.entry == 2;
        // 60: a third gem would add 10 of its 25 points, worth less than the plain one
        int const want = room == 0.0f ? 0 : room == 25.0f ? 1 : room == 60.0f ? 2 : 8;
        Check(taken == want, "goal gems with room " + std::to_string(room) + ": " + std::to_string(taken));
        GemRules::GemSet(
            set, [](std::size_t) {},
            [](std::size_t, GemRules::Pick const& pick) { Check(!pick.Any(), "a set at its goal stays as it is"); });
    }

    // (f) a bare set gemmed as a whole (arena ladder VL21, a granted PvP set): every socket filled, the meta gem on,
    // the caps kept over the set, and a second pass loses nothing
    for (Spec const& spec : SPECS)
    {
        std::vector<Gem> const cands = CandidatesFor(spec);
        std::vector<GemRules::SetPiece> set(pieces.size() + 1);  // the last has no socket, as a cloak
        for (std::size_t p = 0; p < pieces.size(); ++p)
        {
            set[p].piece.socket = pieces[p].socket;
            set[p].piece.prismatic = pieces[p].prismatic;
            set[p].piece.stats = pieces[p].stats;
            set[p].piece.bonus = Weigh(spec.weights, pieces[p].bonus);
        }
        std::vector<std::size_t> order;
        auto const prepare = [&](std::size_t p)
        {
            if (p < pieces.size())
                set[p].candidates = cands;
        };
        auto const apply = [&](std::size_t p, Pick const&) { order.push_back(p); };
        GemRules::GemSet(set, prepare, apply);
        std::string const who = std::string("(f) ") + spec.name + ": ";
        std::size_t const head = 4;
        Check(order.size() >= set.size() && order[set.size() - 1] == head, who + "the head is gemmed last");
        Counts counts{};
        std::map<std::uint32_t, int> worn;
        int empty = 0;
        int jewels = 0;
        for (GemRules::SetPiece const& at : set)
        {
            Body so;
            so.counts = counts;
            counts = CoreCounts(so, at.piece.gem);
            for (std::size_t i = 0; i < S; ++i)
            {
                bool const wanted = std::any_of(cands.begin(), cands.end(), [&](Gem const& g)
                                                { return g.score > 0.0f && GemRules::Fits(at.piece, i, g); });
                empty += wanted && !at.piece.gem[i].entry ? 1 : 0;
                jewels += at.piece.gem[i].entry && at.piece.gem[i].limitCategory == JC_CATEGORY ? 1 : 0;
                if (at.piece.gem[i].unique)
                    ++worn[at.piece.gem[i].entry];
            }
        }
        Check(!empty, who + "no empty socket");
        Check(jewels <= static_cast<int>(JC_MAX), who + "the cap holds over the set");
        Check(std::all_of(worn.begin(), worn.end(), [](auto const& w) { return w.second == 1; }),
              who + "a unique gem is in the set once");
        Gem const meta = set[head].piece.gem[0];
        std::printf("set %s: %s, red %u yellow %u blue %u\n", spec.name, GemsText(set[head].piece.gem).c_str(),
                    counts[1], counts[2], counts[3]);
        bool const anyMeta =
            std::any_of(cands.begin(), cands.end(), [](Gem const& g) { return g.colour == META && g.score > 0.0f; });
        Check(!anyMeta || (meta.colour == META && CoreActive(meta, counts)), who + "the meta gem is on");
        Check(GemRules::InactiveIn(set) == 0, who + "InactiveIn counts none");
        float const value = GemRules::ValueOfSet(set);
        GemRules::GemSet(set, prepare, apply);
        Check(GemRules::ValueOfSet(set) >= value - 0.01f && GemRules::InactiveIn(set) == 0,
              who + "a second pass loses nothing");
    }

    // (c) edge cases
    {
        std::vector<Gem> const cands = CandidatesFor(SPECS[0]);  // warrior arms
        Piece head;
        head.socket = {META, 0, 0};
        head.stats = 100.0f;
        Body body;
        Gems const old = OldPick(head, body, cands);
        Pick const pick = GemRules::Choose(head, body, cands);
        Check(old[0].colour != META, "(c) the old pick put a normal gem in a meta socket (latent fault)");
        Check(pick.choice[0] >= 0 && cands[pick.choice[0]].colour == META, "(c) the new pick puts a meta there");

        // A meta that lacks one blue: the red socket takes the blue gem when the meta is worth more than the
        // difference, the red gem when not
        Piece hood;
        hood.socket = {META, RED, 0};
        hood.stats = 100.0f;
        Body oneBlue;
        oneBlue.counts = {0, 3, 2, 1};
        Gem twoBlue = cands[27];
        twoBlue.score = 40.0f;
        Gem red = cands[0];
        red.score = 30.0f;
        Gem blue = cands[8];
        blue.score = 10.0f;
        std::vector<Gem> metaSet = {twoBlue, red, blue};
        Pick const hp = GemRules::Choose(hood, oneBlue, metaSet);
        Gems const ha = After(hood, metaSet, hp);
        std::printf("edge meta 2-blue hood, red 30 blue 10 meta 40: %s, gain %.2f\n", GemsText(ha).c_str(), hp.gain);
        Check(ha[0].colour == META && ha[1].colour == BLUE && CoreActive(ha[0], CoreCounts(oneBlue, ha)),
              "(c) a red socket takes the blue gem that turns the meta on");
        metaSet[1].score = 60.0f;
        Gems const hb = After(hood, metaSet, GemRules::Choose(hood, oneBlue, metaSet));
        std::printf("edge meta 2-blue hood, red 60 blue 10 meta 40: %s\n", GemsText(hb).c_str());
        Check(hb[0].colour == META && hb[1].colour == RED, "(c) a red gem worth more than the meta keeps the socket");

        // A worn meta needing more red than blue: a blue gem that would turn it off is refused
        Body redMeta;
        redMeta.counts = {0, 2, 0, 1};
        Gem meta = cands[28];
        GemRules::Wear(redMeta, meta);
        Piece bracer;
        bracer.socket = {BLUE, 0, 0};
        bracer.stats = 50.0f;
        bracer.bonus = 30.0f;
        std::vector<Gem> blues = {cands[8], cands[4]};  // solid sta (blue), rigid hit (yellow)
        Pick const bp = GemRules::Choose(bracer, redMeta, blues);
        Gems const ba = After(bracer, blues, bp);
        std::printf("edge worn meta more red than blue, blue socket: %s\n", GemsText(ba).c_str());
        Check(!(ba[0].colour & BLUE), "(c) no blue gem turns the worn meta off");

        // Jewelcrafter cap with three worn: no jewelcrafter gem
        Piece legs;
        legs.socket = {RED, RED, 0};
        legs.stats = 100.0f;
        Body capped;
        capped.limits.push_back({JC_CATEGORY, 3});
        Gems const la = After(legs, cands, GemRules::Choose(legs, capped, cands));
        Check(la[0].limitCategory == 0 && la[1].limitCategory == 0, "(c) the cap counts the worn jewelcrafter gems");
        Body twoWorn;
        twoWorn.limits.push_back({JC_CATEGORY, 2});
        Gems const la2 = After(legs, cands, GemRules::Choose(legs, twoWorn, cands));
        Check((la2[0].limitCategory == JC_CATEGORY) + (la2[1].limitCategory == JC_CATEGORY) == 1,
              "(c) one jewelcrafter gem fills the cap of three");

        // Replacement: only above the old gem's gain
        Piece worn = legs;
        worn.gem[0] = cands[0];  // bold str20
        worn.gem[1] = cands[0];
        std::vector<Gem> same = {cands[0]};
        same[0].entry = 99;
        same[0].score = cands[0].score + 0.0004f;
        Check(!GemRules::Choose(worn, Body(), same).Any(), "(c) no replacement for a gain within the epsilon");
        same[0].score = cands[0].score + 5.0f;
        Pick const rp = GemRules::Choose(worn, Body(), same);
        Check(rp.choice[0] >= 0 && rp.choice[1] >= 0 && std::fabs(rp.gain - 10.0f) < 0.01f,
              "(c) a better gem replaces both, gain 10");
        same[0].score = cands[0].score - 1.0f;
        Check(!GemRules::Choose(worn, Body(), same).Any(), "(c) never a replacement that loses");

        // Bonus against raw: a big bonus takes the colours, a small one the raw best
        Piece chest;
        chest.socket = {RED, YELLOW, BLUE};
        chest.stats = 100.0f;
        std::vector<Gem> three = {cands[0], cands[4], cands[8]};  // str 44, hit 36, sta 3 for arms
        chest.bonus = 60.0f;
        Gems const big = After(chest, three, GemRules::Choose(chest, Body(), three));
        Check(big[2].colour == BLUE, "(c) a big bonus takes the blue gem in the blue socket");
        chest.bonus = 1.0f;
        Gems const small = After(chest, three, GemRules::Choose(chest, Body(), three));
        Check(small[2].colour == RED, "(c) a small bonus loses to the raw best gem");

        // Held gems (WI22d): a live bot puts in no more of a gem than it holds; the next best of the colour fills on
        std::vector<Gem> heldOne = {cands[0], cands[1]};
        heldOne[0].held = 1;
        heldOne[1].held = 1;
        chest.bonus = 0.0f;
        Pick const heldPick = GemRules::Choose(chest, Body(), heldOne);
        Gems const hg = After(chest, heldOne, heldPick);
        int firsts = 0;
        for (Gem const& g : hg)
            firsts += g.entry == heldOne[0].entry ? 1 : 0;
        Check(firsts == 1 && heldPick.Any(), "(c) one held gem goes in once");
        Check(std::count_if(hg.begin(), hg.end(), [](Gem const& g) { return g.entry != 0; }) == 2,
              "(c) two gems held once each fill two sockets");

        // Buckle place: a normal gem, never a meta
        Piece belt;
        belt.socket = {YELLOW, 0, 0};
        belt.prismatic = {false, true, false};
        belt.stats = 60.0f;
        Gems const bl = After(belt, cands, GemRules::Choose(belt, Body(), cands));
        Check(bl[1].entry && bl[1].colour != META && !bl[2].entry, "(c) the buckle place takes a normal gem");

        // (e) WI22e: an added socket is worth what the candidates gain with it above what they gain without it
        Piece plain;
        plain.stats = 60.0f;
        Check(GemRules::SocketGain(plain, Body(), {}) == 0.0f, "(e) an added socket is worth nothing without a gem");
        std::vector<Gem> oneGem = {cands[0]};
        oneGem[0].held = 1;
        Piece plainOpened = plain;
        plainOpened.prismatic = {true, false, false};
        float const opened = GemRules::SocketGain(plain, Body(), oneGem);
        Check(opened > 0.0f && std::fabs(opened - GemRules::Choose(plainOpened, Body(), oneGem).gain) < 1e-4f,
              "(e) an added socket on a piece without sockets is worth the held gem's gain in it");
        Check(GemRules::SocketGain(plainOpened, Body(), oneGem) == 0.0f &&
                  GemRules::Choose(plainOpened, Body(), oneGem).Any(),
              "(e) a piece that has the socket gains nothing from another (control: its socket takes the gem)");
        Piece coloured;
        coloured.socket = {RED, YELLOW, BLUE};
        coloured.stats = 100.0f;
        Check(GemRules::SocketGain(coloured, Body(), cands) == 0.0f,
              "(e) a piece with three coloured sockets has no place for an added one");
        // An empty coloured socket the one held gem could fill: the added socket is worth less than the gem there (the
        // empty socket keeps only its flat factor, PieceWorthRules.h), and a second held gem raises it (control)
        Piece yellowBelt;
        yellowBelt.socket = {YELLOW, 0, 0};
        yellowBelt.stats = 60.0f;
        float const oneHeld = GemRules::SocketGain(yellowBelt, Body(), oneGem);
        Check(oneHeld < GemRules::Choose(yellowBelt, Body(), oneGem).gain,
              "(e) one held gem an empty socket takes anyway makes the added socket worth less than the gem");
        std::vector<Gem> twoGems = oneGem;
        twoGems[0].held = 2;
        Check(GemRules::SocketGain(yellowBelt, Body(), twoGems) > oneHeld + 1.0f,
              "(e) a second held gem makes the added socket worth a gem more (control of the line above)");

        // Unique: the tear only once
        std::vector<Gem> tear = {cands[21]};
        tear[0].score = 500.0f;
        Gems const tt = After(chest, tear, GemRules::Choose(chest, Body(), tear));
        int tears = 0;
        for (Gem const& g : tt)
            tears += g.entry == tear[0].entry ? 1 : 0;
        Check(tears == 1, "(c) a unique-equipped gem once per piece");
        Body tearWorn;
        tearWorn.uniques.push_back(tear[0].entry);
        Check(!GemRules::Choose(chest, tearWorn, tear).Any(), "(c) a unique-equipped gem worn elsewhere stays out");
    }

    // (d) invariants over random draws
    std::mt19937 rng(seed);
    int oldValid = 0;
    int oldWorse = 0;
    std::map<std::string, int> oldBreaches;
    for (std::uint32_t n = 0; n < draws; ++n)
    {
        Draw const d = RandomDraw(rng);
        Pick const pick = GemRules::Choose(d.piece, d.body, d.cands);
        Gems const after = After(d.piece, d.cands, pick);
        float const value = GemRules::ValueOf(d.piece, after, d.body);
        float const base = GemRules::ValueOf(d.piece, d.piece.gem, d.body);

        DrawCheck(Breach(d.piece, after, d.body).empty(), n, "the pick breaks a rule (fit, cap, unique or meta)");
        DrawCheck(!pick.Any() || (pick.gain > 0.0f && std::fabs(pick.gain - (value - base)) < 1e-3f), n,
                  "a change without gain, or a gain that is not value after minus before");
        // Every changed socket adds value: reverting one alone loses
        for (std::size_t i = 0; i < S; ++i)
        {
            if (pick.choice[i] < 0)
                continue;
            Gems reverted = after;
            reverted[i] = d.piece.gem[i];
            if (Breach(d.piece, reverted, d.body).empty())
                DrawCheck(GemRules::ValueOf(d.piece, reverted, d.body) < value, n, "a changed socket adds nothing");
        }
        // A bonus only when it gains: the best change with the bonus ignored is worth less with it counted
        if (pick.Any() && GemRules::SocketsWith(d.piece, after).gemsFit)
        {
            Piece noBonus = d.piece;
            noBonus.bonus = 0.0f;
            Gems const raw = BruteForce(noBonus, d.body, d.cands);
            if (!SameGems(raw, after))
                DrawCheck(KeyOf(d.piece, after, d.body) >= KeyOf(d.piece, raw, d.body), n,
                          "a bonus taken although the raw best gains more");
        }
        DrawCheck(std::fabs(KeyOf(d.piece, after, d.body) -
                            KeyOf(d.piece, BruteForce(d.piece, d.body, d.cands), d.body)) < 1e-3f,
                  n, "the pick is not the brute force's best");
        // The old pick, where it keeps the rules, is never worth more
        Gems const oldGems = OldPick(d.piece, d.body, d.cands);
        std::string const breach = Breach(d.piece, oldGems, d.body);
        if (breach.empty())
        {
            ++oldValid;
            float const oldValue = GemRules::ValueOf(d.piece, oldGems, d.body);
            oldWorse += oldValue < value - 1e-3f ? 1 : 0;
            DrawCheck(value >= oldValue - 3.0f * GemRules::SCORE_EPSILON, n, "the old pick is worth more");
        }
        else
            ++oldBreaches[breach];
    }
    Check(drawFailures == 0, "random draws keep every invariant");
    std::printf("search seed %u: %u draws, %d counterexamples; old pick valid in %d (new worth more in %d)\n", seed,
                draws, drawFailures, oldValid, oldWorse);
    for (auto const& [reason, n] : oldBreaches)
        std::printf("  old pick breaks a rule %4d: %s\n", n, reason.c_str());

    std::printf("gem-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
