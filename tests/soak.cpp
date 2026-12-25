// Levels with a known way through: a random play is flown first, then spikes are put as close to it as asked
// for. The search has to find a way through every one of them.
#include "../src/core/Dump.hpp"
#include <fstream>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
using namespace gdp;

int main(int argc, char** argv) {
    const int seed = argc > 1 ? atoi(argv[1]) : 1;
    const double seconds = argc > 2 ? atof(argv[2]) : 10;
    const float room = argc > 3 ? (float)atof(argv[3]) : 4;   // free space around the known play
    const int only = argc > 4 ? atoi(argv[4]) : -1;           // one mode instead of all
    std::mt19937 rng(seed);
    auto real = [&](double a, double b) { return std::uniform_real_distribution<>(a, b)(rng); };
    auto pick = [&](int a, int b) { return std::uniform_int_distribution<>(a, b)(rng); };
    World w; int uid = 1;
    auto add = [&](Kind k, float x, float y, float ww, float hh) -> Object& {
        Object o; o.uid = uid++; o.kind = k; o.x = x; o.y = y; o.w = ww; o.h = hh; w.objects.push_back(o); return w.objects.back(); };
    static const Kind portals[] = {Kind::Cube, Kind::Ship, Kind::Ball, Kind::Ufo, Kind::Wave, Kind::Robot, Kind::Spider, Kind::Swing};
    Section sec; sec.start.p1.x = 0; sec.start.p1.y = 105; sec.start.p1.grounded = true;
    Physics physics;
    const float length = (float)(seconds * physics.xSpeed[1] * 60);
    // Portals, platforms, orbs and pads; the play goes wherever they send it.
    for (float x = 100; x < length; x += (float)real(450, 1000)) {
        Kind k = portals[only >= 0 ? only : pick(0, 7)];
        add(k, x, 240, 34, 3000);
        if (pick(0, 2) == 0) add(pick(0, 1) ? Kind::SizeMini : Kind::SizeNormal, x + 60, 240, 31, 3000);
        if (pick(0, 3) == 0) add(Kind::Speed, x + 90, 240, 35, 3000).speed = pick(1, 3);
        if (pick(0, 3) == 0) add(pick(0, 1) ? Kind::GravityUp : Kind::GravityDown, x + 120, 240, 25, 3000);
    }
    const Kind extras[] = {Kind::YellowOrb, Kind::PinkOrb, Kind::GravityOrb, Kind::RedOrb, Kind::GreenOrb, Kind::YellowPad, Kind::PinkPad};
    for (float x = 200; x < length; x += (float)real(60, 260)) {
        if (pick(0, 2)) add(Kind::Solid, x, 90 + 30.f * pick(0, 5) + 15, 30.f * pick(1, 5), 30);
        else { Kind k = extras[pick(0, 6)]; add(k, x, 90 + 30.f * pick(0, 7) + 15, 34, 34); }
    }
    w.build();
    // A random play. Whenever it dies it continues from a moment before with other inputs.
    struct Moment { State s; bool button; };
    std::vector<Moment> play{{sec.start, false}};
    int tries = 0, back = 200; float far = 0;
    { Simulator sim(w);
      int hold = 0; bool b = false;
      while (play.back().s.p1.x < length && ++tries < 3'000'000) {
          State s = play.back().s;
          if (hold-- <= 0) { b = !b; hold = pick(0, 2) ? pick(3, 14) : pick(10, 60); if (b && !sim.rested(s.p1)) { b = false; hold = 3; } }
          sim.step(s, b, (int)play.size() - 1);
          if (s.p1.dead || s.p1.y > 700) { play.resize(std::max<int>(1, (int)play.size() - pick(20, back = std::min(back + 1, 3000)))); b = play.back().s.p1.button; hold = 0; continue; }
          play.push_back({s, b});
          if (s.p1.x > far) { far = s.p1.x; back = std::max(200, back - 5); }
      } }
    if (play.back().s.p1.x < length) { printf("seed %d: no play\n", seed); return 0; }
    // Spikes just out of its reach, above and below.
    const size_t before = w.objects.size();
    std::vector<Object> spikes;
    for (size_t t = 60; t + 1 < play.size(); t += pick(6, 16)) for (int side : {-1, 1}) {
        auto const& p = play[t].s.p1;
        Object o; o.kind = Kind::Hazard; o.w = 6; o.h = 12; o.x = p.x + (float)real(-3, 3);
        float edge = p.y;
        for (size_t u = t > 40 ? t - 40 : 0; u < play.size() && play[u].s.p1.x < o.x + 25; ++u) {
            auto const& q = play[u].s.p1;
            if (std::fabs(q.x - o.x) <= q.half() + 3.01f) edge = side > 0 ? std::max(edge, q.y + q.half()) : std::min(edge, q.y - q.half());
        }
        o.y = edge + side * (room + 6.01f);
        if (o.y > 90) spikes.push_back(o);
    }
    for (auto& o : spikes) { o.uid = uid++; w.objects.push_back(o); }
    w.tracks.clear(); w.effects.clear(); w.build();
    Simulator sim(w);
    for (bool clean = false; !clean;) { // the few spikes that do hit the known play go away again
        State s = sec.start; clean = true;
        for (size_t i = 1; i < play.size() && clean; ++i) {
            StepInfo info; sim.step(s, play[i].button, (int)i - 1, &info);
            if (!s.dead()) continue;
            clean = false;
            if (!std::erase_if(w.objects, [&](Object const& o) { return o.uid == info.killer; })) { printf("seed %d: the known play dies\n", seed); return 0; }
            w.tracks.clear(); w.effects.clear(); w.build();
        }
    }
    sec.endX = length - 100;
    if (getenv("DUMP")) { // to continue with `replay`
        Dump d; d.world = w; d.physics = sim.physics; d.section = sec; d.clickCost = sim.clickCost;
        for (auto const& m : play) d.flown.push_back({m.button, m.s.p1});
        std::ofstream out(getenv("DUMP")); save(out, d);
        return 0;
    }
    float last = 0; bool backwards = false;
    SearchResult r = findPlays(sim, sec, {}, [&](float f) { backwards |= f < last; last = f; });
    int modes = 0; for (auto& m : play) modes |= 1 << (int)m.s.p1.mode;
    printf("seed %d %s: %.1f s, nodes %d, ticks %d, objects %zu, types %.6g%s, listed %zu, unconfirmed %d%s", seed, r.groups.empty() ? "MISSED" : "found", r.seconds, r.nodes, (int)play.size(),
        before + spikes.size(), r.types, r.counted ? "" : "+", r.groups.size(), r.unconfirmed, r.coarse ? " coarse" : "");
    if (r.groups.empty()) printf("  stuck at tick %d mode %s x %.0f of %.0f reach=%d fast=%d attempt=%d", r.furthestTick, modeName(play[std::min<size_t>(r.furthestTick, play.size() - 1)].s.p1.mode), r.furthestX, sec.endX, r.reachable, r.tooFast, r.attempt.steps);
    puts(backwards ? " PROGRESS WENT BACK" : "");
    return 0;
}
