// Fast, game-independent simulation of a Geometry Dash player (240 steps per second).
// Coordinates are the game's own: the ground is at y = 90.
#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace gdp {

constexpr int kTps = 240;
constexpr float kGroundY = 90.f;

// Same numbering as the game's GameObjectType, so the mod can cast directly.
enum class Kind : int {
    Solid = 0, Hazard = 2, GravityUp = 3, GravityDown = 4, Ship = 5, Cube = 6, Decoration = 7,
    YellowPad = 8, PinkPad = 9, GravityPad = 10, YellowOrb = 11, PinkOrb = 12, GravityOrb = 13,
    Ball = 16, SizeNormal = 17, SizeMini = 18, Ufo = 19, Breakable = 21, Dual = 23, Solo = 24,
    Slope = 25, Wave = 26, Robot = 27, Teleport = 28, GreenOrb = 29, BlackOrb = 32, Spider = 33,
    RedPad = 34, RedOrb = 35, DashOrb = 37, GravityDashOrb = 38, Swing = 41, GravityToggle = 42,
    SpiderOrb = 43, SpiderPad = 44, AnimatedHazard = 47,
    Speed = 1000, // speed portals; the speed index is in Object::speed
};

enum class Mode : uint8_t { Cube, Ship, Ball, Ufo, Wave, Robot, Spider, Swing };
const char* modeName(Mode m);

struct Object {
    int uid = 0;
    Kind kind = Kind::Solid;
    float x = 0, y = 0, w = 30, h = 30; // centre and full size of the hitbox
    float angle = 0;                    // radians, only used when `oriented`
    float radius = 0;                   // > 0: circular hazard
    bool oriented = false;
    bool noBounds = false;              // portal without floor/ceiling limits
    bool flipped = false;               // faces down: gravity pads, spider orbs and pads
    bool slopeUp = false;               // slope rises to the right
    bool slopeCeiling = false;          // solid part is above the surface
    bool slopeHazard = false;
    int speed = 1;                      // 0..4 for speed portals
    float dashAngle = 0;                // radians, dash orbs
    float exitX = 0, exitY = 0;         // teleport portals
    bool hasExit = false;
    int surface = 0;                    // filled in by World::build
};

// Position of an object that moves, rotates or is toggled, at one step.
struct Placement { int object; float x, y, angle; };

class World {
public:
    std::vector<Object> objects;
    // Optional recording of everything that is not static. moving[i] marks objects that must
    // be looked up in `timeline[tick - timelineStart]`; objects missing there are switched off.
    std::vector<char> moving;
    std::vector<std::vector<Placement>> timeline;
    int timelineStart = 0;

    void build();
    template <class F> void nearby(float x, float reach, int tick, F&& f) const {
        if (!columns.empty()) {
            int a = columnOf(x - reach), b = columnOf(x + reach);
            for (int c = a; c <= b; ++c)
                for (int i : columns[c]) {
                    // Wide objects sit in several columns: report them only once.
                    int first = columnOf(objects[i].x - extent(objects[i]));
                    if (c == a || first == c) f(objects[i]);
                }
        }
        if (timeline.empty()) return;
        int t = tick - timelineStart;
        if (t < 0) t = 0;
        if (t >= (int)timeline.size()) t = (int)timeline.size() - 1;
        for (auto const& p : timeline[t]) {
            Object o = objects[p.object];
            o.x = p.x; o.y = p.y; o.angle = p.angle;
            f(static_cast<Object const&>(o));
        }
    }

private:
    static constexpr float kColumn = 60.f;
    std::vector<std::vector<int>> columns;
    float originX = 0;
    static float extent(Object const& o);
    int columnOf(float x) const {
        int c = (int)((x - originX) / kColumn);
        return c < 0 ? 0 : c >= (int)columns.size() ? (int)columns.size() - 1 : c;
    }
};

struct Player {
    float x = 0, y = 105;
    double vy = 0;                 // units per 1/60 s before the 0.9 time factor, up is positive
    float floor = kGroundY, ceil = 1e9f;
    float slopeVy = 0;             // velocity given by the slope being ridden
    float dash = 0;                // dy per dx while dashing
    float robotTime = 0;
    std::array<int, 6> used{};     // most recently activated objects
    int surface = 0;               // surface stood on (0 = ground)
    Mode mode = Mode::Cube;
    uint8_t speed = 1, usedPos = 0;
    uint8_t cooldown = 0;          // steps until the next click is allowed (first player only)
    bool mini = false, flipped = false, grounded = false, rising = false, boosted = false;
    bool button = false;           // physical button
    bool buffered = false;         // button counts as held for the physics
    bool fresh = false;            // click not consumed by an orb or a jump yet
    bool dashing = false, robotReleased = false, onSlope = false, dead = false;

    float half() const { return mode == Mode::Wave ? (mini ? 3.f : 5.f) : (mini ? 9.f : 15.f); }
    float dir() const { return flipped ? -1.f : 1.f; }
};

struct State {
    Player p1, p2;
    bool dual = false;
    bool dead() const { return p1.dead || (dual && p2.dead); }
};

// What a step did that defines the type of play.
enum class EventKind : uint8_t { None, Jump, Flip, SpiderJump, Orb, Pad, Teleport, Route };
struct Event { EventKind kind = EventKind::None; int id = 0;
    bool operator==(Event const& o) const { return kind == o.kind && id == o.id; } };

struct StepInfo {
    std::array<Event, 4> events; int count = 0;
    int transitions = 0;           // mode, gravity, speed, size changes from portals
    void add(EventKind k, int id) { if (count < 4) events[count++] = {k, id}; }
};

struct Physics {
    float jump[5]    = {10.62f, 11.180032f, 11.42f, 11.23f, 11.23f};
    float gravity[5] = {0.9422f, 0.958199f, 0.955556f, 0.96f, 0.96f};
    float xSpeed[5]  = {4.186f, 5.193f, 6.457f, 7.8f, 9.6f}; // units per 1/60 s
};

class Simulator {
public:
    World const* world;
    Physics physics;
    // Fastest clicking a player can do. A click that comes too soon counts as a failed play.
    int minPressGap = kTps / 15;
    explicit Simulator(World const& w) : world(&w) {}
    // Advances one step with the button up or down during it. `tick` is the absolute step index.
    void step(State& s, bool button, int tick, StepInfo* info = nullptr) const;
    // Floor and ceiling a portal at height y creates for a mode.
    static void corridor(Player& p, float portalY, bool noBounds, bool dual);

private:
    void advance(Player& p, bool button, int tick, StepInfo& info) const;
    void jumpAndGravity(Player& p, int tick, StepInfo& info) const;
    void collide(State& s, Player& p, int tick, StepInfo& info) const;
    void orb(Player& p, Object const& o, int tick, StepInfo& info) const;
    void pad(Player& p, Object const& o, int tick, StepInfo& info) const;
    void portal(State& s, Player& p, Object const& o, StepInfo& info) const;
    void spider(Player& p, int tick) const;
};

} // namespace gdp
