#include "Zones.hpp"
#include "clipper2/clipper.engine.h"
#include "clipper2/clipper.offset.h"
#include <algorithm>
#include <cmath>
#include <sstream>

namespace gdp {
namespace {

// The smallest hitbox (mini wave) is 6 units high, so it cannot fit between two lines this far apart.
constexpr float kLineGap = 5.f;

float pointToSegment(Point p, Point a, Point b) {
    const float dx = b.x - a.x, dy = b.y - a.y, l = dx * dx + dy * dy;
    const float t = l > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / l, 0.f, 1.f) : 0.f;
    return std::hypot(p.x - a.x - t * dx, p.y - a.y - t * dy);
}

// Leaves out points that change the line by less than `tolerance`.
std::vector<Point> simplified(std::vector<Point> const& line, float tolerance) {
    if (line.size() < 3) return line;
    std::vector<char> keep(line.size(), 0);
    keep.front() = keep.back() = 1;
    std::vector<std::pair<size_t, size_t>> open{{0, line.size() - 1}};
    while (!open.empty()) {
        auto [a, b] = open.back(); open.pop_back();
        size_t farthest = a; float most = tolerance;
        for (size_t i = a + 1; i < b; ++i)
            if (float d = pointToSegment(line[i], line[a], line[b]); d > most) { most = d; farthest = i; }
        if (farthest == a) continue;
        keep[farthest] = 1;
        open.push_back({a, farthest}); open.push_back({farthest, b});
    }
    std::vector<Point> out;
    for (size_t i = 0; i < line.size(); ++i) if (keep[i]) out.push_back(line[i]);
    return out;
}

constexpr double kScale = 1000; // the polygon library counts in whole numbers

Clipper2Lib::Paths64 toPaths(Rings const& shape) {
    Clipper2Lib::Paths64 out;
    for (auto const& ring : shape) {
        Clipper2Lib::Path64 path;
        for (auto const& p : ring) path.emplace_back((int64_t)std::llround(p.x * kScale), (int64_t)std::llround(p.y * kScale));
        out.push_back(std::move(path));
    }
    return out;
}
Ring toRing(Clipper2Lib::Path64 const& path) {
    Ring ring;
    for (auto const& p : path) ring.push_back({(float)(p.x / kScale), (float)(p.y / kScale)});
    return ring;
}
Rings toRings(Clipper2Lib::Paths64 const& paths) {
    Rings out;
    for (auto const& path : paths) if (path.size() >= 3) out.push_back(toRing(path));
    return out;
}
Clipper2Lib::Paths64 combine(Clipper2Lib::ClipType type, Clipper2Lib::FillRule rule, Clipper2Lib::Paths64 const& a, Clipper2Lib::Paths64 const& b = {}) {
    Clipper2Lib::Clipper64 clipper;
    clipper.PreserveCollinear(false);
    clipper.AddSubject(a); clipper.AddClip(b);
    Clipper2Lib::Paths64 out;
    clipper.Execute(type, rule, out);
    return out;
}
// Outlines one way round and holes the other, without crossings.
Clipper2Lib::Paths64 tidy(Rings const& shape) { return combine(Clipper2Lib::ClipType::Union, Clipper2Lib::FillRule::EvenOdd, toPaths(shape)); }

bool segmentMeetsBox(Point a, Point b, float x, float y, float half) {
    float lo = 0, hi = 1; // the part of the segment inside the box
    auto clip = [&](float from, float step, float centre) {
        if (std::fabs(step) < 1e-9f) return std::fabs(from - centre) <= half;
        float t0 = (centre - half - from) / step, t1 = (centre + half - from) / step;
        if (t0 > t1) std::swap(t0, t1);
        lo = std::max(lo, t0); hi = std::min(hi, t1);
        return lo <= hi;
    };
    return clip(a.x, b.x - a.x, x) && clip(a.y, b.y - a.y, y);
}

// The part of a vertical line at x that an object takes up.
bool heightAt(Object const& o, float x, float& lo, float& hi) {
    if (o.radius > 0) {
        const float d = o.radius * o.radius - (x - o.x) * (x - o.x);
        if (d <= 0) return false;
        lo = o.y - std::sqrt(d); hi = o.y + std::sqrt(d);
        return true;
    }
    if (o.kind == Kind::Slope) {
        if (std::fabs(x - o.x) >= o.w / 2) return false;
        const float line = o.y + (o.slopeUp ? 1 : -1) * o.h / o.w * (x - o.x);
        lo = o.slopeCeiling ? line : o.y - o.h / 2; hi = o.slopeCeiling ? o.y + o.h / 2 : line;
        return true;
    }
    if (!o.oriented) { lo = o.y - o.h / 2; hi = o.y + o.h / 2; return std::fabs(x - o.x) < o.w / 2; }
    const float c = std::cos(o.angle), s = std::sin(o.angle);
    lo = 1e9f; hi = -1e9f;
    Point p[4]; int i = 0;
    for (auto [u, v] : {std::pair{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}) { const float a = u * o.w / 2, b = v * o.h / 2; p[i++] = {o.x + a * c - b * s, o.y + a * s + b * c}; }
    for (int k = 0; k < 4; ++k) {
        Point const& a = p[k]; Point const& b = p[(k + 1) % 4];
        if ((a.x > x) == (b.x > x)) continue;
        const float y = a.y + (x - a.x) / (b.x - a.x) * (b.y - a.y);
        lo = std::min(lo, y); hi = std::max(hi, y);
    }
    return lo < hi;
}

} // namespace

Bounds boundsOf(Rings const& shape) {
    Bounds b;
    for (auto const& ring : shape) for (auto const& p : ring) {
        b.left = std::min(b.left, p.x); b.right = std::max(b.right, p.x);
        b.bottom = std::min(b.bottom, p.y); b.top = std::max(b.top, p.y);
    }
    return b;
}

std::vector<float> spans(Rings const& shape, float y) {
    std::vector<float> out;
    for (auto const& ring : shape) for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        Point const& a = ring[j]; Point const& b = ring[i];
        if ((a.y > y) != (b.y > y)) out.push_back(a.x + (y - a.y) / (b.y - a.y) * (b.x - a.x));
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool touches(Rings const& shape, float x, float y, float half) {
    const auto b = boundsOf(shape);
    if (x + half < b.left || x - half > b.right || y + half < b.bottom || y - half > b.top) return false;
    for (auto const& ring : shape) for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++)
        if (segmentMeetsBox(ring[j], ring[i], x, y, half)) return true;
    int left = 0;
    for (float at : spans(shape, y)) left += at < x;
    return left % 2 == 1;
}

bool isRectangle(Rings const& shape) {
    if (shape.size() != 1 || shape[0].size() != 4) return false;
    auto const& p = shape[0];
    return (p[0].y == p[1].y && p[1].x == p[2].x && p[2].y == p[3].y && p[3].x == p[0].x)
        || (p[0].x == p[1].x && p[1].y == p[2].y && p[2].x == p[3].x && p[3].y == p[0].y);
}

bool Zone::valid() const {
    if (shape.empty()) return false;
    for (auto const& ring : shape) if (ring.size() < 3) return false;
    return true;
}

Rings rectangle(Point a, Point b) {
    const float l = std::min(a.x, b.x), r = std::max(a.x, b.x), d = std::min(a.y, b.y), u = std::max(a.y, b.y);
    return {{{l, d}, {r, d}, {r, u}, {l, u}}};
}

Rings ellipse(Point a, Point b) {
    const float x = (a.x + b.x) / 2, y = (a.y + b.y) / 2, w = std::fabs(b.x - a.x) / 2, h = std::fabs(b.y - a.y) / 2;
    const int count = std::clamp((int)(4 * std::sqrt(std::max(w, h))) / 4 * 4, 16, 64);
    Ring ring;
    for (int i = 0; i < count; ++i) { const float t = 6.2831853f * i / count; ring.push_back({x + w * std::cos(t), y + h * std::sin(t)}); }
    return {ring};
}

Rings stroke(std::vector<Point> const& line, float radius) {
    if (line.empty() || radius <= 0) return {};
    Clipper2Lib::ClipperOffset offset(2, 0.2 * kScale);
    offset.AddPaths(toPaths({simplified(line, std::max(.5f, radius * .08f))}), Clipper2Lib::JoinType::Round, Clipper2Lib::EndType::Round);
    Clipper2Lib::Paths64 out;
    offset.Execute(radius * kScale, out);
    return toRings(out);
}

Rings unite(std::vector<Rings> const& shapes) {
    Clipper2Lib::Paths64 all;
    for (auto const& s : shapes) for (auto& path : tidy(s)) all.push_back(std::move(path));
    return toRings(combine(Clipper2Lib::ClipType::Union, Clipper2Lib::FillRule::NonZero, all));
}

Rings subtract(Rings const& shape, Rings const& what) {
    return toRings(combine(Clipper2Lib::ClipType::Difference, Clipper2Lib::FillRule::NonZero, tidy(shape), tidy(what)));
}

Rings grown(Rings const& shape, float by) {
    Clipper2Lib::ClipperOffset offset(2, 0.2 * kScale);
    offset.AddPaths(tidy(shape), Clipper2Lib::JoinType::Miter, Clipper2Lib::EndType::Polygon);
    Clipper2Lib::Paths64 out;
    offset.Execute(by * kScale, out);
    return toRings(out);
}

std::vector<Rings> separate(Rings const& shape) {
    Clipper2Lib::Clipper64 clipper;
    clipper.PreserveCollinear(false);
    clipper.AddSubject(toPaths(shape));
    Clipper2Lib::PolyTree64 tree;
    clipper.Execute(Clipper2Lib::ClipType::Union, Clipper2Lib::FillRule::EvenOdd, tree);
    std::vector<Rings> out;
    auto visit = [&](auto& self, Clipper2Lib::PolyPath64 const& parent) -> void {
        for (auto const& outline : parent) {
            Rings part{toRing(outline->Polygon())};
            for (auto const& hole : *outline) { part.push_back(toRing(hole->Polygon())); self(self, *hole); }
            out.push_back(std::move(part));
        }
    };
    visit(visit, tree);
    return out;
}

Rings gap(std::vector<Object> const& objects, Point from, float toX, float bottom, float top) {
    const bool back = toX < from.x;
    const float left = std::min(from.x, toX), right = std::max(from.x, toX);
    std::vector<Object const*> walls;
    std::vector<float> cuts{left, right};
    for (auto const& o : objects) {
        if (!(o.kind == Kind::Solid || o.kind == Kind::Breakable || o.kind == Kind::Slope || o.kind == Kind::Hazard || o.kind == Kind::AnimatedHazard)) continue;
        const float reach = o.radius > 0 ? o.radius : o.oriented ? (o.w + o.h) / 2 : o.w / 2;
        if (o.x + reach <= left || o.x - reach >= right) continue;
        walls.push_back(&o);
        for (float x : {o.x - reach, o.x + reach}) if (x > left && x < right) cuts.push_back(x);
    }
    for (float x = left + 5; x < right; x += 5) cuts.push_back(x); // round and turned objects
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end(), [](float a, float b) { return b - a < .02f; }), cuts.end());
    if (cuts.size() < 2) return {};
    if (back) std::reverse(cuts.begin(), cuts.end());

    // The free stretch at x that shares the most height with [lo, hi]; false if there is none.
    std::vector<std::pair<float, float>> taken;
    auto freeAt = [&](float x, float& lo, float& hi) {
        taken.clear();
        for (auto o : walls) if (float a, b; heightAt(*o, x, a, b)) taken.push_back({a, b});
        taken.push_back({top, 1e9f});
        std::sort(taken.begin(), taken.end());
        float most = -1, newLo = 0, newHi = 0, floor = bottom;
        for (auto [a, b] : taken) {
            const float shared = std::min(a, hi) - std::max(floor, lo);
            if (a - floor > .5f && shared >= 0 && shared > most) { most = shared; newLo = floor; newHi = a; }
            floor = std::max(floor, b);
        }
        if (most < 0) return false;
        lo = newLo; hi = newHi;
        return true;
    };
    float lo = from.y, hi = from.y;
    std::vector<Point> under, over;
    for (size_t i = 0; i + 1 < cuts.size(); ++i) {
        const float a = cuts[i], b = cuts[i + 1], in = (b - a) * .01f;
        if (!freeAt(a + in, lo, hi)) break;
        const float low = lo, high = hi;
        if (!freeAt(b - in, lo, hi)) break;
        under.push_back({a, low}); under.push_back({b, lo});
        over.push_back({a, high}); over.push_back({b, hi});
    }
    if (under.empty()) return {};
    under = simplified(under, .3f); over = simplified(over, .3f);
    under.insert(under.end(), over.rbegin(), over.rend());
    return toRings(tidy({under}));
}

