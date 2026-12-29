#include "../src/core/ZoneEdit.hpp"
#include <cmath>
#include <cstdio>
#include <random>
using namespace gdp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d %s  ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)

static Sign sign(Kind k, float x, float y, float w = 30, float h = 90) { Sign s; s.what.kind = k; s.what.x = x; s.what.y = y; s.what.w = w; s.what.h = h; return s; }
static bool close(float a, float b, float by) { return std::fabs(a - b) <= by; }

// To the right on the ground, back to the left above, to the right again on top: x 300 is passed three times.
static std::vector<Sign> folded() {
    auto up = sign(Kind::Teleport, 1200, 105), again = sign(Kind::Teleport, 90, 405);
    up.what.hasExit = again.what.hasExit = true;
    up.what.exitX = 1100; up.what.exitY = 405; up.what.reverse = true;
    again.what.exitX = 120; again.what.exitY = 705; again.what.reverse = true;
    return {up, again, sign(Kind::Ship, 700, 405), sign(Kind::Wave, 700, 705), sign(Kind::Ball, 200, 105)};
}
// Any speeds will do here: these are places on straight lines, not plays.
static Journey journey(float length, double seconds = 0) { Journey j; j.speeds.x = {4.186f, 5.193f, 6.457f, 7.8f, 9.6f}; j.length = length; j.seconds = seconds; return j; }
static Route walked(std::vector<Sign> const& signs, float length, double seconds = 0) {
    Route r; walk(r, signs, journey(length, seconds)); return r;
}

static const ZoneEdit::Keys kShift{true, false, false};

