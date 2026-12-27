// The search that must not miss a way: what it finds has to work, and it may only end without one if there is none.
#include "../src/core/Reach.hpp"
#include "../src/core/Sim.hpp"
#include <cstdio>
#include <random>
#include <set>
#include <string>
using namespace gdp;
using Verdict = ReachResult::Verdict;

static int failures = 0;
#define CHECK(ok, ...) do { if (!(ok)) { ++failures; printf("line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

struct Level {
    World w; int uid = 1;
    void add(Kind k, float x, float y, float ww, float h) { Object o; o.uid = uid++; o.kind = k; o.x = x; o.y = y; o.w = ww; o.h = h; w.objects.push_back(o); }
    void wall(int column, float bottom, float top) { if (top > bottom) add(Kind::Solid, column * 30 + 15, (bottom + top) / 2, 30, top - bottom); }
};
static Section section(float blocks, Mode m) {
    Section s; s.start.p1.y = 105; s.start.p1.grounded = true; s.start.p1.mode = m;
    if (m != Mode::Cube) Simulator::corridor(s.start.p1, 240, false, false);
    s.endX = blocks * 30; return s;
}
static bool works(Simulator const& sim, Section const& s, std::vector<char> const& buttons) {
    State at = s.start;
    for (size_t t = 0; t < buttons.size(); ++t) { sim.step(at, buttons[t], (int)t); if (at.dead()) return false; }
    return s.reached(at);
}
static const char* nameOf(Verdict v) { return v == Verdict::Found ? "found" : v == Verdict::Impossible ? "impossible" : "stopped"; }

int main() {
    std::mt19937 rng(5);
    auto real = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    // Gaps are built around a random play that survives, so there always is a way, and often hardly another one.
    for (Mode mode : {Mode::Ship, Mode::Wave, Mode::Ufo, Mode::Swing}) for (int k = 0; k < 12; ++k) {
        Level empty; empty.w.build(); Simulator free(empty.w);
        const Section s = section(60, mode);
        State at = s.start; Level l; bool down = false; int wait = 0, column = 6;
        std::vector<char> play;
        for (int t = 0; !s.reached(at); ++t) {
            if (wait > 0) --wait; else if (real(0, 1) < .06f) { down = !down; wait = 9; }
            const float before = at.p1.x; const State old = at;
            free.step(at, down, t); if (at.dead()) { at = old; down = !down; wait = 9; free.step(at, down, t); if (at.dead()) break; }
            play.push_back(down);
            // A thin wall with a hole where the play goes through.
            if (const float x = column * 30 + 15; before < x && at.p1.x >= x) {
                const float hole = at.p1.half() + real(1.5f, 4);
                l.add(Kind::Hazard, x, (90 + at.p1.y - hole) / 2, .5f, std::max(.1f, at.p1.y - hole - 90)); l.add(Kind::Hazard, x, (390 + at.p1.y + hole) / 2, .5f, std::max(.1f, 390 - at.p1.y - hole));
                column += 5;
            }
        }
        if (!s.reached(at)) continue;
        l.w.build(); Simulator sim(l.w);
        if (!works(sim, s, play)) continue; // it clicked faster than allowed
        for (size_t memory : {size_t(1500) << 20, size_t(24) << 20}) {
            ReachOptions o; o.memory = memory;
            const auto r = reach(sim, s, o);
            CHECK(r.verdict == Verdict::Found, "%s %d: %s after %lld", modeName(mode), k, nameOf(r.verdict), r.states);
            CHECK(works(sim, s, r.buttons), "%s %d: the way does not work", modeName(mode), k);
        }
    }
    // Against trying every input there is: short parts, a click every step at most.
    int possible = 0, not_ = 0;
    for (int k = 0; k < 400; ++k) {
        Level l; for (int i = 0; i < 3; ++i) l.add(Kind::Hazard, real(16, 34), real(80, 140), real(2, 6), real(2, 14));
        l.w.build(); Simulator sim(l.w); sim.clickCost = k % 2 ? 0 : 16;
        Section s = section(1, k % 3 ? Mode::Ship : Mode::Wave); s.endX = 24;
        if (k % 4 == 1) s.start.p1.y = 120, s.start.p1.grounded = false;
        bool any = false; std::vector<State> now{s.start};
        for (int t = 0; !any && !now.empty(); ++t) { std::vector<State> next; for (auto const& at : now) for (bool b : {false, true}) { State n = at; sim.step(n, b, t); if (n.dead()) continue; any |= s.reached(n); next.push_back(n); } now = std::move(next); }
        const auto r = reach(sim, s);
        CHECK((r.verdict == Verdict::Found) == any && r.verdict != Verdict::Stopped, "part %d: %s, but %s", k, nameOf(r.verdict), any ? "possible" : "impossible");
        if (any) CHECK(works(sim, s, r.buttons), "part %d: the way does not work", k);
        (any ? possible : not_)++;
    }
    printf("%d parts possible, %d impossible\n", possible, not_);
    CHECK(possible > 40 && not_ > 40, "the parts say nothing");
    { // shut from floor to ceiling, with or without a small hole
        for (bool hole : {false, true}) {
            Level l; l.wall(8, 90, 250); l.wall(8, hole ? 292 : 250, 390); l.w.build(); Simulator sim(l.w);
            const auto r = reach(sim, section(14, Mode::Ship));
            CHECK(r.verdict == (hole ? Verdict::Found : Verdict::Impossible), "wall %d: %s", hole, nameOf(r.verdict));
            CHECK(!r.buttons.empty() && r.furthestX > 150, "shows how far one gets: %f", r.furthestX);
        }
    }
    { // an orb whose trigger changes nothing
        Level l; l.add(Kind::TriggerOrb, 150, 120, 36, 36); l.w.build(); Simulator sim(l.w);
        CHECK(reach(sim, section(12, Mode::Cube)).verdict == Verdict::Found, "trigger orb");
    }
    { // only the user ends it
        Level l; l.wall(40, 90, 250); l.w.build(); Simulator sim(l.w);
        std::atomic<bool> cancel{true};
        CHECK(reach(sim, section(60, Mode::Ship), {}, &cancel).verdict == Verdict::Stopped, "cancel");
    }
    puts(failures ? "FAILED" : "ok");
    return failures != 0;
}
