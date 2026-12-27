#include "ZoneEdit.hpp"
#include <algorithm>
#include <cmath>

namespace gdp {
namespace {
constexpr float kNear = 7; // pixels
float distance(Point a, Point b) { return std::hypot(a.x - b.x, a.y - b.y); }

float areaOf(Ring const& ring) {
    double sum = 0;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) sum += (double)ring[j].x * ring[i].y - (double)ring[i].x * ring[j].y;
    return (float)std::fabs(sum / 2);
}
// The parts of a cut shape, without crumbs nobody can see.
std::vector<Rings> partsOf(Rings const& shape) {
    auto parts = separate(shape);
    std::erase_if(parts, [](Rings const& r) { return areaOf(r[0]) < 1; });
    return parts;
}
bool joined(Rings const& a, Rings const& b) { return separate(unite({a, b})).size() < separate(a).size() + separate(b).size(); }
} // namespace

char const* toolName(Tool tool) {
    static char const* names[] = {"Selection", "Direct selection", "Pen", "Rectangle", "Ellipse", "Brush", "Eraser", "Fill gap", "Hand", "Start and end"};
    return names[(int)tool];
}

// ---- history and selection ------------------------------------------------------------------------

void ZoneEdit::commit(std::vector<Zone> before) { commit(Shot{std::move(before), part}); }
void ZoneEdit::commit(Shot before) {
    if (before.zones == zones && before.part == part) return;
    m_undo.push_back(std::move(before));
    if (m_undo.size() > 200) m_undo.erase(m_undo.begin());
    m_redo.clear();
    m_sameStep = false;
}

void ZoneEdit::restoreAfter(Shot other) {
    // What changed stays selected, so that the effect of undoing can be seen.
    selection.clear(); anchors.clear();
    for (int i = 0; i < (int)other.zones.size(); ++i)
        if (std::find(zones.begin(), zones.end(), other.zones[i]) == zones.end()) selection.push_back(i);
    zones = std::move(other.zones); part = std::move(other.part);
    m_sameStep = false;
}
bool ZoneEdit::undo() {
    if (busy()) return false;
    if (!m_pen.empty()) { m_pen.pop_back(); return true; }
    if (m_undo.empty()) return false;
    auto before = std::move(m_undo.back()); m_undo.pop_back();
    m_redo.push_back({zones, part});
    restoreAfter(std::move(before));
    return true;
}
bool ZoneEdit::redo() {
    if (busy() || m_redo.empty()) return false;
    auto after = std::move(m_redo.back()); m_redo.pop_back();
    m_undo.push_back({zones, part});
    restoreAfter(std::move(after));
    return true;
}

bool ZoneEdit::selected(int i) const { return std::binary_search(selection.begin(), selection.end(), i); }
void ZoneEdit::select(int i) { if (!selected(i)) selection.insert(std::lower_bound(selection.begin(), selection.end(), i), i); }
void ZoneEdit::selectAll() {
    if (busy()) return;
    deselect();
    for (int i = 0; i < (int)zones.size(); ++i) if (!zones[i].locked) selection.push_back(i);
}
void ZoneEdit::deselect() { selection.clear(); anchors.clear(); m_sameStep = false; }
void ZoneEdit::toggle(int zone, bool add) {
    if (busy() || zone < 0 || zone >= (int)zones.size()) return;
    const bool was = selected(zone);
    if (!add) deselect();
    anchors.clear();
    if (add && was) std::erase(selection, zone); else select(zone);
    m_sameStep = false;
}

void ZoneEdit::pick(Point at, float pixel, bool add) {
    if (busy()) return;
    m_pixel = pixel;
    const bool again = !add && selection.size() == 1 && touches(zones[selection[0]].shape, at.x, at.y, 2 * pixel);
    const int hit = zoneAt(at, again ? selection[0] : -1);
    if (hit >= 0) toggle(hit, add); else if (!add) deselect();
}

void ZoneEdit::step(int by) {
    if (busy() || zones.empty()) return;
    std::vector<int> order;
    for (int i = 0; i < (int)zones.size(); ++i) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return boundsOf(zones[a].shape).left < boundsOf(zones[b].shape).left; });
    const int count = (int)order.size();
    int at = by > 0 ? -1 : count;
    if (!selection.empty()) at = (int)(std::find(order.begin(), order.end(), selection.back()) - order.begin());
    toggle(order[((at + by) % count + count) % count], false);
}

void ZoneEdit::choose(Tool tool) {
    if (busy()) return;
    finishPen();
    anchors.clear();
    if (tool == Tool::Section) deselect(); // the keys are for the start and the end now
    m_tool = tool;
}

void ZoneEdit::insert(Zone zone) {
    if (!zone.valid()) return;
    zones.push_back(std::move(zone));
    selection = {(int)zones.size() - 1}; anchors.clear();
}

// ---- finding things --------------------------------------------------------------------------------

