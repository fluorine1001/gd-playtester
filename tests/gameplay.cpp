// Each mark has to react to the flaw it stands for, and to nothing that is not a flaw.
#include "../src/core/Gameplay.hpp"
#include "../src/core/Song.hpp"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
using namespace gdp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d %s  ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)

struct Level {
    World w; int uid = 1;
    Object& add(Kind k, float x, float y, float ww, float hh) { Object o; o.uid = uid++; o.kind = k; o.x = x; o.y = y; o.w = ww; o.h = hh; w.objects.push_back(o); return w.objects.back(); }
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
    auto none = play({}, 3, {}); CHECK(!none.marks[Element::Fun].known, "nothing to do");
    printf(fails ? "%d checks failed\n" : "all checks passed\n", fails);
    return fails != 0;
}
