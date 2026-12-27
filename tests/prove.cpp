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

struct Game { World world; Physics physics; double push = 0; };

static bool survives(Game const& game, Section const& section, Group const& g) {
    Simulator sim(game.world); sim.physics = game.physics; sim.clickCost = 0;
    State s = section.start;
    for (int t = 0; t < g.steps; ++t) { if (!s.p1.grounded) s.p1.vy += game.push; sim.step(s, g.path[t + 1].button, section.startTick + t); if (s.dead()) return false; }
    return true;
}

struct Outcome { int plays = 0, before = 0, passed = 0, changed = 0, wrong = 0; };

static Outcome run(Level const& l, Game const& game) {
    Simulator plan(l.world), real(game.world);
    real.physics = game.physics; real.clickCost = 0;
    const auto found = findPlays(plan, l.section);
    Prover prover(l.world, plan.physics, l.section, plan.clickCost, found.groups);
    for (int flights = 0; prover.next() >= 0 && flights < 1000; ++flights) {
        State s = l.section.start;
        for (int t = 0;; ++t) {
            if (prover.through(t)) { prover.passed(); break; }
            const bool b = prover.button(t, s);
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
        struct Case { const char* name; std::function<void(Game&)> change; };
        const Case cases[] = {
            {"same", [](Game&) {}},
            {"gravity", [](Game& g) { for (float& v : g.physics.gravity) v *= 1.01f; }},
            {"jump", [](Game& g) { for (float& v : g.physics.jump) v *= 0.99f; }},
            {"push", [](Game& g) { g.push = 0.004; }},
            {"larger", [](Game& g) { for (auto& o : g.world.objects) if (o.kind == Kind::Hazard) { o.w += 4; o.h += 4; } }},
            {"unseen", [](Game& g) { Object o; o.uid = 900; o.kind = Kind::Hazard; o.x = 640; o.y = 100; o.w = 10; o.h = 20; g.world.objects.push_back(o); }},
        };
        for (auto const& c : cases) {
            Game game{l.world, {}, 0};
            c.change(game); game.world.build();
            const Outcome o = run(l, game);
            printf("%-6s %-8s plays %2d, got through %2d, now %2d, changed %2d\n", modeName(mode), c.name, o.plays, o.before, o.passed, o.changed);
            CHECK(o.plays > 0, "no play");
            CHECK(!o.wrong, "%d plays count as working but die", o.wrong);
            CHECK(o.passed >= o.before, "working plays were lost");
            if (c.name == std::string("same")) CHECK(o.passed == o.plays && !o.changed, "plays that work were changed");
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
    { // reports keep the flights
        Dump d; d.game = "2.2091"; d.flown.push_back({true, {}});
        Flown f; f.button = true; f.player.y = 123; f.dual = true; f.other.y = 45;
        d.flights = {{"play 1 died", {f, f}}, {"play 2 died", {}}};
        std::stringstream s; save(s, d); Dump e;
        CHECK(load(s, e) && e.flown.size() == 1 && e.flights.size() == 2 && e.flights[0].steps.size() == 2 && e.flights[0].steps[1].other.y == 45 && e.flights[1].note == "play 2 died", "flights in a report");
    }
    puts(failures ? "FAILED" : "ok");
    return failures != 0;
}
