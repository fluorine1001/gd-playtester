// Each mark has to react to the flaw it stands for, and to nothing that is not a flaw.
#include "../src/core/Gameplay.hpp"
#include "../src/core/Zones.hpp"
#include "../src/core/Song.hpp"
#include <functional>
#include <future>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
using namespace gdp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d %s  ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)

struct Level {
    World w; int uid = 1;
    Object& add(Kind k, float x, float y, float ww, float hh) { Object o; o.uid = uid++; o.kind = k; o.x = x; o.y = y; o.w = ww; o.h = hh; w.objects.push_back(o); return w.objects.back(); }
    void spike2(float bx, float by) { add(Kind::Hazard, bx * 30 + 15, 105 + by * 30, 6, 12); }
    void spike(float x) { add(Kind::Hazard, x, 105, 6, 12); }
};

// The simplest cube play over spikes at the given times (seconds).
struct Judged { Gameplay marks; Difficulty d; Group g; double seconds; };
static Judged play(std::vector<double> const& spikes, double length, std::vector<double> const& onsets, std::function<void(Level&)> more = {}, int wide = 1) {
    Level l; const float speed = Physics{}.xSpeed[1] * 60;
    for (double t : spikes) for (int k = 0; k < wide; ++k) l.spike((float)t * speed + k * 30);
    if (more) more(l);
    l.w.build(); Simulator sim(l.w);
    Section s; s.start.p1.grounded = true; s.endX = (float)length * speed;
    SearchOptions so; so.maxGroups = 5;
    auto r = findPlays(sim, s, so);
    CHECK(!r.groups.empty(), "no play");
    if (r.groups.empty()) return {};
    auto const& g = r.groups[0];
    for (auto const& in : g.inputs) CHECK(g.path[in.tick + 1].button == in.press && (in.tick == 0 || g.path[in.tick].button != in.press), "input %d", in.tick);
    Judged j; j.g = g; j.d = rate(g, r, sim.physics);
    auto t0 = std::chrono::steady_clock::now();
    j.marks = judge(g, r, j.d, sim, s, onsets);
    j.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return j;
}
// A course for any mode; the easiest play found is judged.
static Gameplay course(Mode m, float blocks, std::function<void(Level&)> build, float portal = 240, bool dual = false, Mode second = Mode::Cube) {
    Level l; build(l); l.w.build(); Simulator sim(l.w);
    const bool fly = m == Mode::Ship || m == Mode::Ufo || m == Mode::Wave || m == Mode::Swing;
    Section s; s.start.p1.mode = m; s.start.p1.grounded = !fly; s.start.p1.y = fly ? 225 : 105; s.endX = blocks * 30;
    if (m != Mode::Cube && m != Mode::Robot) Simulator::corridor(s.start.p1, portal, false, dual);
    if (dual) {
        s.start.dual = true; Simulator::corridor(s.start.p1, 225, false, true);
        s.start.p2 = s.start.p1; s.start.p2.mode = second; s.start.p2.flipped = true; s.start.p2.y = s.start.p1.ceil - 15;
    }
    SearchOptions so; so.maxGroups = 6; so.maxLayer = m == Mode::Swing ? 4000 : 1500;
    auto r = findPlays(sim, s, so);
    CHECK(!r.groups.empty(), "no play in %s", modeName(m));
    Gameplay best; double least = 1e18;
    for (auto const& g : r.groups) { auto d = rate(g, r, sim.physics); if (d.rating < least) { least = d.rating; best = judge(g, r, d, sim, s, {}); } }
    return best;
}
static void gate(Level& l, float x, int from, int height) {
    for (int y = 0; y < 10; ++y) if (y < from || y >= from + height) l.add(Kind::Solid, x * 30 + 15, 105 + y * 30.f, 30, 30);
}
static void show(const char* name, Judged const& j) {
    printf("%-12s", name);
    for (int e = 0; e < (int)Element::Count; ++e) {
        auto const& m = j.marks.marks[e];
        if (m.known) printf(" %s %.1f@%d", elementName((Element)e), m.value, m.worstTick); else printf(" %s -", elementName((Element)e));
        CHECK(!m.known || (m.value >= 0 && m.value <= 10), "range");
        CHECK(!m.known || (int)m.curve.size() == j.g.steps / Gameplay::kStride + 1, "curve");
    }
    printf("  (%zu inputs, %.0f ms)\n", j.g.inputs.size(), j.seconds * 1000);
}

