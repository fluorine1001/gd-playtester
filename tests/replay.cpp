// Works on a file the mod has saved: searches it again, or compares the recorded flight with the simulation.
//   replay <file> [seconds]
#include "../src/core/Difficulty.hpp"
#include "../src/core/Dump.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
using namespace gdp;

int main(int argc, char** argv) {
    Dump d;
    std::ifstream file(argc > 1 ? argv[1] : "");
    if (!load(file, d)) { puts("cannot read the file"); return 1; }
    d.world.build();
    printf("level %d, %.1f%% to %.1f%%, game %s, %zu objects\nin the game: %s\n", d.level, d.from, d.to, d.game.c_str(), d.world.objects.size(), d.note.c_str());
    Simulator sim(d.world); sim.physics = d.physics; sim.clickCost = 0;
    State s = d.section.start; float worst = 0;
    for (size_t i = 1; i < d.flown.size(); ++i) {
        StepInfo info; const State before = s;
        sim.step(s, d.flown[i].button, d.section.startTick + (int)i - 1, &info);
        auto const& p = d.flown[i].player;
        const float off = std::max(std::fabs(s.p1.x - p.x), std::fabs(s.p1.y - p.y));
        if (off > worst + 0.5f || s.dead()) {
            printf("step %zu %s: game (%.3f %.3f vy %.3f ground %d) sim (%.3f %.3f vy %.3f ground %d)%s killer %d\n", i, modeName(p.mode), p.x, p.y, p.vy, p.grounded, s.p1.x, s.p1.y, s.p1.vy, s.p1.grounded, s.dead() ? " DEAD" : "", info.killer);
            for (auto const& o : d.world.objects) if (std::fabs(o.x - p.x) < 60 && std::fabs(o.y - p.y) < 90) printf("    near: uid %d kind %d at (%.1f %.1f) size %.1f x %.1f\n", o.uid, (int)o.kind, o.x, o.y, o.w, o.h);
            worst = off;
            if (s.dead()) break;
        }
        (void)before;
    }
    if (d.flown.size() > 1) printf("largest difference %.3f in %zu steps\n", worst, d.flown.size() - 1);
    sim.clickCost = d.clickCost;
    SearchOptions options; if (argc > 2) options.maxSeconds = atof(argv[2]);
    auto r = findPlays(sim, d.section, options);
    printf("%s: %zu types of %g%s, %.1f s, %d nodes, furthest step %d x %.1f, blocked by %d%s%s\n", r.groups.empty() ? "NO WAY" : "found", r.groups.size(), r.types, r.counted ? "" : "+", r.seconds, r.nodes, r.furthestTick, r.furthestX, r.blocker, r.tooFast ? ", only too fast" : "", r.coarse ? ", coarse" : "");
    if (argc > 3) { // the play (or the furthest one) for drawing
        std::ofstream path(argv[3]);
        for (auto const& p : (r.groups.empty() ? r.attempt : r.groups[0]).path) path << p.x << ' ' << p.y << ' ' << (int)p.mode << ' ' << p.button << ' ' << p.flipped << ' ' << p.mini << ' ' << (p.dual ? p.x2 : 0) << ' ' << (p.dual ? p.y2 : 0) << '\n';
    }
    if (r.groups.empty()) for (auto const& o : d.world.objects) if (o.uid == r.blocker) printf("  blocked by kind %d at (%.1f %.1f) size %.1f x %.1f radius %.1f\n", (int)o.kind, o.x, o.y, o.w, o.h, o.radius);
    for (auto const& g : r.groups) printf("  %d clicks, rated %.1f\n", g.clicks, rate(g, r, sim.physics).rating);
    return 0;
}
