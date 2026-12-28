// The search with a game that decides every step. The "game" is a simulation that differs a little from the one the
// search knows: every play that is listed has to get through there, without anything being sorted out afterwards.
#include "../src/core/Dump.hpp"
#include "../src/core/Game.hpp"
#include "../src/core/Gameplay.hpp"
#include "../src/core/Search.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <thread>
using namespace gdp;

static int failures = 0;
#define CHECK(ok, ...) do { if (!(ok)) { ++failures; printf("line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

struct Other { World world; Physics physics; double push = 0; };

static void go(Other const& game, Simulator const& real, State& s, bool b, int tick, StepInfo& info) {
    if (!s.p1.grounded) s.p1.vy += game.push;
    real.step(s, b, tick, &info);
}

class Fake : public Game {
    struct Kept : Shot {
        State s;
        uint64_t loose() const override { Kept k; k.s = s; k.s.shot.reset(); k.s.p1.x = k.s.p1.y = 0; k.s.p1.turn = k.s.p1.anchor = 0; k.s.p1.used = {}; k.s.p1.usedPos = 0;
            if (s.dual) { k.s.p2.x = k.s.p2.y = k.s.p2.turn = k.s.p2.anchor = 0; } else k.s.p2 = {}; return k.exact(); }
        uint64_t stance() const override { Kept k; k.s = s; k.s.p1.vy = 0; return k.loose(); }
        uint64_t behind(float) const override { uint64_t h = s.p1.usedPos; for (int u : s.p1.used) h = h * 1000003 + (uint64_t)u; return h; }
        uint64_t exact() const override {
            uint64_t h = 7; auto add = [&](auto const& v) { uint64_t x = 0; std::memcpy(&x, &v, sizeof v); h = (h ^ x) * 0x9E3779B97F4A7C15ull; h ^= h >> 31; };
            for (Player const* p : {&s.p1, &s.p2}) { add(p->x); add(p->y); add(p->vy); add(p->robotTime); add(p->dash); add(p->turn); add(p->slopeVy); add(p->slope); add(p->settling);
                for (int u : p->used) add(u);
                for (bool b : {p->grounded, p->rising, p->boosted, p->buffered, p->fresh, p->dashing, p->robotReleased, p->onSlope, p->flipped, p->mini, p->stood, p->whirls, p->noHold}) add(b); add(p->mode); add(p->speed); }
            return h;
        }
    };
    Other const& m_other; Simulator m_real; State m_live;
    long long m_next = 5000;
    std::thread m_thread;
public:
    Fake(Simulator const& like, Other const& other) : Game(like), m_other(other), m_real(other.world) {
        m_real.physics = other.physics; m_real.clickCost = 0;
        m_thread = std::thread([this] { while (!closed()) { serve(std::chrono::steady_clock::now() + std::chrono::milliseconds(5)); if (stuck()) { m_next += 5000; resume(); } } });
    }
    ~Fake() { close(); m_thread.join(); }
    static ShotPtr keep(State const& s) { auto k = std::make_shared<Kept>(); k->s = s; k->s.shot.reset(); return k; }
    ShotPtr moved(State const& s, std::array<float, 4> const& to) const override {
        auto k = std::make_shared<Kept>(); k->s = static_cast<Kept const&>(*s.shot).s; k->s.p1.y = to[0]; k->s.p1.x = to[1];
        if (s.dual) { k->s.p2.y = to[2]; k->s.p2.x = to[3]; }
        return k;
    }
    static State const& of(State const& s) { return static_cast<Kept const&>(*s.shot).s; }
    bool usual(State const& before, State const& after, int) const override { return of(before).p1.used == of(after).p1.used; } // some of it is forgotten on the way
    ShotPtr made(Shot const& origin, State const& example, State const& now, float y, Trail const*) const override {
        auto k = std::make_shared<Kept>(); k->s = of(example); k->s.p1.y = y; k->s.p1.x = now.p1.x;
        auto const& own = static_cast<Kept const&>(origin).s.p1; k->s.p1.used = own.used; k->s.p1.usedPos = own.usedPos;
        return k;
    }
protected:
    ShotPtr advance(State const& s, bool button, int tick, bool keepIt, Seen& seen) override {
        if (s.shot != live()) m_live = static_cast<Kept const&>(*s.shot).s;
        StepInfo info;
        go(m_other, m_real, m_live, button, tick, info);
        seen.p1 = m_live.p1; seen.p2 = m_live.p2; seen.dual = m_live.dual; seen.dead = m_live.dead(); seen.killer = info.killer;
        for (int i = 0; i < info.count; ++i) seen.add(info.events[i].kind, info.events[i].id);
        return keepIt ? keep(m_live) : live();
    }
    bool ready(State const&, bool, int) override { return steps() < m_next; } // now and then nothing can go on for a moment
    bool moving() const override { return m_other.physics.gravity[1] > .96f; } // both ways of going through the work are tried
};

static bool survives(Other const& game, Section const& section, Group const& g) {
    Simulator sim(game.world); sim.physics = game.physics; sim.clickCost = 0;
    State s = section.start; s.shot.reset();
    for (int t = 0; t < g.steps; ++t) { StepInfo info; go(game, sim, s, g.path[t + 1].button, section.startTick + t, info); if (s.dead()) return false; }
    return std::fabs(s.p1.worldX() - g.path[g.steps].x) < 1e-3f && std::fabs(s.p1.worldY() - g.path[g.steps].y) < 1e-3f;
}

