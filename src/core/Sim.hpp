// Fast, game-independent simulation of a Geometry Dash player (240 steps per second).
// Coordinates are the game's own: the ground is at y = 90.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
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
    RedPad = 34, RedOrb = 35, TriggerOrb = 36, DashOrb = 37, GravityDashOrb = 38, Swing = 41, GravityToggle = 42,
    SpiderOrb = 43, SpiderPad = 44, TeleportOrb = 46, AnimatedHazard = 47,
    Speed = 1000,        // speed portals; the speed index is in Object::speed
    TouchTrigger = 1001, // anything that changes the level when the player touches it
    Reverse = 1002, Rotate = 1003, Force = 1004,
    // Special blocks: waves slide on solids, no repeated jumps while holding, end of a dash,
    // the head may touch blocks, the head turns gravity.
    SlideBlock = 1005, NoHoldBlock = 1006, StopDashBlock = 1007, HeadBlock = 1008, FlipBlock = 1009,
    Forbidden = 1010,    // an area the user does not want plays to go through
};

enum class Mode : uint8_t { Cube, Ship, Ball, Ufo, Wave, Robot, Spider, Swing };
const char* modeName(Mode m);
bool isOrb(Kind k);
bool isPad(Kind k);

struct Object {
    int uid = 0;
    Kind kind = Kind::Solid;
    float x = 0, y = 0, w = 30, h = 30; // centre and full size of the hitbox
    float angle = 0;                    // radians, only used when `oriented`
    float radius = 0;                   // > 0: circular hazard
    bool oriented = false;
    bool oneWay = false;                // solid only from the player's own side: can be stood on, never kills
    bool byMiddle = false;              // filled in by World::build: a saw measured from the player's middle, not corners
    bool noBounds = false;              // portal without floor/ceiling limits
    bool flipped = false;               // faces down: gravity pads, spider orbs and pads
    bool slopeUp = false;               // slope rises to the right
    bool slopeCeiling = false;          // solid part is above the surface
    bool slopeHazard = false;
    int speed = 1;                      // 0..4 for speed portals
    float dashAngle = 0;                // radians, dash orbs
    float exitX = 0, exitY = 0;         // teleport portals
    bool multi = false;                 // orbs that every new click uses again
    bool keepX = false, keepY = false;  // teleports that leave the player's own x or y alone
    bool hasExit = false;
    int change = -1;                    // trigger orbs and touch triggers: index into World::changes
    bool reverse = false;               // also turns the player around
    bool flippedSide = false;           // `flipped` for players who move vertically
    float forceX = 0, forceY = 0;       // force blocks
    bool toSideways = false, toLeft = false, toFlipped = false; // Rotate: how the player moves afterwards
    float keepVy = 1, addVy = 0;        // Rotate: new vy = keepVy * vy + addVy
    int8_t held = 0;                    // 1: exists only while the button is down, -1: only while it is up
    float heldFrom = 0;                 // ... as soon as the player is past this x
    uint8_t players = 3;                // Forbidden: whom it concerns, 1 the first player, 2 the second, 3 both
    int surface = 0, surfaceSide = 0;   // filled in by World::build; the second for vertical movement
    float cosine = 1, sine = 0;         // of `angle`, filled in by World::build and place
};

// Where an object is at one step. In an Effect: the difference made by a trigger, where `on`
// is 0 for no difference, 1 for switched on and -1 for switched off.
struct Pose {
    float x = 0, y = 0, angle = 0; int8_t on = 1;
    bool operator==(Pose const&) const = default;
};
// Positions over time; a value holds until the next key.
struct Track {
    std::vector<std::pair<int, Pose>> keys;
    void push(int tick, Pose const& p) { if (keys.empty() || !(keys.back().second == p)) keys.push_back({tick, p}); }
    Pose at(int tick) const {
        size_t lo = 0, hi = keys.size();
        while (hi - lo > 1) { size_t mid = (lo + hi) / 2; (keys[mid].first <= tick ? lo : hi) = mid; }
        return keys[lo].second;
    }
};
struct Effect { int change; Track track; }; // the track starts at 0 when the player sets it off