int main() {
    // Notes with noise and a held chord, at known times
    std::mt19937 rng(1); std::normal_distribution<float> noise(0, 1);
    std::vector<double> notes; for (int i = 0; i < 40; ++i) notes.push_back(0.5 + i * 0.25);
    const double rate_ = 44100;
    std::vector<float> pcm((size_t)(11 * rate_));
    for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = 0.05f * std::sin(2 * 3.14159f * 220 * (float)(i / rate_)) + 0.002f * noise(rng);
    for (size_t k = 0; k < notes.size(); ++k) for (int i = 0; i < 6000; ++i) {
        const float t = (float)(i / rate_), decay = std::exp(-t * 25);
        pcm[(size_t)(notes[k] * rate_) + i] += decay * (k % 2 ? 0.3f * std::sin(2 * 3.14159f * 660 * t) : 0.15f * noise(rng));
    }
    auto t0 = std::chrono::steady_clock::now();
    auto found = findOnsets(pcm, rate_);
    int hit = 0; double bias = 0;
    for (double n : notes) for (double f : found) if (std::fabs(f - n) < 0.025) { ++hit; bias += f - n; break; }
    printf("onsets: %zu found, %d of %zu right, %.1f ms late, %.0f ms for 11 s\n", found.size(), hit, notes.size(), 1000 * bias / std::max(1, hit), 1000 * std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    CHECK(hit >= 38 && found.size() <= 44, "onsets"); CHECK(std::fabs(bias / std::max(1, hit)) < 0.01, "bias");
    CHECK(findOnsets(std::vector<float>(44100, 0.f), 44100).empty(), "silence");

    std::vector<double> even, dense; for (int i = 0; i < 10; ++i) even.push_back(1.5 + i * 1.0);
    auto base = play(even, 12.5, {});
    std::vector<double> clicks; for (auto const& in : base.g.inputs) if (in.press) clicks.push_back((double)in.tick / kTps);
    std::vector<double> off = clicks; for (double& t : off) t += 0.25;
    std::vector<double> on; for (double t : clicks) { on.push_back(t); on.push_back(t + 0.5); }
    for (double t = 0; t < 13; t += 0.05) dense.push_back(t);
    auto good = play(even, 12.5, on), late = play(even, 12.5, [&] { auto v = off; for (double t : off) v.push_back(t + 0.5); std::sort(v.begin(), v.end()); return v; }()), all = play(even, 12.5, dense);
    show("on beat", good); show("off beat", late); show("dense song", all);
    CHECK(good.marks[Element::Sync].value > 9 && late.marks[Element::Sync].value < 1, "sync");
    CHECK(!all.marks[Element::Sync].known, "a song with notes everywhere proves nothing");
    CHECK(!base.marks[Element::Sync].known, "no song"); CHECK(base.marks[Element::Flow].value > 9, "even clicks flow");
    double lucky = 0; for (int k = 0; k < 8; ++k) { std::vector<double> v; std::uniform_real_distribution<double> u(0, 13); for (int i = 0; i < 26; ++i) v.push_back(u(rng)); std::sort(v.begin(), v.end()); lucky += play(even, 12.5, v).marks[Element::Sync].value / 8; }
    printf("random songs: sync %.1f on average\n", lucky); CHECK(lucky < 3, "luck");

    auto jerky = play({1.5, 3.25, 3.9, 5.65, 6.3, 8.05, 8.7, 10.45, 11.1}, 12.5, {}); show("jerky", jerky);
    CHECK(jerky.marks[Element::Flow].value < base.marks[Element::Flow].value - 1, "flow");
    CHECK(jerky.marks[Element::Variety].value > base.marks[Element::Variety].value, "variety");

    auto fast = play(even, 9, {}, [](Level& l) { auto& o = l.add(Kind::Speed, 100, 200, 30, 400); o.speed = 4; }); show("fast", fast);
    CHECK(fast.marks[Element::Readability].value < base.marks[Element::Readability].value - 2, "readability");

    auto choke = play(even, 12.5, {}, [](Level& l) { const float x = 6.5f * Physics{}.xSpeed[1] * 60; l.spike(x + 30); l.spike(x + 60); }); show("choke point", choke);
    CHECK(choke.marks[Element::Balance].value < base.marks[Element::Balance].value - 2, "balance");
    CHECK(std::abs(choke.marks[Element::Balance].worstTick - 6.5 * kTps) < 200, "place %d", choke.marks[Element::Balance].worstTick);

    // Tiny spikes on the ground so that some late clicks clip one and later ones do not
    auto bug = play(even, 12.5, {}, [](Level& l) { for (double t : {3.5, 5.5, 7.5}) l.add(Kind::Hazard, (float)t * Physics{}.xSpeed[1] * 60 + 95, 150, 1, 1); }); show("odd deaths", bug);
    CHECK(bug.marks[Element::Fairness].value < base.marks[Element::Fairness].value, "fairness");

    auto empty = play({1.5, 11}, 12.5, {}); show("empty", empty);
    CHECK(empty.marks.engaged < base.marks.engaged - .2 && empty.marks[Element::Fun].value < base.marks[Element::Fun].value, "engaged");
    CHECK(good.marks[Element::Fun].value > late.marks[Element::Fun].value + 1, "fun");
    // What makes modes unpopular is judged by what happens, not by the mode: each can do well and badly.
    struct Pair { const char* what; Element element; std::future<Gameplay> good, bad; };
    std::vector<Pair> pairs;
    using Build = std::function<void(Level&)>;
    auto pair = [&](const char* what, Element e, Mode m, float blocks, Build good, Build bad, float portal = 240) {
        pairs.push_back({what, e, std::async(std::launch::async, course, m, blocks, good, portal, false, Mode::Cube),
                         std::async(std::launch::async, course, m, blocks, bad, portal, false, Mode::Cube)});
    };
    // Swing: the same delay is harmless in big arcs and blinds the player in a straight corridor.
    Build arcs = [](Level& l) { for (int k = 0; k < 5; ++k) gate(l, 10 + k * 11.f, k % 2 ? 6 : 1, 4); };
    auto corridor = [](float height) { return [height](Level& l) { for (float x = 8; x < 60; x += 0.5f) for (int d : {-1, 1}) l.add(Kind::Hazard, x * 30, 240 + d * (height * 15 + 50), 15, 100); }; };
    pair("swing: big arcs / straight", Element::Control, Mode::Swing, 60, arcs, corridor(2.5f));
    pair("straight: ship / swing", Element::Control, Mode::Ship, 60, corridor(2.5f), corridor(2.5f));
    pairs.back().bad = std::async(std::launch::async, course, Mode::Swing, 60.f, Build(corridor(2.5f)), 240.f, false, Mode::Cube);
    // The first gates leave room for every hop, the corridor hardly any.
    pair("ufo: gates / a corridor as low as a hop", Element::Control, Mode::Ufo, 60,
        [](Level& l) { for (int k = 0; k < 7; ++k) gate(l, 9 + k * 7.f, 3, 4); },
        corridor(2.5f));
    auto ceilings = [](float gap) { return [gap](Level& l) { bool up = false; for (float x = 9; x < 50; x += gap, up = !up) l.spike2(x, up ? 8 : 0); }; };
    pair("spider: time to look / at once", Element::Readability, Mode::Spider, 54, ceilings(11), ceilings(3.5f), 225);
    auto hops = [](bool low) { return [low](Level& l) {
        for (float x : {9.f, 17.f, 25.f, 33.f}) {
            l.spike2(x, 0);
            if (low) for (int i = -3; i < 4; ++i) l.add(Kind::Hazard, (x + i) * 30 + 15, 105 + 1.7f * 30, 30, 10);
        }
    }; };
    pair("robot: free hops / micro clicks", Element::Flow, Mode::Robot, 40, hops(false), hops(true));
    Build both = [](Level& l) { for (float x : {9.f, 17.f, 25.f, 33.f}) { l.spike2(x, 0); l.spike2(x, 8); } };
    pairs.push_back({"dual: mirrored / different modes", Element::Readability,
        std::async(std::launch::async, course, Mode::Cube, 40.f, both, 225.f, true, Mode::Cube),
        std::async(std::launch::async, course, Mode::Cube, 40.f, both, 225.f, true, Mode::Ship)});
    for (auto& p : pairs) {
        auto good = p.good.get(), bad = p.bad.get();
        printf("%-36s %-11s %.1f / %.1f\n", p.what, elementName(p.element), good[p.element].value, bad[p.element].value);
        CHECK(good[p.element].value > (p.what[1] == 't' ? 6 : 8), "%s: the good one", p.what); // a tight ship is not perfect
        CHECK(good[p.element].value > bad[p.element].value + 2.5, "%s", p.what);
    }

    // How long the button is held is no difference to the player where holding does nothing.
    for (Mode m : {Mode::Ufo, Mode::Swing, Mode::Ship, Mode::Wave}) {
        Level l; for (int k = 0; k < 5; ++k) gate(l, 9 + k * 7.f, k % 2 ? 5 : 2, 4);
        l.w.build(); Simulator sim(l.w);
        Section s; s.start.p1.mode = m; s.start.p1.y = 225; s.endX = 1350; Simulator::corridor(s.start.p1, 240, false, false);
        SearchOptions so; so.maxGroups = 1; so.maxLayer = 800;
        auto r = findPlays(sim, s, so);
        CHECK(!r.groups.empty(), "no play in %s", modeName(m));
        if (r.groups.empty()) continue;
        auto g = r.groups[0]; auto d = rate(g, r, sim.physics);
        const auto was = judge(g, r, d, sim, s, {});
        for (size_t i = 1; i < g.inputs.size(); ++i) if (!g.inputs[i].press) g.inputs[i].tick = g.inputs[i - 1].tick + 1 + (int)(i * 7 % 12);
        bool down = false; size_t k = 0;
        for (int t = 0; t + 1 < (int)g.path.size(); ++t) { while (k < g.inputs.size() && g.inputs[k].tick == t) down = g.inputs[k++].press; g.path[t + 1].button = down; }
        const auto now = judge(g, r, d, sim, s, {});
        auto near_ = [](double x, double y) { return std::fabs(x - y) < 0.05; };
        const bool same = near_(was[Element::Variety].value, now[Element::Variety].value) && near_(was[Element::Flow].value, now[Element::Flow].value) && near_(was.engaged, now.engaged);
        printf("%-5s holds changed: variety %.1f / %.1f, engaged %.2f / %.2f\n", modeName(m), was[Element::Variety].value, now[Element::Variety].value, was.engaged, now.engaged);
        CHECK(same == (m == Mode::Ufo || m == Mode::Swing), "%s: hold length", modeName(m));
    }

    // What keeps players off a way: the objects it leaves out, spikes along it, nothing around it.
    {
        Level l; // a ship may fly through the orb in the middle or past it, along spikes or in the open
        const int orb = l.add(Kind::YellowOrb, 600, 300, 36, 36).uid;
        for (int k = 0; k < 60; ++k) { l.add(Kind::Solid, 15 + k * 30.f, 120, 30, 30); l.add(Kind::Solid, 15 + k * 30.f, 480, 30, 30); }
        for (int k = 30; k < 60; ++k) l.add(Kind::Hazard, 15 + k * 30.f, 148, 6, 12);
        l.w.build(); Simulator sim(l.w); sim.clickCost = 0;
        Section s; s.start.p1.mode = Mode::Ship; s.start.p1.floor = 0; s.start.p1.ceil = 2000; s.endX = 1700;
        auto fly = [&](float at) { // holds a height
            s.start.p1.y = at;
            Group g; State now = s.start; std::vector<char> buttons; bool was = false;
            auto point = [&] { PathPoint p{}; p.x = now.p1.x; p.y = now.p1.y; p.mode = now.p1.mode; p.button = now.p1.button; p.speed = now.p1.speed; g.path.push_back(p); };
            point();
            for (int t = 0; now.p1.x < s.endX && !now.dead(); ++t) {
                const bool b = now.p1.y + 6 * now.p1.vy < at + (was ? 1 : -1);
                if (b != was) g.inputs.push_back({t, b, 4, 4, false});
                was = b; sim.step(now, b, t); point();
            }
            g.steps = (int)g.path.size() - 1;
            return g;
        };
        SearchResult r; r.groups = {fly(300), fly(205), fly(700)}; r.groups[0].type = {{EventKind::Orb, orb}};
        double sum[3][(int)Reason::Count] = {};
        for (int i = 0; i < 3; ++i) {
            s.start.p1.y = r.groups[i].path[0].y;
            CHECK(r.groups[i].path.back().x >= s.endX, "way %d gets there", i);
            for (auto const& p : judge(r.groups[i], r, rate(r.groups[i], r, sim.physics), sim, s, {}).pulls) sum[i][(int)p.why] += p.log;
        }
        for (int i = 0; i < 3; ++i) printf("way %d: objects %.2f, danger %.2f, outside %.2f, clicks %.2f\n", i, sum[i][(int)Reason::Objects], sum[i][(int)Reason::Danger], sum[i][(int)Reason::Outside], sum[i][(int)Reason::Effort]);
        CHECK(sum[0][(int)Reason::Objects] == 0 && sum[1][(int)Reason::Objects] < -0.05, "the way past the orb");
        CHECK(sum[1][(int)Reason::Danger] < 4 * sum[0][(int)Reason::Danger] && sum[1][(int)Reason::Danger] < -0.1, "along the spikes");
        CHECK(sum[2][(int)Reason::Outside] < -0.5 && sum[0][(int)Reason::Outside] > -0.2, "above everything");
    }

    // What is on the screen: always the same course and the same play, only seen differently.
    struct Seen { float ahead = 330, icon = 1; std::function<void(World&, Screen&, std::vector<double> const&)> spikes = {}; float up = 0; };
    auto look = [&](Seen const& how) {
        Level l; const float speed = Physics{}.xSpeed[1] * 60;
        for (double t : even) l.spike((float)t * speed);
        Screen screen;
        for (int t = 0; t < 13 * kTps; ++t) screen.views.push_back({speed * t / kTps + how.ahead - 285, 210 + how.up, 285, 160, 0, how.icon});
        if (how.spikes) how.spikes(l.w, screen, even);
        l.w.build(); Simulator sim(l.w);
        Section s; s.start.p1.grounded = true; s.endX = 12.5f * speed;
        return judge(base.g, {}, base.d, sim, s, {}, &screen)[Element::Readability].value;
    };
    const double plain = look({}), usual = base.marks[Element::Readability].value;
    printf("seen: all along %.1f (camera not recorded %.1f)", plain, usual);
    CHECK(std::fabs(plain - usual) < 0.2, "an ordinary camera changes nothing");
    CHECK(std::fabs(look({330, 1, {}, 300}) - plain) < 0.2, "the scan flew higher: the camera follows the play");
    // Areas the user has closed lie behind the objects of the level and are nothing one could see.
    auto closed = [](float bottom, float top) { return [=](World& w, Screen& screen, std::vector<double> const& at) {
        for (size_t i = 0; i < at.size(); ++i) screen.draw((int)i, 0, 1.f);
        Zone z; z.shape = rectangle({100, bottom}, {9000, top}); z.from = 1; std::vector<float> percent; for (int t = 0; t < 13 * kTps; ++t) percent.push_back(t / 40.f);
        place({z}, w, percent); w.build(); place({z}, w, percent); }; }; // twice, as when only the areas change
    CHECK(std::fabs(look({330, 1, closed(400, 500)}) - plain) < 0.2, "areas elsewhere");
    const double low = look({330, 1, closed(170, 200)}); CHECK(std::fabs(low - plain) < 0.5, "an area right above the jumps: %f", low);
    // Switched on, faded in, or brought in some time before the click.
    auto pops = [](double lead) { return [lead](World& w, Screen&, std::vector<double> const& at) { w.tracks.resize(w.objects.size());
        for (size_t i = 0; i < at.size(); ++i) { auto& o = w.objects[i]; w.tracks[i].push(0, {o.x, o.y, 0, 0}); w.tracks[i].push((int)((at[i] - lead) * kTps), {o.x, o.y, 0, 1}); } }; };
    auto fades = [](double lead) { return [lead](World&, Screen& screen, std::vector<double> const& at) {
        for (size_t i = 0; i < at.size(); ++i) for (int t = 0; t <= 12; ++t) screen.draw((int)i, (int)((at[i] - lead - .25 + t / 48.) * kTps), t / 12.f); }; };
    auto falls = [](double lead, double takes) { return [lead, takes](World& w, Screen&, std::vector<double> const& at) { w.tracks.resize(w.objects.size());
        for (size_t i = 0; i < at.size(); ++i) { auto& o = w.objects[i]; const int end = (int)((at[i] - lead) * kTps), n = (int)(takes * kTps);
            for (int t = 0; t <= n; ++t) if (end - n + t >= 0) w.tracks[i].push(end - n + t, {o.x, o.y + 200 - 200.f * t / n, 0, 1}); } }; };
    double before[2] = {plain + 0.1, plain + 0.1};
    for (double lead : {1.2, 0.8, 0.5, 0.3, 0.1}) {
        const double p = look({330, 1, pops(lead)}), f = look({330, 1, fades(lead)});
        printf("; %.1f s before: switched on %.1f, faded in %.1f", lead, p, f);
        CHECK(p <= before[0] && f <= before[1], "the later, the worse"); before[0] = p; before[1] = f;
    }
    CHECK(before[0] < 1 && before[1] < 2, "out of nowhere");
    const double sudden = look({330, 1, falls(0.2, 0.1)}), steady = look({330, 1, falls(0, 1.4)});
    const double close = look({110}), blind = look({330, 0.f}), faint = look({330, 1, [](World&, Screen& screen, std::vector<double> const& at) { for (size_t i = 0; i < at.size(); ++i) screen.draw((int)i, 0, 0.3f); }});
    printf("\n      jumps in late %.1f, comes down steadily %.1f, camera shows little ahead %.1f, icon hidden %.1f, faint obstacles %.1f\n", sudden, steady, close, blind, faint);
    CHECK(sudden < 2 && steady > 8, "movement"); CHECK(close < 4 && blind < 0.1, "camera and icon"); CHECK(faint < plain - 1 && faint > close, "faint");

    auto none = play({}, 3, {}); CHECK(!none.marks[Element::Fun].known, "nothing to do");
    printf(fails ? "%d checks failed\n" : "all checks passed\n", fails);
    return fails != 0;
}
