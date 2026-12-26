#include "../src/core/Difficulty.hpp"
#include <algorithm>
#include <cstdio>
#include <random>
#include <set>
#include <string>
using namespace gdp;

struct Level {
    World w; int uid = 1;
    Object& add(Kind k, float bx, float by, float ww, float hh) { // block coordinates, centre of the cell
        Object o; o.uid = uid++; o.kind = k; o.x = bx * 30 + 15; o.y = 90 + by * 30 + 15; o.w = ww; o.h = hh;
        w.objects.push_back(o); return w.objects.back();
    }
    void block(float x, float y) { add(Kind::Solid, x, y, 30, 30); }
    void spike(float x, float y) { add(Kind::Hazard, x, y, 6, 12); }
    void wall(float x, float y0, float y1) { for (float y = y0; y <= y1; ++y) block(x, y); }
};
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d %s  ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)

static Section section(float endBlock, Mode m = Mode::Cube) {
    Section s; s.start.p1.x = 0; s.start.p1.y = 105; s.start.p1.grounded = true; s.start.p1.mode = m;
    if (m != Mode::Cube && m != Mode::Robot) Simulator::corridor(s.start.p1, 90 + 150, false, false);
    s.endX = endBlock * 30; return s;
}
static void show(const char* name, SearchResult const& r) {
    printf("%-14s %5.2fs nodes=%d ticks=%d groups=%zu of %.6g%s unconfirmed=%d%s\n", name, r.seconds, r.nodes, r.ticks, r.groups.size(), r.types, r.counted ? "" : "+", r.unconfirmed, r.coarse ? " coarse" : "");
    for (size_t i = 0; i < r.groups.size() && i < 6; ++i) {
        auto& g = r.groups[i];
        Difficulty d = rate(g, r, Physics{});
        printf("   #%zu D=%.1f L24=%.1f peak=%.1f [", i, d.rating, d.precision24h, d.peak);
        for (double v : d.share) printf("%.1f ", v);
        printf("] ");
        for (auto& e : g.type) printf("%d:%d ", (int)e.kind, e.id);
        printf(" |");
        for (auto& in : g.inputs) printf(" %c%d[-%d+%d%s]", in.press ? 'P' : 'R', in.tick, in.early, in.late, in.free ? " free" : "");
        puts("");
    }
}
static void checkGroups(const char* name, Simulator const& sim, Section const& s, SearchResult const& r) {
    CHECK(r.reachable && !r.groups.empty(), "%s", name);
    std::set<std::vector<std::pair<int, int>>> words;
    for (auto& g : r.groups) {
        CHECK(g.exact, "%s", name);
        std::vector<int> presses; // 15 clicks per second, with up to three in quick succession
        for (auto& in : g.inputs) if (in.press) presses.push_back(in.tick);
        for (size_t i = 1; i < presses.size(); ++i) CHECK(presses[i] - presses[i - 1] >= 5, "%s gap %d", name, presses[i] - presses[i - 1]);
        for (size_t i = 3; i < presses.size(); ++i) CHECK(presses[i] - presses[i - 3] >= 16, "%s burst %d", name, presses[i] - presses[i - 3]);
        State st = s.start; // replay
        for (size_t i = 1; i < g.path.size(); ++i) sim.step(st, g.path[i].button, s.startTick + (int)i - 1);
        CHECK(!st.dead() && s.reached(st), "%s replay x=%f", name, st.p1.x);
    }
}
// Random plays that survive must be covered: same clicks, with timings inside a known type.
static void randomCover(const char* name, Simulator const& sim, Section const& s, SearchResult const& r, int tries, double flip) {
    std::mt19937 rng(7); std::uniform_real_distribution<> u(0, 1);
    std::set<std::set<std::pair<int, int>>> known; // the objects used; in what order does not matter
    for (auto& g : r.groups) { std::set<std::pair<int, int>> w; for (auto& e : g.type) if (e.kind != EventKind::Route) w.insert({(int)e.kind, e.id}); known.insert(w); }
    int wins = 0, missing = 0;
    for (int t = 0; t < tries; ++t) {
        State st = s.start; bool b = false; std::set<std::pair<int, int>> w;
        for (int i = 0; i < 6000 && !st.dead() && !s.reached(st, 60); ++i) {
            if (u(rng) < flip) b = !b;
            StepInfo info; sim.step(st, b, i, &info);
            if (!s.reached(st, -25)) for (int e = 0; e < info.count; ++e) if (auto k = info.events[e].kind; k == EventKind::Orb || k == EventKind::Pad || k == EventKind::Teleport || k == EventKind::Trigger || k == EventKind::Portal) w.insert({(int)k, info.events[e].id});
        }
        if (st.dead()) continue;
        ++wins; if (!known.count(w)) ++missing;
    }
    printf("   random: %d wins, %d of an unlisted type%s\n", wins, missing, r.complete ? "" : " (list is not complete)");
    if (r.complete) CHECK(missing == 0, "%s", name);
    CHECK(wins == 0 || r.reachable, "%s", name);
}

