// Difficulty of one type of play.
//
// Unit: sigma per second, as in the community's precision model (nandl.pages.dev). A player of
// skill s hits inputs with a normally distributed error of 1/s seconds. The rating of a section is
// the skill that passes it in half of the attempts.
//
// Precision alone cannot tell easy levels apart, so two things are added:
//  * every needed input also has a small chance of a plain mistake that shrinks with skill, which
//    makes length and consistency count even when all timings are wide;
//  * inputs that are harder to execute or to read act as if the player were less precise ("load").
#pragma once
#include "Search.hpp"

namespace gdp {

enum class Factor { Precision, Consistency, Speed, Rhythm, Reading, Traps, Endurance, Count };
const char* factorName(Factor f);

struct DifficultyOptions {
    double passRate = 0.5;
    double mistakes = 0.4;       // chance of a plain mistake per input = mistakes * load / skill
    double speedWeight = 0.35, rhythmWeight = 0.15, readingWeight = 0.3, trapWeight = 0.5, enduranceWeight = 0.12;
    double curveWidth = 0.35;    // seconds; how local the momentary curve is
    double respawn = 1.0;        // seconds, for the expected clear time
    double startTime = 0;        // seconds already played before the section
};

struct InputLoad { double time, window, x; double load[(int)Factor::Count] = {}; double total() const; bool press; bool counts = true; };

struct Difficulty {
    double rating = 0;                              // sigma/s for a 50% pass
    double precision24h = 0;                        // the community's L*: clear within 24 h on average
    double share[(int)Factor::Count] = {};          // parts of `rating`; they add up to it
    std::vector<InputLoad> inputs;
    std::vector<float> curve;                       // momentary difficulty, one value per step of the path
    float peak = 0; int peakTick = 0;
};

Difficulty rate(Group const& group, SearchResult const& result, Physics const& physics, float endX, DifficultyOptions const& options = {});
// Chance to pass for a given skill.
double passChance(Difficulty const& d, double skill, DifficultyOptions const& options = {});

} // namespace gdp
