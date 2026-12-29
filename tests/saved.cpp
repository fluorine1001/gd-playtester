// Results have to come back from a file exactly as they were, and damaged files must be noticed.
#include "../src/core/Overall.hpp"
#include "../src/core/Saved.hpp"
#include <cmath>
#include <cstdio>
#include <random>
#include <sstream>
using namespace gdp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d %s  ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)

// A few plays with something in every field. They are written down here and were never played.
static Saved analysis() {
    std::mt19937 rng(7);
    auto real = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
    std::vector<Group> made;
    for (int n = 0; n < 4; ++n) {
        Group g; g.steps = 900; g.clicks = 3 + n; g.exact = n % 2;
        for (int t = 0; t <= g.steps; ++t) g.path.push_back({100 + t * 1.3f, (float)real(105, 200), 0, 0, (Mode)(n % 8), n == 3, t % 50 < 10, n == 1, n == 2, (uint8_t)(n % 5), t == 300});
        for (int k = 0; k < g.clicks; ++k) { g.inputs.push_back({100 + 100 * k, true, 3 + n, 4, false}); g.inputs.push_back({140 + 100 * k, false, 9, 9, k == 1}); }
        g.type = {{EventKind::Orb, 4 + n}, {EventKind::Route, -n}}; g.events = g.type; g.eventTicks = {200, 300};
        made.push_back(std::move(g));
    }
    Saved s;
    for (auto const& g : made) {
        RatedGroup r{g, rate(g, {}, {}), {}};
        for (auto& m : r.gameplay.marks) { m.known = true; m.value = real(0, 10); for (int t = 0; t <= g.steps; t += Gameplay::kStride) m.curve.push_back((float)real(0, 10)); }
        r.check = s.groups.size() % 2 ? RatedGroup::Check::Died : RatedGroup::Check::Passed; r.checkPercent = 12.5f; r.drift = .25f; r.counted = s.groups.size() != 1;
        s.groups.push_back(std::move(r));
    }
    if (!s.groups.empty()) s.attempt = s.groups[0];
    s.info = {"\xEC\xA7\x80\xEB\xA9\x94 1", 1798374286, 123, "Level", 0xfedcba9876543210ull, "2.2081", 10.5f, 20.25f, (int)s.groups.size(), 17.5, kRatingVersion};
    s.began = Saved::Began::Checkpoint;
    s.part.start = StartAt{100, 15, Mode::Wave, 3, true, false, true, false, false, 2, 1, true, false, true, -3.5f, 1, true};
    s.part.end = EndAt{1200, 300, 2}; s.part.from = 10.5f; s.part.to = 20.25f;
    for (int i = 0; i < 1000; ++i) s.percent.push_back(10 + i * .01f);
    s.passRate = .7; s.nerve = .002; s.startTime = 12; s.zones = "zones"; s.complete = true; s.seconds = 1.25; s.message = "message"; s.notes = {"one", "", "three"};
    return s;
}
static std::string text(Saved const& s) { std::ostringstream out; save(out, s); return out.str(); }
static bool read(std::string const& data, Saved& s) { std::istringstream in(data); return load(in, s); }
static Overall verdict(Saved const& s) {
    std::vector<RatedPlay> plays; std::vector<char> counts;
    for (auto const& g : s.groups) { plays.push_back({&g.play, &g.difficulty, &g.gameplay}); counts.push_back(g.counted); }
    return combine(plays, compare(plays, counts));
}