// The front area at a place, or the next one below `below`.
int ZoneEdit::zoneAt(Point p, int below) const {
    const int count = (int)zones.size();
    if (below < 0) below = count;
    for (int k = 1; k <= count; ++k) {
        const int i = ((below - k) % count + count) % count;
        if (!zones[i].locked && touches(zones[i].shape, p.x, p.y, 2 * m_pixel)) return i;
    }
    return -1;
}

bool ZoneEdit::anchorAt(Point p, Anchor& out) const {
    float best = kNear * m_pixel;
    bool found = false;
    for (int z : selection) if (!zones[z].locked)
        for (int r = 0; r < (int)zones[z].shape.size(); ++r) for (int i = 0; i < (int)zones[z].shape[r].size(); ++i)
            if (float d = distance(zones[z].shape[r][i], p); d < best) { best = d; out = {z, r, i}; found = true; }
    return found;
}

// The side near a place, given by its second point.
bool ZoneEdit::edgeAt(Point p, Anchor& out, Point& on) const {
    float best = kNear * .7f * m_pixel;
    bool found = false;
    for (int z : selection) if (!zones[z].locked)
        for (int r = 0; r < (int)zones[z].shape.size(); ++r) {
            auto const& ring = zones[z].shape[r];
            for (int i = 0, j = (int)ring.size() - 1; i < (int)ring.size(); j = i++) {
                const Point a = ring[j], b = ring[i];
                const float dx = b.x - a.x, dy = b.y - a.y, l = dx * dx + dy * dy;
                const float t = l > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / l, 0.f, 1.f) : 0;
                const Point q{a.x + t * dx, a.y + t * dy};
                if (float d = distance(p, q); d < best) { best = d; out = {z, r, i}; on = q; found = true; }
            }
        }
    return found;
}

// Edges of objects close to the pointer come before the grid. Returns whether anything was near.
bool ZoneEdit::snapAxis(float& value, float other, bool sideways) const {
    const float from = value;
    float best = 8 * m_pixel;
    bool found = false;
    if (snapToObjects) for (auto const& o : objects) {
        if (o.oriented || o.radius > 0 || o.w > 3000 || o.h > 3000) continue;
        const float centre = sideways ? o.x : o.y, half = (sideways ? o.w : o.h) / 2;
        if (std::fabs(centre - from) > half + best || std::fabs((sideways ? o.y : o.x) - other) > (sideways ? o.h : o.w) / 2 + 45) continue;
        for (float edge : {centre - half, centre + half}) if (float d = std::fabs(edge - from); d < best) { best = d; value = edge; found = true; }
    }
    if (!found && grid > 0) { value = std::round(from / grid) * grid; found = true; }
    return found;
}
Point ZoneEdit::snapped(Point p) const {
    Point q = p;
    snapAxis(q.x, p.y, true); snapAxis(q.y, p.x, false);
    return q;
}

Bounds ZoneEdit::frame() const {
    Bounds b;
    for (int i : selection) if (!zones[i].locked) {
        const auto z = boundsOf(zones[i].shape);
        b.left = std::min(b.left, z.left); b.right = std::max(b.right, z.right);
        b.bottom = std::min(b.bottom, z.bottom); b.top = std::max(b.top, z.top);
    }
    return b;
}
Point ZoneEdit::handle(int x, int y, float pixel) const {
    const auto b = frame();
    const float cx = (b.left + b.right) / 2, cy = (b.bottom + b.top) / 2;
    if (!x && !y) return {cx, b.top + 18 * pixel};
    return {cx + x * b.width() / 2, cy + y * b.height() / 2};
}

// ---- the pointer -------------------------------------------------------------------------------------