std::vector<Object> pieces(Zone const& zone) {
    std::vector<Object> out;
    if (!zone.valid()) return out;
    auto add = [&](float x, float y, float w, float h) -> Object& {
        Object o; o.kind = Kind::Forbidden; o.players = zone.players; o.x = x; o.y = y; o.w = w; o.h = h;
        out.push_back(o);
        return out.back();
    };
    const auto b = boundsOf(zone.shape);
    if (isRectangle(zone.shape)) { add((b.left + b.right) / 2, (b.bottom + b.top) / 2, b.width(), b.height()); return out; }
    // The outline, and lines through the inside for players who get there without crossing it.
    std::vector<float> corners;
    for (auto const& ring : zone.shape) for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        const Point p = ring[j], q = ring[i];
        corners.push_back(q.y);
        const float dx = q.x - p.x, dy = q.y - p.y, x = (p.x + q.x) / 2, y = (p.y + q.y) / 2;
        if (dy == 0) add(x, y, std::fabs(dx), 0);
        else if (dx == 0) add(x, y, 0, std::fabs(dy));
        else { Object& o = add(x, y, std::hypot(dx, dy), 0); o.oriented = true; o.angle = std::atan2(dy, dx); }
    }
    std::vector<float> below; float since = 0, last = 0;
    auto close = [&] { for (size_t i = 0; i + 1 < below.size(); i += 2) add((below[i] + below[i + 1]) / 2, (since + last) / 2, below[i + 1] - below[i], last - since); };
    for (float y = b.bottom + kLineGap / 2; y < b.top; y += kLineGap) {
        auto now = spans(zone.shape, y);
        // Lines of the same width join into one box, unless a corner lies between them.
        const bool same = now == below && std::none_of(corners.begin(), corners.end(), [&](float c) { return c >= last && c <= y; });
        if (!same) { close(); below = std::move(now); since = y; }
        last = y;
    }
    close();
    return out;
}