// Triggers the player has set off so far, with the step from which they act.
struct Activations {
    static constexpr int kMax = 20;
    std::array<int, kMax> tick{};
    std::array<uint16_t, kMax> change{};
    uint8_t count = 0;
    bool has(int c) const { for (int i = 0; i < count; ++i) if (change[i] == c) return true; return false; }
    void add(int c, int t) { if (c >= 0 && count < kMax && !has(c)) { change[count] = (uint16_t)c; tick[count++] = t; } }
    bool operator==(Activations const&) const = default;
};

struct Player;
class World {
public:
    std::vector<Object> objects;
    // Recording of objects that move, turn or get toggled; empty for the others.
    std::vector<Track> tracks;
    std::vector<std::vector<Effect>> effects;
    struct Change {
        int settled = 0;                 // steps after which nothing moves any more
        int onClick = -1;                // the change that the next click brings about, for triggers that wait for one
    };
    // Per step: the game does not listen to player 1 (1) or 2 (2), as in cutscenes. build() adds 4 where that has
    // been so for a while; a press there counts as a failed play, before that it only does nothing.
    std::vector<uint8_t> locks;
    uint8_t lockAt(int tick) const { return tick >= 0 && tick < (int)locks.size() ? locks[tick] : 0; }
    void spreadLocks();
    bool sawsByMiddle = false;           // the level's "fix radius collision"
    bool clicksChange = false;           // filled in by build: there are such triggers
    std::vector<Change> changes;
    bool restricted = false;             // filled in by build: there are areas the user has ruled out
    bool revisits = false;               // filled in by build: the player may turn around, so any object may be come back to
    struct Back { float from, to; };
    std::vector<Back> backs;             // filled in by build: teleports to the left, from where to where
    std::vector<Back> tilts[2];          // filled in by build: where objects that are turned take room along the level, by x and by y
    // Whether the player, who is at x, has left this object behind for good. One that moves counts as past as soon as it is not here.
    bool past(int uid, float x, int tick, Activations const& acts, bool sideways) const;
    void forget(Player& p, int tick, Activations const& acts) const; // the ones in `used` that are past: plays that only differ in them are the same from here on
    std::vector<Object> headBlocks;      // filled in by build, by x: they matter before any solid is looked at
    template <class F> void headsNear(float x, float half, F&& f) const {
        auto it = std::lower_bound(headBlocks.begin(), headBlocks.end(), x - half - widestHead, [](Object const& o, float v) { return o.x < v; });
        for (; it != headBlocks.end() && it->x < x + half + widestHead; ++it) f(*it);
    }
    bool tilted = false;                 // filled in by build: some objects are turned, so the player's own angle counts
    bool vertical = false;               // the player may move vertically: also sort objects by y

