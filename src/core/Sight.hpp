// What the player gets to see: the camera and how clearly the obstacles are drawn.
//
// The camera is recorded while the part is scanned. A play that is higher or lower than the scan flight
// moves the camera with it, just as much as is needed to keep the icon in the picture.
#pragma once
#include "Search.hpp"
#include <memory>

namespace gdp {

// The visible part of the level. `x`, `y`: its centre, in level coordinates.
struct View { float x = 0, y = 0, halfWidth = 0, halfHeight = 0, angle = 0; float icon = 1; }; // icon: 0-1, how visible the player is

struct Screen {
    static constexpr int kStride = 12;                         // steps between two looks at the drawing of the objects
    std::vector<View> views;                                   // one per step; empty: not recorded
    std::vector<std::vector<std::pair<int, float>>> drawn;     // per object, 0-1 from a step on; empty: fully drawn
    void draw(int object, int tick, float clear);              // ticks must not decrease
};

struct SightOptions {
    float ahead = 330;       // units of level in front of the icon where no camera was recorded
    float margin = 90;       // units the camera keeps between the icon and the edge of the picture, assumed
    float detail = 30;       // units; the part of an obstacle that has to be seen, one block
    float place = 30;        // units by which an obstacle may miss where it seems to be heading, assumed
    double dim = 0.5;        // an opacity of a looks like a^dim: small differences count most when faint (Stevens' law)
    double before = 3;       // s that are looked at
};

// What a click depends on: the part of an object that is met at `tick`, or a place if `object` < 0.
struct Target { int object = -1; float x = 0, y = 0; int tick = 0; };

class Sight {
public:
    Sight(World const& world, Physics const& physics, Section const& section, std::vector<PathPoint> const& path, Screen const* screen, SightOptions const& options = {});
    // 0-1: how much a look at step `tick` tells about the target.
    double clear(Target const& target, int tick, Activations const& acts) const;
    // Seconds the target has been seen until step `tick`, each moment weighted with clear().
    double seen(Target const& target, int tick, Activations const& acts) const;
    int indexOf(int uid) const;
private:
    View viewAt(int tick) const;
    World const& m_world; Physics const& m_physics; Section const& m_section; std::vector<PathPoint> const& m_path;
    Screen const* m_screen; SightOptions m_options;
    std::vector<std::pair<int, int>> m_index;                  // uid, index; sorted
};

} // namespace gdp