struct Tally { int plays = 0, alive = 0; double seconds = 0; long long steps = 0; double busy = 0; };
static Tally run(Simulator plan, Section section, Other const& other, bool native, int count = 60) {
    std::unique_ptr<Fake> fake;
    if (native) { fake = std::make_unique<Fake>(plan, other); plan.game = fake.get(); section.start.shot = Fake::keep(section.start); }
    SearchOptions options; options.maxGroups = count;
    const auto found = findPlays(plan, section, options);
    Tally t; t.plays = (int)found.groups.size(); t.seconds = found.seconds;
    for (auto const& g : found.groups) t.alive += survives(other, section, g);
    if (fake) { t.steps = fake->steps(); t.busy = fake->busy(); }
    return t;
}

static World layout(Mode mode, Section& section) {
    World w; int uid = 1;
    auto add = [&](Kind k, float x, float y, float ww, float h) { Object o; o.uid = uid++; o.kind = k; o.x = x; o.y = y; o.w = ww; o.h = h; w.objects.push_back(o); };
    section.start.p1.y = 105; section.start.p1.grounded = true; section.endX = 1500;
    if (mode == Mode::Cube) {
        for (float x : {250.f, 520.f, 760.f, 1100.f}) { add(Kind::Hazard, x, 103, 6, 12); add(Kind::Hazard, x + 30, 103, 6, 12); }
        add(Kind::Solid, 900, 105, 90, 30); add(Kind::Solid, 430, 150, 120, 20);
        add(Kind::YellowOrb, 1300, 160, 36, 36); add(Kind::Hazard, 1350, 103, 120, 12);
    } else {
        add(Kind::Solid, 1240, 190, 60, 30);
        add(mode == Mode::Ship ? Kind::Ship : mode == Mode::Ufo ? Kind::Ufo : mode == Mode::Wave ? Kind::Wave : Kind::Ball, 60, 200, 34, 3000);
        if (mode == Mode::Ball) for (int i = 0; i < 5; ++i) add(Kind::Hazard, 350 + i * 220.f, i % 2 ? 95.f : 325.f, 40, 40);
        else for (int i = 0; i < 4; ++i) {
            const float middle = i % 2 ? 170.f : 215.f, room = 38;
            add(Kind::Hazard, 350 + i * 220.f, middle - room - 100, 12, 200); add(Kind::Hazard, 350 + i * 220.f, middle + room + 100, 12, 200);
        }
    }
    w.build();
    return w;
}

struct Case { const char* name; std::function<void(Other&)> change; };
static const Case kCases[] = {
    {"same", [](Other&) {}},
    {"gravity", [](Other& g) { for (float& v : g.physics.gravity) v *= 1.01f; }},
    {"jump", [](Other& g) { for (float& v : g.physics.jump) v *= 0.99f; }},
    {"push", [](Other& g) { g.push = 0.004; }},
    {"larger", [](Other& g) { for (auto& o : g.world.objects) if (o.kind == Kind::Hazard) { o.w += 4; o.h += 4; } }},
    {"unseen", [](Other& g) { Object o; o.uid = 900; o.kind = Kind::Hazard; o.x = 640; o.y = 100; o.w = 10; o.h = 20; g.world.objects.push_back(o); }},
};

int main(int argc, char** argv) {
    if (argc > 1) { // a report, to see how long it takes: file [case] [plays]
        Dump d; std::ifstream f(argv[1]); if (!load(f, d)) return 1;
        d.world.build();
        Simulator plan(d.world); plan.physics = d.physics; plan.clickCost = d.clickCost;
        Other other{d.world, d.physics, 0};
        const int c = argc > 2 ? std::atoi(argv[2]) : 0;
        kCases[c].change(other); other.world.build();
        for (bool native : {false, true}) {
            const Tally t = run(plan, d.section, other, native, argc > 3 ? std::atoi(argv[3]) : 60);
            printf("%s %-8s %2d plays, %2d get through, %.1f s, %lld steps of the game in %.1f s\n", native ? "game " : "model", kCases[c].name, t.plays, t.alive, t.seconds, t.steps, t.busy);
        }
        return 0;
    }
    const int only = std::getenv("ONLY") ? std::atoi(std::getenv("ONLY")) : -1;
    for (Mode mode : {Mode::Cube, Mode::Ship, Mode::Ufo, Mode::Wave, Mode::Ball}) {
        if (only >= 0 && mode != (Mode)only) continue;
        Section section; const World world = layout(mode, section);
        Simulator plan(world);
        for (auto const& c : kCases) {
            Other other{world, {}, 0};
            c.change(other); other.world.build();
            const Tally model = run(plan, section, other, false), game = run(plan, section, other, true);
            printf("%-5s %-8s model %2d of %2d get through, game %2d of %2d, %.1f s, %lld steps\n", modeName(mode), c.name, model.alive, model.plays, game.alive, game.plays, game.seconds, game.steps);
            CHECK(game.plays > 0, "no play");
            CHECK(game.alive == game.plays, "%d listed plays die", game.plays - game.alive);
        }
    }
    puts(failures ? "FAILED" : "ok");
    return failures != 0;
}
