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
    const auto ways_ = compare(plays, counts);
    auto o = combine(plays, ways_);
    double sum = 0; for (double s : o.shares) sum += s;
    CHECK(!o.known || std::fabs(sum - 1) < 1e-9, "shares %f", sum);
    double factors = 0; for (double f : o.factors) factors += f;
    CHECK(!o.known || std::fabs(factors - o.rating) < 1e-6, "factors %f %f", factors, o.rating);
    double last = -1;
    for (double c : {0.5, 0.2, 0.11, 0.058, 0.03, 0.0155, 0.005}) { const double p = passChance(plays, ways_, c); CHECK(p >= last - 1e-9, "a better player passes less: %f %f", last, p); last = p; }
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

    // What draws players to a way or keeps them off it, although all of these are equally hard.
    auto with = [](Way w, Reason why, double log) { for (int k = 0; k < 10; ++k) w.m.pulls.push_back({100 + k * 100, why, log}); return w; };
    auto unseen = [](Way w, double clear) { w.m.signs.push_back({300, clear}); return w; };
    const auto left = way(0, 24, 8), right = way(6, 24, 2), third = way(12, 24, 4);
    for (Reason why : {Reason::OffBeat, Reason::Objects, Reason::Danger, Reason::Outside, Reason::Effort}) {
        double last = .5;
        for (double log : {-0.02, -0.1, -0.3, -3.0}) {
            auto o = all({left, with(right, why, log)});
            CHECK(o.shares[1] < last && o.shares[1] > 0.03, "%s: %f", reasonText(why), o.shares[1]); last = o.shares[1];
            const bool finding = why == Reason::Objects || why == Reason::Outside; // these only cost a few tries unless they are strong
            CHECK(log > (finding ? -1 : -0.05) || (o.why[1] == why && o.why[0] == Reason::None), "%s is given as the reason", reasonText(why));
        }
    }
    // The easy way is the rule. What people like decides between ways that are about equally hard, however much of it comes together.
    {
        auto worst = right;
        for (Reason why : {Reason::OffBeat, Reason::Danger, Reason::Effort}) worst = with(worst, why, -3);
        const double liked = all({left, worst}).shares[1];
        CHECK(std::fabs(liked - 1 / (1 + ChoiceOptions{}.most)) < 0.01, "all dislikes together: %f", liked);
        const auto harder = way(0, 21, 8);
        const double p = passChance(harder.d, DifficultyOptions{}.averagePerson * 10 / worst.d.rating);
        const double taken = all({harder, worst}).shares[1];
        printf("a disliked way against one that passes in %.0f %% instead of 50 %%: taken by %.0f %%\n", 100 * p, 100 * taken);
        CHECK(p < 0.4 && taken > 0.6, "the easier way is taken although nothing speaks for it: %f", taken);
    }
    {
        std::vector<Way> crowded(20, way(0, 12, 8)); crowded[0] = left; crowded.push_back(right); // an easy way among hard ones that look like it
        CHECK(std::fabs(all(crowded).shares[0] - .5) < 0.02, "hard copies do not count against the easy way: %f", all(crowded).shares[0]);
    }
    CHECK(all({unseen(way(1, 24, 8), 0), left}).shares[0] > 1.5 * all({unseen(way(9, 24, 8), 0), left}).shares[0], "what is next to a known way is found by accident");
    auto same = all({left, with(left, Reason::OffBeat, -1)});
    CHECK(std::fabs(same.shares[0] - .5) < 1e-6, "where the ways do not part nothing is chosen: %f", same.shares[0]);
    double last = 0;
    for (double clear : {0.0, 0.1, 0.3, 0.7, 1.0}) {
        auto o = all({unseen(way(0, 26, 8), clear), right}); // a little easier than the other one
        printf("seen in time by %.0f %%: taken by %.0f %%\n", 100 * clear, 100 * o.shares[0]);
        CHECK(o.shares[0] > last, "the clearer, the more take it"); last = o.shares[0];
        if (clear == 0) CHECK(o.shares[0] < 0.1 && o.why[0] == Reason::Unseen, "nobody takes what nobody sees: %f", o.shares[0]);
    }
    const auto trap = unseen(way(0, 60, 8), 0.3);
    CHECK(all({trap, hard}).shares[0] > 0.9, "whoever is stuck on a hard way finds the easy one in the end: %f", all({trap, hard}).shares[0]);
    std::vector<Way> hidden(20, unseen(left, 0.3)); hidden.push_back(right);
    CHECK(std::fabs(all(hidden).shares.back() - all({unseen(left, 0.3), right}).shares.back()) < 0.02, "copies of a hidden way are one");

    // The integral against going through all sets of known ways.
    {
        std::vector<Way> const ways = {unseen(way(0, 27, 8), 0.04), unseen(way(60, 26, 2), 0.1), way(120, 25, 4)};
        std::vector<RatedPlay> plays; for (auto const& w : ways) plays.push_back({&w.g, &w.d, &w.m});
        const auto w = compare(plays, {1, 1, 1}); const auto o = combine(plays, w);
        double p[3], sum[3] = {}, total = 0;
        for (int i = 0; i < 3; ++i) p[i] = passChance(ways[i].d, DifficultyOptions{}.averagePerson * 10 / o.rating);
        for (int i = 0; i < 3; ++i) for (int set = 0; set < 8; ++set) if (set >> i & 1) {
            const double level = -std::log2(p[i]), f = level - std::floor(level), a = ChoiceOptions{}.favour();
            double chance = 1, weights = 0;
            for (int j = 0; j < 3; ++j) {
                auto k = [&](double l) { return 1 - 1 / (1 - ChoiceOptions{}.tries / 2 * std::pow(2, l) * std::log(1 - std::min(w.seen[j], 1 - 1e-9))); };
                const double known = k(std::floor(level)) * (1 - f) + k(std::floor(level) + 1) * f;
                chance *= set >> j & 1 ? known : 1 - known; weights += set >> j & 1 ? std::pow(p[j], a) : 0;
            }
            sum[i] += chance * std::pow(p[i], a) / weights; total += chance * std::pow(p[i], a) / weights;
        }
        for (int i = 0; i < 3; ++i) CHECK(std::fabs(sum[i] / total - o.shares[i]) < 0.01, "way %d: %f by hand, %f", i, sum[i] / total, o.shares[i]);
    }
    CHECK(all({left, right, third}).ways > 2.9, "three ways");

    printf(fails ? "%d checks failed\n" : "all checks passed\n", fails);
    return fails != 0;
}
