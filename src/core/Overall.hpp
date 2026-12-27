// One verdict over several types of play.
//
// The number of ways the search lists says little: many differ by a hair, and nobody takes the one
// that is far harder than the rest. So each type counts by the chance that a player ends up with it. That
// is two questions, with other reasons behind each of them.
//
// Does the player find the way? (sets of known ways, Manski 1977) One try shows way i with the chance
//
//     seen_i = clear_i * objects_i * inside_i
//
// that its least visible click was seen coming, that nobody was led elsewhere by an orb, pad or portal it leaves out,
// and that leaving the structures came to mind. Next to a way that is seen, one is found by accident too. People differ
// in what they notice (an exponential mixture), so after n tries 1 - 1 / (1 - n ln(1 - seen_i)) of them know the way.
//
// Which of the known ways do they take? The easiest, unless they cannot tell. Way i has the weight
//
//     u_i p_i^a m_i           u_i = 1 / sum_j exp(-d_ij) min(1, p_j^a m_j / (p_i^a m_i))
//
// p is the chance to pass with that type, for the player who passes the part in half of the attempts. The weight is the
// chance that way i did best in n tries of each, so a grows with sqrt(n): see ChoiceOptions::favour.
// m is what people like or dislike about a way that works as well as another: clicks on or off the beat, deadly things
// right next to it, needless clicks. All of it together is worth `most`, so it decides between ways that are about equally hard.
// u is the uniqueness of its path, as in route choice (path size, Ben-Akiva & Bierlaire 1999), with d the mean distance
// between two paths in blocks (Shepard 1987). Ten near copies count like one, and copies that nobody would
// take do not count against the easy way next to them (generalised path size, Ramming 2001; Duncan et al. 2020).
//
// Only what sets the ways apart where they part counts. The rating is that of a part that is passed with the
// chance sum(share_i p_i). README.md has more.
#pragma once
#include "Gameplay.hpp"
#include <cmath>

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
    double tries = 30;       // assumed: tries of a part until a player settles on a way, if half of them pass. Harder ways take more
    double most = 3;         // everything people like and dislike together makes a way at most this many times as likely. Between tasks with
                             // the same outcome 61-73 % of the choices go to the easier one (PMC2970648), which makes 1.6-2.7
    double ahead = 0.5;      // s after a click in which its way has to part from another one
    double patience = 100;   // assumed: tries after which a way that never works is given up
    double luck = 0.003;     // assumed: chance per try to stumble upon a way nothing points to
    // Of two ways that pass in p and q of n tries each, the one that is better by asin sqrt(p) - asin sqrt(q) looks better by that and an error
    // of sqrt(1 / 2n). As a logistic curve, at p = 1/2, that is a preference for p^a with
    double favour() const { return 3.14159265 / std::sqrt(6.0) * std::sqrt(tries); }
};

// What the choice between the types depends on, apart from how hard they are.
struct Ways {
    std::vector<char> counts;                // whether type i takes part
    std::vector<std::vector<float>> alike;   // exp(-d)
    std::vector<double> unique, seen;        // u if all were equally good, and the chance to notice the way in one try
    std::vector<std::array<double, (int)Reason::Count>> pulls; // parts of ln m, and for Unseen, Objects and Outside of ln seen
    ChoiceOptions options;
};
Ways compare(std::vector<RatedPlay> const& plays, std::vector<char> const& counts, ChoiceOptions const& choice = {});
Overall combine(std::vector<RatedPlay> const& plays, Ways const& ways, DifficultyOptions const& options = {});
// Chance to pass in one attempt for a player with precision c who may take any type that counts.
double passChance(std::vector<RatedPlay> const& plays, Ways const& ways, double c, DifficultyOptions const& options = {});

} // namespace gdp