    void build();
    // Calls f for every object around x (around y for vertical movement, with the object turned into
    // the player's frame).
    template <class F> void nearby(float at, float reach, int tick, Activations const& acts, bool sideways, F&& f) const {
        auto visit = [&](Grid const& grid, bool moves) {
            if (grid.cells.empty()) return;
            const int a = grid.cellOf(at - reach), b = grid.cellOf(at + reach);
            for (int c = a; c <= b; ++c)
                for (auto const& [i, first] : grid.cells[c]) {
                    if (c != a && first != c) continue; // wide objects sit in several cells: once is enough
                    if (!moves) {
                        if (sideways) f(static_cast<Object const&>(turned(objects[i]))); else f(objects[i]);
                        continue;
                    }
                    Object o = objects[i];
                    if (!place(i, tick, acts, o)) continue;
                    if (sideways) o = turned(o);
                    if (at - reach > o.x + extent(o) || at + reach < o.x - extent(o)) continue;
                    f(static_cast<Object const&>(o));
                }
        };
        visit(fixed[sideways], false);
        visit(moving[sideways], true);
    }
    // The same for what a player at (x, y) may touch in this step, much faster: most objects are sorted out by
    // where they are, and moving ones are placed once for all players of a step. `kReach` is what a player that is turned
    // takes up to the side, and the fastest step on top; `kRoom` is how far the player may still be moved up or down meanwhile. What `f` gets stays where it is until the next step.
    static constexpr float kReach = 27, kRoom = 25;
    template <class F> void around(float x, float y, int tick, Activations const& acts, bool sideways, F&& f) const {
        Near const& grid = touch[sideways];
        if (!grid.start.empty()) {
            const int c = grid.cellOf(x, y);
            auto const& list = sideways ? mirrored : objects;
            for (int k = grid.start[c], end = grid.start[c + 1]; k < end; ++k) {
                auto const& i = grid.items[k];
                if (std::fabs(x - i.x) <= i.w && std::fabs(y - i.y) <= i.h) f(list[i.object]);
            }
        }
        if (movers[sideways].cells.empty()) return;
        static thread_local std::array<Object, 512> own; static thread_local size_t next = 0;
        for (auto const& i : placedNear(x, tick, sideways)) {
            if (i.varies && acts.count) {
                Object& o = own[next++ % own.size()]; o = objects[i.object];
                if (!place(i.object, tick, acts, o)) { --next; continue; }
                if (sideways) o = turned(o);
                const float w = extent(o) + kReach, h = tall(o) + kReach + kRoom;
                if (std::fabs(x - o.x) <= w && std::fabs(y - o.y) <= h) f(static_cast<Object const&>(o));
            } else if (i.on && std::fabs(x - i.o.x) <= i.w && std::fabs(y - i.o.y) <= i.h) f(i.o);
        }
    }
    // Whether the object with this uid is still beside a player at x.
    bool beside(int uid, float x, int tick, Activations const& acts, bool sideways) const;
    // Mirrored at the diagonal: what was up is now to the right.
    static Object turned(Object o);
    // Half of what an object takes up to the sides, and upwards.
    static float extent(Object const& o);
    static float tall(Object const& o) { return o.radius > 0 || o.oriented ? extent(o) : o.h * .5f; }
    // Puts a copy of object `i` where it is at a step; false while it is switched off.
    bool place(int i, int tick, Activations const& acts, Object& o) const;

private:
    float widestHead = 0;
    static constexpr float kCell = 60.f;
    struct Grid {
        std::vector<std::vector<std::pair<int, int>>> cells; // object, its first cell
        float origin = 0;
        int cellOf(float x) const {
            int c = (int)((x - origin) / kCell);
            return c < 0 ? 0 : c >= (int)cells.size() ? (int)cells.size() - 1 : c;
        }
    };
    Grid fixed[2], moving[2]; // by x, by y
    // What can be touched from every cell of a fine grid.
    struct Near {
        struct Item { float x, y, w, h; int object; };
        static constexpr float kWide = 30, kHigh = 45;
        float left = 0, bottom = 0; int columns = 0, rows = 0;
        std::vector<int> start; std::vector<Item> items;
        int column(float x) const { return std::clamp((int)((x - left) / kWide), 0, columns - 1); }
        int row(float y) const { return std::clamp((int)((y - bottom) / kHigh), 0, rows - 1); }
        int cellOf(float x, float y) const { return column(x) * rows + row(y); }
    };
    struct Placed { Object o; float w, h; int object; bool on, varies; };
    Near touch[2];
    Grid movers[2];                      // moving objects by the cells from which they can ever be touched
    std::vector<Object> mirrored;        // `objects` for vertical movement
    std::vector<std::pair<int, int>> byUid;
    int serial = 0;                      // tells worlds apart in caches
    std::vector<Placed> const& placedNear(float x, int tick, bool sideways) const;
};

// Player coordinates are relative to the direction of movement: x along it, y across it. They
// equal the level's coordinates, or are swapped while the gameplay is rotated ("sideways").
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
    // Click limit (first player only). Every click adds Simulator::clickCost, every step takes one off.
    uint8_t strain = 0;
    uint8_t wait = 0;              // steps until the finger can click again at all
    bool mini = false, flipped = false, grounded = false, rising = false, boosted = false;
    bool button = false;           // physical button
    bool buffered = false;         // button counts as held for the physics
    bool fresh = false;            // click not consumed by an orb or a jump yet
    bool dashing = false, robotReleased = false, onSlope = false, dead = false;
    bool left = false;             // moves towards smaller x
    bool sideways = false;
    bool noHold = false;           // inside a block that stops repeated jumps
    int slope = 0; int8_t slopeSide = 0; // the slope ridden last and whether it was a floor (1) or a ceiling (-1)
    uint8_t settling = 0;          // steps in which a change of mode or gravity is still forgiven under slopes
    float turn = 0;                // angle of the player's box in radians
    bool stood = false;            // has touched the ground since the last jump, orb or pad
    bool whirls = false;           // the ball spins at the pace it has in the air
    float anchor = 0;              // y at which the gameplay was rotated

    float worldX() const { return sideways ? y : x; }
    float worldY() const { return sideways ? x : y; }
    float ahead() const { return left ? -1.f : 1.f; }

    float half() const { return mode == Mode::Wave ? (mini ? 3.f : 5.f) : mode == Mode::Spider ? (mini ? 8.1f : 13.5f) : (mini ? 9.f : 15.f); }
    float dir() const { return flipped ? -1.f : 1.f; }
};

