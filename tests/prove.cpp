// The "game" is a simulation that differs a little from the one that plans: every play that counts as working has
// to get through there, and most plays have to be repaired.
#include "../src/core/Dump.hpp"
#include "../src/core/Prove.hpp"
#include <cmath>
#include <cstdio>
#include <functional>
#include <sstream>
using namespace gdp;

static int failures = 0;
#define CHECK(ok, ...) do { if (!(ok)) { ++failures; printf("line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

struct Level { World world; Section section; };

static Level level(Mode mode) {
    Level l; int uid = 1;
    auto add = [&](Kind k, float x, float y, float w, float h) { Object o; o.uid = uid++; o.kind = k; o.x = x; o.y = y; o.w = w; o.h = h; l.world.objects.push_back(o); };
    l.section.start.p1.y = 105; l.section.start.p1.grounded = true;
    if (mode == Mode::Cube) {
        for (float x : {250.f, 520.f, 760.f, 1100.f}) { add(Kind::Hazard, x, 103, 6, 12); add(Kind::Hazard, x + 30, 103, 6, 12); }
        add(Kind::Solid, 900, 105, 90, 30); add(Kind::Solid, 430, 150, 120, 20);
        add(Kind::YellowOrb, 1300, 160, 36, 36); add(Kind::Hazard, 1350, 103, 120, 12);
    } else {
        add(Kind::Solid, 1240, 190, 60, 30); // two ways around it
        add(mode == Mode::Ship ? Kind::Ship : mode == Mode::Ufo ? Kind::Ufo : mode == Mode::Wave ? Kind::Wave : Kind::Ball, 60, 200, 34, 3000);
        if (mode == Mode::Ball) for (int i = 0; i < 5; ++i) for (float y : {i % 2 ? 95.f : 325.f}) add(Kind::Hazard, 350 + i * 220.f, y, 40, 40);
        else for (int i = 0; i < 4; ++i) {
            const float middle = i % 2 ? 170.f : 215.f, room = 38;
            add(Kind::Hazard, 350 + i * 220.f, middle - room - 100, 12, 200); add(Kind::Hazard, 350 + i * 220.f, middle + room + 100, 12, 200);
        }
    }
    l.world.build();
    l.section.endX = 1500;
    return l;
}

struct Real { World world; Physics physics; double push = 0; };

static bool survives(Real const& game, Section const& section, Group const& g) {
    Simulator sim(game.world); sim.physics = game.physics; sim.clickCost = 0;
    State s = section.start;
    for (int t = 0; t < g.steps; ++t) { if (!s.p1.grounded) s.p1.vy += game.push; sim.step(s, g.path[t + 1].button, section.startTick + t); if (s.dead()) return false; }
    return true;
}

struct Outcome { int plays = 0, before = 0, passed = 0, changed = 0, wrong = 0; };

static Outcome run(Level const& l, Real const& game, bool asTheyAre = false) {
    Simulator plan(l.world), real(game.world);
    real.physics = game.physics; real.clickCost = 0;
    const auto found = findPlays(plan, l.section);
    Prover::Options options; options.asTheyAre = asTheyAre;
    Prover prover(l.world, plan.physics, l.section, plan.clickCost, found.groups, options);
    for (int flights = 0; prover.next() >= 0 && flights < 1000; ++flights) {
        State s = l.section.start;
        for (int t = 0;; ++t) {
            if (prover.through(t)) { prover.passed(); break; }
            const bool b = prover.button(t, s, game.world.lockAt(l.section.startTick + t) & 3);
            if (!s.p1.grounded) s.p1.vy += game.push;
            StepInfo info; real.step(s, b, l.section.startTick + t, &info);
            if (!s.dead()) continue;
            Object const* killer = nullptr;
            for (auto const& o : game.world.objects) if (o.uid == info.killer) killer = &o;
            prover.died(s, killer);
            break;
        }
    }
    Outcome out; out.plays = (int)found.groups.size();
    for (int i = 0; i < out.plays; ++i) {
        out.before += survives(game, l.section, found.groups[i]);
        auto const& r = prover.result(i);
        CHECK(r.flown, "a play was not tried");
        out.passed += r.passed; out.changed += r.changed;
        out.wrong += r.passed && !survives(game, l.section, prover.play(i));
        auto const& p = prover.play(i);
        for (auto const& in : p.inputs) if (in.tick + 1 < (int)p.path.size()) CHECK(p.path[in.tick + 1].button == in.press, "inputs and path do not fit");
    }
    return out;
}