void place(std::vector<Zone> const& zones, World& world, std::vector<float> const& percent, int startTick) {
    world.tracks.resize(world.objects.size()); world.effects.resize(world.objects.size());
    while (!world.objects.empty() && world.objects.back().kind == Kind::Forbidden) {
        world.objects.pop_back(); world.tracks.pop_back(); world.effects.pop_back();
    }
    int uid = 0;
    for (auto const& zone : zones) {
        if (!zone.on || !zone.valid()) continue;
        int first = 0, end = (int)percent.size();
        if (!zone.always() && !percent.empty()) {
            while (first < end && percent[first] < zone.from) ++first;
            // After the last recorded step the zone stays as it was there.
            end = first;
            while (end < (int)percent.size() && percent[end] <= zone.to) ++end;
            if (first == end) continue; // never while this part is played
        }
        for (auto& o : pieces(zone)) {
            o.uid = --uid;
            Track track;
            if (first > 0) track.push(0, {o.x, o.y, o.angle, 0});
            if (first > 0 || end < (int)percent.size()) track.push(first ? startTick + first : 0, {o.x, o.y, o.angle, 1});
            if (end < (int)percent.size()) track.push(startTick + end, {o.x, o.y, o.angle, 0});
            world.objects.push_back(o);
            world.tracks.push_back(std::move(track));
            world.effects.push_back({});
        }
    }
}