struct Shot; // see Game.hpp
using ShotPtr = std::shared_ptr<Shot const>;
class Game;

struct State {
    Player p1, p2;
    bool dual = false;
    uint8_t turns = 0;             // how often the direction of movement has changed
    Activations acts;
    ShotPtr shot;                  // the same player as the game keeps it, if the game does the steps
    bool dead() const { return p1.dead || (dual && p2.dead); }
};

// What a step did that defines the type of play.
enum class EventKind : uint8_t { None, Jump, Flip, SpiderJump, Orb, Pad, Teleport, Route, Trigger, Portal };
struct Event { EventKind kind = EventKind::None; int id = 0;
    bool operator==(Event const& o) const { return kind == o.kind && id == o.id; } };

struct StepInfo {
    std::array<Event, 8> events; int count = 0;
    int killer = 0;                // uid of the object that ended the play, 0 for the limits of the play area
    int transitions = 0;           // mode, gravity, speed, size changes from portals
    bool turned = false;           // an object changed the player's gravity
    bool turnedOnClick = false;    // ... an orb at the moment of the click
    void add(EventKind k, int id) { if (count < (int)events.size()) events[count++] = {k, id}; }
};

struct Physics {
    float jump[5]    = {10.62f, 11.180032f, 11.42f, 11.23f, 11.23f};
    float gravity[5] = {0.9422f, 0.958199f, 0.955556f, 0.96f, 0.96f};
    float xSpeed[5]  = {4.186f, 5.193f, 6.457f, 7.8f, 9.6f}; // units per 1/60 s
    bool hangs = false; // upside down cubes and balls can still jump just after leaving a ceiling (levels without "fix gravity bug")
};

class Simulator {
public:
    World const* world;
    Physics physics;
    Game* game = nullptr;          // does the steps in place of the simulation, for states with a `shot`
    // Fastest clicking a player can keep up, as steps per click; 0 = no limit. Two or three clicks may
    // come faster than that, as in a double click. A click that comes too soon counts as a failed play.
    int clickCost = kTps / 15;
    bool rested(Player const& p) const { return p.wait == 0 && p.strain <= 2 * clickCost; }
    explicit Simulator(World const& w) : world(&w) {}
    // Advances one step with the button up or down during it. `tick` is the absolute step index.
    void step(State& s, bool button, int tick, StepInfo* info = nullptr) const;
    // What comes before a step: clicks are counted, and the button may not get through. False if that ends the play.
    bool press(State& s, bool& button, int tick) const;
    // An area the user has ruled out and that one of the players touches; 0 if there is none.
    int forbidden(State const& s, int tick) const;
    // Floor and ceiling a portal at height y creates for a mode.
    static void corridor(Player& p, float portalY, bool noBounds, bool dual);

private:
    void advance(State& s, Player& p, bool button, int tick, StepInfo& info) const;
    void jumpAndGravity(State& s, Player& p, bool clicked, int tick, StepInfo& info) const;
    void collide(State& s, Player& p, int tick, StepInfo& info) const;
    void orb(State& s, Player& p, Object const& o, int tick, StepInfo& info) const;
    void pad(State& s, Player& p, Object const& o, int tick, StepInfo& info) const;
    void portal(State& s, Player& p, Object const& o, StepInfo& info) const;
    void spider(State& s, Player& p, int tick) const;
    static void turnAround(State& s, Player& p);
    void rotate(State& s, Player& p, Object const& o) const;
};

} // namespace gdp