void ZoneEdit::press(Point at, float pixel, Keys keys) {
    if (busy()) return;
    m_start = zones; m_startPart = part; m_startSelection = selection;
    m_from = m_to = at; m_pixel = pixel; m_keys = keys;
    m_moved = m_copied = false; m_hit = -1;
    m_sameStep = false;
    m_using = m_tool;
    const bool shapes = m_tool == Tool::Box || m_tool == Tool::Ellipse || m_tool == Tool::Gap;
    if (keys.ctrl && (shapes || m_tool == Tool::Brush || m_tool == Tool::Eraser || (m_tool == Tool::Pen && m_pen.empty()))) {
        m_using = Tool::Select;
        keys.ctrl = m_keys.ctrl = false; // does not mean the one behind here
    } else if (shapes && !keys.shift && !selection.empty()) {
        if (frame().width() >= 0) for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y)
            if (distance(handle(x, y, pixel), at) < kNear * pixel) m_using = Tool::Select;
        for (int i : selection) if (!zones[i].locked && touches(zones[i].shape, at.x, at.y, 0)) m_using = Tool::Select;
    }
    switch (m_using) {
        case Tool::Select: {
            m_frame = frame();
            if (m_frame.width() >= 0 && !keys.ctrl) {
                if (distance(handle(0, 0, pixel), at) < kNear * pixel) { m_drag = Drag::Rotate; return; }
                for (int corners : {1, 0}) for (int x = -1; x <= 1; ++x) for (int y = -1; y <= 1; ++y) {
                    if ((!x && !y) || (x && y) != corners || distance(handle(x, y, pixel), at) >= kNear * pixel) continue;
                    m_drag = Drag::Scale; m_x = x; m_y = y;
                    return;
                }
            }
            // Ctrl reaches the area behind the selected one.
            m_hit = zoneAt(at, keys.ctrl && selection.size() == 1 ? selection[0] : -1);
            // What is selected can be moved even if something lies in front of it.
            if (!keys.ctrl && !keys.shift)
                for (int i : selection) if (!zones[i].locked && touches(zones[i].shape, at.x, at.y, 0)) { m_hit = i; break; }
            if (m_hit < 0) { m_drag = Drag::Marquee; if (!keys.shift) deselect(); return; }
            m_drag = Drag::Move;
            m_again = selected(m_hit);
            if (!m_again) { if (!keys.shift) deselect(); select(m_hit); }
            m_frame = frame();
            return;
        }
        case Tool::Direct: {
            Anchor a; Point on;
            if (anchorAt(at, a)) {
                const bool chosen = std::find(anchors.begin(), anchors.end(), a) != anchors.end();
                if (keys.shift && chosen) { std::erase(anchors, a); return; }
                if (!keys.shift && !chosen) anchors.clear();
                if (!chosen) anchors.push_back(a);
                m_grabbed = zones[a.zone].shape[a.ring][a.point];
            } else if (edgeAt(at, a, on)) {
                const int count = (int)zones[a.zone].shape[a.ring].size();
                const Anchor b{a.zone, a.ring, (a.point + count - 1) % count};
                if (!keys.shift) anchors.clear();
                for (auto const& end : {a, b}) if (std::find(anchors.begin(), anchors.end(), end) == anchors.end()) anchors.push_back(end);
                m_grabbed = zones[b.zone].shape[b.ring][b.point];
            } else if ((m_hit = zoneAt(at, -1)) >= 0) {
                if (!keys.shift) deselect();
                select(m_hit);
                std::erase_if(anchors, [&](Anchor const& x) { return x.zone == m_hit; });
                for (int r = 0; r < (int)zones[m_hit].shape.size(); ++r) for (int i = 0; i < (int)zones[m_hit].shape[r].size(); ++i) anchors.push_back({m_hit, r, i});
                const auto b = boundsOf(zones[m_hit].shape);
                m_grabbed = {b.left, b.bottom};
            } else { m_drag = Drag::Marquee; if (!keys.shift) anchors.clear(); return; }
            m_drag = Drag::Anchors;
            return;
        }
        case Tool::Pen: {
            Anchor a; Point on;
            if (m_pen.empty() && anchorAt(at, a)) { // takes the point away
                auto& ring = zones[a.zone].shape[a.ring];
                if (ring.size() > 3) ring.erase(ring.begin() + a.point);
                commit(m_start);
                return;
            }
            if (m_pen.empty() && edgeAt(at, a, on)) { // adds a point, which can be dragged at once
                auto& ring = zones[a.zone].shape[a.ring];
                ring.insert(ring.begin() + a.point, on);
                anchors = {a}; m_grabbed = on;
                m_drag = Drag::Anchors;
                return;
            }
            if (m_pen.size() >= 3 && distance(m_pen[0], at) < kNear * 1.3f * pixel) { finishPen(); return; }
            if (m_pen.empty()) deselect();
            m_pen.push_back({});
            m_drag = Drag::Pen;
            drag(at, keys);
            return;
        }
        case Tool::Section: {
            if (keys.ctrl) { // the whole part in one go: from here to where it is released
                m_drag = Drag::Mark; m_hit = 0; m_grabbed = {};
                placingEnd = false; putMark(at, keys.shift);
                placingEnd = true;
                return;
            }
            // Markers can be dragged; a free place gets the one that is due.
            const bool start = onMark(at, false), end = onMark(at, true);
            const Point s = mark(false);
            m_hit = -1;
            if (start || end) {
                m_drag = Drag::Mark;
                placingEnd = end && !(start && distance(s, at) < 15);
                const Point p = mark(placingEnd);
                m_grabbed = {p.x - at.x, p.y - at.y};
            } else m_drag = Drag::Place; // set when released, unless it becomes a drag
            return;
        }
        case Tool::Hand: case Tool::Count: return;
        default: m_drag = Drag::Draw; m_line = {at}; return;
    }
}

