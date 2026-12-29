#include "Route.hpp"
#include <algorithm>
#include <cmath>
#include <tuple>

namespace gdp {
namespace {
constexpr float kLeap = 100;    // farther in one step: a teleport, which passes nothing on its way

// What a sign does to the player. False if it does nothing.
bool follow(Place& p, Object const& o) {
    switch (o.kind) {
        case Kind::Cube: p.mode = Mode::Cube; break;
        case Kind::Ship: p.mode = Mode::Ship; break;
        case Kind::Ball: p.mode = Mode::Ball; break;
        case Kind::Ufo: p.mode = Mode::Ufo; break;
        case Kind::Wave: p.mode = Mode::Wave; break;
        case Kind::Robot: p.mode = Mode::Robot; break;
        case Kind::Spider: p.mode = Mode::Spider; break;
        case Kind::Swing: p.mode = Mode::Swing; break;
        case Kind::SizeNormal: p.mini = false; break;
        case Kind::SizeMini: p.mini = true; break;
        case Kind::Dual: p.dual = true; break;
        case Kind::Solo: p.dual = false; break;
        case Kind::GravityUp: p.flipped = true; break;
        case Kind::GravityDown: p.flipped = false; break;
        case Kind::GravityToggle: p.flipped = !p.flipped; break;
        case Kind::Speed: p.speed = (uint8_t)o.speed; break;
        case Kind::Reverse: p.left = !p.left; return true;
        case Kind::Rotate: p.sideways = o.toSideways; p.left = o.toLeft; p.flipped = o.toFlipped; return true;
        case Kind::Teleport: if (!o.hasExit) return false; break;
        default: return false;
    }
    if (o.reverse) p.left = !p.left;
    return true;
}

// Signs of one kind replace each other: only one of them is passed at a time.
int familyOf(Kind k) {
    switch (k) {
        case Kind::SizeNormal: case Kind::SizeMini: return 1;
        case Kind::Dual: case Kind::Solo: return 2;
        case Kind::GravityUp: case Kind::GravityDown: case Kind::GravityToggle: return 3;
        case Kind::Speed: return 4;
        case Kind::Reverse: case Kind::Rotate: return 5;
        case Kind::Teleport: return 6;
        default: return 0;
    }
}
} // namespace

void lead(Route& route, Route const& head) {
    auto end = head.end();
    if (!route.empty()) end = std::find_if(head.begin(), end, [&](Place const& p) { return p.time >= route.front().time; });
    route.insert(route.begin(), head.begin(), end);
}

void walk(Route& route, std::vector<Sign> const& signs, Journey const& journey) {
    if (route.empty()) route.push_back({});
    // By column and by row, so that long levels do not take long.
    constexpr float kCell = 60;
    struct Entry { int cell, sign; };
    std::vector<Entry> grid[2];
    for (int turned : {0, 1}) {
        for (int i = 0; i < (int)signs.size(); ++i) grid[turned].push_back({(int)std::floor((turned ? signs[i].what.y : signs[i].what.x) / kCell), i});
        std::stable_sort(grid[turned].begin(), grid[turned].end(), [](Entry const& a, Entry const& b) { return a.cell < b.cell; });
    }
    float low = -600, high = 3000, left = -600; // beyond that there is nothing more to come
    for (auto const& s : signs) { low = std::min(low, s.what.y - 600); high = std::max(high, s.what.y + 600); left = std::min(left, s.what.x - 600); }

    Place p = route.back();
    p.flown = p.lost = false;
    std::vector<int> hit;
    for (int step = 0; step < 60 * 900; ++step) {
        Place next = p;
        const float ahead = p.left ? -1.f : 1.f;
        const float speed = journey.speeds.x[std::min<int>(p.speed, 4)];
        if (speed <= 0) break;
        (p.sideways ? next.y : next.x) += ahead * speed;
        next.time += 1 / 60.;
        // Signs work as soon as the icon touches them.
        const float from = p.along() + ahead * 15, to = next.along() + ahead * 15;
        hit.clear();
        auto const& g = grid[p.sideways];
        const int first = (int)std::floor((std::min(from, to) - kCell) / kCell), last = (int)std::floor((std::max(from, to) + kCell) / kCell);
        for (auto it = std::lower_bound(g.begin(), g.end(), first, [](Entry const& e, int c) { return e.cell < c; }); it != g.end() && it->cell <= last; ++it) {
            Object const& o = signs[it->sign].what;
            const bool line = o.h > 5000; // goes off by itself as the player passes
            const float edge = (p.sideways ? o.y : o.x) - ahead * (line ? 30 : p.sideways ? o.h : o.w) / 2;
            if ((edge - from) * ahead < 0 || (edge - to) * ahead >= 0) continue;
            const float across = p.sideways ? o.x : o.y, reach = (p.sideways ? o.w : o.h) / 2 + 120; // most of the height of a flying part
            if (std::fabs(across - p.across()) <= reach) hit.push_back(it->sign);
        }
        // Mirroring changes nothing about the way, so it does not compete with the others.
        std::erase_if(hit, [&](int i) { if (signs[i].mirror >= 0) next.mirrored = signs[i].mirror; return signs[i].mirror >= 0; });
        auto gap = [&](int i) { return std::fabs((p.sideways ? signs[i].what.x : signs[i].what.y) - p.across()); };
        std::stable_sort(hit.begin(), hit.end(), [&](int a, int b) { return gap(a) < gap(b); });
        uint32_t done = 0;
        for (int i : hit) {
            Object const& o = signs[i].what;
            const uint32_t family = 1u << familyOf(o.kind);
            if (done & family) { // another way leads through this one: does it change something else?
                Place other = next;
                next.unsure |= follow(other, o) && (o.kind == Kind::Teleport || std::tie(other.mode, other.speed, other.mini, other.dual, other.flipped, other.left, other.sideways)
                    != std::tie(next.mode, next.speed, next.mini, next.dual, next.flipped, next.left, next.sideways));
                continue;
            }
            if (!follow(next, o)) continue;
            done |= family;
            if (signs[i].channel >= 0) next.channel = signs[i].channel;
            if (signs[i].order) next.order = signs[i].order;
            if (o.h <= 5000) { // the player is somewhere within it
                float& across = p.sideways ? next.x : next.y;
                const float at = p.sideways ? o.x : o.y, half = std::max(0.f, (p.sideways ? o.w : o.h) / 2 - 15);
                across = std::clamp(across, at - half, at + half);
            }
            if (o.kind == Kind::Teleport) { if (!o.keepX) next.x = o.exitX; if (!o.keepY) next.y = o.exitY; }
        }
        if (journey.seconds > 0) next.percent = (float)std::min(100., next.time / journey.seconds * 100);
        else if (journey.length > 0) next.percent = std::clamp(next.x / journey.length * 100, 0.f, 100.f);
        route.push_back(p = next);
        if (!p.sideways && !p.left && p.x >= journey.length) break;
        if ((journey.seconds > 0 && p.percent >= 100) || p.x < left || p.y < low || p.y > high) break;
    }
}

bool crosses(Place const& a, Place const& b, Point at) {
    if (a.sideways != b.sideways || std::hypot(b.x - a.x, b.y - a.y) > kLeap) return false;
    const float line = a.sideways ? at.y : at.x, from = a.along(), to = b.along();
    return from < to ? from < line && line <= to : to <= line && line < from;
}

std::vector<int> passes(Route const& route, Point at) {
    std::vector<int> found;
    for (int i = 1; i < (int)route.size(); ++i) if (crosses(route[i - 1], route[i], at)) found.push_back(i);
    return found;
}

int nearest(Route const& route, std::vector<int> const& passes, Point at) {
    int best = -1; float gap = 0;
    for (int k = 0; k < (int)passes.size(); ++k) {
        auto const& p = route[passes[k]];
        const float d = std::fabs((p.sideways ? at.x : at.y) - p.across());
        if (best < 0 || d < gap - 1) { best = k; gap = d; } // the same way again: the first time
    }
    return best;
}

int atPercent(Route const& route, float percent) {
    for (int i = 0; i < (int)route.size(); ++i) if (route[i].percent >= percent) return i;
    return (int)route.size() - 1;
}

namespace {
Place between(Place const& a, Place const& b, double t) {
    Place p = b; // the state after whatever lies between them
    t = std::clamp(t, 0., 1.);
    auto mix = [&](auto from, auto to) { return (decltype(from))(from + (to - from) * t); };
    p.x = mix(a.x, b.x); p.y = mix(a.y, b.y); p.time = mix(a.time, b.time); p.percent = mix(a.percent, b.percent);
    return p;
}
} // namespace

Place exactly(Route const& route, int index, Point at) {
    if (index < 1) return route[std::max(index, 0)];
    auto const &a = route[index - 1], &b = route[index];
    if (!crosses(a, b, at)) return b;
    Place p = between(a, b, ((b.sideways ? at.y : at.x) - a.along()) / (double)(b.along() - a.along()));
    (p.sideways ? p.y : p.x) = p.sideways ? at.y : at.x; // without rounding
    return p;
}

Place exactly(Route const& route, float percent) {
    const int i = atPercent(route, percent);
    if (i < 1) return route[0];
    auto const &a = route[i - 1], &b = route[i];
    if (a.sideways != b.sideways || std::hypot(b.x - a.x, b.y - a.y) > kLeap || b.percent <= a.percent || percent > b.percent) return b;
    Place p = between(a, b, (percent - a.percent) / (double)(b.percent - a.percent));
    p.percent = percent;
    return p;
}

StartAt startFrom(Route const& route, int index) {
    auto const& p = route[index];
    StartAt s;
    s.x = p.x; s.y = p.y - kGroundY; s.mode = p.mode; s.speed = p.speed; s.mini = p.mini; s.dual = p.dual;
    s.flipped = p.flipped; s.reverse = p.left; s.sideways = p.sideways; s.order = p.order; s.channel = p.channel; s.mirror = p.mirrored;
    const auto all = passes(route, {p.x, p.y});
    s.pass = std::max(0, (int)(std::lower_bound(all.begin(), all.end(), index) - all.begin()));
    if (!all.empty()) s.pass = std::min(s.pass, (int)all.size() - 1);
    return s;
}

namespace {
int pick(Route const& route, Point at, int pass) {
    const auto all = passes(route, at);
    return all.empty() ? -1 : all[std::clamp(pass, 0, (int)all.size() - 1)];
}
} // namespace
int indexOf(Route const& route, StartAt const& s) { return pick(route, {s.x, s.y + kGroundY}, s.pass); }
int indexOf(Route const& route, EndAt const& e) { return pick(route, {e.x, e.y}, e.pass); }
int startOf(Route const& route, Part const& part) { return part.start ? indexOf(route, *part.start) : part.from <= 0 && !route.empty() ? 0 : atPercent(route, part.from); }
int endOf(Route const& route, Part const& part) { return part.end ? indexOf(route, *part.end) : atPercent(route, part.to); }

int passesUntil(Route const& route, Part const& part) {
    if (!part.end) return 0;
    const int from = std::max(0, startOf(route, part)), to = indexOf(route, *part.end);
    const Point end{part.end->x, part.end->y};
    // Both can lie between the same two places.
    const double begin = part.start ? exactly(route, from, {part.start->x, part.start->y + kGroundY}).time : exactly(route, part.from).time;
    int count = 0;
    for (int i : passes(route, end)) count += (i > from || (i == from && exactly(route, i, end).time > begin)) && i <= to;
    return count;
}

bool closed(std::vector<Zone> const& zones, Point at, float half, int icon, float percent) {
    return std::any_of(zones.begin(), zones.end(), [&](Zone const& z) {
        return z.on && (z.players & icon) && percent >= z.from && percent <= z.to && touches(z.shape, at.x, at.y, half);
    });
}

int playableUntil(Route const& route, std::vector<Zone> const& zones, int from) {
    int i = std::max(from, 0);
    while (i < (int)route.size() && route[i].flown && !route[i].lost && !closed(zones, {route[i].x, route[i].y}, route[i].half(), 1, route[i].percent)) ++i;
    return i;
}

void lose(Route& route, double seconds) {
    if (route.empty()) return;
    const double end = route.back().time;
    for (size_t i = route.size(); i-- > 0 && end - route[i].time <= seconds;) route[i].lost = true;
}

Point settle(std::vector<Object> const& objects, Point at, float half, float reach) {
    float best = reach, y = at.y;
    auto offer = [&](float to) { if (std::fabs(to - at.y) < best) { best = std::fabs(to - at.y); y = to; } };
    offer(kGroundY + half);
    for (auto const& o : objects) {
        if (o.kind != Kind::Solid || o.oriented || std::fabs(o.x - at.x) >= o.w / 2 + half) continue;
        offer(o.y + o.h / 2 + half);
        if (!o.oneWay) offer(o.y - o.h / 2 - half);
    }
    return {at.x, std::max(y, kGroundY + half)};
}

} // namespace gdp