Pose poseWhenMet(Track const& track, std::vector<Player> const& flight) {
    if (track.keys.empty()) return {};
    Pose best = track.keys[0].second; float nearest = 1e30f;
    size_t k = 0;
    for (int t = 0; t < (int)flight.size(); ++t) {
        while (k + 1 < track.keys.size() && track.keys[k + 1].first <= t) ++k;
        Pose const& at = track.keys[k].second;
        // Along the direction of movement: the flight does not follow the height a player would take.
        const float gap = std::fabs(flight[t].sideways ? at.y - flight[t].x : at.x - flight[t].x) + (at.on ? 0 : 1000);
        if (gap < nearest) { nearest = gap; best = at; }
    }
    return best;
}

// One zone per line: on locked players from to, then for every ring its size and points.
std::string writeZones(std::vector<Zone> const& zones) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out.precision(9);
    for (auto const& z : zones) {
        out << z.on << ' ' << z.locked << ' ' << (int)z.players << ' ' << z.from << ' ' << z.to;
        for (auto const& ring : z.shape) {
            out << ' ' << ring.size();
            for (auto const& p : ring) out << ' ' << p.x << ' ' << p.y;
        }
        out << '\n';
    }
    return out.str();
}

std::vector<Zone> readZones(std::string const& text) {
    std::vector<Zone> zones;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        std::istringstream in(line);
        in.imbue(std::locale::classic());
        Zone z; int players = 0; size_t count = 0;
        if (!(in >> z.on >> z.locked >> players >> z.from >> z.to) || players < 1 || players > 3) continue;
        z.players = (uint8_t)players;
        while (in >> count) {
            Ring ring; Point p;
            while (ring.size() < count && in >> p.x >> p.y) ring.push_back(p);
            z.shape.push_back(std::move(ring)); // a cut off ring makes the zone invalid below
            if (z.shape.back().size() < count) { z.shape.clear(); break; }
        }
        if (z.valid()) zones.push_back(std::move(z));
    }
    return zones;
}

} // namespace gdp