void ZoneEdit::drag(Point at, Keys keys) {
    if (!busy()) return;
    m_keys = keys; m_to = at;
    if (distance(at, m_from) >= 3 * m_pixel) m_moved = true;
    if (m_drag == Drag::Pen) {
        Point p = snapped(at);
        if (m_pen.size() > 1 && keys.shift) { // straight or at 45 degrees
            const Point last = m_pen[m_pen.size() - 2];
            const float dx = at.x - last.x, dy = at.y - last.y;
            if (std::fabs(dx) > 2.4f * std::fabs(dy)) p = {p.x, last.y};
            else if (std::fabs(dy) > 2.4f * std::fabs(dx)) p = {last.x, p.y};
            else { const float l = std::fabs(p.x - last.x); p = {last.x + std::copysign(l, dx), last.y + std::copysign(l, dy)}; }
        }
        m_pen.back() = p;
        return;
    }
    if (m_drag == Drag::Mark && m_moved) { putMark({at.x + m_grabbed.x, at.y + m_grabbed.y}, keys.shift); return; }
    if (!m_moved) return;
    Point by{at.x - m_from.x, at.y - m_from.y};
    auto straight = [&](Point& p) { if (keys.shift) (std::fabs(by.x) >= std::fabs(by.y) ? p.y : p.x) = 0; };
    switch (m_drag) {
        case Drag::Move: {
            if (keys.alt && !m_copied) { // drags a copy and leaves the original
                m_copied = true;
                std::vector<int> copies;
                for (int i : selection) if (!m_start[i].locked) { copies.push_back((int)m_start.size()); m_start.push_back(m_start[i]); }
                selection = copies;
            }
            // Whichever side of the frame is nearest to something snaps.
            auto settle = [&](float lo, float hi, float d, float other, bool sideways) {
                float a = lo + d, b = hi + d;
                const float a0 = a, b0 = b;
                const bool sa = snapAxis(a, other, sideways), sb = snapAxis(b, other, sideways);
                if (sa && (!sb || std::fabs(a - a0) <= std::fabs(b - b0))) return d + a - a0;
                return sb ? d + b - b0 : d;
            };
            Point to{settle(m_frame.left, m_frame.right, by.x, at.y, true), settle(m_frame.bottom, m_frame.top, by.y, at.x, false)};
            straight(to);
            zones = m_start;
            moveSelection(to);
            break;
        }
        case Drag::Scale: {
            const Bounds b = m_frame;
            const Point centre{(b.left + b.right) / 2, (b.bottom + b.top) / 2}, grip{centre.x + m_x * b.width() / 2, centre.y + m_y * b.height() / 2};
            const Point fixed = keys.alt ? centre : Point{centre.x - m_x * b.width() / 2, centre.y - m_y * b.height() / 2};
            const Point to = snapped({grip.x + by.x, grip.y + by.y});
            float sx = m_x && grip.x != fixed.x ? (to.x - fixed.x) / (grip.x - fixed.x) : 1, sy = m_y && grip.y != fixed.y ? (to.y - fixed.y) / (grip.y - fixed.y) : 1;
            if (keys.shift) {
                const float s = !m_x ? sy : !m_y ? sx : std::max(std::fabs(sx), std::fabs(sy));
                sx = m_x ? std::copysign(s, sx) : s; sy = m_y ? std::copysign(s, sy) : s;
            }
            if (std::fabs(sx) * b.width() < .5f || std::fabs(sy) * b.height() < .5f) break; // would vanish
            zones = m_start;
            for (int i : selection) if (!zones[i].locked)
                transform(zones[i].shape, [&](Point p) { return Point{fixed.x + (p.x - fixed.x) * sx, fixed.y + (p.y - fixed.y) * sy}; });
            break;
        }
        case Drag::Rotate: {
            const Point c{(m_frame.left + m_frame.right) / 2, (m_frame.bottom + m_frame.top) / 2};
            float turn = std::atan2(at.y - c.y, at.x - c.x) - std::atan2(m_from.y - c.y, m_from.x - c.x);
            if (keys.shift) turn = std::round(turn / .2617994f) * .2617994f; // 15 degrees
            const float cs = std::cos(turn), sn = std::sin(turn);
            zones = m_start;
            for (int i : selection) if (!zones[i].locked)
                transform(zones[i].shape, [&](Point p) { return Point{c.x + (p.x - c.x) * cs - (p.y - c.y) * sn, c.y + (p.x - c.x) * sn + (p.y - c.y) * cs}; });
            break;
        }
        case Drag::Anchors: {
            Point to = snapped({m_grabbed.x + by.x, m_grabbed.y + by.y});
            to = {to.x - m_grabbed.x, to.y - m_grabbed.y};
            straight(to);
            if (m_using != Tool::Pen) zones = m_start;
            for (auto const& a : anchors) {
                Point& p = zones[a.zone].shape[a.ring][a.point];
                const Point was = m_using == Tool::Pen ? m_grabbed : p;
                p = {was.x + to.x, was.y + to.y};
            }
            break;
        }
        case Drag::Draw:
            if (m_tool != Tool::Brush && m_tool != Tool::Eraser) break;
            if (keys.shift) { m_line.resize(1); m_line.push_back(at); }
            else if (distance(m_line.back(), at) > 2 * m_pixel) m_line.push_back(at);
            break;
        default: break;
    }
}

