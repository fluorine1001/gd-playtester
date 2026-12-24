// Finds every way through a section and sorts them into types of play.
//
// 1. Every reachable state is explored step by step; states that are practically equal are merged,
//    so the cost grows with the number of distinct positions and not with the number of inputs.
// 2. States that cannot reach the end are removed. What is left contains all solutions.
// 3. Solutions are split into types: the same clicks on the same platforms/orbs, or the same route
//    for flying modes. Timings of one type always form one unbroken range.
// 4. For each type a comfortable play is chosen and the timing window of every input is measured.
#pragma once
#include "Sim.hpp"
#include <atomic>
#include <functional>
#include <string>

namespace gdp {

struct Section {
    State start;
    int startTick = 0;   // absolute step index of `start`
    // The part ends when the player crosses `endX` (a height if `endSideways`) in the given
    // direction, after at least `endTurns` changes of direction.
    float endX = 0;
    bool endSideways = false, endLeft = false;
    uint8_t endTurns = 0;

    bool reached(State const& s, float further = 0) const {
        if (s.turns < endTurns || s.p1.sideways != endSideways || s.p1.left != endLeft) return false;
        return (s.p1.x - endX) * s.p1.ahead() >= further;
    }
    // Grows while the player gets closer to the end.
    double progress(State const& s) const { return s.turns * 1e6 + s.p1.x * s.p1.ahead(); }
};

struct SearchOptions {
    int maxGroups = 60;
    int maxLayer = 4000;        // states kept per step before merging gets coarser
    int maxNodes = 6'000'000;
    int flyingStep = 4;         // steps an input is held at least while searching ship/swing parts
    float beyondEnd = 60;       // a play must also survive this distance after the end
    float quietDistance = 25;   // clicks this close to the end do not create new types
    int maxTicks = kTps * 60;
    int maxExpansions = 6000;
    int stallTicks = kTps * 4;  // give up when the end keeps moving away
};

struct InputTiming {
    int tick = 0;               // relative to the start of the section
    bool press = true;
    int early = 0, late = 0;    // steps the input may move and still allow this type of play
    int window() const { return early + late + 1; }
    bool free = false;          // timing does not matter at all
};

struct PathPoint { float x, y, x2, y2;  // in level coordinates
    Mode mode; bool dual, button, mini, flipped; uint8_t speed; int transitions; };

struct Group {
    std::vector<Event> events;       // what defines the type
    std::vector<int> eventTicks;
    std::vector<InputTiming> inputs;
    std::vector<PathPoint> path;     // one entry per step, path[0] is the start
    bool exact = false;              // the play was re-simulated from start to end without merging
    int clicks = 0;
    int steps = 0;                   // index in `path` at which the end of the section is reached
};

struct SearchResult {
    std::vector<Group> groups;       // easiest estimate first; Difficulty.hpp gives the real order
    std::vector<float> trap;         // per step: share of still-living states that are already lost
    int nodes = 0, ticks = 0;
    int unconfirmed = 0;             // types whose play failed the exact re-simulation
    bool complete = false;           // every type was listed
    bool reachable = false;          // the end can be reached
    bool coarse = false;             // merging had to get coarser: tiny gaps may be missed
    bool cancelled = false;
    int furthestTick = 0;            // when the furthest point was reached
    double seconds = 0;
};

using Progress = std::function<void(float fraction)>;

SearchResult findPlays(Simulator const& sim, Section const& section, SearchOptions const& options = {},
                       Progress const& progress = {}, std::atomic<bool> const* cancel = nullptr);

} // namespace gdp
