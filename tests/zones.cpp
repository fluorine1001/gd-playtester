#include "../src/core/Search.hpp"
#include "../src/core/Zones.hpp"
#include <cmath>
#include <cstdio>
#include <random>
using namespace gdp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d %s  ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)

struct Level {
    World w; int uid = 1;
    void add(Kind k, float bx, float by, float ww, float hh) {
        Object o; o.uid = uid++; o.kind = k; o.x = bx * 30 + 15; o.y = 90 + by * 30 + 15; o.w = ww; o.h = hh; w.objects.push_back(o);
    }
    void wall(float x, float y0, float y1) { for (float y = y0; y <= y1; ++y) add(Kind::Solid, x, y, 30, 30); }
};
static Section section(float endBlock, Mode m = Mode::Cube) {
    Section s; s.start.p1.y = 105; s.start.p1.grounded = true; s.start.p1.mode = m;
    if (m != Mode::Cube) Simulator::corridor(s.start.p1, 240, false, false);
    s.endX = endBlock * 30; return s;
}
static SearchResult search(Level l, Section const& s, std::vector<Zone> const& zones, std::vector<float> const& percent = {}) {
    place(zones, l.w, percent); l.w.build();
    Simulator sim(l.w); return findPlays(sim, s);
}
static bool hits(World const& w, Player p, int tick = 1) { // a dead stop: does the simulator see a zone here?
    bool hit = false;
    w.nearby(p.x, p.half() + 2, tick, {}, false, [&](Object const& o) {
        World one; one.objects = {o}; one.build();
        Simulator sim(one); for (float& v : sim.physics.xSpeed) v = 0;
        State s; s.p1 = p; s.p1.floor = -1e9f; s.p1.grounded = false; s.p1.dashing = true; // keeps it from falling
        sim.step(s, false, tick); hit |= s.dead();
    });
    return hit;
}