void ZoneEdit::release() {
    const Drag drag = m_drag;
    m_drag = Drag::None;
    switch (drag) {
        case Drag::None: case Drag::Pen: return;
        case Drag::Move:
            // A click on one of several selected areas leaves only that one; with Shift, all but that one.
            if (!m_moved && m_again) { if (m_keys.shift) std::erase(selection, m_hit); else selection = {m_hit}; }
            break;
        case Drag::Marquee: {
            if (!m_moved) { if (m_using == Tool::Direct && !m_keys.shift) deselect(); return; }
            const Bounds area{std::min(m_from.x, m_to.x), std::min(m_from.y, m_to.y), std::max(m_from.x, m_to.x), std::max(m_from.y, m_to.y)};
            const Rings box = rectangle({area.left, area.bottom}, {area.right, area.top});
            for (int i = 0; i < (int)zones.size(); ++i) {
                if (zones[i].locked) continue;
                if (m_using == Tool::Select) {
                    const auto b = boundsOf(zones[i].shape);
                    if (b.left > area.right || b.right < area.left || b.bottom > area.top || b.top < area.bottom) continue;
                    if (joined(zones[i].shape, box)) select(i);
                } else for (int r = 0; r < (int)zones[i].shape.size(); ++r) for (int k = 0; k < (int)zones[i].shape[r].size(); ++k) {
                    const Point p = zones[i].shape[r][k];
                    if (p.x < area.left || p.x > area.right || p.y < area.bottom || p.y > area.top) continue;
                    select(i);
                    if (std::find(anchors.begin(), anchors.end(), Anchor{i, r, k}) == anchors.end()) anchors.push_back({i, r, k});
                }
            }
            return;
        }
        case Drag::Draw:
            // A click with a tool that draws by dragging selects, or deselects beside everything.
            if (!m_moved && m_tool != Tool::Brush && m_tool != Tool::Eraser) {
                const int hit = zoneAt(m_from, -1);
                if (hit >= 0 || m_tool != Tool::Gap) { if (hit >= 0) toggle(hit, m_keys.shift); else if (!m_keys.shift) deselect(); m_line.clear(); return; }
            }
            finishDrawing();
            break;
        case Drag::Mark: case Drag::Place: {
            const bool fresh = drag == Drag::Place;
            if (fresh) { placingEnd = false; putMark(m_from, m_keys.shift); }
            commit(Shot{std::move(m_start), m_startPart});
            return;
        }
        default: break;
    }
    if (m_copied) m_start.resize(m_start.size() - selection.size()); // the copies are part of this step
    commit(std::move(m_start));
}

void ZoneEdit::cancel() {
    if (busy()) {
        part = m_startPart;
        if (m_drag != Drag::Pen) { zones = std::move(m_start); if (m_copied) zones.resize(zones.size() - selection.size()); selection = m_startSelection; anchors.clear(); }
        m_drag = Drag::None;
    }
    m_pen.clear(); m_line.clear();
}

Rings ZoneEdit::corners(Keys keys) const {
    Point a = snapped(m_from), b = snapped(m_to);
    if (keys.shift) {
        const float side = std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y));
        b = {a.x + std::copysign(side, m_to.x - m_from.x), a.y + std::copysign(side, m_to.y - m_from.y)};
    }
    if (keys.alt) a = {2 * a.x - b.x, 2 * a.y - b.y};
    if (a.x == b.x || a.y == b.y) return {};
    return m_tool == Tool::Ellipse ? ellipse(a, b) : rectangle(a, b);
}

Rings ZoneEdit::preview() const {
    if (m_drag != Drag::Draw) return {};
    switch (m_tool) {
        case Tool::Box: case Tool::Ellipse: return m_moved ? corners(m_keys) : Rings{};
        case Tool::Brush: case Tool::Eraser: return stroke(m_line, brush);
        case Tool::Gap: {
            // Always whole cells of the grid, in the direction of the drag.
            const float cell = grid > 0 ? grid : m_moved ? 0 : 30, under = m_from.y > kGroundY ? kGroundY : bottom;
            float left = std::min(m_from.x, m_to.x), right = std::max(m_from.x, m_to.x);
            if (cell > 0) { left = std::floor(left / cell) * cell; right = std::max(left + cell, std::ceil(right / cell) * cell); }
            const Rings a = gap(objects, m_from, left, under, top), b = gap(objects, m_from, right, under, top);
            return a.empty() ? b : b.empty() ? a : gdp::unite({a, b});
        }
        default: return {};
    }
}

void ZoneEdit::finishDrawing() {
    m_drag = Drag::Draw; // the preview is what gets added
    Rings shape = m_tool == Tool::Box || m_tool == Tool::Ellipse ? corners(m_keys) : preview();
    m_drag = Drag::None;
    m_line.clear();
    if (shape.empty()) return;
    if (m_tool == Tool::Eraser) {
        // Only from the selected areas, or from all if none is selected.
        std::vector<Zone> left; std::vector<int> chosen;
        for (int i = 0; i < (int)zones.size(); ++i) {
            const bool keep = selected(i);
            std::vector<Rings> parts{zones[i].shape};
            if (!zones[i].locked && (keep || selection.empty()) && joined(zones[i].shape, shape)) parts = partsOf(subtract(zones[i].shape, shape));
            for (auto& part : parts) { // what falls apart becomes separate areas
                if (keep) chosen.push_back((int)left.size());
                left.push_back(zones[i]);
                left.back().shape = std::move(part);
            }
        }
        zones = std::move(left); selection = std::move(chosen); anchors.clear();
        return;
    }
    if (m_tool == Tool::Brush) // painting on from a selected area makes it larger
        for (int i : selection) if (!zones[i].locked && joined(zones[i].shape, shape)) {
            zones[i].shape = gdp::unite({zones[i].shape, shape});
            selection = {i}; anchors.clear();
            return;
        }
    Zone zone; zone.shape = std::move(shape);
    insert(std::move(zone));
}

