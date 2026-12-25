// Areas the user has marked as "not this way". The search treats touching one like touching a spike.
#pragma once
#include "Sim.hpp"
#include <string>
#include <vector>

namespace gdp {

struct Point { float x = 0, y = 0; bool operator==(Point const&) const = default; };
using Ring = std::vector<Point>;     // a closed outline
using Rings = std::vector<Ring>;     // outlines and holes: a place enclosed an odd number of times is inside
struct Bounds { float left = 1e9f, bottom = 1e9f, right = -1e9f, top = -1e9f;
    float width() const { return right - left; } float height() const { return top - bottom; } };

Bounds boundsOf(Rings const& shape);
// Whether a square around (x, y) touches the shape; with half = 0, whether the point is in it.
bool touches(Rings const& shape, float x, float y, float half);
// Where a horizontal line runs inside the shape: starts and ends in turn. For drawing.
std::vector<float> spans(Rings const& shape, float y);
bool isRectangle(Rings const& shape); // along the axes

// --- shapes ---
Rings rectangle(Point a, Point b);
Rings ellipse(Point a, Point b);
Rings stroke(std::vector<Point> const& line, float radius);
// The free space above and below `from`, between solids and hazards, for every x up to `toX`. Stops where the way is closed.
Rings gap(std::vector<Object> const& objects, Point from, float toX, float bottom, float top);

// --- changing shapes ---
Rings unite(std::vector<Rings> const& shapes);
Rings subtract(Rings const& shape, Rings const& what);
Rings grown(Rings const& shape, float by); // by < 0: shrunk; empty when nothing is left
std::vector<Rings> separate(Rings const& shape); // parts that do not touch, with their holes
template <class F> void transform(Rings& shape, F&& f) { for (auto& ring : shape) for (auto& p : ring) p = f(p); }

struct Zone {
    Rings shape;                    // in level coordinates
    uint8_t players = 3;            // 1 = first player, 2 = second player, 3 = both
    float from = 0, to = 100;       // level percentages between which the zone counts
    bool on = true, locked = false;
    bool operator==(Zone const&) const = default;
    bool valid() const;
    bool always() const { return from <= 0 && to >= 100; }
};

// The zone as boxes and circles the simulator can test.
std::vector<Object> pieces(Zone const& zone);
// Puts the zones into the world, in place of the ones put there before. `percent` is the level percentage
// at every step since `startTick`. Call it before World::build.
void place(std::vector<Zone> const& zones, World& world, std::vector<float> const& percent, int startTick = 0);

// Where an object that moves is when the player gets to it.
Pose poseWhenMet(Track const& track, std::vector<Player> const& flight);

std::string writeZones(std::vector<Zone> const& zones);
std::vector<Zone> readZones(std::string const& text); // skips what it cannot read

} // namespace gdp