int main() {
    for (auto& of : Player::sizes) of = {15, 9}; // any will do, nobody moves here
    { // straight on: portals, the nearer of two above one another, percentages by length and by time
        auto fast = sign(Kind::Speed, 600, 105); fast.what.speed = 3;
        auto r = walked({fast, sign(Kind::Ship, 900, 105), sign(Kind::Wave, 900, 330), sign(Kind::SizeMini, 900, 105), sign(Kind::GravityUp, 1500, 105)}, 3000);
        CHECK(close(r.back().x, 3000, 10) && close(r.back().percent, 100, .1f), "reaches the end");
        const int i = atPercent(r, 40); auto s = startFrom(r, i);
        CHECK(close(s.x, 1200, 10) && s.mode == Mode::Ship && s.speed == 3 && s.mini && !s.flipped && close(s.y, 15, 40), "x %f y %f", s.x, s.y);
        CHECK(indexOf(r, s) == i && passes(r, {1200, 105}).size() == 1, "found again");
        CHECK(startFrom(r, atPercent(r, 10)).mode == Mode::Cube && startFrom(r, atPercent(r, 80)).flipped, "before and after");
        const double all = r.back().time; auto t = walked({fast}, 3000, all * 2);
        CHECK(close(t.back().percent, 50, 6), "by time: %f", t.back().percent);
    }
    { // the same place three times
        auto r = walked(folded(), 2000);
        auto all = passes(r, {300, 105}); CHECK(all.size() == 3, "%zu passes", all.size());
        if (all.size() == 3) {
            CHECK(!r[all[0]].left && r[all[1]].left && !r[all[2]].left && r[all[0]].mode == Mode::Ball && r[all[1]].mode == Mode::Ship && r[all[2]].mode == Mode::Ship, "states");
            CHECK(nearest(r, all, {300, 400}) == 1 && nearest(r, all, {300, 700}) == 2 && nearest(r, all, {300, 100}) == 0, "by height");
        }
        for (int k = 0; k < 3; ++k) { auto s = startFrom(r, all[k]); CHECK(s.pass == k && indexOf(r, s) == all[k] && s.reverse == (k == 1), "pass %d", k); }
        // How often the end comes by after the start.
        Part p; p.end = EndAt{300, 700, 2}; CHECK(passesUntil(r, p) == 3, "from the beginning");
        p.start = startFrom(r, all[1]); p.end = EndAt{600, 700, 2}; CHECK(passesUntil(r, p) == 1, "after the second pass: %d", passesUntil(r, p));
        p.end = EndAt{600, 105, 0}; CHECK(passesUntil(r, p) == 0, "the end lies before the start");
        // Counted step by step, as the scan does it, the end is at the same moment.
        p.end = EndAt{600, 700, 2}; int count = 0, at = -1;
        for (int i = startOf(r, p) + 1; i < (int)r.size() && at < 0; ++i) if (crosses(r[i - 1], r[i], {600, 700}) && ++count == passesUntil(r, p)) at = i;
        CHECK(at == endOf(r, p), "same moment");
    }
    { // gameplay turned upwards
        auto up = sign(Kind::Rotate, 600, 500, 0, 1e5f); up.what.toSideways = true;
        auto r = walked({up, sign(Kind::Ship, 600, 600, 90, 30)}, 3000);
        CHECK(r.back().sideways && r.back().y > 600 && r.back().mode == Mode::Ship && close(r.back().x, 600, 30), "y %f", r.back().y);
        auto all = passes(r, {500, 400}); CHECK(all.size() == 2 && r[all[1]].sideways, "both directions count");
        CHECK(nearest(r, all, {590, 400}) == 1, "beside the way up");
    }
    { // flown places are kept and the rest is added
        Route r; for (int i = 0; i < 50; ++i) { Place p; p.x = i * 10.f; p.y = 200; p.time = i / 30.; p.flown = true; p.mode = Mode::Ufo; r.push_back(p); }
        walk(r, {}, journey(1000));
        CHECK(r[20].flown && !r.back().flown && r.back().mode == Mode::Ufo && r.back().y == 200 && r.back().x >= 1000, "continued");
    }
    { // only what can really be played is shown
        Route r; for (int i = 0; i < 300; ++i) { Place p; p.x = i * 5.f; p.y = 105; p.time = i / 60.; p.percent = i / 10.f; p.flown = true; r.push_back(p); }
        CHECK(playableUntil(r, {}, 0) == 300, "all of it");
        Zone z; z.shape = rectangle({600, 90}, {630, 120}); CHECK(playableUntil(r, {z}, 0) == 117 && playableUntil(r, {z}, 150) == 300, "until the area: %d", playableUntil(r, {z}, 0));
        z.from = 50; CHECK(playableUntil(r, {z}, 0) == 300, "an area for later"); z.from = 0; z.players = 2; CHECK(playableUntil(r, {z}, 0) == 300, "for the other icon"); z.players = 3; z.on = false; CHECK(playableUntil(r, {z}, 0) == 300, "off");
        lose(r); const int end = playableUntil(r, {}, 0); CHECK(end >= 238 && end <= 240, "without the way to the death: %d", end);
        walk(r, {}, journey(3000)); CHECK(playableUntil(r, {}, 0) == end && !r.back().lost && playableUntil(r, {}, 400) == 400, "a guess is no play");
        auto two = walked({sign(Kind::Ship, 600, 105), sign(Kind::Wave, 600, 225)}, 2000), one = walked({sign(Kind::Ship, 600, 105), sign(Kind::Ship, 600, 225)}, 2000);
        CHECK(two.back().unsure && !two[10].unsure && !one.back().unsure, "a choice of portals");
    }
    { // on surfaces
        Object o; o.x = 300; o.y = 135; o.w = o.h = 30;
        CHECK(settle({o}, {310, 170}, 15, 20).y == 165, "on the block"); CHECK(settle({o}, {400, 112}, 15, 20).y == 105, "on the ground");
        CHECK(settle({o}, {310, 250}, 15, 20).y == 250, "in the air"); CHECK(settle({o}, {400, 40}, 15, 20).y == 105, "never below the ground");
    }
    { // the tool
        ZoneEdit e; e.route = walked(folded(), 2000); e.choose(Tool::Section);
        auto click = [&](Point p) { e.press(p, 1, {}); e.release(); };
        click({500, 110}); CHECK(e.part.start && e.part.start->y == 20 && e.part.start->mode == Mode::Ball && e.part.start->pass == 0 && !e.placingEnd, "start");
        e.placeMark({602, 400}, true); CHECK(e.part.end && e.part.end->x == 602 && e.part.end->pass == 1 && passesUntil(e.route, e.part) == 2, "end on the way back");
        e.nextPass(1); CHECK(e.part.end->pass == 2 && close(e.part.to, e.route[endOf(e.route, e.part)].percent, .1f), "next pass");
        e.press({505, 100}, 1, {}); CHECK(!e.placingEnd, "takes the start"); e.drag({560, 408}, {}); e.release();
        CHECK(e.part.start->reverse && e.part.start->mode == Mode::Ship && e.part.start->pass == 1 && !e.placingEnd, "dragged to the other way");
        const Part was = e.part;
        e.placeAt(5); e.placeAt(50); e.undo(); CHECK(e.part == was, "typing is one step");
        for (int i = 0; i < 4; ++i) { CHECK(e.undo(), "undo"); }
        CHECK(e.part == Part{} && !e.undo(), "all undone");
        while (e.redo()) {}
        CHECK(e.part.start && std::fabs(e.part.from - 50) < 1, "redone");
        e.press({400, 100}, 1, {}); CHECK(e.framing(), "may move the view"); e.cancel(); CHECK(std::fabs(e.part.from - 50) < 1, "cancelled");
        auto hand = *e.part.start; hand.mode = Mode::Robot; hand.own = true; e.setStart(hand); e.placeAt(20); CHECK(e.part.start->mode == Mode::Robot, "a chosen state stays");
        e.placingEnd = false; e.clearMark(); CHECK(!e.part.start && e.part.from == 0, "cleared");
    }
    { // start and end can be anywhere, not only where the route has a place or the grid a line
        ZoneEdit e; e.route = walked({}, 3000); e.choose(Tool::Section); e.placingEnd = false;
        float last = -1;
        for (float x = 700; x < 701; x += .05f) {
            e.placeMark({x, 200.03f}, false); CHECK(e.part.start->x == x && close(e.part.start->y, 110.03f, 1e-3f), "%f", e.part.start->x);
            CHECK(close(e.part.from, x / 30, 1e-4f) && e.part.from > last, "%f percent at %f", e.part.from, x); last = e.part.from;
            e.placeMark({x + 1, 105}, true); CHECK(e.part.end->x == x + 1 && close(e.part.to, (x + 1) / 30, 1e-4f) && passesUntil(e.route, e.part) == 1, "end");
        }
        for (float p = 41; p < 41.05f; p += .001f) {
            e.placingEnd = false; e.placeAt(p); CHECK(close(e.part.start->x, p * 30, .002f) && e.part.from == p, "%f", e.part.start->x);
            e.placingEnd = true; e.placeAt(p + 1); CHECK(close(e.mark(true).x, p * 30 + 30, .002f), "%f", e.mark(true).x);
        }
        e.endStep(); e.placingEnd = false; e.nudge(.1f, 0); CHECK(close(e.part.start->x, 41.049f * 30 + .1f, .04f), "arrow keys");
        e.press(e.mark(false), .1f, {}); const Point m = e.mark(false); e.drag({m.x + 7.77f, m.y}, {}); e.release(); CHECK(close(e.mark(false).x, m.x + 7.77f, 1e-3f), "dragged");
        e.press(e.mark(false), 1, kShift); e.drag({1501, 107}, kShift); e.release(); CHECK(e.mark(false).x == 1500 && e.mark(false).y == 105, "snaps with Shift: %f %f", e.mark(false).x, e.mark(false).y);
        e.press({900, 120}, 1, {false, false, true}); for (float x : {910.f, 1000.f, 1200.5f}) e.drag({x, 130}, {}); e.release();
        CHECK(e.part.start->x == 900 && e.part.end->x == 1200.5f && passesUntil(e.route, e.part) == 1, "both in one go");
        e.press({1202, 700}, 1, {}); CHECK(e.placingEnd && !e.framing(), "the end at any height"); e.drag({1302, 700}, {}); e.release(); CHECK(close(e.part.end->x, 1300.5f, 1e-3f), "%f", e.part.end->x);
        e.undo(); e.undo();
        // Switched off and on again, with everything that was chosen.
        auto hand = *e.part.start; hand.own = hand.mirror = hand.resetCamera = true; hand.order = 7; hand.channel = 2; e.setStart(hand); const Part was = e.part;
        e.switchStart(); CHECK(!e.part.start && e.part.from == 0 && e.part.spare == hand, "off"); e.switchStart(); CHECK(e.part == was, "on");
        e.switchStart(); e.placeMark({600, 105}, false); CHECK(e.part.start->order == 7 && !e.part.spare, "placing it switches it on"); e.undo(); e.undo(); CHECK(e.part == was, "undone");
        e.placeMark({-20, 105}, false); CHECK(e.part.start->x == -20 && e.part.from == 0, "before the level");
    }
    { // the state by hand
        ZoneEdit e; e.route = walked({sign(Kind::Ship, 600, 105)}, 3000); e.choose(Tool::Section);
        e.changeStart([](StartAt& s) { s.speed = 3; }); CHECK(e.part.start && e.part.start->own && e.part.start->x == 0 && e.part.start->speed == 3, "from the beginning");
        e.placeMark({900, 105}, false); CHECK(e.part.start->mode == Mode::Cube && e.part.start->speed == 3, "stays when moved");
        const Part was = e.part; e.changeStart([](StartAt& s) { s.order = 1; }, true); e.changeStart([](StartAt& s) { s.order = 12; }, true); e.undo(); CHECK(e.part == was, "typing is one step");
        e.followRoute(); CHECK(e.part.start->mode == Mode::Ship && e.part.start->speed == 1 && e.part.start->x == 900 && !e.part.start->own, "follows the level");
        e.switchStart(); e.changeStart([](StartAt& s) { s.mini = true; }); CHECK(!e.part.start && e.part.spare->mini, "changed while off");
    }
    { // an attempt from the middle: the way before it is filled in
        Route all = walked({}, 3000), late(all.begin() + 100, all.begin() + 200), none;
        lead(late, all); CHECK(late.size() == 200 && late[0].percent == 0 && late[150].x == all[150].x, "%zu", late.size());
        lead(none, all); CHECK(none.size() == all.size(), "nothing flown");
    }
    { // the level has a start position of its own: that is where it starts, not at 0
        ZoneEdit e; e.route = walked({}, 3000); e.choose(Tool::Section);
        StartAt own; own.x = 900; own.y = 45; own.mode = Mode::Wave; e.levelStart = own; e.begin = e.part.from = 30;
        CHECK(e.mark(false) == (Point{900, 135}) && e.startNow() == own, "shown");
        e.placeAt(50); CHECK(close(e.part.start->x, 1500, .01f), "percent of the whole level: %f", e.part.start->x);
        e.clearMark(); CHECK(!e.part.start && e.part.from == 30 && e.startNow() == own, "back to it");
        e.placeAt(0); CHECK(e.part.start->x == 0 && e.part.from == 0, "the beginning can still be chosen");
        e.switchStart(); CHECK(e.part.from == 30, "disabled");
    }
    { // mirrored
        auto m = sign(Kind::Decoration, 600, 105); m.mirror = 1; auto n = m; n.mirror = 0; n.what.x = 900;
        auto r = walked({m, n}, 2000); CHECK(!startFrom(r, atPercent(r, 20)).mirror && startFrom(r, atPercent(r, 40)).mirror && !startFrom(r, atPercent(r, 60)).mirror, "mirror portals");
    }
    { // whatever the level: it ends, and every place finds its moment again
        std::mt19937 rng(5); auto real = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
        const Kind kinds[] = {Kind::Ship, Kind::Cube, Kind::Speed, Kind::Reverse, Kind::Rotate, Kind::Teleport, Kind::GravityToggle, Kind::Dual};
        for (int round = 0; round < 60; ++round) {
            std::vector<Sign> signs;
            for (int i = 0; i < 60; ++i) {
                auto s = sign(kinds[rng() % 8], real(0, 6000), real(90, 900)); s.what.speed = rng() % 5; s.what.toSideways = rng() % 2; s.what.toLeft = rng() % 2;
                s.what.hasExit = rng() % 2; s.what.exitX = real(0, 6000); s.what.exitY = real(90, 900); signs.push_back(s);
            }
            auto r = walked(signs, 6000);
            for (int k = 0; k < 40; ++k) {
                const int i = 1 + rng() % (r.size() - 1);
                if (std::hypot(r[i].x - r[i - 1].x, r[i].y - r[i - 1].y) > 50 || r[i].sideways != r[i - 1].sideways || r[i].left != r[i - 1].left) continue;
                CHECK(std::abs(indexOf(r, startFrom(r, i)) - i) <= 1, "round %d place %d", round, i);
            }
            if (fails > 5) return 1;
        }
    }
    printf(fails ? "%d checks failed\n" : "all checks passed\n", fails);
    return fails != 0;
}