bool ZoneEdit::marquee(Bounds& area) const {
    if (m_drag != Drag::Marquee || !m_moved) return false;
    area = {std::min(m_from.x, m_to.x), std::min(m_from.y, m_to.y), std::max(m_from.x, m_to.x), std::max(m_from.y, m_to.y)};
    return true;
}

// ---- start and end ----------------------------------------------------------------------------------

Point ZoneEdit::mark(bool end) const {
    if (end ? part.end.has_value() : part.start.has_value()) return end ? Point{part.end->x, part.end->y} : Point{part.start->x, part.start->y + kGroundY};
    if (!end && atLevelStart()) return {levelStart->x, levelStart->y + kGroundY};
    if (route.empty()) return {0, 105};
    const Place p = exactly(route, end ? part.to : part.from);
    return {p.x, p.y};
}

bool ZoneEdit::onMark(Point p, bool end) const {
    const Point m = mark(end);
    const float reach = kNear * m_pixel;
    if (!end) return std::fabs(p.x - m.x) < 15 + reach && std::fabs(p.y - m.y) < 15 + reach;
    // The end is a line across the way.
    const int i = markIndex(true);
    const bool lying = i >= 0 && route[i].sideways;
    return std::fabs(lying ? p.y - m.y : p.x - m.x) < reach; // at any height
}

// Exactly where it is put. With `snap` it stands on top of something, otherwise at the edges of objects or in the grid.
void ZoneEdit::putMark(Point at, bool snap) {
    if (route.empty()) return;
    Point p = at;
    // Before the beginning and after the end nobody comes past.
    auto beyond = [&] { return at.x <= route.front().x ? 0.f : 100.f; };
    if (!placingEnd) {
        const float half = part.start && part.start->mini ? 9.f : 15.f;
        if (snap) {
            if (grid > 0) p.x = std::round((at.x - 15) / (grid / 2)) * grid / 2 + 15;
            p = settle(objects, p, half, 20 * m_pixel);
            if (p.y == at.y && grid > 0) p.y = std::round((at.y - half) / grid) * grid + half;
        }
        const auto all = passes(route, p);
        const int k = nearest(route, all, p);
        // What was chosen by hand stays, whatever the place. Otherwise the state is the one the player has here.
        auto const& old = part.start ? part.start : part.spare;
        StartAt s = old && (old->own || k < 0) ? *old : k < 0 ? StartAt{} : startFrom(route, all[k]);
        s.x = p.x; s.y = p.y - kGroundY; s.pass = std::max(k, 0);
        part.start = s; part.spare.reset();
        part.from = k < 0 ? beyond() : exactly(route, all[k], p).percent;
        return;
    }
    if (snap) { snapAxis(p.x, at.y, true); snapAxis(p.y, at.x, false); }
    const auto all = passes(route, p);
    // What comes after the start makes sense, so it goes first.
    const int start = startOf(route, part);
    std::vector<int> later;
    for (int i : all) if (i > start || (i == start && exactly(route, i, p).percent > part.from)) later.push_back(i);
    int k = nearest(route, later, p);
    if (k >= 0) k += (int)(all.size() - later.size()); else k = nearest(route, all, p);
    if (k < 0) { part.end.reset(); part.to = beyond(); return; }
    part.end = EndAt{p.x, p.y, k};
    part.to = exactly(route, all[k], p).percent;
}

void ZoneEdit::placeMark(Point at, bool end) {
    if (busy()) return;
    const Shot before{zones, part};
    placingEnd = end;
    putMark(at, false);
    commit(before);
}

void ZoneEdit::placeAt(float percent) {
    if (busy() || route.empty()) return;
    const Shot before{zones, part};
    if (placingEnd) { part.end.reset(); part.to = percent; }
    else {
        const auto old = part.start ? part.start : part.spare;
        const float half = 15;
        const int i = atPercent(route, percent);
        const Place p = exactly(route, percent);
        StartAt s = startFrom(route, i);
        s.x = p.x; s.y = p.y - kGroundY;
        if (!route[i].flown && !s.sideways) s.y = settle(objects, {s.x, s.y + kGroundY}, half, 45).y - kGroundY; // its height is a guess
        if (old && old->own) { StartAt keep = *old; keep.x = s.x; keep.y = s.y; keep.pass = s.pass; s = keep; }
        part.start = s; part.spare.reset(); part.from = percent;
    }
    // Typing a number is one step.
    if (m_sameStep) return;
    commit(before);
    m_sameStep = !(before.part == part);
}