int main() {
    const Saved s = analysis();
    CHECK(s.groups.size() >= 2, "%zu types", s.groups.size());
    const std::string data = text(s);
    printf("%zu types, %zu bytes\n", s.groups.size(), data.size());

    Saved t;
    CHECK(read(data, t), "does not load");
    CHECK(text(t) == data, "differs after a round trip"); // covers every field that is written
    CHECK(t.info.name == s.info.name && t.info.time == s.info.time && t.info.looks == s.info.looks && t.info.types == s.info.types, "info");
    CHECK(t.part == s.part && t.began == s.began && t.percent == s.percent && t.notes == s.notes && t.zones == s.zones && t.attempt, "part");
    CHECK(t.passRate == s.passRate && t.nerve == s.nerve && t.startTime == s.startTime && t.complete && !t.coarse && t.message == s.message, "options");
    for (size_t i = 0; i < std::min(s.groups.size(), t.groups.size()); ++i) {
        auto const& a = s.groups[i]; auto const& b = t.groups[i];
        CHECK(a.play.type == b.play.type && a.play.steps == b.play.steps && a.play.clicks == b.play.clicks && a.play.inputs.size() == b.play.inputs.size(), "play %zu", i);
        CHECK(a.check == b.check && a.checkPercent == b.checkPercent && a.drift == b.drift && a.counted == b.counted, "check %zu", i);
        bool same = a.play.path.size() == b.play.path.size();
        for (size_t k = 0; same && k < a.play.path.size(); ++k) {
            auto const& p = a.play.path[k]; auto const& q = b.play.path[k];
            same = p.x == q.x && p.y == q.y && p.button == q.button && p.dual == q.dual && p.mode == q.mode && p.speed == q.speed && p.mini == q.mini && p.flipped == q.flipped && p.transitions == q.transitions
                && (!p.dual || (p.x2 == q.x2 && p.y2 == q.y2));
        }
        CHECK(same, "path %zu", i);
        CHECK(a.difficulty.rating == b.difficulty.rating && a.difficulty.curve == b.difficulty.curve && a.difficulty.inputs.size() == b.difficulty.inputs.size(), "difficulty %zu", i);
        for (int f = 0; f < (int)Factor::Count; ++f) CHECK(a.difficulty.share[f] == b.difficulty.share[f], "share %d", f);
        for (int e = 0; e < (int)Element::Count; ++e) CHECK(a.gameplay.marks[e].value == b.gameplay.marks[e].value && a.gameplay.marks[e].known == b.gameplay.marks[e].known && a.gameplay.marks[e].curve == b.gameplay.marks[e].curve, "mark %d", e);
        CHECK(a.gameplay.pulls.size() == b.gameplay.pulls.size() && a.gameplay.signs.size() == b.gameplay.signs.size(), "pulls %zu", i);
        for (size_t k = 0; k < std::min(a.gameplay.pulls.size(), b.gameplay.pulls.size()); ++k) CHECK(a.gameplay.pulls[k].why == b.gameplay.pulls[k].why && a.gameplay.pulls[k].log == b.gameplay.pulls[k].log, "pull %zu", k);
    }
    // The verdict that is worked out again is the one from before.
    const auto before = verdict(s), after = verdict(t);
    CHECK(before.known && before.rating == after.rating && before.shares == after.shares, "%f %f", before.rating, after.rating);

    // The list only needs the beginning of the file.
    SavedInfo info;
    std::istringstream first(data.substr(0, 400));
    CHECK(load(first, info) && info.name == s.info.name && info.rating == s.info.rating, "info alone");

    // Nothing at all is fine too.
    Saved none, back;
    CHECK(read(text(none), back) && back.groups.empty() && !back.attempt && !back.part.start, "empty");

    // Cut off, changed or foreign files.
    std::mt19937 random(1);
    for (int i = 0; i < 300; ++i) CHECK(!read(data.substr(0, random() % data.size()), t), "cut off");
    for (int i = 0; i < 300; ++i) {
        std::string bad = data;
        bad[i < 100 ? i : random() % bad.size()] ^= (char)(1 << random() % 8);
        CHECK(!read(bad, t), "changed, %d", i);
    }
    CHECK(!read("", t) && !read("playtester 1\n", t) && !read(std::string(1000, '\xff'), t), "foreign");

    puts(fails ? "FAILED" : "all passed");
    return fails != 0;
}
