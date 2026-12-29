#include "Sim.hpp"
#include "Game.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>

namespace gdp {

bool isOrb(Kind k) {
    switch (k) {
        case Kind::YellowOrb: case Kind::PinkOrb: case Kind::GravityOrb: case Kind::GreenOrb: case Kind::BlackOrb:
        case Kind::RedOrb: case Kind::DashOrb: case Kind::GravityDashOrb: case Kind::SpiderOrb: case Kind::TeleportOrb: return true;
        default: return false;
    }
}
bool isPad(Kind k) {
    return k == Kind::YellowPad || k == Kind::PinkPad || k == Kind::RedPad || k == Kind::GravityPad || k == Kind::SpiderPad;
}

namespace {

bool isSolid(Kind k) { return k == Kind::Solid || k == Kind::Breakable; }
bool isHazard(Kind k) { return k == Kind::Hazard || k == Kind::AnimatedHazard; }

// Whether an icon is in an area that the user has drawn. `turn` is its angle, which only matters for areas that are turned themselves.
bool boxHit(float px, float py, float half, Object const& o, float turn = 0) {
    float dx = px - o.x, dy = py - o.y;
    if (o.radius > 0) {
        if (o.byMiddle) return dx * dx + dy * dy <= (o.radius + half) * (o.radius + half);
        // The game tests the corners of the player's box and whether the middle of the saw is inside it.
        dx = std::fabs(dx); dy = std::fabs(dy);
        if (dx <= half && dy <= half) return true;
        return (dx - half) * (dx - half) + (dy - half) * (dy - half) <= o.radius * o.radius;
    }
    if (!o.oriented) return std::fabs(dx) <= half + o.w * .5f && std::fabs(dy) <= half + o.h * .5f;
    // The game first compares upright boxes, then both boxes as they are turned.
    const float c = o.cosine, s = o.sine, ac = std::fabs(c), as = std::fabs(s);
    if (std::fabs(dx) > half + (o.w * ac + o.h * as) * .5f) return false;
    if (std::fabs(dy) > half + (o.w * as + o.h * ac) * .5f) return false;
    const float pc = std::cos(turn), ps = std::sin(turn), rc = std::fabs(c * pc + s * ps), rs = std::fabs(s * pc - c * ps);
    const float reach = half * (rc + rs);
    if (std::fabs(dx * c + dy * s) > reach + o.w * .5f || std::fabs(-dx * s + dy * c) > reach + o.h * .5f) return false;
    return std::fabs(dx * pc + dy * ps) <= half + (o.w * rc + o.h * rs) * .5f && std::fabs(-dx * ps + dy * pc) <= half + (o.w * rs + o.h * rc) * .5f;
}

} // namespace

const char* modeName(Mode m) {
    static const char* names[] = {"Cube", "Ship", "Ball", "UFO", "Wave", "Robot", "Spider", "Swing"};
    return names[(int)m];
}

float World::extent(Object const& o) {
    if (o.radius > 0) return o.radius;
    return o.oriented ? (o.w + o.h) * .5f : o.w * .5f;
}

Object World::turned(Object o) {
    std::swap(o.x, o.y); std::swap(o.w, o.h);
    o.sine = -o.sine; o.angle = -o.angle;                       // of a box whose sides are swapped as well
    if (o.kind == Kind::Slope && o.slopeUp) o.slopeCeiling = !o.slopeCeiling;
    o.flipped = o.flippedSide;
    std::swap(o.surface, o.surfaceSide);
    std::swap(o.exitX, o.exitY); std::swap(o.keepX, o.keepY);
    std::swap(o.forceX, o.forceY);
    o.dashAngle = std::remainder(1.5707963f - o.dashAngle, 3.1415927f);
    return o;
}

bool World::place(int i, int tick, Activations const& acts, Object& o) const {
    Pose p{o.x, o.y, o.angle, 1};
    if (!tracks[i].keys.empty()) p = tracks[i].at(tick);
    if (!effects[i].empty())
        for (int k = 0; k < acts.count; ++k)
            for (auto const& e : effects[i]) if (e.change == acts.change[k] && tick >= acts.tick[k]) {
                const Pose d = e.track.at(tick - acts.tick[k]);
                p.x += d.x; p.y += d.y; p.angle += d.angle;
                if (d.on) p.on = d.on > 0;
            }
    o.x = p.x; o.y = p.y;
    if (o.angle != p.angle) { o.angle = p.angle; o.cosine = std::cos(p.angle); o.sine = std::sin(p.angle); }
    return p.on != 0;
}

std::vector<World::Placed> const& World::placedNear(float x, int tick, bool sideways) const {
    struct Entry { int serial = 0, tick = 0, cell = 0; std::vector<Placed> list; };
    thread_local std::vector<Entry> cache(4096);
    Grid const& grid = movers[sideways];
    const int cell = grid.cellOf(x) * 2 + sideways;
    Entry& e = cache[((unsigned)tick + (unsigned)cell * 1021) & 4095];
    if (e.serial == serial && e.tick == tick && e.cell == cell) return e.list;
    e.serial = serial; e.tick = tick; e.cell = cell; e.list.clear();
    static const Activations none;
    const float left = grid.origin + (float)(cell / 2) * kCell;
    for (auto const& [i, _] : grid.cells[cell / 2]) {
        Placed p; p.object = i; p.varies = !effects[i].empty(); p.o = objects[i];
        p.on = place(i, tick, none, p.o);
        if (sideways) p.o = turned(p.o);
        p.w = extent(p.o) + kReach; p.h = tall(p.o) + kReach + kRoom;
        const bool reached = p.on && p.o.x + p.w >= left && p.o.x - p.w <= left + kCell;
        const bool edge = cell / 2 == 0 || cell / 2 + 1 == (int)grid.cells.size();
        if (p.varies || reached || (p.on && edge)) e.list.push_back(p);
    }
    return e.list;
}

bool World::beside(int uid, float x, int tick, Activations const& acts, bool sideways) const {
    auto it = std::lower_bound(byUid.begin(), byUid.end(), std::make_pair(uid, -1));
    if (it == byUid.end() || it->first != uid) return false;
    Object o = objects[it->second];
    if ((!tracks[it->second].keys.empty() || !effects[it->second].empty()) && !place(it->second, tick, acts, o)) return false;
    if (sideways) o = turned(o);
    return std::fabs(o.x - x) <= extent(o) + 17;
}

bool World::past(int uid, float x, int tick, Activations const& acts, bool sideways) const {
    if (revisits || beside(uid, x, tick, acts, sideways)) return false;
    if (backs.empty()) return true;
    auto it = std::lower_bound(byUid.begin(), byUid.end(), std::make_pair(uid, -1));
    if (it == byUid.end() || it->first != uid || !tracks[it->second].keys.empty() || !effects[it->second].empty()) return true;
    constexpr float room = 60;
    const float right = objects[it->second].x + extent(objects[it->second]) + room;
    for (float least = x;;) { // how far back one can get, by one teleport after the other
        float next = least;
        for (Back const& b : backs) if (b.from + room >= least) next = std::min(next, b.to);
        if (next >= least) return right < least;
        least = next;
    }
}

void World::forget(Player& p, int tick, Activations const& acts) const {
    bool any = false;
    for (int& uid : p.used) if (uid) { if (past(uid, p.x, tick, acts, p.sideways)) uid = 0; else any = true; }
    if (!any) p.usedPos = 0;
}

void World::spreadLocks() {
    int since = 0;
    for (auto& lock : locks) { since = lock & 3 ? since + 1 : 0; lock = (uint8_t)((lock & 3) | (since > kTps / 4 ? 4 : 0)); }
}

void World::build() {
    spreadLocks();
    static std::atomic<int> worlds{0};
    serial = ++worlds;
    tracks.resize(objects.size()); effects.resize(objects.size());
    restricted = std::any_of(objects.begin(), objects.end(), [](Object const& o) { return o.kind == Kind::Forbidden; });
    revisits = vertical || std::any_of(objects.begin(), objects.end(), [](Object const& o) {
        return o.reverse || o.kind == Kind::Reverse; });
    backs.clear();
    for (auto& o : objects) { o.byMiddle = sawsByMiddle; o.cosine = std::cos(o.angle); o.sine = std::sin(o.angle); }
    // Recorded objects that never change are ordinary ones.
    std::vector<char> moves(objects.size(), 0), gone(objects.size(), 0);
    for (size_t i = 0; i < objects.size(); ++i) gone[i] = objects[i].kind == Kind::Decoration;
    for (size_t i = 0; i < objects.size(); ++i) {
        auto& keys = tracks[i].keys;
        moves[i] = !gone[i] && (keys.size() > 1 || !effects[i].empty());
        if (moves[i] || keys.empty()) continue;
        objects[i].x = keys[0].second.x; objects[i].y = keys[0].second.y; objects[i].angle = keys[0].second.angle;
        objects[i].cosine = std::cos(objects[i].angle); objects[i].sine = std::sin(objects[i].angle);
        if (!keys[0].second.on) { gone[i] = 1; objects[i].kind = Kind::Decoration; } // stays away when this is built again
        keys.clear();
    }
    for (size_t i = 0; i < objects.size(); ++i) {
        Object const& o = objects[i];
        if (gone[i] || (!o.hasExit && o.kind != Kind::Teleport && o.kind != Kind::TeleportOrb) || (o.hasExit && o.keepX)) continue;
        const float from = moves[i] ? 1e9f : o.x + extent(o), to = o.hasExit ? o.exitX : -1e9f;
        if (to < from) backs.push_back({from, to});
    }
    clicksChange = std::any_of(changes.begin(), changes.end(), [](Change const& c) { return c.onClick >= 0; });
    headBlocks.clear();
    tilted = std::any_of(objects.begin(), objects.end(), [](Object const& o) { return o.oriented; });
    for (size_t i = 0; i < objects.size(); ++i) if (!gone[i] && !moves[i] && (objects[i].kind == Kind::HeadBlock || objects[i].kind == Kind::FlipBlock)) headBlocks.push_back(objects[i]);
    std::sort(headBlocks.begin(), headBlocks.end(), [](Object const& a, Object const& b) { return a.x < b.x; });
    widestHead = 0;
    for (auto const& o : headBlocks) widestHead = std::max(widestHead, extent(o));
    // Special blocks come first, since they change how solids act. Solids are tested before hazards
    // so that landing can lift the player off a spike.
    auto rank = [&](int i) {
        const Kind k = objects[i].kind;
        return k >= Kind::SlideBlock ? 0 : k == Kind::Slope ? 1 : isSolid(k) ? 2 : isHazard(k) ? 4 : 3;
    };
    std::vector<int> order;
    for (size_t i = 0; i < objects.size(); ++i) if (!gone[i]) order.push_back((int)i);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return rank(a) < rank(b); });
    for (auto& t : tilts) t.clear();
    for (int axis = 0; axis < (vertical ? 2 : 1); ++axis) for (int m = 0; m < 2; ++m) {
        struct Span { int object; float lo, hi; };
        std::vector<Span> spans;
        float lo = 1e9f, hi = -1e9f;
        for (int i : order) {
            if (moves[i] != m) continue;
            auto pick = [&](Pose const& p) { return axis ? p.y : p.x; };
            Span span{i, axis ? objects[i].y : objects[i].x, 0};
            span.hi = span.lo;
            for (size_t k = 0; k < tracks[i].keys.size(); ++k) {
                const float v = pick(tracks[i].keys[k].second);
                span.lo = k ? std::min(span.lo, v) : v; span.hi = k ? std::max(span.hi, v) : v;
            }
            for (auto const& e : effects[i]) {
                float down = 0, up = 0;
                for (auto const& [_, d] : e.track.keys) { down = std::min(down, pick(d)); up = std::max(up, pick(d)); }
                span.lo += down; span.hi += up;
            }
            const float reach = axis ? extent(turned(objects[i])) : extent(objects[i]);
            span.lo -= reach; span.hi += reach;
            lo = std::min(lo, span.lo); hi = std::max(hi, span.hi);
            spans.push_back(span);
            const float angle = objects[i].angle;
            if (objects[i].kind != Kind::Decoration && (objects[i].oriented || std::any_of(tracks[i].keys.begin(), tracks[i].keys.end(), [&](auto const& k) { return k.second.angle != angle; })
                || std::any_of(effects[i].begin(), effects[i].end(), [](auto const& e) { return std::any_of(e.track.keys.begin(), e.track.keys.end(), [](auto const& k) { return k.second.angle != 0; }); }))) tilts[axis].push_back({span.lo, span.hi});
        }
        Grid& grid = m ? moving[axis] : fixed[axis];
        grid.cells.clear();
        if (m) movers[axis].cells.clear();
        if (spans.empty()) continue;
        grid.origin = lo;
        grid.cells.resize((size_t)((hi - lo) / kCell) + 1);
        for (auto const& span : spans)
            for (int c = grid.cellOf(span.lo), first = c; c <= grid.cellOf(span.hi); ++c) grid.cells[c].push_back({span.object, first});
        if (!m) continue;
        Grid& wide = movers[axis];
        wide.origin = lo; wide.cells.assign(grid.cells.size(), {});
        for (auto const& span : spans)
            for (int c = wide.cellOf(span.lo - kReach), first = c; c <= wide.cellOf(span.hi + kReach); ++c) wide.cells[c].push_back({span.object, first});
    }
    // Blocks that form one continuous platform share a surface id, so jumping from the first or
    // the second block of a floor is the same type of play.
    for (bool side : {false, true}) {
        std::map<std::pair<int, int>, std::vector<int>> rows;
        auto view = [&](int i) { return side ? turned(objects[i]) : objects[i]; };
        auto id = [&](int i) -> int& { return side ? objects[i].surfaceSide : objects[i].surface; };
        for (int i = 0; i < (int)objects.size(); ++i) {
            id(i) = objects[i].uid;
            if (!isSolid(objects[i].kind) || moves[i] || gone[i]) continue;
            const Object o = view(i);
            rows[{(int)std::lround(o.y + o.h * .5f), (int)std::lround(o.y - o.h * .5f)}].push_back(i);
        }
        for (auto& [_, row] : rows) {
            std::sort(row.begin(), row.end(), [&](int a, int b) { return view(a).x < view(b).x; });
            for (size_t k = 1; k < row.size(); ++k) {
                const Object a = view(row[k - 1]), b = view(row[k]);
                if (b.x - b.w * .5f - (a.x + a.w * .5f) < 16.f) id(row[k]) = id(row[k - 1]);
            }
        }
    }
    byUid.clear();
    for (int i = 0; i < (int)objects.size(); ++i) byUid.push_back({objects[i].uid, i});
    std::sort(byUid.begin(), byUid.end());
    mirrored.clear();
    if (vertical) for (auto const& o : objects) mirrored.push_back(turned(o));
    for (int side = 0; side < (vertical ? 2 : 1); ++side) {
        Near& grid = touch[side]; grid = {};
        auto const& list = side ? mirrored : objects;
        float right = -1e9f, top = -1e9f; grid.left = grid.bottom = 1e9f;
        std::vector<Near::Item> all;
        for (int i : order) if (!moves[i]) {
            Object const& o = list[i];
            all.push_back({o.x, o.y, extent(o) + kReach, tall(o) + kReach + kRoom, i});
            grid.left = std::min(grid.left, o.x); right = std::max(right, o.x);
            grid.bottom = std::min(grid.bottom, o.y); top = std::max(top, o.y);
        }
        if (all.empty()) continue;
        grid.columns = (int)((right - grid.left) / Near::kWide) + 1;
        grid.rows = std::min((int)((top - grid.bottom) / Near::kHigh) + 1, 400); // the last row also covers what is above
        grid.start.assign((size_t)grid.columns * grid.rows + 1, 0);
        for (bool fill : {false, true}) { // count first, then fill
            for (auto const& i : all)
                for (int c = grid.column(i.x - i.w); c <= grid.column(i.x + i.w); ++c) for (int r = grid.row(i.y - i.h); r <= grid.row(i.y + i.h); ++r) {
                    int& at = grid.start[(size_t)c * grid.rows + r];
                    if (fill) grid.items[--at] = i; else ++at;
                }
            if (fill) break;
            int sum = 0;
            for (int& at : grid.start) at = sum += at;
            grid.items.resize(sum);
            std::reverse(all.begin(), all.end()); // filled from the back, so that the order stays
        }
    }
}