void ZoneEdit::nextPass(int by) {
    if (busy() || (placingEnd ? !part.end : !part.start)) return;
    const Shot before{zones, part};
    const auto all = passes(route, mark(placingEnd));
    if (all.empty()) return;
    int& pass = placingEnd ? part.end->pass : part.start->pass;
    const int count = (int)all.size();
    const int to = ((std::min(pass, count - 1) + by) % count + count) % count;
    const float percent = exactly(route, all[to], mark(placingEnd)).percent;
    if (placingEnd) { pass = to; part.to = percent; }
    else {
        StartAt s = part.start->own ? *part.start : startFrom(route, all[to]);
        s.x = part.start->x; s.y = part.start->y; s.pass = to;
        part.start = s; part.from = percent;
    }
    commit(before);
}

void ZoneEdit::setStart(std::optional<StartAt> start) {
    if (busy()) return;
    const Shot before{zones, part};
    part.start = std::move(start);
    if (part.start) part.spare.reset();
    if (part.start) { if (const int i = indexOf(route, *part.start); i >= 0) part.from = exactly(route, i, mark(false)).percent; }
    else part.from = begin;
    commit(before);
}

void ZoneEdit::clearMark() {
    if (!placingEnd) { setStart({}); return; }
    if (busy()) return;
    const Shot before{zones, part};
    part.end.reset(); part.to = 100;
    commit(before);
}

StartAt ZoneEdit::startNow() const {
    if (part.spare) return *part.spare;
    if (part.start) return *part.start;
    if (atLevelStart()) return *levelStart;
    if (route.empty()) return {};
    const Place p = exactly(route, part.from);
    StartAt s = startFrom(route, atPercent(route, part.from));
    s.x = p.x; s.y = p.y - kGroundY;
    return s;
}

void ZoneEdit::typePlace(std::optional<float> x, std::optional<float> y) {
    if (busy()) return;
    const Shot before{zones, part};
    const StartAt s = startNow();
    placingEnd = false;
    putMark({x.value_or(s.x), y.value_or(s.y) + kGroundY}, false);
    if (m_sameStep) return;
    commit(before);
    m_sameStep = !(before.part == part);
}

void ZoneEdit::changeStart(std::function<void(StartAt&)> const& change, bool sameStep) {
    if (busy() || route.empty()) return;
    const Shot before{zones, part};
    StartAt s = startNow();
    change(s);
    s.own = true;
    (part.spare ? part.spare : part.start) = s; // one that is switched off stays so
    if (sameStep && m_sameStep) return;
    const bool changed = !(before.part == part);
    commit(before);
    m_sameStep = sameStep && changed;
}

void ZoneEdit::followRoute() {
    if (busy() || route.empty()) return;
    const Shot before{zones, part};
    const StartAt was = startNow();
    const int i = std::max(0, indexOf(route, was));
    StartAt s = startFrom(route, i);
    s.x = was.x; s.y = was.y; s.pass = was.pass;
    (part.spare ? part.spare : part.start) = s;
    commit(before);
}

void ZoneEdit::switchStart() {
    if (busy() || !(part.start || part.spare)) return;
    auto other = part.start ? std::optional<StartAt>{} : part.spare;
    const Shot before{zones, part};
    part.spare = part.start;
    part.start = other;
    part.from = begin;
    if (other) if (const int i = indexOf(route, *other); i >= 0) part.from = exactly(route, i, mark(false)).percent;
    commit(before);
}

// ---- commands -------------------------------------------------------------------------------------------

void ZoneEdit::moveSelection(Point by) {
    for (int i : selection) if (!zones[i].locked) transform(zones[i].shape, [&](Point p) { return Point{p.x + by.x, p.y + by.y}; });
}

void ZoneEdit::finishPen() {
    if (m_pen.empty()) return;
    auto before = zones;
    std::vector<Point> points;
    for (auto const& p : m_pen) if (points.empty() || !(p == points.back())) points.push_back(p);
    while (points.size() > 1 && points.front() == points.back()) points.pop_back();
    m_pen.clear();
    if (points.size() < 3 || areaOf(points) < 1) return;
    Zone zone; zone.shape = {std::move(points)};
    insert(std::move(zone));
    commit(std::move(before));
}

void ZoneEdit::remove() {
    if (busy()) return;
    if (!m_pen.empty()) { m_pen.pop_back(); return; }
    auto before = zones;
    if (!anchors.empty()) {
        std::sort(anchors.begin(), anchors.end(), [](Anchor const& a, Anchor const& b) { return std::tie(a.zone, a.ring, a.point) > std::tie(b.zone, b.ring, b.point); });
        for (auto const& a : anchors) { auto& ring = zones[a.zone].shape[a.ring]; ring.erase(ring.begin() + a.point); }
        for (auto& z : zones) std::erase_if(z.shape, [](Ring const& r) { return r.size() < 3; });
        std::vector<int> left; int at = 0;
        for (int i = 0; i < (int)zones.size(); ++i) if (zones[i].valid()) { if (selected(i)) left.push_back(at); ++at; }
        std::erase_if(zones, [](Zone const& z) { return !z.valid(); });
        selection = left;
    } else {
        std::vector<Zone> left; std::vector<int> kept;
        for (int i = 0; i < (int)zones.size(); ++i) if (!selected(i) || zones[i].locked) { if (selected(i)) kept.push_back((int)left.size()); left.push_back(zones[i]); }
        zones = std::move(left);
        selection = std::move(kept);
    }
    anchors.clear();
    commit(std::move(before));
}

