#include "Sim.hpp"
#include <algorithm>
#include <cmath>
#include <map>

namespace gdp {

namespace {

constexpr float kDt = 60.f / kTps;       // step length in 1/60 s
constexpr float kDtY = kDt * 0.9f;       // vertical motion runs at 0.9 time
constexpr float kFlyGravity = 0.958199f;
constexpr float kCore = 4.5f, kWaveCore = 1.5f; // half of the box that dies inside a block, whatever the size

bool isFlying(Mode m) { return m == Mode::Ship || m == Mode::Ufo || m == Mode::Wave || m == Mode::Swing; }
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
bool isSolid(Kind k) { return k == Kind::Solid || k == Kind::Breakable; }
bool isHazard(Kind k) { return k == Kind::Hazard || k == Kind::AnimatedHazard; }

bool wasUsed(Player const& p, int uid) {
    return std::find(p.used.begin(), p.used.end(), uid) != p.used.end();
}
void markUsed(Player& p, int uid) {
    p.used[p.usedPos] = uid;
    p.usedPos = (p.usedPos + 1) % p.used.size();
}

bool boxHit(float px, float py, float half, Object const& o) {
    float dx = px - o.x, dy = py - o.y;
    if (o.radius > 0) {
        if (o.moved) return dx * dx + dy * dy <= (o.radius + half) * (o.radius + half);
        // The game tests the corners of the player's box and whether the middle of the saw is inside it.
        dx = std::fabs(dx); dy = std::fabs(dy);
        if (dx <= half && dy <= half) return true;
        return (dx - half) * (dx - half) + (dy - half) * (dy - half) <= o.radius * o.radius;
    }
    if (!o.oriented) return std::fabs(dx) <= half + o.w * .5f && std::fabs(dy) <= half + o.h * .5f;
    // Separating axes: ours, then the object's.
    float c = std::cos(o.angle), s = std::sin(o.angle), ac = std::fabs(c), as = std::fabs(s);
    if (std::fabs(dx) > half + (o.w * ac + o.h * as) * .5f) return false;
    if (std::fabs(dy) > half + (o.w * as + o.h * ac) * .5f) return false;
    float reach = half * (ac + as);
    return std::fabs(dx * c + dy * s) <= reach + o.w * .5f && std::fabs(-dx * s + dy * c) <= reach + o.h * .5f;
}

constexpr uint8_t kSettle = kTps / 10;

void flipGravity(Player& p, bool flipped) {
    if (p.flipped == flipped) return;
    p.flipped = flipped; p.settling = kSettle;
    p.vy *= 0.5;
    p.grounded = false;
    p.onSlope = false;
}

void launch(Player& p, double v) { // v is relative to the player's gravity
    p.vy = v * p.dir();
    p.rising = true;
    p.grounded = false;
    p.onSlope = false;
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
    o.angle = -o.angle;                       // of a box whose sides are swapped as well
    if (o.kind == Kind::Slope && o.slopeUp) o.slopeCeiling = !o.slopeCeiling;
    o.flipped = o.flippedSide;
    std::swap(o.surface, o.surfaceSide);
    std::swap(o.exitX, o.exitY);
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
    o.x = p.x; o.y = p.y; o.angle = p.angle;
    o.moved = true;
    return p.on != 0;
}

void World::build() {
    tracks.resize(objects.size()); effects.resize(objects.size());
    revisits = vertical || std::any_of(objects.begin(), objects.end(), [](Object const& o) {
        return o.reverse || o.kind == Kind::Reverse || o.kind == Kind::Teleport || o.kind == Kind::TeleportOrb; });
    // Recorded objects that never change are ordinary ones.
    std::vector<char> moves(objects.size(), 0), gone(objects.size(), 0);
    for (size_t i = 0; i < objects.size(); ++i) gone[i] = objects[i].kind == Kind::Decoration;
    for (size_t i = 0; i < objects.size(); ++i) {
        auto& keys = tracks[i].keys;
        moves[i] = !gone[i] && (keys.size() > 1 || !effects[i].empty());
        if (moves[i] || keys.empty()) continue;
        objects[i].x = keys[0].second.x; objects[i].y = keys[0].second.y; objects[i].angle = keys[0].second.angle;
        gone[i] |= !keys[0].second.on;
        keys.clear();
    }
    headBlocks.clear();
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
        }
        Grid& grid = m ? moving[axis] : fixed[axis];
        grid.cells.clear();
        if (spans.empty()) continue;
        grid.origin = lo;
        grid.cells.resize((size_t)((hi - lo) / kCell) + 1);
        for (auto const& span : spans)
            for (int c = grid.cellOf(span.lo), first = c; c <= grid.cellOf(span.hi); ++c) grid.cells[c].push_back({span.object, first});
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
}

void Simulator::corridor(Player& p, float portalY, bool noBounds, bool dual) {
    float height = dual && !isFlying(p.mode) ? 270.f : p.mode == Mode::Ball ? 240.f : p.mode == Mode::Spider ? 270.f : 300.f;
    bool bounded = (dual || isFlying(p.mode) || p.mode == Mode::Ball || p.mode == Mode::Spider) && !noBounds;
    const float ground = p.sideways ? -1e9f : kGroundY;
    if (!bounded) { p.floor = ground; p.ceil = 1e9f; return; }
    p.floor = std::max(ground, kGroundY + std::floor((portalY - kGroundY - height * .5f) / 30.f) * 30.f);
    p.ceil = p.floor + height;
}

void Simulator::step(State& s, bool button, int tick, StepInfo* out) const {
    StepInfo local; StepInfo& info = out ? *out : local;
    info = {};
    if (s.dead()) return;
    if (button && !s.p1.button) {
        if (!rested(s.p1)) { s.p1.dead = true; return; }
        s.p1.strain = (uint8_t)(s.p1.strain + clickCost);
        s.p1.wait = (uint8_t)(clickCost / 3);
    }
    if (s.p1.strain > 0) --s.p1.strain;
    if (s.p1.wait > 0) --s.p1.wait;
    bool two = s.dual;
    advance(s, s.p1, button, tick, info);
    collide(s, s.p1, tick, info);
    if (two && s.dual) { // the second player's events are implied by the first one's clicks
        StepInfo second;
        advance(s, s.p2, button, tick, second);
        collide(s, s.p2, tick, second);
        for (int i = 0; i < second.count; ++i) info.add(second.events[i].kind, -second.events[i].id - 1);
        info.transitions += second.transitions;
        if (s.p2.dead) info.killer = second.killer;
    }
}

void Simulator::turnAround(State& s, Player& p) {
    p.left = !p.left;
    p.onSlope = false;
    if (&p == &s.p1) s.turns += s.turns < 255;
}

void Simulator::rotate(State& s, Player& p, Object const& o) const {
    if (p.sideways != o.toSideways) {
        std::swap(p.x, p.y);
        p.sideways = o.toSideways;
        // Limits of the play area do not carry over; ground and portals set them again.
        p.floor = p.sideways ? -1e9f : kGroundY; p.ceil = 1e9f;
        p.anchor = p.y;
        if (&p == &s.p1) s.turns += s.turns < 255;
    } else if (p.left != o.toLeft && &p == &s.p1) s.turns += s.turns < 255;
    p.left = o.toLeft; p.flipped = o.toFlipped;
    p.vy = p.vy * o.keepVy + o.addVy;
    p.grounded = p.onSlope = p.dashing = p.rising = false;
}

void Simulator::advance(State& s, Player& p, bool button, int tick, StepInfo& info) const {
    if (p.settling > 0) --p.settling;
    if (button != p.button) {
        p.button = p.buffered = p.fresh = button;
        if (!button) {
            p.robotReleased = true;
            if (p.dashing) { p.dashing = false; p.vy = 0; }
        } else {
            // A click while touching an orb uses the orb first.
            Object hit; bool found = false;
            world->nearby(p.x, 60, tick, s.acts, p.sideways, [&](Object const& o) {
                if (o.kind == Kind::TriggerOrb) {
                    if (!s.acts.has(o.change) && boxHit(p.x, p.y, p.half(), o)) { s.acts.add(o.change, tick); info.add(EventKind::Trigger, o.uid); if (o.reverse) turnAround(s, p); }
                } else if (!found && isOrb(o.kind) && !wasUsed(p, o.uid) && boxHit(p.x, p.y, p.half(), o)) { hit = o; found = true; }
            });
            if (found) orb(s, p, hit, tick, info);
        }
    }
    const float dx = physics.xSpeed[p.speed] * kDt;
    if (p.dashing) {
        p.vy = 0;
        p.y += p.dash * dx * p.ahead();
    } else if (p.mode == Mode::Wave) {
        float d = (p.buffered ? 1.f : -1.f) * p.dir() * dx * (p.mini ? 2.f : 1.f);
        p.vy = d / kDtY;
        p.y += d;
    } else {
        jumpAndGravity(s, p, tick, info);
        p.y += (float)(p.vy * kDtY);
    }
    p.x += dx * p.ahead();
    if (isFlying(p.mode)) p.fresh = false; // flying modes cannot buffer a click into an orb
}

void Simulator::jumpAndGravity(State& s, Player& p, int tick, StepInfo& info) const {
    const double d = p.dir();
    double v = p.vy * d; // from here on, positive means away from the player's floor
    auto jumpScale = p.mini ? 0.8 : 1.0;
    if (isFlying(p.mode)) {
        const double size = p.mini ? 0.85 : 1.0, upCap = 8.0 / size, downCap = (p.mode == Mode::Swing ? 8.0 : 6.4) / size;
        if (v <= upCap && v >= -downCap) p.boosted = false;
        const bool falling = v < kFlyGravity * 2;
        const double g = kDtY * kFlyGravity;
        if (p.mode == Mode::Ship) {
            if (p.buffered && !p.boosted) v += g * (falling ? 0.5 : 0.4) / size;
            else v -= g * (falling ? 0.8 : 1.2) * 0.4 / size;
        } else if (p.mode == Mode::Ufo) {
            if (p.fresh) { v = std::max(v, (p.mini ? 8.0 : 7.0) * size); p.fresh = false; p.grounded = false; }
            else v -= g * (falling ? 0.8 : 1.2) * 0.5 / size;
        } else {
            if (p.fresh) {
                p.fresh = false;
                p.flipped = !p.flipped;
                p.vy = p.vy * 0.8;
                info.add(EventKind::None, 0);
                info.count--;
                v = p.vy * p.dir();
            }
            v -= g * (p.mini ? 0.6 : 0.4);
        }
        if (!p.boosted) v = std::clamp(v, -downCap, upCap);
        p.vy = v * p.dir();
        return;
    }

    const bool wants = p.buffered && (p.fresh || (p.mode != Mode::Robot && !p.noHold));
    if (wants && p.grounded) {
        if (p.mode == Mode::Spider) {
            info.add(EventKind::SpiderJump, p.surface);
            spider(s, p, tick);
            p.buffered = p.fresh = false;
            return;
        }
        double jump = physics.jump[p.speed] * (p.mode == Mode::Robot ? 0.5 : 1.0) * jumpScale;
        if (p.onSlope && p.slopeVy > 0) jump = std::min(jump + 0.25 * p.slopeVy, jump * 1.4);
        info.add(p.mode == Mode::Ball ? EventKind::Flip : EventKind::Jump, p.surface);
        launch(p, jump);
        p.fresh = false;
        p.robotTime = 0; p.robotReleased = false;
        if (p.mode == Mode::Ball) { flipGravity(p, !p.flipped); p.vy *= 0.6; p.buffered = false; p.rising = false; }
        return;
    }
    const double scale = p.mode == Mode::Ball || p.mode == Mode::Spider ? 0.6 : p.mode == Mode::Robot ? 0.9 : 1.0;
    const double base = p.mode == Mode::Ball || p.mode == Mode::Spider ? kFlyGravity : physics.gravity[p.speed];
    const double pull = kDtY * base * scale;
    bool thrust = p.mode == Mode::Robot && p.rising && p.buffered && !p.robotReleased && p.robotTime < 1.5f;
    if (thrust) p.robotTime += kDtY * 0.1f; else v -= pull;
    if (v < base * 2) p.rising = false;
    if (!p.rising) {
        if (v < 0) p.grounded = false;
        v = std::max(v, -15.0);
        v = std::round(v * 1000.0) / 1000.0;
    }
    p.vy = v * d;
}

void Simulator::spider(State& s, Player& p, int tick) const {
    // Teleports to the nearest surface on the other side.
    float up = p.dir(), half = p.half();
    float target = p.flipped ? p.floor : p.ceil;
    int surface = 0;
    const float reach = half + (p.mode == Mode::Spider ? 1.f : 0.f); // the game looks a little wider than the player
    world->nearby(p.x, reach, tick, s.acts, p.sideways, [&](Object const& o) {
        if (!isSolid(o.kind) || std::fabs(o.x - p.x) >= reach + o.w * .5f) return;
        float face = o.y - up * o.h * .5f;
        if ((face - p.y) * up < half * .5f) return;
        if ((face - target) * up < 0) { target = face; surface = o.surface; }
    });
    if (std::fabs(target) > 1e8f) target = p.y + up * 2000;
    p.y = target - up * half;
    p.flipped = !p.flipped;
    p.vy = 0;
    p.grounded = true; p.onSlope = false;
    p.surface = surface;
}

void Simulator::orb(State& s, Player& p, Object const& o, int tick, StepInfo& info) const {
    markUsed(p, o.uid);
    info.add(EventKind::Orb, o.uid);
    p.fresh = false;
    if (o.reverse) turnAround(s, p);
    const double size = p.mini ? 0.8 : 1.0;
    double jump = physics.jump[p.speed];
    switch (o.kind) {
        case Kind::DashOrb: case Kind::GravityDashOrb:
            if (o.kind == Kind::GravityDashOrb) flipGravity(p, !p.flipped);
            p.dashing = true; p.grounded = false; p.rising = false; p.vy = 0;
            p.dash = std::tan(std::clamp(o.dashAngle, -1.2217f, 1.2217f));
            return;
        case Kind::BlackOrb: {
            double v = isFlying(p.mode) ? (p.mode == Mode::Ufo ? 11.2 : 14.0) : p.mode == Mode::Spider ? 16.5 : 15.0;
            p.vy = -v * p.dir();
            p.boosted = true; p.grounded = false; p.rising = false;
            if (p.mode == Mode::Ball || p.mode == Mode::Swing) p.buffered = false;
            return;
        }
        case Kind::TeleportOrb:
            if (o.hasExit) { p.x = o.exitX; p.y = o.exitY; p.grounded = false; }
            return;
        case Kind::SpiderOrb:
            if (o.flipped != p.flipped) flipGravity(p, !p.flipped);
            spider(s, p, tick);
            return;
        case Kind::GravityOrb: jump *= 0.8; break;
        case Kind::GreenOrb: if (p.mode == Mode::Ship) jump *= 0.7; break;
        case Kind::PinkOrb:
            jump *= p.mode == Mode::Ship ? 0.37 : p.mode == Mode::Ufo ? 0.42 : p.mode == Mode::Ball ? 0.77 : 0.72; break;
        case Kind::RedOrb:
            jump *= p.mode == Mode::Ship ? (p.mini ? 1.4 : 1.0) : p.mode == Mode::Ufo ? (p.mini ? 1.36 : 1.02)
                  : p.mode == Mode::Ball || p.mode == Mode::Spider ? 1.34 : p.mode == Mode::Robot ? 1.28 : 1.38;
            p.boosted = true; break;
        default: if (p.mode == Mode::Robot) jump *= 0.9; break;
    }
    if (o.kind == Kind::GreenOrb) flipGravity(p, !p.flipped);
    launch(p, jump * size);
    if (p.mode == Mode::Ball || p.mode == Mode::Spider) { p.vy *= 0.7; p.buffered = false; }
    else if (p.mode == Mode::Swing) { p.vy *= 0.6; p.buffered = false; }
    p.robotReleased = true;
    if (o.kind == Kind::GravityOrb) flipGravity(p, !p.flipped);
}

void Simulator::pad(State& s, Player& p, Object const& o, int tick, StepInfo& info) const {
    markUsed(p, o.uid);
    info.add(EventKind::Pad, o.uid);
    p.dashing = false;
    p.robotReleased = true;
    if (o.kind == Kind::SpiderPad) {
        if (o.flipped != p.flipped) flipGravity(p, !p.flipped);
        spider(s, p, tick);
        return;
    }
    if (o.kind == Kind::GravityPad && o.flipped != p.flipped) return; // already pulled that way
    if (o.reverse) turnAround(s, p);
    double v = o.kind == Kind::PinkPad ? 10.4 : o.kind == Kind::RedPad ? 20.0 : o.kind == Kind::GravityPad ? 12.8 : 16.0;
    if (p.mini) v *= 0.8;
    if (p.mode == Mode::Ball || p.mode == Mode::Spider || p.mode == Mode::Swing) v *= 0.6;
    launch(p, v);
    p.boosted = o.kind == Kind::RedPad;
    if (o.kind == Kind::GravityPad) flipGravity(p, !p.flipped);
}

void Simulator::portal(State& s, Player& p, Object const& o, StepInfo& info) const {
    auto change = [&](Mode m) {
        if (p.mode != m) {
            bool gentle = p.mode == Mode::Wave || (isFlying(p.mode) && m == Mode::Ship);
            p.vy *= gentle ? 0.25 : 0.5;
            p.mode = m; p.settling = kSettle;
            p.boosted = p.rising = p.dashing = p.grounded = p.onSlope = false;
            p.robotReleased = true;
            p.fresh = p.button;
            p.buffered = p.button;
            info.transitions++;
        }
        corridor(p, o.y, o.noBounds, s.dual);
    };
    markUsed(p, o.uid);
    if (o.reverse && o.kind != Kind::Reverse) turnAround(s, p);
    switch (o.kind) {
        case Kind::Reverse: turnAround(s, p); info.transitions++; break;
        case Kind::Rotate:
            rotate(s, p, o); info.transitions++;
            if (s.dual) { // both players turn; the second keeps its own gravity
                Player& other = &p == &s.p1 ? s.p2 : s.p1;
                if (!wasUsed(other, o.uid)) { markUsed(other, o.uid); rotate(s, other, o); other.flipped = !p.flipped; }
            }
            break;
        case Kind::Cube: change(Mode::Cube); break;
        case Kind::Ship: change(Mode::Ship); break;
        case Kind::Ball: change(Mode::Ball); break;
        case Kind::Ufo: change(Mode::Ufo); break;
        case Kind::Wave: change(Mode::Wave); break;
        case Kind::Robot: change(Mode::Robot); break;
        case Kind::Spider: change(Mode::Spider); break;
        case Kind::Swing: change(Mode::Swing); break;
        case Kind::GravityUp: if (!p.flipped) { flipGravity(p, true); info.transitions++; } break;
        case Kind::GravityDown: if (p.flipped) { flipGravity(p, false); info.transitions++; } break;
        case Kind::GravityToggle: flipGravity(p, !p.flipped); info.transitions++; break;
        case Kind::SizeMini: if (!p.mini) { p.mini = true; info.transitions++; } break;
        case Kind::SizeNormal: if (p.mini) { p.mini = false; info.transitions++; } break;
        case Kind::Speed:
            if (p.speed != o.speed) info.transitions++;
            s.p1.speed = s.p2.speed = (uint8_t)o.speed; break;
        case Kind::Teleport:
            if (o.hasExit) { p.x = o.exitX; p.y = o.exitY; p.grounded = false; info.add(EventKind::Teleport, o.uid); }
            break;
        case Kind::Dual:
            if (!s.dual) {
                s.dual = true; info.transitions++;
                corridor(p, o.y, o.noBounds, true);
                Player other = p; // the caller may be either player, but only p1 exists before this
                other.flipped = !p.flipped; other.vy = -p.vy; other.grounded = false;
                s.p2 = other;
            }
            break;
        case Kind::Solo:
            if (s.dual) {
                s.dual = false; info.transitions++;
                Player keep = p;
                keep.strain = s.p1.strain; keep.wait = s.p1.wait;
                s.p1 = keep;
                corridor(s.p1, o.y, o.noBounds, false);
            }
            break;
        default: break;
    }
}

void Simulator::collide(State& s, Player& p, int tick, StepInfo& info) const {
    unsigned close = 0;                                  // used objects that are still around
    const bool wasGrounded = p.grounded, wasOnSlope = p.onSlope;
    const float half = p.half();
    const int ridden = p.slope; const float riddenSide = p.slopeSide;
    p.onSlope = p.noHold = false;
    bool slides = false, headSafe = false, headFlips = false;

    auto kill = [&](Object const& o) { p.dead = true; info.killer = o.uid; };
    auto land = [&](float y, int surface) {
        p.y = y; p.vy = 0; p.grounded = true; p.rising = false; p.boosted = false; p.surface = surface;
    };
    // Limits of the play area.
    auto limits = [&] {
        const float half = p.mode == Mode::Wave ? (p.mini ? 6.f : 10.f) : p.half();
        if (p.y - half <= p.floor) {
            if (!p.flipped) { if (p.vy <= 0 || p.mode == Mode::Wave) land(p.floor + half, 0); else p.y = p.floor + half; }
            else if (p.ceil < 1e8f) { p.y = p.floor + half; if (p.vy < 0) p.vy = 0; if (!isFlying(p.mode)) land(p.y, 0); }
            else p.dead = true;
        }
        if (p.y + half >= p.ceil) {
            if (p.flipped) { if (p.vy >= 0 || p.mode == Mode::Wave) land(p.ceil - half, 0); else p.y = p.ceil - half; }
            else { p.y = p.ceil - half; if (p.vy > 0) p.vy = 0; }
        }
        if (p.sideways ? std::fabs(p.y - p.anchor) > 1500.f : p.y > 3200.f) p.dead = true;
    };
    limits();

    auto solid = [&](Object const& o) {
        if (!boxHit(p.x, p.y, half, o)) return;
        if (p.mode == Mode::Wave && !slides) { if (!o.oneWay && boxHit(p.x, p.y, kWaveCore, o)) kill(o); return; }
        const float d = p.dir(), snap = isFlying(p.mode) ? 6.f : 10.f;
        const float top = o.y * d + o.h * .5f, bottom = o.y * d - o.h * .5f, y = p.y * d;
        if (y - half >= top - snap && p.vy * d <= 0.01) { land((top + half) * d, o.surface); return; }
        if (o.oneWay) return;
        if ((isFlying(p.mode) || p.mode == Mode::Ball || headSafe) && y + half <= bottom + snap && p.vy * d >= 0) {
            p.y = (bottom - half) * d; p.vy = 0;
            if (headFlips) { flipGravity(p, !p.flipped); land(p.y, o.surface); info.transitions++; }
            return;
        }
        if (boxHit(p.x, p.y, p.mode == Mode::Spider ? 4.05f : kCore, o)) kill(o);
    };

    if (!world->headBlocks.empty()) world->headsNear(p.x, half, [&](Object const& o) {
        if (!p.sideways && boxHit(p.x, p.y, half, o)) { headSafe = true; headFlips |= o.kind == Kind::FlipBlock; }
    });
    Object touched[8]; int touchedCount = 0;
    Object threats[16]; int threatCount = 0;
    world->nearby(p.x, half + 2, tick, s.acts, p.sideways, [&](Object const& o) {
        if (p.dead) return;
        if (o.kind >= Kind::Force) {
            if (!boxHit(p.x, p.y, half, o)) return;
            switch (o.kind) {
                case Kind::Forbidden: if (o.players & (&p == &s.p1 ? 1 : 2)) kill(o); break;
                case Kind::SlideBlock: slides = true; break;
                case Kind::NoHoldBlock: p.noHold = true; break;
                case Kind::StopDashBlock: if (p.dashing) { p.dashing = false; p.vy = 0; p.buffered = false; } break;
                case Kind::HeadBlock: headSafe = true; break;
                case Kind::FlipBlock: headSafe = headFlips = true; break;
                default: { // force block: pushes a little at every step
                    double k = p.mode == Mode::Ship ? .47 : p.mode == Mode::Ufo ? .58 : p.mode == Mode::Swing ? .4
                             : p.mode == Mode::Ball || p.mode == Mode::Spider ? .6 : p.mode == Mode::Robot ? .9 : 1.0;
                    if (p.mini && (p.mode == Mode::Ship || p.mode == Mode::Ufo)) k *= 1.25;
                    if (p.mini && p.mode == Mode::Swing) k = .615;
                    p.vy += o.forceY * kDtY * k;
                    p.boosted = true;
                    if (o.forceY * p.dir() > 0) p.grounded = false;
                }
            }
            return;
        }
        if (o.kind == Kind::Slope) {
            if (std::fabs(o.x - p.x) > o.w * .5f + half || std::fabs(o.y - p.y) > o.h * .5f + half) return;
            const float grade = (o.slopeUp ? 1.f : -1.f) * o.h / o.w, uphill = grade * p.ahead(), inv = std::sqrt(1 + grade * grade);
            const float side = o.slopeCeiling ? -1.f : 1.f;       // which way is out of the slope
            const float low = o.y - o.h * .5f, high = o.y + o.h * .5f, line = o.y + grade * (p.x - o.x);
            if (o.slopeHazard || p.mode == Mode::Wave) {
                if ((p.y - (o.y + grade * (std::clamp(p.x, o.x - o.w * .5f, o.x + o.w * .5f) - o.x))) * side > half * inv + 1.f && !o.slopeHazard) return;
                // Deadly up to a line parallel to the surface, but no higher than the slope's own box.
                const float y = p.y * side, edge = o.y * side + o.h * .5f, inner = p.mode == Mode::Wave ? kWaveCore : kCore;
                const float reach = line * side + half * inv;
                if (y < std::min(reach, edge) && y > edge - o.h - inner) kill(o);
                return;
            }
            // Coming from its upright side, the slope is a wall until the player's centre is past it.
            const float wall = o.x - o.w * .5f * p.ahead();
            if ((uphill > 0) == o.slopeCeiling && (p.x - wall) * p.ahead() < 0) {
                Object strip = o; strip.kind = Kind::Solid; strip.x = wall + p.ahead() * .5f; strip.w = 1; strip.surface = o.uid;
                solid(strip);
                return;
            }
            const bool same = wasOnSlope && ridden == o.uid;
            if (!wasOnSlope && (p.y + half < low + 1 || p.y - half > high - 1)) return;
            // Changing from a floor to a ceiling or back, the game gives way by this much.
            const float slack = wasOnSlope && !same && riddenSide != side ? (p.mini ? 12.f : 20.f) : 0.f;
            const float seat = o.slopeCeiling ? std::min(std::max(line - half * inv + slack, low - half + slack), high)
                                              : std::max(std::min(line + half * inv - slack, high + half - slack), low);
            const float gap = (p.y - seat) * side;                // < 0: inside
            const double along = uphill * physics.xSpeed[p.speed] / 0.9; // vy that follows the surface
            if (side == p.dir()) {
                if (gap > 1.f || ((p.vy - along) * side > 0.01 && !wasOnSlope)) return; // not there or moving away
                p.y = seat; p.vy = along; p.grounded = true; p.rising = false; p.surface = o.uid; p.onSlope = true;
                p.slopeVy = (float)(along * p.dir()); p.slope = o.uid; p.slopeSide = (int8_t)side;
                return;
            }
            // Under it. Cubes, robots and spiders are crushed, except right after a change of mode or gravity.
            if (gap >= 0) return;
            const float d = p.dir();
            const bool cube = !isFlying(p.mode) && p.mode != Mode::Ball;
            if (cube && !p.settling && !headSafe) { if (gap < -2.f) kill(o); else p.grounded = false; return; }
            p.y = seat; p.vy = std::min(p.vy * d, cube ? -2. : 0.) * d;
            if (isFlying(p.mode) && !p.button && along * d < 0) p.vy = std::min(p.vy * d, -2.) * d;
            return;
        }
        if (isSolid(o.kind)) { solid(o); return; }
        if (isHazard(o.kind)) { if (threatCount < 16) threats[threatCount++] = o; return; }
        if (o.kind == Kind::TouchTrigger || o.kind == Kind::TriggerOrb) {
            // What a trigger does is seen from the next step on.
            if (s.acts.has(o.change) || (o.kind == Kind::TriggerOrb && !(p.fresh && p.buffered)) || !boxHit(p.x, p.y, half, o)) return;
            s.acts.add(o.change, tick + 1);
            info.add(EventKind::Trigger, o.uid);
            if (o.reverse) turnAround(s, p);
            return;
        }
        for (size_t i = 0; i < p.used.size(); ++i) if (p.used[i] == o.uid) { close |= 1u << i; return; }
        if (boxHit(p.x, p.y, half, o) && touchedCount < 8) touched[touchedCount++] = o;
    });
    // Objects left behind are forgotten: plays that only differ in them are the same from here on.
    if (!world->revisits) for (size_t i = 0; i < p.used.size(); ++i) if (!(close >> i & 1)) p.used[i] = 0;
    // Running off the end of an upward slope launches the player.
    if (wasOnSlope && !p.onSlope && !p.grounded && p.slopeVy > 0 && p.vy * p.dir() <= p.slopeVy) p.vy = p.slopeVy * p.dir();
    if (wasGrounded && !p.grounded) p.slopeVy = 0;

    for (int i = 0; i < threatCount && !p.dead; ++i)
        if (boxHit(p.x, p.y, half, threats[i])) kill(threats[i]);
    for (int i = 0; i < touchedCount && !p.dead; ++i) {
        Object const& o = touched[i];
        if (isOrb(o.kind)) { if (p.fresh && p.buffered && !p.dashing) orb(s, p, o, tick, info); }
        else if (isPad(o.kind)) pad(s, p, o, tick, info);
        else portal(s, p, o, info);
    }
}

} // namespace gdp
