// The verdict over all types has to follow what players do, not how many types were listed.
#include "../src/core/Overall.hpp"
#include <cmath>
#include <cstdio>
using namespace gdp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d %s  ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)

// A play at a height with evenly spaced clicks of one timing window.
struct Way { Group g; Difficulty d; Gameplay m; };
static Way way(float blocksUp, int window, double fun, int clicks = 10) {
    Way w; const int steps = 5 * kTps;
    for (int t = 0; t <= steps; ++t) { PathPoint p{}; p.x = t * 1.3f; p.y = 105 + blocksUp * 30; p.speed = 1; w.g.path.push_back(p); }
    w.g.steps = steps;
    for (int k = 0; k < clicks; ++k) w.g.inputs.push_back({100 + k * 100, true, window / 2, window - 1 - window / 2, false});
    w.d = rate(w.g, {}, {});
    for (auto& m : w.m.marks) { m.known = true; m.value = fun; m.curve.assign(steps / Gameplay::kStride + 1, (float)fun); }
    w.m[Element::Sync] = {};
    return w;
}
static Overall all(std::vector<Way> const& ways, std::vector<char> counts = {}) {
    std::vector<RatedPlay> plays; for (auto const& w : ways) plays.push_back({&w.g, &w.d, &w.m});
    if (counts.empty()) counts.assign(ways.size(), 1);
    const auto alike = likeness(plays);
    auto o = combine(plays, counts, alike);
    double sum = 0; for (double s : o.shares) sum += s;
    CHECK(!o.known || std::fabs(sum - 1) < 1e-9, "shares %f", sum);
    double factors = 0; for (double f : o.factors) factors += f;
    CHECK(!o.known || std::fabs(factors - o.rating) < 1e-6, "factors %f %f", factors, o.rating);
    double last = -1;
    for (double c : {0.5, 0.2, 0.11, 0.058, 0.03, 0.0155, 0.005}) { const double p = passChance(plays, counts, alike, c); CHECK(p >= last - 1e-9, "a better player passes less: %f %f", last, p); last = p; }
    return o;
}

int main() {
    const auto easy = way(0, 24, 8), hard = way(6, 8, 2), equal = way(6, 24, 2);
    printf("easy %.1f, hard %.1f\n", easy.d.rating, hard.d.rating);
    auto one = all({easy});
    CHECK(std::fabs(one.rating - easy.d.rating) < 0.01 && std::fabs(one.ways - 1) < 1e-6, "one type is itself: %f %f", one.rating, one.ways);
    CHECK(one.gameplay[Element::Fun].value == 8 && !one.gameplay[Element::Sync].known, "marks");

    auto copies = all(std::vector<Way>(20, easy));
    CHECK(std::fabs(copies.rating - easy.d.rating) < 0.01 && std::fabs(copies.ways - 1) < 1e-3, "copies change nothing: %f %f", copies.rating, copies.ways);

    auto mixed = all({easy, hard});
    printf("with a hard way: %.2f, taken by %.1f %%, worth %.2f ways, fun %.2f\n", mixed.rating, 100 * mixed.shares[1], mixed.ways, mixed.gameplay[Element::Fun].value);
    CHECK(mixed.shares[1] < 0.05 && std::fabs(mixed.rating - easy.d.rating) < 0.3 && mixed.gameplay[Element::Fun].value > 7.6, "a much harder way hardly counts");

    auto half = all({easy, equal});
    CHECK(std::fabs(half.shares[0] - .5) < 1e-6 && std::fabs(half.ways - 2) < 0.02 && std::fabs(half.gameplay[Element::Fun].value - 5) < 1e-6, "two equal ways: %f %f", half.shares[0], half.ways);
    std::vector<Way> many(20, easy); many.push_back(equal);
    auto crowd = all(many);
    CHECK(std::fabs(crowd.shares.back() - .5) < 0.02 && std::fabs(crowd.ways - 2) < 0.03, "copies do not outvote another way: %f", crowd.shares.back());

    auto off = all({easy, hard}, {0, 1});
    CHECK(std::fabs(off.rating - hard.d.rating) < 0.01 && off.shares[0] == 0 && off.gameplay[Element::Fun].value == 2, "an unchecked type has no say");
    CHECK(!all({easy, hard}, {0, 0}).known, "nothing checked");
    auto idle = way(3, 24, 5, 0);
    CHECK(all({idle}).rating == 0, "nothing to do");
    CHECK(all({idle, hard}).rating < 0.01, "a way with nothing to do");

    printf(fails ? "%d checks failed\n" : "all checks passed\n", fails);
    return fails != 0;
}
