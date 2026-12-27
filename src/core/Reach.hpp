// Finds a way through a section whenever there is one.
//
// The layered search (Search.hpp) merges states that are nearly equal. That makes it fast and lets it sort all plays into
// types, but the one input that fits through a gap can be merged into its neighbour and lost. This search
// never throws anything away except what cannot make a difference:
//
//   * a state that was reached before, bit for bit in everything the next steps depend on, and
//   * a state in which a player is dead.
//
// Everything else that looks like a state already seen is only put off. How long depends on how alike they are: a grid
// over height and speed is refined level by level, and a state belongs to the first level at which its cell
// is still empty. States that are new on a coarse level go first, the ones furthest ahead before the others. When
// those are used up, finer ones follow, near the furthest point first and then further and further back.
//
// Why it is complete: the states up to any step are finitely many, since every step has two inputs. Each one that can be
// reached is either expanded or equal to one that was. Each waiting state has a cost, and only finitely many are
// cheaper, so its turn comes. If the search ends by itself without a way, there is none. There is no limit on
// time, length or the number of states: only `cancel` stops it, and then it says so (`Stopped`).
//
// Memory is limited, though. When it runs out, only what can be worked out again is given up: first the states
// themselves (they follow from the inputs), then the knowledge of what was there before (which costs time, not ways). In the
// end every waiting state is searched on its own, which takes no more memory than one play. See `Search::relieve`.
//
// Why a way it finds is right: it is not put together from merged states. Every state is the exact result of
// the inputs that lead to it from the start.
#pragma once
#include "Search.hpp"

namespace gdp {

// A play that is known to work, to come back to: arriving where it is counts as a way if the rest of its inputs does work from there.
struct Along { std::vector<State> const* states; std::vector<char> const* buttons; int from; }; // state `from` is as old as the start
struct ReachOptions {
    Along const* along = nullptr;
    int levels = 0;                          // for a guess as well: only the first ones of the grid, `Impossible` then means up to that fineness; 0 = all
    size_t memory = size_t(1000) << 20;      // bytes, roughly
    float further = 0;                       // better if the play survives this distance after the end, too
    SearchLive* live = nullptr;
    double look = 0;                         // for tests: stop after so many seconds, and tell where the plays have come to
    long long tries = 0;                     // for a guess that may stay open: stop after so many states; 0 = never
};
struct ReachResult {
    enum class Verdict { Found, Impossible, Stopped } verdict = Verdict::Stopped;
    std::vector<char> buttons;       // the way, or the inputs up to the furthest point
    bool further = false;            // it survives `ReachOptions::further` as well
    long long states = 0;            // expanded
    int furthestTick = 0; float furthestX = 0;
    int level = 0;                   // finest level that was needed
    long long left = 0;              // with `levels`: states that were too much like others to be tried; 0 if it is proven
    int relieved = 0;                // how often memory ran out
    int blocker = 0;                 // uid of what ends most tries at the furthest point
    double seconds = 0;
    std::string course;              // with `look`
};
ReachResult reach(Simulator const& sim, Section const& section, ReachOptions const& options = {},
                  std::atomic<bool> const* cancel = nullptr, std::function<void(float)> const& progress = {});

// The other question: every play that gets through, without listing them. Step by step it keeps all states there are, equal ones once,
// and which of them each input leads to. What does not get to the end is taken away from the back. The paths of what remains are exactly
// the inputs that work, and counting them takes one pass. Nothing that is only similar is put together, so how far this goes depends on how
// many different states a level allows at one moment. This is what it measures.
struct Every {
    std::vector<int> width;          // states at each step
    long long steps = 0;             // tried
    bool complete = false;           // false: more than `most` at one step, or cancelled
    long long useful = 0;            // states that lead to the end
    double inputs = 0;               // log10 of the number of inputs that get through, -1 if there is none
    int crowd = 0;                   // the most useful states at one step
    double seconds = 0;
    std::string text() const;
};
Every every(Simulator const& sim, Section const& section, int most, std::atomic<bool> const* cancel = nullptr);

} // namespace gdp
