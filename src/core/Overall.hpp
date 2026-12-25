// One verdict over several types of play.
//
// The number of ways the search lists says little: many differ by a hair, and nobody takes the one
// that is far harder than the rest. So each type counts by the chance that a player takes it,
//
//     share_i = u_i p_i / sum(u_j p_j)        u_i = 1 / sum_j exp(-d_ij)
//
// p is the chance to pass with that type, for the player who passes the part in half of the
// attempts: people spread their choices like the success they bring (matching law, Herrnstein 1961).
// u is the uniqueness of its path, as in route choice (path size, Ben-Akiva & Bierlaire 1999), with
// d the mean distance between two paths in blocks (Shepard 1987). Ten near copies count like one.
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
    double ways = 0;                // how many entirely different ways the types are worth
    double factors[(int)Factor::Count] = {}; // parts of `rating`
    std::vector<float> curve;       // momentary difficulty, one value per step
    float peak = 0; int peakTick = 0;
    Gameplay gameplay;              // what a player gets on average
};

// `counts[i]`: whether type i takes part. Likeness of the paths can be kept between calls.
using Likeness = std::vector<std::vector<float>>;
Likeness likeness(std::vector<RatedPlay> const& plays);
Overall combine(std::vector<RatedPlay> const& plays, std::vector<char> const& counts, Likeness const& alike, DifficultyOptions const& options = {});
// Chance to pass in one attempt for a player with precision c who may take any type that counts.
double passChance(std::vector<RatedPlay> const& plays, std::vector<char> const& counts, Likeness const& alike, double c, DifficultyOptions const& options = {});

} // namespace gdp