int main(int argc, char** argv) {
    std::string only = argc > 1 ? argv[1] : "";
    { // known jump: about 1.94 blocks high, 3.6 blocks long at normal speed
        World w; Simulator sim(w); State s = section(1).start; float top = 0; int t = 0;
        sim.step(s, true, 0); do { sim.step(s, false, ++t); top = std::max(top, s.p1.y); } while (!s.p1.grounded);
        printf("jump height %.2f length %.2f\n", (top - 105) / 30, s.p1.x / 30);
        CHECK(top - 105 > 60 && top - 105 < 70, "%f", top); CHECK(s.p1.x > 130 && s.p1.x < 140, "%f", s.p1.x);
    }
    auto run = [&](const char* name, Level& l, Section s, int tries = 20000, double flip = 0.02) {
        if (!only.empty() && std::string(name).find(only) == std::string::npos) return SearchResult{};
        l.w.build(); Simulator sim(l.w); auto r = findPlays(sim, s); show(name, r); checkGroups(name, sim, s, r); randomCover(name, sim, s, r, tries, flip); return r;
    };
    SearchOptions hurry; hurry.maxSeconds = 2; // for sections without a way through
    { Level l; l.spike(8, 0); run("one spike", l, section(12)); }
    { Level l; l.spike(8, 0); l.spike(9, 0); l.spike(10, 0); run("triple", l, section(14)); }
    { Level l; for (int x = 8; x < 11; ++x) l.block(x, 0); l.spike(11, 0); l.spike(12, 0); run("platform", l, section(16)); }
    { Level l; for (int x = 6; x < 14; ++x) l.spike(x, 0); l.add(Kind::YellowOrb, 8.2f, 2, 36, 36); l.add(Kind::PinkOrb, 8.2f, 3, 36, 36); run("orbs", l, section(18), 40000, 0.03); }
    { Level l; l.wall(10, 3, 6); auto r = run("ship pillar", l, section(20, Mode::Ship), 20000, 0.05); if (only.empty()) CHECK(r.groups.size() == 2, "routes %zu", r.groups.size()); }
    for (float x : {8.f, 10.f, 14.f}) for (bool stands : {false, true}) { // over it and under it, wherever it is
        Level l; l.wall(x, 4, 5); l.wall(x + 1, 4, 5); auto s = section(16, Mode::Ship); s.start.p1.grounded = stands;
        auto r = run("block", l, s, 20000, 0.05); if (!r.nodes) continue;
        CHECK(r.groups.size() == 2, "around a block at %.0f: %zu", x, r.groups.size());
    }
    { Level l; l.wall(8, 0, 3); l.wall(8, 6, 9); l.wall(14, 0, 1); l.wall(14, 4, 9); auto r = run("ship gaps", l, section(20, Mode::Ship), 20000, 0.05); if (only.empty()) CHECK(r.groups.size() == 1, "%zu", r.groups.size()); }
    { Level l; l.wall(8, 0, 3); l.wall(8, 5, 9); l.wall(12, 0, 5); l.wall(12, 7, 9); run("wave", l, section(18, Mode::Wave), 20000, 0.05); }
    { Level l; l.wall(8, 4, 4); l.wall(14, 0, 3); run("ufo", l, section(20, Mode::Ufo), 20000, 0.05); }
    { Level l; l.wall(8, 4, 4); run("swing", l, section(16, Mode::Swing), 20000, 0.05); }
    { Level l; l.spike(6, 0); l.spike(12, 7); run("ball", l, section(18, Mode::Ball)); }
    { Level l; l.spike(6, 0); l.spike(12, 8); run("spider", l, section(18, Mode::Spider)); }
    { Level l; l.block(8, 0); l.block(8, 1); l.block(8, 2); run("robot", l, section(12, Mode::Robot)); }
    { Level l; for (int x = 8; x < 11; ++x) { auto& o = l.add(Kind::Slope, x, x - 8, 30, 30); o.slopeUp = true; } for (int x = 11; x < 14; ++x) l.block(x, 2); run("slope", l, section(20), 10000); }
    { Level l; auto& d = l.add(Kind::Dual, 4, 3, 30, 90); (void)d; l.spike(9, 0); l.spike(15, 9); run("dual", l, section(20)); }
    // Every way through must use the trigger, and does so in the exact simulation.
    auto needs = [&](const char* name, SearchResult const& r, EventKind kind) {
        for (auto& g : r.groups) CHECK(std::any_of(g.events.begin(), g.events.end(), [&](Event const& e) { return e.kind == kind; }), "%s", name);
    };
    auto change = [](Level& l, Object& o, int settled) { o.change = (int)l.w.changes.size(); l.w.changes.push_back({settled}); return o.change; };
    { // a trigger orb that switches a wall off
        Level l; int c = change(l, l.add(Kind::TriggerOrb, 8, 2, 36, 36), 0); l.wall(14, 0, 40);
        l.w.effects.resize(l.w.objects.size());
        for (size_t i = 1; i < l.w.objects.size(); ++i) { Effect e{c, {}}; e.track.push(0, {0, 0, 0, -1}); l.w.effects[i].push_back(e); }
        needs("trigger orb", run("trigger orb", l, section(18), 40000, 0.03), EventKind::Trigger); }
    { // touching a trigger in the air slowly pulls long spikes into the ground
        Level l; int c = change(l, l.add(Kind::TouchTrigger, 7, 2, 30, 30), 80); for (int x = 14; x < 22; ++x) l.spike(x, 0);
        l.w.effects.resize(l.w.objects.size());
        for (size_t i = 1; i < l.w.objects.size(); ++i) { Effect e{c, {}}; for (int t = 0; t <= 80; ++t) e.track.push(t, {0, -t * .5f, 0, 0}); l.w.effects[i].push_back(e); }
        needs("touch trigger", run("touch trigger", l, section(26)), EventKind::Trigger); }
    { // turn around and run back over the same spike
        Level l; l.spike(9, 0); l.add(Kind::Reverse, 16, 5, 30, 300); auto s = section(4); s.endLeft = true; s.endTurns = 1;
        auto r = run("reverse", l, s); for (auto& g : r.groups) CHECK(g.path.back().x < 130, "%f", g.path.back().x); }
    { // up along a wall on the right, with a spike on it
        Level l; auto& o = l.add(Kind::Rotate, 12, 0, 30, 60); o.toSideways = true; o.toFlipped = true;
        l.wall(15, 0, 40); l.add(Kind::Hazard, 14, 14, 12, 6); l.w.vertical = true;
        auto s = section(0); s.endX = 90 + 22 * 30; s.endSideways = true; s.endTurns = 1;
        auto r = run("rotated", l, s); for (auto& g : r.groups) CHECK(g.path.back().x > 340 && g.path.back().y > 700, "end"); }
    { // the only way over the spikes is an orb that teleports past them
        Level l; for (int x = 9; x < 20; ++x) l.spike(x, 0); auto& o = l.add(Kind::TeleportOrb, 8, 2, 36, 36); o.exitX = 640; o.exitY = 180; o.hasExit = true;
        needs("teleport orb", run("teleport orb", l, section(26), 40000, 0.03), EventKind::Orb); }
    { // long spikes under an updraft
        Level l; for (int x = 9; x < 16; ++x) { l.spike(x, 0); auto& o = l.add(Kind::Force, x, 4, 30, 270); o.forceY = 1.1f; }
        run("force blocks", l, section(20)); }
    { // a wave may slide along a wall only inside a slide block
        Level l; for (int x = 6; x < 12; ++x) { l.wall(x, 0, 3); l.wall(x, 4, 9); } auto blocked = [&] { Simulator sim(l.w); l.w.build(); return !findPlays(sim, section(16, Mode::Wave), hurry).reachable; };
        CHECK(blocked(), "closed"); }
    { Level l; for (int x = 6; x < 12; ++x) { l.wall(x, 0, 0); l.add(Kind::SlideBlock, x, 1, 30, 60); l.wall(x, 2, 9); }
      run("slide block", l, section(16, Mode::Wave), 20000, 0.05); }
    { // block that rises out of the ground: static at first, then a wall
        Level l; l.block(10, 0); l.spike(10, 1); l.w.tracks.resize(2);
        for (int t = 0; t < 2000; ++t) for (int i = 0; i < 2; ++i) l.w.tracks[i].push(t, {315, 105 + i * 30 + std::min(60.f, t * .2f) - 60 , 0});
        run("moving", l, section(14)); }
    // What is one type of play and what is not.
    auto types = [&](const char* name, size_t expected, Level& l, Section s) {
        if (auto r = run(name, l, s, 0); r.nodes) CHECK(r.groups.size() == expected && r.types == (double)expected, "%s: %zu types of %g", name, r.groups.size(), r.types);
    };
    { Level l; types("type: straight on", 1, l, section(20, Mode::Ship)); }
    { Level l; l.spike(8, 0); l.spike(16, 0); l.spike(24, 0); types("type: jumps over spikes", 1, l, section(30)); }
    { // a portal over the whole height, met at any height and speed, a little earlier or later
        Level l; l.add(Kind::GravityUp, 8, 4.5f, 30, 300).angle = 0; types("type: one portal", 1, l, section(18, Mode::Ship)); }
    { // two portals above one another do the same as a tall one
        Level l; l.add(Kind::SizeMini, 8, 2, 30, 150); l.add(Kind::SizeMini, 8, 7, 30, 150); types("type: portals in line", 1, l, section(18, Mode::Ship)); }
    { // the same way, but as a ship or as a wave
        Level l; l.add(Kind::Wave, 8, 1.5f, 30, 90); types("type: portal left out", 2, l, section(18, Mode::Ship)); }
    for (float apart : {0.f, .3f, 4.f}) { // over the spikes with one of two orbs on top of each other, or with one or both of two that are apart
        Level l; for (int x = 6; x < 13; ++x) l.spike(x, 0);
        l.add(Kind::YellowOrb, 8.2f, 2, 36, 36); l.add(Kind::YellowOrb, 8.2f + apart, 2, 36, 36);
        types("type: twin orbs", apart < 1 ? 1 : 2, l, section(18)); }
    { // past two walls: over or under each of them
        Level l; l.wall(8, 4, 5); l.wall(18, 4, 5); types("type: two blocks", 4, l, section(26, Mode::Ship)); }
    { // two portals next to each other in a different order, depending on the height
        Level l; auto& a = l.add(Kind::SizeMini, 8, 4.5f, 30, 330); a.angle = .1f; a.oriented = true; auto& b = l.add(Kind::GravityUp, 8, 4.5f, 30, 330); b.angle = -.1f; b.oriented = true;
        types("type: crossed portals", 1, l, section(18, Mode::Ship)); }
    { // long mixed level for speed
        Level l; for (int k = 0; k < 14; ++k) { l.spike(10 + k * 9, 0); l.spike(11 + k * 9, 0); if (k % 3 == 1) { l.block(14 + k * 9, 0); l.block(15 + k * 9, 0); } }
        run("long cube", l, section(136), 1000); }
    { Level l; for (int k = 0; k < 14; ++k) { int c = 2 + (k * 5) % 6; l.wall(8 + k * 8, 0, c - 1); l.wall(8 + k * 8, c + 2, 9); } run("long ship", l, section(120, Mode::Ship), 1000); }
    { Level l; l.wall(8, 0, 9); l.w.build(); Simulator sim(l.w); auto r = findPlays(sim, section(12, Mode::Ship), hurry); CHECK(!r.reachable, "impossible"); CHECK(r.groups.empty(), "impossible"); }
    if (only.empty() || only == "difficulty") {
        // What a sensible measure has to satisfy.
        auto rated = [&](auto build, float end, Mode m = Mode::Cube) {
            Level l; build(l); l.w.build(); Simulator sim(l.w); auto s = section(end, m);
            auto r = findPlays(sim, s); double best = 1e9;
            for (auto& g : r.groups) best = std::min(best, rate(g, r, sim.physics).rating);
            return best;
        };
        auto spikes = [](int width, int count, float gap = 10) { return [=](Level& l) { for (int k = 0; k < count; ++k) for (int i = 0; i < width; ++i) l.spike(8 + k * gap + i, 0); }; };
        auto gate = [](int height) { return [=](Level& l) { for (int k = 0; k < 3; ++k) { int c = k % 2 ? 5 : 2; l.wall(8 + k * 8, 0, c - 1); l.wall(8 + k * 8, c + height, 9); } }; };
        double one = rated(spikes(1, 1), 14), two = rated(spikes(2, 1), 14), three = rated(spikes(3, 1), 14);
        double many = rated(spikes(1, 6), 64), nothing = rated([](Level& l) { l.block(50, 5); }, 14);
        double wide = rated(gate(4), 30, Mode::Ship), tight = rated(gate(2), 30, Mode::Ship);
        printf("difficulty: none %.1f, spike %.1f, double %.1f, triple %.1f, six easy spikes %.1f, ship wide %.1f tight %.1f\n", nothing, one, two, three, many, wide, tight);
        CHECK(nothing == 0, "none"); CHECK(one <= two && two < three, "width"); CHECK(one < many, "count"); CHECK(wide < tight, "gap");

        // The rating is one smooth formula: no jumps when a value moves a little, and its parts add up.
        Level l; spikes(1, 6)(l); l.w.build(); Simulator sim(l.w); auto s = section(64); auto r = findPlays(sim, s);
        Group g = r.groups.at(0); double last = -1, worst = 0;
        for (int w = 60; w >= 0; --w) { // from 0.5 s to one step
            for (auto& in : g.inputs) { in.early = in.late = w; in.free = false; }
            Difficulty d = rate(g, r, sim.physics); double sum = 0; for (double v : d.share) sum += v;
            CHECK(std::fabs(sum - d.rating) < 0.01 * d.rating + 1e-6, "parts %f of %f", sum, d.rating);
            CHECK(d.rating >= last, "narrower is not easier: %f after %f", d.rating, last);
            if (last > 0) worst = std::max(worst, d.rating / last / ((2 * w + 3.0) / (2 * w + 1.0)));
            last = d.rating;
        }
        CHECK(worst < 1.05, "a jump of %f", worst); // never grows faster than the window shrinks
        Difficulty d = rate(r.groups.at(0), r, sim.physics); // the same jump right after another one gets familiar
        std::vector<double> unusual; for (auto& in : d.inputs) if (in.press) unusual.push_back(in.unusual);
        CHECK(unusual.size() < 3 || unusual.back() < unusual[1], "%f %f", unusual[1], unusual.back());
    }
    printf(fails ? "%d checks failed\n" : "all checks passed\n", fails);
    return fails != 0;
}
