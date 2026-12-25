// Areas the user has marked as "not this way". The search treats touching one like touching a spike.
#pragma once
#include "Sim.hpp"
#include <string>
#include <vector>

namespace gdp {

struct Point { float x = 0, y = 0; bool operator==(Point const&) const = default; };

struct Zone {
    std::vector<Point> points;      // in level coordinates
    float radius = 0;               // 0: the points are the corners of a filled shape; > 0: a brush stroke along them
    uint8_t players = 3;            // 1 = first player, 2 = second player, 3 = both
    float from = 0, to = 100;       // level percentages between which the zone counts
    bool on = true;
    bool operator==(Zone const&) const = default;

    bool valid() const { return points.size() >= (radius > 0 ? 1u : 3u); }
    bool always() const { return from <= 0 && to >= 100; }
    struct Bounds { float left, bottom, right, top; };
    Bounds bounds() const;
    // Whether a square around (x, y) touches the zone; with half = 0, whether the point is in it.
    bool touches(float x, float y, float half) const;
    // Where a horizontal line runs inside the zone: starts and ends in turn. For drawing.
    std::vector<float> spans(float y) const;
    // Moves one corner. Upright rectangles stay rectangles.
    void movePoint(size_t i, Point to);
    bool upright() const; // a rectangle along the axes
};

Zone rectangle(Point a, Point b);
// Leaves out points that change the line by less than `tolerance`.
std::vector<Point> simplified(std::vector<Point> const& line, float tolerance);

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