int main() {
    std::mt19937 rng(1);
    auto real = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };

    // The pieces given to the simulator cover exactly the drawn shape, whatever it looks like.
    int inside = 0, total = 0, differ = 0;
    for (int k = 0; k < 400; ++k) {
        Zone z; const int n = 3 + k % 7;
        if (k % 5 == 0) z = rectangle({real(0, 150), real(100, 250)}, {real(0, 150), real(100, 250)});
        else for (int i = 0; i < n; ++i) z.points.push_back({real(0, 150), real(100, 250)}); // also crosses itself
        if (k % 3 == 1) z.radius = real(2, 20);
        World w; place({z}, w, {}); w.build();
        for (int i = 0; i < 60; ++i) {
            Player p; p.x = real(-20, 170); p.y = real(80, 270); p.mode = i % 2 ? Mode::Wave : Mode::Cube; p.mini = i % 4 < 2;
            const bool want = z.touches(p.x, p.y, p.half()), got = hits(w, p);
            // Right at the edge rounding may decide either way.
            if (want != got && z.touches(p.x, p.y, p.half() - .01f) == z.touches(p.x, p.y, p.half() + .01f)) ++differ;
            inside += want; ++total;
        }
    }
    printf("shapes: %d of %d squares touch, %d differ\n", inside, total, differ);
    CHECK(differ == 0, "%d", differ); CHECK(inside > total / 5 && inside < total, "%d", inside);

    { // two ways around a block for a ship: each can be ruled out, and both
        Level l; l.wall(10, 4, 5); l.wall(11, 4, 5);
        auto s = section(16, Mode::Ship);
        Zone over = rectangle({300, 270}, {360, 400}), under; // a slanted stroke
        under.radius = 8; under.points = {{310, 95}, {330, 150}, {350, 205}};
        auto ways = [&](SearchResult const& r) { int w = 0; for (auto& g : r.groups) for (auto& p : g.path) if (std::fabs(p.x - 330) < 2) w |= p.y > 240 ? 1 : 2; return w; };
        CHECK(ways(search(l, s, {})) == 3, "both ways");
        CHECK(ways(search(l, s, {over})) == 2, "only below"); CHECK(ways(search(l, s, {under})) == 1, "only above");
        auto none = search(l, s, {over, under}); CHECK(!none.reachable && none.groups.empty(), "none");
        over.on = false; CHECK(ways(search(l, s, {over, under})) == 1, "switched off");
        // Only counts while the player is between the two percentages: 0.1 % per step here.
        over.on = true; std::vector<float> percent; for (int t = 0; t < 1000; ++t) percent.push_back(t * .1f);
        auto when = [&](float from, float to) { over.from = from; over.to = to; return ways(search(l, s, {over}, percent)); };
        CHECK(when(0, 5) == 3, "over before"); CHECK(when(60, 100) == 3, "not yet"); CHECK(when(10, 40) == 2, "during");
        CHECK(when(0, 40) == 2, "from the start"); CHECK(when(10, 100) == 2, "until the end");
        // Drawing again replaces what was there, without another scan.
        over.from = 0; over.to = 100;
        place({over}, l.w, {}); l.w.build(); place({under}, l.w, {}); l.w.build(); Simulator sim(l.w);
        CHECK(ways(findPlays(sim, s)) == 1, "replaced"); place({}, l.w, {}); l.w.build(); CHECK(l.w.objects.size() == 4, "removed");
    }
    { // one of the two icons
        Zone z = rectangle({0, 100}, {900, 130}); World w;
        for (int who : {1, 2, 3}) {
            z.players = (uint8_t)who; place({z}, w, {}); w.build(); Simulator sim(w);
            State s; s.dual = true; s.p1 = section(1, Mode::Ship).start.p1; s.p2 = s.p1; s.p1.x = s.p2.x = 300; s.p1.y = s.p2.y = 200;
            State a = s, b = s; a.p1.y = 115; b.p2.y = 115;
            sim.step(a, false, 0); sim.step(b, false, 0);
            CHECK(a.dead() == ((who & 1) != 0), "first, zone for %d", who); CHECK(b.dead() == ((who & 2) != 0), "second, zone for %d", who);
        }
    }
    { // what is drawn on screen is what counts
        int off = 0;
        for (int k = 0; k < 300; ++k) {
            Zone z; for (int i = 0; i < 1 + k % 6 + (k % 2 ? 0 : 2); ++i) z.points.push_back({real(0, 150), real(100, 250)});
            if (k % 2) z.radius = real(2, 30);
            for (int i = 0; i < 40; ++i) {
                const float x = real(-20, 170), y = real(80, 270); int left = 0; for (float at : z.spans(y)) left += at < x;
                off += (left % 2 == 1) != z.touches(x, y, 0);
            }
        }
        CHECK(off == 0, "%d", off);
    }
    { // pulling any corner of a rectangle keeps it a rectangle
        for (int i = 0; i < 4; ++i) for (bool turned : {false, true}) {
            Zone z = rectangle({30, 120}, {90, 180}); if (turned) std::swap(z.points[1], z.points[3]);
            const Point stays = z.points[(i + 2) % 4]; z.movePoint(i, {200, 300});
            CHECK(z.upright() && z.points[i] == (Point{200, 300}) && z.points[(i + 2) % 4] == stays && pieces(z).size() == 1, "corner %d", i);
        }
        Zone z; z.points = {{0, 0}, {30, 5}, {10, 40}}; z.movePoint(1, {60, 60}); CHECK(z.points[0] == (Point{0, 0}) && z.points[2] == (Point{10, 40}), "free");
    }
    { // saving
        std::vector<Zone> zones{rectangle({1.5f, 2}, {30123.25f, 400})}; Zone stroke; stroke.points = {{1, 2}, {3.1f, 4}}; stroke.radius = 7.5f; stroke.players = 2; stroke.from = 12.5f; stroke.to = 40; stroke.on = false;
        zones.push_back(stroke);
        CHECK(readZones(writeZones(zones)) == zones, "round trip"); CHECK(readZones("nonsense\n1 3 0\n1 9 0 100 0 1 1 2 2 3 3\n").empty(), "damaged"); CHECK(readZones("").empty(), "empty");
    }
    { // brush strokes keep their shape with fewer points
        std::vector<Point> line; for (int i = 0; i <= 200; ++i) line.push_back({(float)i, i < 100 ? 0.f : (float)i - 100});
        auto s = simplified(line, 1); CHECK(s.size() <= 4 && s.front() == line.front() && s.back() == line.back(), "%zu", s.size());
    }
    { // a block that rises into place just before the player arrives is shown up there
        Track track; for (int t = 0; t < 400; ++t) track.push(t, {600, std::min(105.f, (float)t - 300), 0});
        std::vector<Player> flight(400); for (int t = 0; t < 400; ++t) flight[t].x = t * 1.5f;
        CHECK(std::fabs(poseWhenMet(track, flight).y - 99) < 3, "%f", poseWhenMet(track, flight).y);
    }
    printf(fails ? "%d checks failed\n" : "all checks passed\n", fails);
    return fails != 0;
}
