#include "../src/core/ZoneEdit.hpp"
#include <cmath>
#include <cstdio>
#include <random>
using namespace gdp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d %s  ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); puts(""); } } while (0)

using Keys = ZoneEdit::Keys;
static const Keys kShift{true, false, false}, kAlt{false, true, false}, kCtrl{false, false, true};

static void click(ZoneEdit& e, Point p, Keys k = {}) { e.press(p, 1, k); e.release(); }
static void pull(ZoneEdit& e, Point a, Point b, Keys k = {}) {
    e.press(a, 1, k);
    for (int i = 1; i <= 10; ++i) e.drag({a.x + (b.x - a.x) * i / 10, a.y + (b.y - a.y) * i / 10}, k);
    e.release();
}
static bool box(Zone const& z, float l, float b, float r, float t) {
    auto q = boundsOf(z.shape);
    auto same = [](float x, float y) { return std::fabs(x - y) < .01f; };
    return isRectangle(z.shape) && same(q.left, l) && same(q.bottom, b) && same(q.right, r) && same(q.top, t);
}
static ZoneEdit with(std::initializer_list<Rings> shapes) { ZoneEdit e; for (auto& s : shapes) { Zone z; z.shape = s; e.zones.push_back(z); } return e; }

int main() {
    const Rings one = rectangle({30, 120}, {90, 180}), two = rectangle({150, 120}, {210, 180});
    { // rectangle: snaps to the grid, a click draws nothing, Shift gives a square, Alt draws from the centre
        ZoneEdit e; e.choose(Tool::Box);
        pull(e, {33, 118}, {88, 208}); CHECK(e.zones.size() == 1 && box(e.zones[0], 30, 120, 90, 210), "grid");
        click(e, {200, 100}); CHECK(e.zones.size() == 1 && e.selection.empty(), "a click beside everything deselects");
        pull(e, {92, 92}, {118, 118}); CHECK(e.zones.size() == 2 && box(e.zones[1], 90, 90, 120, 120), "second");
        pull(e, {300, 300}, {360, 310}, kShift); CHECK(box(e.zones[2], 300, 300, 360, 360), "square");
        e.deselect(); pull(e, {300, 300}, {330, 330}, kAlt); CHECK(box(e.zones[3], 270, 270, 330, 330), "centre");
        CHECK(e.selection == std::vector<int>{3}, "new areas are selected");
        for (int i = 0; i < 4; ++i) CHECK(e.undo(), "undo");
        CHECK(e.zones.empty() && !e.undo(), "all undone");
        for (int i = 0; i < 4; ++i) CHECK(e.redo(), "redo");
        CHECK(e.zones.size() == 4 && !e.redo(), "all redone");
        // Edges of objects that are not on the grid.
        Object o; o.x = 317; o.y = 111; o.w = 30; o.h = 30; e.objects = {o};
        pull(e, {330, 128}, {388, 190}); CHECK(box(e.zones[4], 332, 126, 390, 180), "object edges");
        e.grid = 0; e.snapToObjects = false; e.deselect(); pull(e, {330, 128}, {388, 190}); CHECK(box(e.zones[5], 330, 128, 388, 190), "free");
    }
    { // selecting
        ZoneEdit e = with({one, two, one});
        click(e, {60, 150}); CHECK(e.selection == std::vector<int>{2}, "front");
        click(e, {60, 150}, kCtrl); CHECK(e.selection == std::vector<int>{0}, "behind");
        click(e, {180, 150}, kShift); CHECK(e.selection == (std::vector<int>{0, 1}), "add");
        click(e, {180, 150}, kShift); CHECK(e.selection == std::vector<int>{0}, "take away");
        click(e, {500, 500}); CHECK(e.selection.empty(), "none");
        pull(e, {0, 100}, {40, 130}); CHECK(e.selection == (std::vector<int>{0, 2}), "marquee touches");
        { const auto before = e.selection; e.press({250, 300}, 1, {}); CHECK(e.framing(), "beside everything"); e.cancel(); CHECK(!e.busy() && e.selection == before, "moving the view keeps the selection"); }
        e.press({60, 150}, 1, {}); CHECK(!e.framing(), "on an area"); e.cancel();
        pull(e, {140, 100}, {220, 200}, kShift); CHECK(e.selection.size() == 3, "marquee adds");
        e.deselect(); e.zones[2].locked = true; click(e, {60, 150}); CHECK(e.selection == std::vector<int>{0}, "locked is skipped");
        e.selectAll(); CHECK(e.selection == (std::vector<int>{0, 1}), "all but locked"); CHECK(!e.canUndo(), "selecting is no step");
    }
    { // selecting while a drawing tool is chosen
        ZoneEdit e = with({one, two}); e.choose(Tool::Box);
        click(e, {60, 150}); CHECK(e.selection == std::vector<int>{0}, "a click selects");
        click(e, {180, 150}, kShift); CHECK(e.selection == (std::vector<int>{0, 1}), "Shift adds");
        click(e, {60, 150}); CHECK(e.selection == std::vector<int>{0}, "one of them");
        pull(e, {60, 150}, {90, 150}); CHECK(e.zones.size() == 2 && box(e.zones[0], 60, 120, 120, 180), "the selected one moves");
        pull(e, {120, 180}, {120, 240}); CHECK(e.zones.size() == 2 && box(e.zones[0], 60, 120, 120, 240), "and scales");
        pull(e, {180, 130}, {240, 150}); CHECK(e.zones.size() == 3, "elsewhere it draws, on other areas too");
        click(e, {500, 500}); CHECK(e.selection.empty(), "deselected");
        e.choose(Tool::Brush); pull(e, {90, 150}, {150, 150}, kCtrl); CHECK(e.zones.size() == 3 && box(e.zones[0], 120, 120, 180, 240), "Ctrl selects with any tool");
        e.press({500, 500}, 1, kCtrl); CHECK(e.framing(), "a frame"); e.cancel();
        e.choose(Tool::Gap); click(e, {150, 200}); CHECK(e.zones.size() == 3 && e.selection == std::vector<int>{0}, "no gap in an area");
    }
    { // the right button, and going from one to the next
        ZoneEdit e = with({two, one, one}); e.choose(Tool::Pen);
        e.pick({60, 150}, 1, false); CHECK(e.selection == std::vector<int>{2}, "front"); e.pick({60, 150}, 1, false); CHECK(e.selection == std::vector<int>{1}, "behind"); e.pick({60, 150}, 1, false); CHECK(e.selection == std::vector<int>{2}, "front again");
        e.pick({180, 150}, 1, true); CHECK(e.selection == (std::vector<int>{0, 2}), "added"); e.pick({500, 500}, 1, true); CHECK(e.selection.size() == 2, "kept"); e.pick({500, 500}, 1, false); CHECK(e.selection.empty(), "none");
        for (int i : {1, 2, 0, 1}) { e.step(1); CHECK(e.selection == std::vector<int>{i}, "next"); } e.step(-1); CHECK(e.selection == std::vector<int>{0}, "previous");
    }
    { // moving
        ZoneEdit e = with({one, two}); e.selectAll();
        pull(e, {60, 150}, {88, 155}); CHECK(box(e.zones[0], 60, 120, 120, 180) && box(e.zones[1], 180, 120, 240, 180), "both, on the grid");
        e.undo(); e.selectAll(); pull(e, {60, 150}, {120, 200}, kShift); CHECK(box(e.zones[0], 90, 120, 150, 180), "straight");
        e.undo(); e.deselect(); pull(e, {60, 150}, {60, 240}, kAlt); CHECK(e.zones.size() == 3 && box(e.zones[0], 30, 120, 90, 180) && box(e.zones[2], 30, 210, 90, 270), "copy");
        e.undo(); CHECK(e.zones.size() == 2, "copy undone");
        e.press({60, 150}, 1, kAlt); e.drag({200, 300}, kAlt); e.cancel(); CHECK(e.zones.size() == 2 && box(e.zones[0], 30, 120, 90, 180) && !e.busy(), "cancelled");
        e.selection = {0}; e.nudge(1, 0); CHECK(box(e.zones[0], 31, 120, 91, 180), "arrow key");
    }
    { // scaling with the handles
        ZoneEdit e = with({one}); e.selectAll();
        pull(e, {90, 180}, {150, 240}); CHECK(box(e.zones[0], 30, 120, 150, 240), "corner");
        pull(e, {150, 180}, {120, 190}); CHECK(box(e.zones[0], 30, 120, 120, 240), "side");
        pull(e, {120, 180}, {150, 180}, kAlt); CHECK(box(e.zones[0], 0, 120, 150, 240), "from the centre");
        pull(e, {150, 240}, {300, 250}, kShift); auto b = boundsOf(e.zones[0].shape); CHECK(std::fabs(b.width() / b.height() - 1.25f) < .01f && b.width() > 150, "keeps the shape");
        ZoneEdit two_ = with({one, two}); two_.selectAll(); pull(two_, {210, 150}, {390, 150}); CHECK(box(two_.zones[0], 30, 120, 150, 180) && box(two_.zones[1], 270, 120, 390, 180), "several");
    }
    { // rotating
        ZoneEdit e = with({rectangle({0, 100}, {100, 140})}); e.selectAll();
        const Point h = e.handle(0, 0, 1); pull(e, h, {50 + (h.y - 120), 123}, kShift);
        CHECK(box(e.zones[0], 30, 70, 70, 170) || boundsOf(e.zones[0].shape).height() > 99, "quarter turn");
    }
    { // direct selection: points, sides, several points
        ZoneEdit e = with({one}); e.choose(Tool::Direct); e.selectAll();
        pull(e, {90, 180}, {120, 210}); CHECK(e.zones[0].shape[0][2] == (Point{120, 210}) && e.zones[0].shape[0][0] == (Point{30, 120}), "point");
        e.undo(); e.selectAll(); pull(e, {90, 150}, {150, 150}); CHECK(box(e.zones[0], 30, 120, 150, 180), "side");
        pull(e, {20, 170}, {160, 190}); CHECK(e.anchors.size() == 2, "marquee"); e.nudge(0, 30); CHECK(box(e.zones[0], 30, 120, 150, 210), "top moved");
        click(e, {30, 120}); e.remove(); CHECK(e.zones[0].shape[0].size() == 3, "point removed");
        click(e, {150, 120}); e.remove(); CHECK(e.zones.empty() && e.selection.empty(), "nothing left");
        e.undo(); CHECK(e.zones.size() == 1, "undo");
    }
    { // pen
        ZoneEdit e; e.choose(Tool::Pen);
        for (Point p : {Point{30, 120}, {90, 120}, {90, 180}}) click(e, p);
        click(e, {150, 220}); e.remove(); CHECK(e.pen().size() == 3, "last point taken back");
        click(e, {32, 122}); CHECK(e.zones.size() == 1 && e.zones[0].shape[0].size() == 3 && e.pen().empty(), "closed");
        pull(e, {60, 150}, {30, 180}); CHECK(e.zones[0].shape[0].size() == 4 && touches(e.zones[0].shape, 40, 165, 0), "point added on a side");
        e.undo(); CHECK(e.zones[0].shape[0].size() == 3, "undo"); e.redo(); e.selectAll();
        click(e, {90, 120}); CHECK(e.zones[0].shape[0].size() == 3, "point taken away");
        e.deselect(); click(e, {300, 300}); click(e, {360, 300}); e.choose(Tool::Select); CHECK(e.zones.size() == 1, "two points are no area");
        e.choose(Tool::Pen); click(e, {300, 300}); click(e, {357, 311}, kShift); CHECK(e.pen()[1] == (Point{360, 300}), "straight"); e.cancel(); CHECK(e.pen().empty(), "cancelled");
    }
    { // brush and eraser
        ZoneEdit e; e.choose(Tool::Brush);
        pull(e, {0, 200}, {100, 200}); CHECK(e.zones.size() == 1 && touches(e.zones[0].shape, 50, 208, 0) && !touches(e.zones[0].shape, 50, 212, 0), "stroke");
        pull(e, {90, 200}, {90, 300}); CHECK(e.zones.size() == 1 && touches(e.zones[0].shape, 90, 290, 0), "joins the selected one");
        pull(e, {300, 200}, {400, 200}); CHECK(e.zones.size() == 2, "elsewhere a new one");
        e.zones[1].players = 1; e.choose(Tool::Eraser); pull(e, {350, 150}, {350, 250});
        CHECK(e.zones.size() == 3 && e.zones[1].players == 1 && e.zones[2].players == 1 && !touches(e.zones[1].shape, 350, 200, 0), "falls into two with the same settings");
        e.selection = {1}; pull(e, {40, 150}, {40, 250}); CHECK(e.zones.size() == 3, "only the selected one");
        e.deselect(); e.brush = 150; pull(e, {0, 220}, {400, 220}); CHECK(e.zones.empty(), "all"); e.undo(); CHECK(e.zones.size() == 3, "undo");
    }
    { // gap: one click closes the way between floor and ceiling
        ZoneEdit e; e.choose(Tool::Gap); e.top = 600;
        for (int x = 0; x < 6; ++x) for (int y : {0, 1, 5, 6, 7}) { Object o; o.x = x * 30 + 15; o.y = 105 + y * 30; o.w = o.h = 30; e.objects.push_back(o); }
        click(e, {70, 200}); CHECK(e.zones.size() == 1 && box(e.zones[0], 60, 150, 90, 240), "one cell");
        pull(e, {130, 200}, {95, 100}); CHECK(e.zones.size() == 2 && box(e.zones[1], 90, 150, 150, 240), "dragged to the left");
        click(e, {15, 105}); CHECK(e.zones.size() == 2, "nothing inside a block");
    }
    { // joining, cutting out, growing, mirroring, clipboard, settings
        ZoneEdit e = with({one, rectangle({60, 150}, {120, 210}), two}); e.selection = {0, 1}; e.zones[1].from = 20;
        e.unite(); CHECK(e.zones.size() == 2 && e.zones[0].from == 20 && e.selection == std::vector<int>{0} && touches(e.zones[0].shape, 40, 130, 0) && touches(e.zones[0].shape, 110, 200, 0), "united");
        e.undo(); e.selection = {0, 1}; e.cutOut(); CHECK(e.zones.size() == 2 && !touches(e.zones[0].shape, 80, 170, 0) && touches(e.zones[0].shape, 40, 130, 0), "cut out");
        e.undo(); e.selection = {2}; e.grow(7.5f); CHECK(box(e.zones[2], 142.5f, 112.5f, 217.5f, 187.5f), "grown"); e.grow(-500); CHECK(e.zones.size() == 3, "never vanishes");
        e.selection = {2}; e.copy(); e.paste({600, 300}); CHECK(e.zones.size() == 4 && e.selection == std::vector<int>{3}, "pasted"); e.cut(); CHECK(e.zones.size() == 3, "cut"); e.paste({}, true); CHECK(e.zones.size() == 4, "in place");
        ZoneEdit m = with({{{{0, 0}, {30, 0}, {0, 60}}}}); m.selectAll(); m.mirror(true); CHECK(touches(m.zones[0].shape, 28, 50, 0) && !touches(m.zones[0].shape, 2, 50, 0), "mirrored");
        m.edit([](Zone& z) { z.from = 1; }, false, true); m.edit([](Zone& z) { z.from = 12; }, false, true); m.undo(); CHECK(m.zones[0].from == 0, "typing is one step");
        m.selectAll(); m.edit([](Zone& z) { z.locked = true; }, true); m.grow(5); m.nudge(5, 5); m.remove(); CHECK(m.zones.size() == 1 && boundsOf(m.zones[0].shape).left == 0, "locked"); m.edit([](Zone& z) { z.locked = false; }, true); CHECK(!m.zones[0].locked, "unlocked");
    }
    { // whatever is clicked in whatever order: no broken areas, and undo leads back to the beginning
        std::mt19937 rng(3); auto real = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
        for (int round = 0; round < 40; ++round) {
            ZoneEdit e; Object o; o.x = 200; o.y = 200; o.w = 50; o.h = 40; e.objects = {o}; e.top = 500;
            for (int i = 0; i < 120; ++i) {
                const Keys k{rng() % 4 == 0, rng() % 5 == 0, rng() % 8 == 0};
                switch (rng() % 14) {
                    case 0: case 1: case 2: e.choose((Tool)(rng() % (int)Tool::Count)); break;
                    case 3: case 4: case 5: case 6: pull(e, {real(0, 400), real(90, 400)}, {real(0, 400), real(90, 400)}, k); break;
                    case 7: click(e, {real(0, 400), real(90, 400)}, k); break;
                    case 8: rng() % 2 ? e.undo() : e.redo(); break;
                    case 9: rng() % 2 ? e.remove() : e.duplicate(); break;
                    case 10: rng() % 2 ? e.unite() : e.cutOut(); break;
                    case 11: e.grow(real(-10, 10)); break;
                    case 12: rng() % 2 ? e.selectAll() : e.deselect(); break;
                    case 13: e.press({real(0, 400), real(90, 400)}, 1, k); e.drag({real(0, 400), real(90, 400)}, k); e.cancel(); break;
                }
                for (auto& z : e.zones) CHECK(z.valid(), "round %d step %d", round, i);
                for (int s : e.selection) CHECK(s >= 0 && s < (int)e.zones.size(), "selection");
                for (auto& a : e.anchors) CHECK(a.zone < (int)e.zones.size() && a.ring < (int)e.zones[a.zone].shape.size() && a.point < (int)e.zones[a.zone].shape[a.ring].size(), "anchors");
                if (e.zones.size() > 60) { e.selectAll(); e.remove(); }
                if (fails > 5) return 1;
            }
            e.cancel(); int steps = 0; while (e.undo()) ++steps;
            CHECK(e.zones.empty() || steps >= 200, "round %d", round);
        }
    }
    printf(fails ? "%d checks failed\n" : "all checks passed\n", fails);
    return fails != 0;
}