int main() {
    int total = 0, before = 0, passed = 0;
    for (Mode mode : {Mode::Cube, Mode::Ship, Mode::Ufo, Mode::Wave, Mode::Ball}) {
        const Level l = level(mode);
        struct Case { const char* name; std::function<void(Real&)> change; };
        const Case cases[] = {
            {"same", [](Real&) {}},
            {"gravity", [](Real& g) { for (float& v : g.physics.gravity) v *= 1.01f; }},
            {"jump", [](Real& g) { for (float& v : g.physics.jump) v *= 0.99f; }},
            {"push", [](Real& g) { g.push = 0.004; }},
            {"larger", [](Real& g) { for (auto& o : g.world.objects) if (o.kind == Kind::Hazard) { o.w += 4; o.h += 4; } }},
            {"unseen", [](Real& g) { Object o; o.uid = 900; o.kind = Kind::Hazard; o.x = 640; o.y = 100; o.w = 10; o.h = 20; g.world.objects.push_back(o); }},
        };
        for (auto const& c : cases) {
            Real game{l.world, {}, 0};
            c.change(game); game.world.build();
            const Outcome o = run(l, game);
            printf("%-6s %-8s plays %2d, got through %2d, now %2d, changed %2d\n", modeName(mode), c.name, o.plays, o.before, o.passed, o.changed);
            CHECK(o.plays > 0, "no play");
            CHECK(!o.wrong, "%d plays count as working but die", o.wrong);
            CHECK(o.passed >= o.before, "working plays were lost");
            if (c.name == std::string("same")) CHECK(o.passed == o.plays && !o.changed, "plays that work were changed");
            const Outcome once = run(l, game, true); // nothing is repaired, and nothing gets lost
            CHECK(once.passed == o.before && !once.changed && !once.wrong, "flown differently from what was found");
            total += o.plays; before += o.before; passed += o.passed;
        }
    }
    printf("%d plays: %d got through as found, %d after trying them\n", total, before, passed);
    CHECK(passed >= total * 9 / 10, "too few were repaired");

    { // building a world again must not bring back objects that are switched off
        World w; Object o; o.uid = 1; o.kind = Kind::Solid; o.x = 100; o.y = 135; o.w = 300; o.h = 30; w.objects.push_back(o);
        w.tracks.push_back({{{0, Pose{100, 135, 0, 0}}}});
        w.build(); w.build();
        Simulator sim(w); State s; s.p1.x = 0; s.p1.y = 165; for (int t = 0; t < 120; ++t) sim.step(s, false, t);
        CHECK(s.p1.y < 110, "stands on something that is not there");
    }
    { // clicks while the game does not listen do nothing, and plays do without them
        Level l; l.section.start.p1.y = 105; l.section.start.p1.grounded = true; l.section.endX = 700;
        Object o; o.uid = 1; o.kind = Kind::Hazard; o.x = 420; o.y = 103; o.w = 6; o.h = 12; l.world.objects.push_back(o);
        l.world.locks.assign(150, 1); l.world.build(); // until shortly before the spike
        Simulator sim(l.world); State s = l.section.start;
        for (int t = 0; t < 40; ++t) sim.step(s, t > 5, t);
        CHECK(s.p1.grounded && !s.dead() && !s.p1.button, "jumped without being allowed to");
        const auto r = findPlays(sim, l.section);
        CHECK(!r.groups.empty(), "no play");
        for (auto const& g : r.groups) for (auto const& in : g.inputs) CHECK(!in.press || in.tick - in.early >= 150, "clicks too early");
        World none = l.world; none.locks.clear(); // what the scan has missed shows in the first flight
        Simulator free(none); Section sec = l.section;
        const auto wrong = findPlays(free, sec);
        Prover prover(none, free.physics, sec, free.clickCost, wrong.groups);
        while (prover.next() >= 0) {
            State now = sec.start;
            for (int t = 0;; ++t) {
                if (prover.through(t)) { prover.passed(); break; }
                sim.step(now, prover.button(t, now, l.world.lockAt(t) & 3), t);
                if (now.dead()) { prover.died(now, &l.world.objects[0]); break; }
            }
        }
        for (size_t i = 0; i < wrong.groups.size(); ++i) CHECK(prover.result((int)i).passed, "not repaired");
    }
    { // a wave on a slope, as measured in the game (level 109585036)
        World w; auto add = [&](Kind k, float x, float y, float ww, float h, bool up) { Object o; o.uid = (int)w.objects.size() + 1; o.kind = k; o.x = x; o.y = y; o.w = ww; o.h = h; o.slopeUp = up; w.objects.push_back(o); };
        add(Kind::Slope, 852, 832.5f, 30, 30, true); add(Kind::Slope, 882, 832.5f, 30, 30, false); w.build();
        Simulator sim(w); State s; s.p1.mode = Mode::Wave; s.p1.speed = 0; s.p1.x = 868.5995f; s.p1.y = 853.372f; s.p1.floor = 690; s.p1.ceil = 990;
        sim.step(s, false, 0); CHECK(!s.dead(), "died a step too soon");
        sim.step(s, false, 1); CHECK(s.dead(), "flies over the top of a slope that it touches");
        w = {}; add(Kind::Solid, 15, 795, 30, 30, false); add(Kind::Slope, 39, 825, 30, 30, true); add(Kind::Solid, 75, 825, 42, 30, false); add(Kind::SlideBlock, 24, 833, 60, 60, false); w.build();
        Simulator slide(w); s = {}; s.p1.mode = Mode::Wave; s.p1.speed = 0; s.p1.x = 11.5f; s.p1.y = 822.49f; s.p1.floor = 690; s.p1.ceil = 990;
        for (int t = 0; t < 30; ++t) slide.step(s, false, t);
        CHECK(!s.dead() && std::fabs(s.p1.y - (s.p1.x + 786 + 7.071f)) < .05f, "does not slide up: %.2f %.2f", s.p1.x, s.p1.y);
    }
    { // reports keep the flights
        Dump d; d.game = "2.2091"; d.flown.push_back({true, {}});
        Flown f; f.button = true; f.player.y = 123; f.dual = true; f.other.y = 45;
        d.world.locks = {0, 1, 1, 3, 0};
        d.flights = {{"play 1 died", {f, f}}, {"play 2 died", {}}};
        std::stringstream s; save(s, d); Dump e;
        CHECK(load(s, e) && e.flown.size() == 1 && e.flights.size() == 2 && e.flights[0].steps.size() == 2 && e.flights[0].steps[1].other.y == 45 && e.flights[1].note == "play 2 died" && e.world.lockAt(2) == 1 && e.world.lockAt(3) == 3 && !e.world.lockAt(0), "flights in a report");
    }
    puts(failures ? "FAILED" : "ok");
    return failures != 0;
}
