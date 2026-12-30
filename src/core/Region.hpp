// Every input that gets through a section at once, as regions instead of plays.
//
// Two plays that are the same in everything but their height go on in the same way as long as neither touches anything: the
// distance between them stays. So for one moment, and for everything about a player except its height (a `manner`), one step
// of the game answers for a whole range of heights. The range only has to be split where the outcome changes, at the edges
// of objects, and there the game is asked again until the edge is known.
//
//   forward    which manners there are at each step and at which heights, roughly; and for each of them and each input the
//              pieces of the range: where they lead to, moved along or all put to one height (a floor), or that they are deadly
//   backward   from the end, which heights of each manner still get through. The preimage of a range under a piece is a range
//              again, so nothing is tried here, and nothing is guessed: what is left at the start is every play that works.
//
// How tired the finger is does not multiply the manners: whoever gets through with a tired finger does so with a rested one,
// so each range only carries the most tired finger that still gets through (`Finger`).
//
// A way is then taken from the regions, with real steps of the game, and cannot run into a dead end, except by rounding
// at the very edge of a region; then the other input is taken.
#pragma once
#include "Search.hpp"
#include "Game.hpp"

namespace gdp {

struct Regions {
    bool complete = false;           // false: cancelled, or something here cannot be put into ranges (`why`)
    std::string why;
    bool through = false;            // something gets from the start to the end
    bool further = false;            // and survives for a while after it
    std::vector<char> buttons;       // one way, flown in the game
    // Every step that has been worked out. From `start`, a search never has to ask the game: it can go to wherever the player can get.
    std::shared_ptr<Atlas const> atlas; State start;
    std::vector<float> trap;         // per step: share of the heights that can be reached but do not get through any more
    std::vector<State> path; std::vector<char> pathButtons; // with `most`: the states of the way, or how far one that does not work has come, with real steps
    std::vector<char> nearly;        // if nothing gets through, inputs that come as far as any
    size_t table = 0, waited = 0;    // the most that was kept at a time: of what is known, and with `most` of those that wait
    int broken = 0, brokeAt = 0;     // with `most`: how often the end was reached in a way that does not lead back, and up to where it did
    int resumed = 0;                 // with `most`: how often it went on from there
    int retries = 0;                 // steps taken back on the way
    std::vector<int> width;          // manners at each step
    long long manners = 0, asked = 0, pieces = 0, ranges = 0, taken = 0, rough = 0; // steps of the game; edges left open
    long long checked = 0, wrong = 0; std::string odd; // with Game::study: ranges looked up that the game was asked about, too
    std::array<std::pair<long long, long long>, 6> spent{}; // what the steps went to: ranges and steps, by what was known before
    long long told = 0, toldAsked = 0, untold = 0; // ranges two others had met the same in, the steps still needed there, and those that went on differently
    bool coarse = false;             // how plays are turned has only been told apart roughly, so it proves nothing where nothing gets through
    long long turned = 0;            // steps of the way at which it was turned otherwise than those taken for the same
    long long unseen = 0;            // plays that died where no object was expected
    long long tried = 0, held = 0;   // ranges for which one step was to be enough, as others had found no edge there; and was
    long long twins = 0, renamed = 0, puzzling = 0; // steps taken again with what others taken for the same had; those after which only the key was another; and those that ended otherwise without a reason to be found
    long long spread = 0, unlike = 0; // what is known of the open asked at more heights: as often it held there, and did not
    std::vector<std::string> learned; bool again = false; int anew = 0; // what has turned out to tell plays apart; this search is void because of that; how often that was so
    int sweeps = 0;                  // with `most`: how often it had to go back for others
    bool dropped = false;            // with `most`: some that waited were given up, so nothing is proven
    int furthest = 0;
    double forward = 0, backward = 0, flight = 0; // seconds
    std::string text() const;
};
// `most`: only one way is wanted, and only so many manners go on together until that is not enough.
// -1: all of them, but only if that is not too much.
Regions regions(Simulator const& sim, Section const& section, float further = 0, std::atomic<bool> const* cancel = nullptr, std::function<void(float)> const& progress = {}, int most = 0, SearchLive* live = nullptr);

} // namespace gdp