bool Simulator::press(State& s, bool& button, int tick) const {
    const uint8_t lock = world->lockAt(tick);
    if (button && (lock & 1) && (!s.dual || (lock & 2))) {
        if (lock & 4) return false;
        button = false;
    }
    if (button && !s.p1.button) {
        if (!rested(s.p1)) return false;
        s.p1.strain = (uint8_t)(s.p1.strain + clickCost);
        s.p1.wait = (uint8_t)(clickCost / 3);
    }
    if (world->clicksChange && button && !s.p1.button)
        for (int k = 0, n = s.acts.count; k < n; ++k)
            if (const int then = world->changes[s.acts.change[k]].onClick; then >= 0 && !s.acts.has(then)) s.acts.add(then, tick);
    if (s.p1.strain > 0) --s.p1.strain;
    if (s.p1.wait > 0) --s.p1.wait;
    return true;
}

void Simulator::step(State& s, bool button, int tick, StepInfo* out) const {
    StepInfo local; StepInfo& info = out ? *out : local;
    info = {};
    if (s.dead()) return;
    if (!press(s, button, tick)) { s.p1.dead = true; return; }
    if (!game || !s.shot || s.p1.half() <= 0) { s.p1.dead = true; lost = true; return; }
    game->step(s, button, tick, info);
}

int World::surfaceOf(int uid, bool sideways) const {
    const auto it = std::lower_bound(byUid.begin(), byUid.end(), std::pair{uid, 0});
    return it == byUid.end() || it->first != uid ? uid : sideways ? objects[it->second].surfaceSide : objects[it->second].surface;
}

int Simulator::forbidden(State const& s, int tick) const {
    int found = 0;
    if (world->restricted) for (int k = 0; k < (s.dual ? 2 : 1); ++k) {
        Player const& p = k ? s.p2 : s.p1;
        world->around(p.x, p.y, tick, s.acts, p.sideways, [&](Object const& o) {
            if (o.kind == Kind::Forbidden && (o.players & (k + 1)) && boxHit(p.x, p.y, p.half(), o, p.turn)) found = o.uid;
        });
    }
    return found;
}

} // namespace gdp