void ZoneEdit::copy() {
    if (selection.empty()) return;
    m_clipboard.clear();
    for (int i : selection) { m_clipboard.push_back(zones[i]); m_clipboard.back().locked = false; }
}
void ZoneEdit::cut() { copy(); anchors.clear(); remove(); }

void ZoneEdit::paste(Point middle, bool inPlace) {
    if (busy() || m_clipboard.empty()) return;
    auto before = zones;
    deselect();
    for (auto const& z : m_clipboard) { selection.push_back((int)zones.size()); zones.push_back(z); }
    if (!inPlace) {
        const auto b = frame();
        Point by{middle.x - (b.left + b.right) / 2, middle.y - (b.bottom + b.top) / 2};
        if (grid > 0) by = {std::round(by.x / grid) * grid, std::round(by.y / grid) * grid}; // keeps its place in the grid
        moveSelection(by);
    }
    commit(std::move(before));
}

void ZoneEdit::duplicate() {
    if (busy() || selection.empty()) return;
    auto before = zones;
    std::vector<int> copies;
    for (int i : selection) { copies.push_back((int)zones.size()); Zone z = zones[i]; z.locked = false; zones.push_back(std::move(z)); }
    selection = copies; anchors.clear();
    moveSelection({grid > 0 ? grid : 30, 0});
    commit(std::move(before));
}

void ZoneEdit::nudge(float dx, float dy) {
    if (busy()) return;
    if (m_tool == Tool::Section) { const Point m = mark(placingEnd); placeMark({m.x + dx, m.y + dy}, placingEnd); return; }
    if (selection.empty()) return;
    auto before = zones;
    if (anchors.empty()) moveSelection({dx, dy});
    else for (auto const& a : anchors) { Point& p = zones[a.zone].shape[a.ring][a.point]; p = {p.x + dx, p.y + dy}; }
    commit(std::move(before));
}

void ZoneEdit::grow(float by) {
    if (busy()) return;
    auto before = zones;
    for (int i : selection) if (!zones[i].locked) if (auto shape = grown(zones[i].shape, by); !shape.empty()) zones[i].shape = std::move(shape);
    anchors.clear();
    commit(std::move(before));
}

void ZoneEdit::unite() {
    if (busy()) return;
    std::vector<Rings> shapes; std::vector<int> used;
    for (int i : selection) if (!zones[i].locked) { shapes.push_back(zones[i].shape); used.push_back(i); }
    if (used.size() < 2) return;
    auto before = zones;
    zones[used.back()].shape = gdp::unite(shapes); // keeps the settings of the front one
    for (size_t k = used.size() - 1; k-- > 0;) zones.erase(zones.begin() + used[k]);
    selection = {used.back() - (int)used.size() + 1}; anchors.clear();
    commit(std::move(before));
}

void ZoneEdit::cutOut() {
    if (busy()) return;
    std::vector<int> used;
    for (int i : selection) if (!zones[i].locked) used.push_back(i);
    if (used.size() < 2) return;
    auto before = zones;
    const Rings front = zones[used.back()].shape;
    std::vector<Zone> left; selection.clear(); anchors.clear();
    for (int i = 0; i < (int)zones.size(); ++i) {
        if (i == used.back()) continue;
        if (!std::binary_search(used.begin(), used.end(), i)) { left.push_back(zones[i]); continue; }
        for (auto& part : partsOf(subtract(zones[i].shape, front))) {
            selection.push_back((int)left.size());
            left.push_back(zones[i]);
            left.back().shape = std::move(part);
        }
    }
    zones = std::move(left);
    commit(std::move(before));
}

void ZoneEdit::mirror(bool sideways) {
    if (busy()) return;
    const auto b = frame();
    if (b.width() < 0) return;
    auto before = zones;
    for (int i : selection) if (!zones[i].locked)
        transform(zones[i].shape, [&](Point p) { return sideways ? Point{b.left + b.right - p.x, p.y} : Point{p.x, b.bottom + b.top - p.y}; });
    commit(std::move(before));
}

// With `sameStep`, changes in a row (typing a number) are undone together.
void ZoneEdit::edit(std::function<void(Zone&)> const& change, bool evenLocked, bool sameStep) {
    if (busy()) return;
    auto before = zones;
    for (int i : selection) if (evenLocked || !zones[i].locked) change(zones[i]);
    if (sameStep && m_sameStep) return;
    const bool changed = !(before == zones);
    commit(std::move(before));
    m_sameStep = sameStep && changed;
}

} // namespace gdp
