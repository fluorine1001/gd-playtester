// One verdict over several types of play.
//
// The number of ways the search lists says little: many differ by a hair, and nobody takes the one
// that is far harder than the rest. So each type counts by the chance that a player takes it. Among
// the ways a player knows, way i is taken in proportion to
//
//     u_i p_i^a m_i           u_i = 1 / sum_j exp(-d_ij)
//
// p is the chance to pass with that type, for the player who passes the part in half of the
// attempts. People come back to what works, more than in proportion (a > 1).
// m is what else draws people to a way or puts them off (Gameplay::pulls): clicks on or off the beat, visible
// orbs and portals left out, deadly things right next to it, leaving the structures, needless clicks.
// u is the uniqueness of its path, as in route choice (path size, Ben-Akiva & Bierlaire 1999), with
// d the mean distance between two paths in blocks (Shepard 1987). Ten near copies count like one.
//
// Which ways a player knows is chance too (choice sets, Manski 1977). A way is found in one try with the chance
// `seen` that its least visible click was seen coming, compared with the clearest way that can be done, and whoever takes way i
// has had 1 / p_i tries. The share is the mean over all sets of known ways. Only clicks where the ways part
// count for m and for what is seen.
//
// The rating is that of a part that is passed with the chance sum(share_i p_i). README.md has more.
#pragma once
#include "Gameplay.hpp"

namespace gdp {

struct RatedPlay { Group const* play; Difficulty const* difficulty; Gameplay const* gameplay; };

struct Overall {
    bool known = false;             // false if no type counts
    double rating = 0;              // on the scale of Difficulty::rating
    std::vector<double> shares;     // of players per type; they add up to 1
    std::vector<Reason> why;        // per type: what most keeps it below the others, if anything does
    double ways = 0;                // how many entirely different ways the types are worth
    double factors[(int)Factor::Count] = {}; // parts of `rating`
    std::vector<float> curve;       // momentary difficulty, one value per step
    float peak = 0; int peakTick = 0;
    Gameplay gameplay;              // what a player gets on average
};

struct ChoiceOptions {
    double favour = 2;       // a; of two options that win 70 % and 30 % of the time, 79-87 % of the choices go to the better one
                             // after practice (PMC5776328, doi 10.3758/s13421-012-0268-3), which makes 1.6-2.2
    double most = 10;        // assumed: no reason of one kind makes a way more than this many times as likely
    double ahead = 0.5;      // s after a click in which its way has to part from another one
    double patience = 100;   // assumed: tries after which a way that never works is given up
    double luck = 0.01;      // assumed: chance to stumble upon a way nothing points to
};

// What the choice between the types depends on, apart from how hard they are.
struct Ways {
    std::vector<char> counts;                // whether type i takes part
    std::vector<std::vector<float>> alike;   // exp(-d)
    std::vector<double> unique, seen;        // u, and the chance to notice the way in one try
    std::vector<std::array<double, (int)Reason::Count>> pulls; // parts of ln m
    ChoiceOptions options;
};
Ways compare(std::vector<RatedPlay> const& plays, std::vector<char> const& counts, ChoiceOptions const& choice = {});
Overall combine(std::vector<RatedPlay> const& plays, Ways const& ways, DifficultyOptions const& options = {});
// Chance to pass in one attempt for a player with precision c who may take any type that counts.
double passChance(std::vector<RatedPlay> const& plays, Ways const& ways, double c, DifficultyOptions const& options = {});

} // namespace gdp
