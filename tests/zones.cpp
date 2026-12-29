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
static bool hits(World const& w, Player const& p, int tick = 1) {
    State s; s.p1 = p; return Simulator(w).forbidden(s, tick) != 0;
}

int main() {
    for (auto& of : Player::sizes) of = {15, 9}; // any will do, nobody moves here
    std::mt19937 rng(1);
    auto real = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };

    auto random = [&](int corners) { Ring r; for (int i = 0; i < corners; ++i) r.push_back({real(0, 150), real(100, 250)}); return r; };
    auto zoneOf = [](Rings shape) { Zone z; z.shape = std::move(shape); return z; };

    // The pieces that are tested cover exactly the drawn shape, whatever it looks like.
    int inside = 0, total = 0, differ = 0;
    for (int k = 0; k < 400; ++k) {
        Zone z = zoneOf({random(3 + k % 7)});                                             // also crosses itself
        if (k % 5 == 0) z.shape = rectangle({real(0, 150), real(100, 250)}, {real(0, 150), real(100, 250)});
        if (k % 5 == 1) z.shape = stroke(random(1 + k % 6), real(2, 20));                 // may enclose holes
        if (k % 5 == 2) z.shape = subtract(z.shape, ellipse({40, 130}, {110, 220}));
        if (!z.valid()) continue;
        World w; place({z}, w, {}); w.build();
        for (int i = 0; i < 60; ++i) {
            Player p; p.x = real(-20, 170); p.y = real(80, 270); p.mode = i % 2 ? Mode::Wave : Mode::Cube; p.mini = i % 4 < 2;
            const bool want = touches(z.shape, p.x, p.y, p.half()), got = hits(w, p);
            // Right at the edge rounding may decide either way.
            if (want != got && touches(z.shape, p.x, p.y, p.half() - .01f) == touches(z.shape, p.x, p.y, p.half() + .01f)) ++differ;
            inside += want; ++total;
        }
    }
    printf("shapes: %d of %d squares touch, %d differ\n", inside, total, differ);
    CHECK(differ == 0, "%d", differ); CHECK(inside > total / 10 && inside < total, "%d", inside);

    { // joining, cutting, growing: compared point by point with what they should do
        int wrong = 0;
        for (int k = 0; k < 150; ++k) {
            const Rings a{random(3 + k % 5)}, b = k % 2 ? stroke(random(3), 15) : Rings{random(4)};
            const Rings both = unite({a, b}), cut = subtract(a, b), more = grown(a, 10), less = grown(a, -6);
            auto parts = separate(both);
            for (int i = 0; i < 60; ++i) {
                const float x = real(-20, 170), y = real(80, 270);
                auto near_ = [&](Rings const& r) { return touches(r, x, y, .02f) != touches(r, x, y, 0); };
                if (near_(a) || near_(b)) continue; // on an outline
                const bool ina = touches(a, x, y, 0), inb = touches(b, x, y, 0);
                wrong += touches(both, x, y, 0) != (ina || inb);
                wrong += touches(cut, x, y, 0) != (ina && !inb);
                wrong += ina && !touches(more, x, y, 0);
                wrong += !ina && touches(less, x, y, 0);
                int in = 0; for (auto& p : parts) in += touches(p, x, y, 0);
                wrong += in != (ina || inb); // in exactly one part
            }
        }
        CHECK(wrong == 0, "%d", wrong);
        const Rings box = rectangle({30, 120}, {90, 180}), big = grown(box, 7.5f);
        CHECK(isRectangle(big) && boundsOf(big).left == 22.5f && boundsOf(big).top == 187.5f, "a rectangle stays one");
        CHECK(isRectangle(grown(big, -7.5f)) && grown(box, -31).empty(), "back, and away");
        CHECK(separate(subtract(box, rectangle({50, 100}, {60, 200}))).size() == 2, "cut in two");
        auto ring = subtract(box, rectangle({50, 140}, {60, 150}));
        CHECK(ring.size() == 2 && separate(ring).size() == 1 && !touches(ring, 55, 145, 3) && touches(ring, 55, 145, 6), "hole");
        const auto dot = boundsOf(stroke({{10, 10}}, 5)); CHECK(std::fabs(dot.left - 5) < .3f && std::fabs(dot.top - 15) < .3f, "dot");
        std::vector<Point> line; for (int i = 0; i <= 200; ++i) line.push_back({(float)i, i < 100 ? 0.f : (float)i - 100});
        CHECK(stroke(line, 10)[0].size() < 60, "%zu", stroke(line, 10)[0].size());
        CHECK(isRectangle(unite({rectangle({0, 0}, {30, 30}), rectangle({30, 0}, {60, 30})})), "side by side");
    }
    auto isBox = [](Rings const& r, float l, float d, float ri, float u) { auto b = boundsOf(r); return isRectangle(r) && b.left == l && b.bottom == d && b.right == ri && b.top == u; };
    { // the gap tool follows floor and ceiling
        Level l; l.wall(4, 0, 0); l.wall(4, 4, 9); l.wall(5, 0, 1); l.wall(5, 4, 9);
        auto one = gap(l.w.objects, {135, 170}, 125, 90, 600); CHECK(isBox(one, 125, 120, 135, 210), "between two blocks");
        auto two = gap(l.w.objects, {120, 170}, 180, 90, 600); auto b = boundsOf(two);
        CHECK(b.left == 120 && b.right == 180 && touches(two, 135, 130, 0) && !touches(two, 165, 130, 0) && touches(two, 165, 200, 0) && !touches(two, 135, 220, 0), "steps");
        auto open = gap(l.w.objects, {70, 170}, 110, 90, 600); CHECK(isBox(open, 70, 90, 110, 600), "ground to top");
        CHECK(gap(l.w.objects, {135, 100}, 140, 90, 600).empty(), "inside a block");
        l.wall(6, 0, 9); b = boundsOf(gap(l.w.objects, {120, 170}, 400, 90, 390)); CHECK(b.right == 180, "stops at the wall: %f", b.right);
        Level s; s.add(Kind::Slope, 4, 0, 30, 30); s.w.objects[0].slopeUp = true;
        auto up = gap(s.w.objects, {110, 200}, 160, 90, 300); CHECK(touches(up, 125, 97, 0) && !touches(up, 145, 113, 0) && touches(up, 145, 117, 0), "slope");
    }
    { // drawing again replaces what was there, without another scan
        Level l; l.wall(10, 4, 5); l.wall(11, 4, 5);
        Zone over = zoneOf(rectangle({300, 270}, {360, 400})), under = zoneOf(stroke({{310, 95}, {330, 150}, {350, 205}}, 8)); // slanted
        Player high, low; high.x = low.x = 330; high.y = 300; low.y = 150;
        auto closed = [&](std::vector<Zone> const& zones) { place(zones, l.w, {}); l.w.build(); return hits(l.w, high) + 2 * hits(l.w, low); };
        CHECK(closed({}) == 0, "none"); CHECK(closed({over}) == 1, "above"); CHECK(closed({under}) == 2, "below"); CHECK(closed({over, under}) == 3, "both");
        over.on = false; CHECK(closed({over, under}) == 2, "switched off");
        CHECK(closed({}) == 0 && l.w.objects.size() == 4, "removed");
    }
    { // one of the two icons
        Zone z = zoneOf(rectangle({0, 100}, {900, 130})); World w;
        for (int who : {1, 2, 3}) {
            z.players = (uint8_t)who; place({z}, w, {}); w.build(); Simulator sim(w);
            State s; s.dual = true; s.p1.x = s.p2.x = 300; s.p1.y = s.p2.y = 200;
            State a = s, b = s; a.p1.y = 115; b.p2.y = 115;
            CHECK((sim.forbidden(a, 0) != 0) == ((who & 1) != 0), "first, zone for %d", who); CHECK((sim.forbidden(b, 0) != 0) == ((who & 2) != 0), "second, zone for %d", who);
        }
    }
    { // what is drawn on screen is what counts
        int off = 0;
        for (int k = 0; k < 300; ++k) {
            const Rings r{random(3 + k % 6), random(3)};
            for (int i = 0; i < 40; ++i) { const float x = real(-20, 170), y = real(80, 270); int left = 0; for (float at : spans(r, y)) left += at < x; off += (left % 2 == 1) != touches(r, x, y, 0); }
        }
        CHECK(off == 0, "%d", off);
    }
    { // saving
        std::vector<Zone> zones{zoneOf(rectangle({1.5f, 2}, {30123.25f, 400})), zoneOf(subtract(rectangle({0, 0}, {90, 90}), ellipse({20, 20}, {50.5f, 60})))};
        zones[1].players = 2; zones[1].from = 12.5f; zones[1].to = 40; zones[1].on = false; zones[1].locked = true;
        CHECK(readZones(writeZones(zones)) == zones, "round trip"); CHECK(readZones("nonsense\n1 0 3 0\n1 0 9 0 100 3 1 1 2 2 3 3\n1 0 3 0 100 4 1 1 2 2 3 3\n").empty(), "damaged"); CHECK(readZones("").empty(), "empty");
    }
    { // a block that rises into place just before the player arrives is shown up there
        Track track; for (int t = 0; t < 400; ++t) track.push(t, {600, std::min(105.f, (float)t - 300), 0});
        std::vector<Player> flight(400); for (int t = 0; t < 400; ++t) flight[t].x = t * 1.5f;
        CHECK(std::fabs(poseWhenMet(track, flight).y - 99) < 3, "%f", poseWhenMet(track, flight).y);
    }
    printf(fails ? "%d checks failed\n" : "all checks passed\n", fails);
    return fails != 0;
}
