#include "Zones.hpp"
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

// Where a horizontal line enters and leaves the shape.
std::vector<float> crossings(std::vector<Point> const& points, float y) {
    std::vector<float> out;
    for (size_t i = 0, j = points.size() - 1; i < points.size(); j = i++) {
        Point const& a = points[j]; Point const& b = points[i];
        if ((a.y > y) != (b.y > y)) out.push_back(a.x + (y - a.y) / (b.y - a.y) * (b.x - a.x));
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace

Zone::Bounds Zone::bounds() const {
    Bounds b{1e9f, 1e9f, -1e9f, -1e9f};
    for (auto const& p : points) {
        b.left = std::min(b.left, p.x - radius); b.right = std::max(b.right, p.x + radius);
        b.bottom = std::min(b.bottom, p.y - radius); b.top = std::max(b.top, p.y + radius);
    }
    return b;
}

bool Zone::touches(float x, float y, float half) const {
    if (!valid()) return false;
    const auto b = bounds();
    if (x + half < b.left || x - half > b.right || y + half < b.bottom || y - half > b.top) return false;
    if (radius > 0) {
        for (size_t i = 0; i < points.size(); ++i) {
            const Point p = points[i], q = points[i + 1 < points.size() ? i + 1 : i];
            if (segmentMeetsBox(p, q, x, y, half)) return true;
            for (float cx : {x - half, x + half}) for (float cy : {y - half, y + half})
                if (pointToSegment({cx, cy}, p, q) < radius) return true;
            const float dx = std::max(std::fabs(p.x - x) - half, 0.f), dy = std::max(std::fabs(p.y - y) - half, 0.f);
            if (dx * dx + dy * dy < radius * radius) return true;
        }
        return false;
    }
    for (size_t i = 0, j = points.size() - 1; i < points.size(); j = i++)
        if (segmentMeetsBox(points[j], points[i], x, y, half)) return true;
    int left = 0;
    for (float at : crossings(points, y)) left += at < x;
    return left % 2 == 1;
}

std::vector<float> Zone::spans(float y) const {
    if (!valid()) return {};
    if (radius <= 0) return crossings(points, y);
    std::vector<std::pair<float, float>> parts; // one for every straight piece of the stroke
    for (size_t i = points.size() > 1; i < points.size(); ++i) {
        const Point a = points[i ? i - 1 : 0], b = points[i];
        float lo = 1e9f, hi = -1e9f;
        for (Point c : {a, b}) if (const float d = radius * radius - (y - c.y) * (y - c.y); d > 0) {
            lo = std::min(lo, c.x - std::sqrt(d)); hi = std::max(hi, c.x + std::sqrt(d));
        }
        if (const float l = std::hypot(b.x - a.x, b.y - a.y); l > 0) {
            const float nx = -(b.y - a.y) / l * radius, ny = (b.x - a.x) / l * radius;
            for (float x : crossings({{a.x + nx, a.y + ny}, {b.x + nx, b.y + ny}, {b.x - nx, b.y - ny}, {a.x - nx, a.y - ny}}, y)) { lo = std::min(lo, x); hi = std::max(hi, x); }
        }
        if (lo < hi) parts.push_back({lo, hi});
    }
    std::sort(parts.begin(), parts.end());
    std::vector<float> out;
    for (auto [lo, hi] : parts) {
        if (!out.empty() && lo <= out.back()) out.back() = std::max(out.back(), hi);
        else { out.push_back(lo); out.push_back(hi); }
    }
    return out;
}

bool Zone::upright() const {
    auto const& p = points;
    return radius <= 0 && p.size() == 4 && ((p[0].y == p[1].y && p[1].x == p[2].x && p[2].y == p[3].y && p[3].x == p[0].x)
        || (p[0].x == p[1].x && p[1].y == p[2].y && p[2].x == p[3].x && p[3].y == p[0].y));
}

void Zone::movePoint(size_t i, Point to) {
    if (upright()) {
        // The two neighbours follow along one axis each; the opposite corner stays.
        const bool level = points[0].y == points[1].y && points[2].y == points[3].y; // the first side is horizontal
        Point& next = points[(i + 1) % 4]; Point& before = points[(i + 3) % 4];
        if ((i % 2 == 0) == level) { next.y = to.y; before.x = to.x; } else { next.x = to.x; before.y = to.y; }
    }
    points[i] = to;
}

Zone rectangle(Point a, Point b) {
    Zone z;
    z.points = {{std::min(a.x, b.x), std::min(a.y, b.y)}, {std::max(a.x, b.x), std::min(a.y, b.y)},
                {std::max(a.x, b.x), std::max(a.y, b.y)}, {std::min(a.x, b.x), std::max(a.y, b.y)}};
    return z;
}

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

std::vector<Object> pieces(Zone const& zone) {
    std::vector<Object> out;
    if (!zone.valid()) return out;
    auto add = [&](float x, float y, float w, float h) -> Object& {
        Object o; o.kind = Kind::Forbidden; o.players = zone.players; o.x = x; o.y = y; o.w = w; o.h = h;
        out.push_back(o);
        return out.back();
    };
    auto line = [&](Point a, Point b, float thick) {
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float x = (a.x + b.x) / 2, y = (a.y + b.y) / 2;
        if (dy == 0) { if (dx != 0) add(x, y, std::fabs(dx), thick); return; }
        if (dx == 0) { add(x, y, thick, std::fabs(dy)); return; }
        Object& o = add(x, y, std::hypot(dx, dy), thick);
        o.oriented = true; o.angle = std::atan2(dy, dx);
    };
    auto const& p = zone.points;
    if (zone.radius > 0) {
        for (size_t i = 0; i < p.size(); ++i) {
            add(p[i].x, p[i].y, 2 * zone.radius, 2 * zone.radius).radius = zone.radius;
            if (i) line(p[i - 1], p[i], 2 * zone.radius);
        }
        return out;
    }
    const auto b = zone.bounds();
    if (zone.upright()) { add((b.left + b.right) / 2, (b.bottom + b.top) / 2, b.right - b.left, b.top - b.bottom); return out; }
    // The outline, and lines through the inside for players who get there without crossing it.
    for (size_t i = 0, j = p.size() - 1; i < p.size(); j = i++) line(p[j], p[i], 0);
    std::vector<float> below; float since = 0, last = 0;
    auto close = [&] { for (size_t i = 0; i + 1 < below.size(); i += 2) add((below[i] + below[i + 1]) / 2, (since + last) / 2, below[i + 1] - below[i], last - since); };
    for (float y = b.bottom + kLineGap / 2; y < b.top; y += kLineGap) {
        auto now = crossings(p, y);
        // Lines of the same width join into one box, unless a corner lies between them.
        const bool same = now == below && std::none_of(p.begin(), p.end(), [&](Point const& q) { return q.y >= last && q.y <= y; });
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

// One zone per line: on players from to radius x y x y ...
std::string writeZones(std::vector<Zone> const& zones) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out.precision(9);
    for (auto const& z : zones) {
        out << z.on << ' ' << (int)z.players << ' ' << z.from << ' ' << z.to << ' ' << z.radius;
        for (auto const& p : z.points) out << ' ' << p.x << ' ' << p.y;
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
        Zone z; int players = 3; Point p;
        if (!(in >> z.on >> players >> z.from >> z.to >> z.radius) || players < 1 || players > 3 || z.radius < 0) continue;
        z.players = (uint8_t)players;
        while (in >> p.x >> p.y) z.points.push_back(p);
        if (z.valid()) zones.push_back(std::move(z));
    }
    return zones;
}

} // namespace gdp
