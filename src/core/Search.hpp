// Finds every way through a section and sorts them into types of play.
//
// 1. Every reachable state is explored step by step; states that are practically equal are merged,
//    so the cost grows with the number of distinct positions and not with the number of inputs.
// 2. States that cannot reach the end are removed. What is left contains all solutions.
// 3. Solutions are split into types. Two plays are of the same type if one can be turned into the other bit
//    by bit: no obstacle lies between them, they are in the same mode, size, speed and gravity all along, and
//    use the same orbs, pads, portals and triggers. The number of clicks does not matter.
// 4. For each type a comfortable play is chosen and the timing window of every input is measured.
#pragma once
#include <memory>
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

// To look at from another thread while the search goes on.
struct SearchLive {
    std::atomic<long long> states{0};  // tried so far by the search for one way
    std::atomic<int> farthest{0};      // step it has come to
    std::atomic<bool> found{false};    // there is a way; now all others are sorted into types
    std::atomic<float> took{0};        // seconds until then
    std::atomic<int> types{0}, open{0}; // so far; places at which it is not known yet whether another way gets through
    std::atomic<bool> enough{false};   // set from outside: what there is will do
};
struct SearchOptions {
    std::shared_ptr<SearchLive> live;
    int maxGroups = 60;
    int maxLayer = 4000;        // states kept per step before merging gets coarser
    int minLayer = 250;         // the same for long sections, which share `maxNodes`
    int maxNodes = 4'000'000;
    long long maxWork = 40'000'000; // states tried in total, including the second looks at tight spots
    double maxSeconds = 0;      // for tests only: time for sorting the ways into types; 0 = no limit
    int flyingStep = 4;         // steps an input is held at least while searching ship/swing parts
    int every = 0;              // for tests: only count every play that gets through, with at most so many states per step (Reach.hpp)
    int narrow = 0;            // with `regions`: one way only, and so many manners together at first
    bool regions = false;      // for tests: only the regions that get through, see Region.hpp
    bool atlas = true;         // in the game: work every step out first if that is not too much, see Region.hpp, and search in what is known then
    double look = 0;           // for tests: how many seconds to look for one way only, and then to tell what is in it (`course`)
    int whole = 1500;           // steps up to which all types of the section are told apart; in longer ones those along the way, see `along`
    float beyondEnd = 60;       // a play must also survive this distance after the end
    float quietDistance = 25;   // clicks this close to the end do not create new types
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
    std::vector<Event> type;         // what sets it apart: orbs, pads, portals and triggers used, places changed to
    std::vector<Event> events;       // everything that happens in the play, with the step at which it does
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
    double types = 0;                // how many types there are
    bool counted = false;            // false: there are more than `types`
    int listed = 0;                  // types worked out so far, including unconfirmed ones
    bool complete = false;           // every type was listed
    bool reachable = false;          // the end can be reached
    bool coarse = false;             // merging had to get coarser: tiny gaps may be missed
    bool cancelled = false;
    int furthestTick = 0;            // when the furthest point was reached
    float furthestX = 0;             // where that was
    int blocker = 0;                 // uid of the object that stops most tries there
    Group attempt;                   // if there is no way: a play up to the furthest point
    bool tooFast = false;            // there is no way because of the click limit only
    double seconds = 0;
    State known;                    // with a shot: the start in an atlas of all steps, to go on looking around without the game
    std::string course;              // of a long section: what took how long, for the report
};

using Progress = std::function<void(float fraction)>;

SearchResult findPlays(Simulator const& sim, Section const& section, SearchOptions const& options = {},
                       Progress const& progress = {}, std::atomic<bool> const* cancel = nullptr);

} // namespace gdp
