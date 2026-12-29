// Difficulty of one type of play, from models of human timing.
//
// Every input is hit with a normally distributed error. Its size follows the model of Lee et al.
// for timed button presses (CHI 2016, CHI 2018, and "An Intermittent Click Planning Model"):
//
//     error = c * D        1/D^2 = 1/P^2 + 1/V^2        V = 1 / (e^(nu * seen) - 1) + delta
//
// P is the time since the previous input (the rhythm the player can lean on), `seen` the time the
// player has watched the situation before the input, and c the precision of the player. A part is
// rated by the c that passes it in half of the attempts, shown as 10 * (c of an average person) / c.
// So 10 is an average person, 19 an average gamer; see kPeople.
//
// Timing windows alone cannot rate easy levels, where everything is wide. As in measurements of
// human observers, there is also a chance e of a plain mistake at every input. Everything that makes the
// right action less obvious enters it as information, in one formula:
//
//     e / (1 - e) = o / skill * exp(I)      I = -ln(share of the ways that look fine and are)
//                                               -ln((1 + familiarity) / 2)
//
// No property of a level adds or removes points by itself. How unusual a situation is follows from the
// path the icon draws around the input, compared with the paths around earlier inputs, so an orb, turned
// gravity or a reversed direction count by how differently the icon moves, and less once they repeat.
//
// Next to it stands the community's precision (NaN GD, nandl.pages.dev): the timing precision that
// clears the part within 24 hours of play on average.
//
// Where a number is not from a publication it is marked "assumed".
#pragma once
#include "Search.hpp"

namespace gdp {

enum class Factor { Precision, Consistency, Speed, Rhythm, Reading, Traps, Endurance, Nerves, Count };
const char* factorName(Factor f);

// A jump of a normal cube at normal speed from flat ground, as the game has flown it; the button is down in step 60 only.
std::vector<std::array<float, 2>> recordedJump();

struct DifficultyOptions {
    double passRate = 0.5;
    double averagePerson = 0.11;    // c of non-gamers (Intermittent Click Planning, study 2)
    double nu = 22.8, delta = 0.40; // means of the moving target studies: 20.2, 25.3 and .366, .337, .484
    double longestRhythm = 1.8;     // s; tapping along breaks down above this (Repp & Su 2013)
    double motor = 0.233;           // s^2; with P it gives professional percussionists' 16, 10 and 12 ms
    double motorFrom = 0.3;         // s; at 1000, 500 and 300 ms (Fujii et al. 2011). Level below: assumed
    double bend = 8;                // assumed: how sharply one regime of speed goes over into the next
    double tapRate = 7.1;           // Hz; mean fastest tapping
    double tapFatigue = 0.18;       // loss of rate after 30 s at full speed (both: PMC6008331)
    double twoPlayers = 1.49;       // timing spread with an unrelated second task (45.1 ms against 30.3 ms, PMC12550904)
    double lapse = 0.025;           // per input for c = averagePerson; middle of the 0-5 % of Wichmann & Hill 2001
    double unevenRhythm = 1.0;      // assumed: how much an uneven gap weakens the rhythm
    double tap = 0.1;               // s, assumed: how long a finger stays down when nobody thinks about it
    // Familiarity of a situation: exp(-distance) (Shepard 1987) to what came before. Earlier inputs count
    // with the two rates at which people learn movements (Smith et al. 2006, PMC1463025).
    double learnFast = 0.21, keepFast = 0.59, learnSlow = 0.02, keepSlow = 0.992; // per input
    double before = 1.0;            // assumed: weight of what every player knows, a plain jump
    std::vector<std::array<float, 2>> jump = recordedJump(); int jumpAt = 60; // that jump: x and y at every step, and the step of the click
    double block = 30;              // assumed: units of path difference that make one unit of distance
    double around = 0.25;           // s, assumed: how much of the path belongs to an input
    // Nerves: precision falls by exp(-nerve * seconds since the level started), NaN GD's form. His
    // constant is unpublished; this one is fitted to 15 extreme demons (see README).
    double nerve = 0.002;
    double startTime = 0;           // s of level before the part
    double curveWidth = 0.35;       // s; how local the momentary curve is
    double respawn = 1.0;           // s, for the expected clear time
};

// Published precision of groups of people on the scale of the rating.
struct Person { const char* name; double c; };
constexpr Person kPeople[] = {{"Average person", 0.11}, {"Gamer", 0.058}, {"Drummer", 0.0155}};

struct InputLoad {
    double time = 0, window = 0;     // seconds
    double cue = 0;                  // D from the eyes and an even rhythm with a clear view
    double cueRhythm = 0, cueReading = 0, cueBoth = 0; // the same with uneven rhythm, short view, both
    double motor = 0;                // spread of the finger itself
    double endurance = 1, nerves = 1, second = 1; // multipliers
    double unusual = 0;              // information, in nats, from how unlike earlier inputs this one is
    double trap = 0;                 // the same from wrong ways that look fine
    double needed = 1;               // chance that the input does not come right without thinking about it
    bool press = true;
};

struct Difficulty {
    double rating = 0;
    double precision24h = 0;                        // the community's L*: clear within 24 h on average
    double share[(int)Factor::Count] = {};          // parts of `rating` that add up to it (Shapley values)
    std::vector<InputLoad> inputs;
    std::vector<float> curve;                       // momentary difficulty, one value per step of the path
    float peak = 0; int peakTick = 0;
};

Difficulty rate(Group const& group, SearchResult const& result, Speeds const& speeds, DifficultyOptions const& options = {});
// Chance to pass in one attempt for a player with precision c.
double passChance(Difficulty const& d, double c, DifficultyOptions const& options = {});

} // namespace gdp
