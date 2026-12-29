// The way of the player through the level as a line of places over time. It connects a spot on the screen
// with a moment: levels may pass the same spot several times, so a spot alone does not say when.
#pragma once
#include "Zones.hpp"
#include <optional>
#include <vector>

namespace gdp {

struct Place {
    float x = 0, y = 105;       // in the level
    double time = 0;            // seconds
    float percent = 0;
    Mode mode = Mode::Cube;
    uint8_t speed = 1;
    bool mini = false, dual = false, flipped = false, left = false, sideways = false, mirrored = false;
    int order = 0, channel = 0; // of the gameplay, see StartAt
    bool flown = false;         // seen in the game, not worked out from the portals
    bool lost = false;          // flown, but it led to a death soon after
    bool unsure = false;        // there was a choice of portals before

    float along() const { return sideways ? y : x; }
    float across() const { return sideways ? x : y; }
    float half() const { Player p; p.mode = mode; p.mini = mini; return p.half(); }
};
using Route = std::vector<Place>;

// Where a part starts, like a start position of the level editor: the ground is at height 0.
struct StartAt {
    float x = 0, y = 15;
    Mode mode = Mode::Cube;
    int speed = 1;              // 0 half, 1 normal, 2 double, 3 triple, 4 quadruple
    bool mini = false, dual = false, flipped = false, reverse = false, sideways = false;
    int order = 0, channel = 0; // tell the game which pass is meant
    bool mirror = false;        // the picture is mirrored
    bool resetCamera = false;
    bool freeMode = false;      // the camera follows without bounds; from 2.2091 on
    float yVelocity = 0;        // from 2.2091 on
    int pass = 0;               // of the route, from 0
    bool own = false;           // the state was chosen by hand and does not follow the route
    bool operator==(StartAt const&) const = default;
};
// Where it ends: when the player passes this place (in the level) for the given time.
struct EndAt {
    float x = 0, y = 0;
    int pass = 0;
    bool operator==(EndAt const&) const = default;
};
// Without a place, the percentages count.
struct Part {
    std::optional<StartAt> start;
    std::optional<EndAt> end;
    float from = 0, to = 100;
    std::optional<StartAt> spare; // a start that is switched off for now
    bool operator==(Part const&) const = default;
};

// Something that changes how the player goes on.
struct Sign { Object what; int order = 0, channel = -1, mirror = -1; }; // -1: does not change it

struct Journey {
    Speeds speeds;              // from the game; without them nothing is worked out
    float length = 0;           // x at which the level ends
    double seconds = 0;         // percentages are shares of this time; 0: of the length
};
// Goes on from the last place to the end of the level by following the portals. Which of several portals above
// one another is taken is a guess: the one nearest to the last known height.
void walk(Route& route, std::vector<Sign> const& signs, Journey const& journey);
// Puts the places of another route before one that begins later.
void lead(Route& route, Route const& head);

// Whether the player passes the height or width of `at` in this step, whichever way they are going.
bool crosses(Place const& a, Place const& b, Point at);
std::vector<int> passes(Route const& route, Point at);      // indices of the first places behind it
int nearest(Route const& route, std::vector<int> const& passes, Point at); // the pass closest to it; -1: none
int atPercent(Route const& route, float percent);           // index of the first place there
// The route has a place every few steps. These two give the exact one in between.
Place exactly(Route const& route, int index, Point at);     // where the way to place `index` crosses `at`
Place exactly(Route const& route, float percent);
StartAt startFrom(Route const& route, int index);
int indexOf(Route const& route, StartAt const& start);      // -1: the route does not go there
int indexOf(Route const& route, EndAt const& end);
int startOf(Route const& route, Part const& part);
int endOf(Route const& route, Part const& part);
// How many times the end is passed after the start until it counts; 0: never.
int passesUntil(Route const& route, Part const& part);

// Whether an icon (1 the first, 2 the second) is in an area that counts at this moment.
bool closed(std::vector<Zone> const& zones, Point at, float half, int icon, float percent);
// The flown way from place `from` on that can really be played: ends (exclusive) where it was not flown, led to
// a death or meets an area.
int playableUntil(Route const& route, std::vector<Zone> const& zones, int from);
// The user died in the last place: the way there from `seconds` before leads nowhere.
void lose(Route& route, double seconds = 1);

// Puts an icon of this size on the nearest surface within `reach`.
Point settle(std::vector<Object> const& objects, Point at, float half, float reach);

} // namespace gdp
