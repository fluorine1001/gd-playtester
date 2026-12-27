#include "Prove.hpp"
#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace gdp {

namespace {

constexpr float kDtY = 60.f / kTps * 0.9f; // as in the simulator
constexpr int kLayer = 4;                  // steps an input is held at least while looking for a way back
constexpr int kOwn = 2'000'000'000;        // unique ids from here on are places where players have died

bool sameKind(Player const& a, Player const& b) {
    return a.mode == b.mode && a.flipped == b.flipped && a.mini == b.mini && a.speed == b.speed && a.left == b.left && a.sideways == b.sideways;
}

PathPoint pointOf(State const& s, int transitions) {
    return {s.p1.worldX(), s.p1.worldY(), s.p2.worldX(), s.p2.worldY(), s.p1.mode, s.dual, s.p1.button, s.p1.mini, s.p1.flipped, s.p1.speed, transitions};
}

} // namespace

Prover::Prover(World world, Physics const& physics, Section const& section, int clickCost, std::vector<Group> const& plays, Options const& options)
    : m_world(std::move(world)), m_sim(m_world), m_free(m_world), m_section(section), m_options(options), m_plays(plays), m_results(plays.size()) {
    m_sim.physics = m_free.physics = physics;
    m_sim.clickCost = clickCost; m_free.clickCost = 0;
}

void Prover::plan(int from, State const& s) {
    m_planned.resize(from + 1); m_planned[from] = s;
    for (int t = from; t < (int)m_plan.size(); ++t) {
        State n = m_planned.back();
        m_free.step(n, m_plan[t], m_section.startTick + t);
        if (n.dead()) return;
        m_planned.push_back(n);
    }
}

void Prover::load(int play) {
    Group const& g = m_plays[play];
    m_end = g.steps;
    m_plan.clear();
    for (size_t t = 1; t < g.path.size(); ++t) m_plan.push_back(g.path[t].button);
    if (m_options.asTheyAre) return;
    plan(0, m_section.start);
    // Where others have died in the meantime, this one does not have to try.
    for (int k = 0; k < 6 && (int)m_planned.size() <= m_end; ++k) {
        const int dead = (int)m_planned.size() - 1;
        // The path of the search shows where the play is meant to go on.
        const State last = m_planned.back();
        for (int t = dead + 1; t < (int)g.path.size(); ++t) {
            State s = last; auto const& p = g.path[t]; auto const& before = g.path[t - 1];
            auto put = [&](Player& to, float x, float y, float dy) {
                to.x = to.sideways ? y : x; to.y = to.sideways ? x : y; to.vy = dy / kDtY;
                to.mode = p.mode; to.mini = p.mini; to.speed = p.speed; to.button = to.buffered = p.button; to.grounded = std::fabs(dy) < 1e-4f;
            };
            put(s.p1, p.x, p.y, s.p1.sideways ? p.x - before.x : p.y - before.y);
            s.p1.flipped = p.flipped;
            s.dual = p.dual;
            if (p.dual) put(s.p2, p.x2, p.y2, s.p2.sideways ? p.x2 - before.x2 : p.y2 - before.y2);
            m_planned.push_back(s);
        }
        m_flown.assign(m_planned.begin(), m_planned.begin() + dead + 1);
        if (!escape(dead)) break;
    }
    m_flown.clear();
}

int Prover::next() {
    while (m_now < 0 || !m_waits) {
        if (m_now + 1 >= (int)m_plays.size()) return -1;
        m_new = false; m_waits = true;
        load(++m_now);
    }
    return m_now;
}

bool Prover::like(State const& a, State const& b) const {
    if (a.dual != b.dual || a.turns != b.turns || a.acts.count != b.acts.count) return false;
    auto one = [](Player const& p, Player const& q) {
        if (!sameKind(p, q) || p.button != q.button || p.dashing != q.dashing) return false;
        if (std::fabs(p.x - q.x) > 2 || p.grounded != q.grounded) return false;
        return std::fabs(p.y - q.y) < (p.grounded ? 0.6f : 2.f) && std::fabs(p.vy - q.vy) < 0.6;
    };
    return one(a.p1, b.p1) && (!a.dual || one(a.p2, b.p2));
}

bool Prover::works(State s, int tick, int steps) const {
    for (int t = tick, end = std::min((int)m_plan.size(), tick + steps); t < end; ++t) {
        m_free.step(s, m_plan[t], m_section.startTick + t);
        if (s.dead()) return false;
    }
    return true;
}

// Looks at all inputs from `from` on, cheapest first, until one is back on the plan at or after step `after`.
bool Prover::lead(State const& from, int tick, int after, int until) {
    struct Node { State s; int parent; char button; float cost; };
    std::vector<std::vector<Node>> layers{{{from, -1, 0, 0}}};
    until = std::min(until, (int)m_plan.size());
    const int known = (int)m_planned.size();
    for (int t = tick; t < until;) {
        const int length = std::min(kLayer, until - t);
        std::vector<Node> next;
        std::unordered_map<uint64_t, int> seen;
        auto const& now = layers.back();
        for (int i = 0; i < (int)now.size(); ++i) for (char b : {0, 1}) {
            Node n{now[i].s, i, b, now[i].cost};
            n.cost += 3.f * (bool(b) != now[i].s.p1.button);
            if (b && !now[i].s.p1.button && !m_sim.rested(now[i].s.p1)) continue;
            for (int k = 0; k < length && !n.s.dead(); ++k) m_sim.step(n.s, b, m_section.startTick + t + k);
            if (n.s.dead()) continue;
            // Orbs, portals and triggers have to stay the same, and the way close to the planned one.
            const int at = t + length;
            if (at < known) {
                State const& plan = m_planned[at];
                n.cost += std::min(200.f, std::fabs(n.s.p1.y - plan.p1.y) + (n.s.dual && plan.dual ? std::fabs(n.s.p2.y - plan.p2.y) : 0.f)) * 0.01f;
            }
            auto key = [](Player const& p) {
                uint64_t k = (uint64_t)(int64_t)std::floor(p.y) & 0xffff;
                k = k << 9 | ((uint64_t)(int64_t)std::floor(p.vy * 2.5) & 0x1ff);
                return k << 7 | (uint64_t)p.mode << 4 | (uint64_t)p.flipped << 3 | (uint64_t)p.grounded << 2 | (uint64_t)p.button << 1 | (uint64_t)p.fresh;
            };
            uint64_t k = key(n.s.p1);
            if (n.s.dual) k ^= key(n.s.p2) * 0x9E3779B97F4A7C15ull;
            k ^= (uint64_t)n.s.acts.count << 60;
            auto [it, first] = seen.try_emplace(k, (int)next.size());
            if (first) next.push_back(std::move(n));
            else if (n.cost < next[it->second].cost) next[it->second] = std::move(n);
        }
        if (next.empty()) return false;
        std::sort(next.begin(), next.end(), [](Node const& a, Node const& b) { return a.cost < b.cost; });
        if ((int)next.size() > m_options.width) next.resize(m_options.width);
        t += length;
        layers.push_back(std::move(next));
        if (t < after || t >= known) { if (t >= known && t < (int)m_plan.size()) return false; if (t < after) continue; }
        int tried = 0;
        for (auto const& n : layers.back()) {
            if (t < known && !like(n.s, m_planned[t])) continue;
            if (!works(n.s, t, m_options.ahead)) { if (++tried == 6) break; continue; }
            int node = (int)(&n - layers.back().data());
            for (int l = (int)layers.size() - 1, end = t; l > 0; --l) {
                const int start = tick + (l - 1) * kLayer;
                std::fill(m_plan.begin() + start, m_plan.begin() + end, layers[l][node].button);
                node = layers[l][node].parent; end = start;
            }
            // The planned states follow the new inputs; behind the point where both meet the old ones are still good.
            State s = from;
            for (int u = tick; u < t; ++u) { m_planned[u] = s; m_free.step(s, m_plan[u], m_section.startTick + u); }
            m_new = true;
            return true;
        }
    }
    return false;
}

// Takes over the player as the game shows it. What cannot be seen, such as orbs already used, stays as simulated.
void Prover::follow(State& model, State const& seen) const {
    auto one = [&](Player& p, Player const& q) {
        const float dy = std::fabs(p.y - q.y);
        const bool same = sameKind(p, q);
        if (dy <= m_options.noticed && std::fabs(p.x - q.x) <= 0.5f && same) return;
        const Player was = p;
        p.x = q.x; p.y = q.y; p.vy = q.vy;
        p.mode = q.mode; p.flipped = q.flipped; p.mini = q.mini; p.speed = q.speed; p.left = q.left; p.sideways = q.sideways;
        p.grounded = q.grounded; p.rising = q.rising;
        if (p.mode != was.mode) { p.floor = q.floor; p.ceil = q.ceil; p.dashing = false; }
        p.dead = false;
    };
    if (model.dual != seen.dual) { model.dual = seen.dual; if (seen.dual) { const bool held = model.p1.button; model.p2 = seen.p2; model.p2.button = model.p2.buffered = held; } }
    one(model.p1, seen.p1);
    if (model.dual) one(model.p2, seen.p2);
}

bool Prover::button(int tick, State const& seen, uint8_t locks) {
    if (m_options.asTheyAre) {
        auto& r = m_results[m_now];
        if (!tick) { m_flown.clear(); ++r.flights; r.flown = true; }
        m_flown.push_back(seen);
        if (tick < (int)m_plays[m_now].path.size()) {
            auto const& p = m_plays[m_now].path[tick];
            r.drift = std::max({r.drift, std::fabs(p.x - seen.p1.worldX()), std::fabs(p.y - seen.p1.worldY())});
        }
        return tick < (int)m_plan.size() && m_plan[tick];
    }
    State model;
    const int now = m_section.startTick + tick;
    const bool other = (m_world.lockAt(now) & 3) != locks;
    if (other) {
        if ((int)m_world.locks.size() <= now) m_world.locks.resize(now + 1);
        m_world.locks[now] = locks; m_world.spreadLocks();
    }
    if (!tick) { m_flown.clear(); m_apart = m_stale = false; m_seenAt = 1e9f; m_pause = 0; model = m_section.start; ++m_results[m_now].flights; m_results[m_now].flown = true; }
    else {
        model = m_flown.back();
        m_free.step(model, m_plan[tick - 1], m_section.startTick + tick - 1);
        if (model.dead()) { // the game is kinder
            State kept = m_flown.back();
            kept.p1.button = kept.p2.button = m_plan[tick - 1];
            kept.p1.buffered = kept.p1.button; kept.p2.buffered = kept.p2.button;
            model = kept; m_apart = true;
        }
    }
    const State guess = model;
    // Now and then the game shows the player where it was a step ago, and in the right place again a step later.
    m_stale = !m_stale && seen.p1.x == m_seenAt && model.p1.x != m_seenAt;
    m_seenAt = seen.p1.x;
    if (!m_stale) follow(model, seen);
    m_apart |= other;
    m_apart |= model.p1.y != guess.p1.y || model.p1.x != guess.p1.x || model.p2.y != guess.p2.y || !sameKind(model.p1, guess.p1) || model.dual != guess.dual;
    m_flown.resize(tick); m_flown.push_back(model);
    if (tick < (int)m_plays[m_now].path.size()) {
        auto const& p = m_plays[m_now].path[tick];
        m_results[m_now].drift = std::max({m_results[m_now].drift, std::fabs(p.x - model.p1.worldX()), std::fabs(p.y - model.p1.worldY())});
    }
    const bool changed = tick < (int)m_planned.size() && (!sameKind(model.p1, m_planned[tick].p1) || model.dual != m_planned[tick].dual);
    if (m_apart && tick < m_end && (changed || tick >= m_pause) && (changed || tick % kLayer == 0)) {
        // Where the inputs as they are still lead to a good end, nothing has to change.
        auto close = [](Player const& a, Player const& b) { return std::fabs(a.y - b.y) < 8; };
        const bool beside = !changed && tick < (int)m_planned.size() && close(model.p1, m_planned[tick].p1) && (!model.dual || close(model.p2, m_planned[tick].p2));
        if ((beside && works(model, tick, m_options.ahead)) || lead(model, tick, tick + kLayer, tick + m_options.ahead) || works(model, tick, m_options.ahead)) m_apart = false;
        else m_pause = tick + kTps / 10; // no way back from here; soon there may be one
    }
    return tick < (int)m_plan.size() && m_plan[tick];
}

void Prover::addPoint(Player const& p, uint8_t players, float reach) {
    Object o; o.uid = kOwn + m_points++; o.kind = Kind::Forbidden; o.players = players;
    o.x = p.worldX(); o.y = p.worldY();
    o.w = o.h = 2 * (reach - p.half()); // the box of the player is as large as it is: only its middle must not come here
    m_world.objects.push_back(o);
    m_world.build();
}

bool Prover::escape(int tick) {
    for (int back : {16, 32, 64, 120, 200, 320, 480, 720}) {
        const int from = std::max(0, (tick - back) / kLayer * kLayer);
        if (from >= (int)m_flown.size()) continue;
        if (lead(m_flown[from], from, tick + kLayer, tick + m_options.ahead)) return true;
        if (!from) break;
    }
    return false;
}

void Prover::died(State const& seen, Object const* killer) {
    auto& r = m_results[m_now];
    r.diedAt = (int)m_flown.size();
    if (m_flown.empty() || m_options.asTheyAre) { m_waits = false; return; }
    const State last = m_flown.back();
    // Does the simulation know that this kills?
    State s = last; StepInfo info;
    const int fatal = (int)m_flown.size() - 1;
    m_free.step(s, fatal < (int)m_plan.size() && m_plan[fatal], m_section.startTick + fatal, &info);
    if (!s.dead()) {
        bool shown = false;
        if (killer && (killer->kind == Kind::Hazard || killer->kind == Kind::AnimatedHazard)) {
            auto it = std::find_if(m_world.objects.begin(), m_world.objects.end(), [&](Object const& o) { return o.uid == killer->uid; });
            Object at;
            const bool there = it != m_world.objects.end() && it->kind == killer->kind && (at = *it, m_world.place((int)(it - m_world.objects.begin()), m_section.startTick + fatal, last.acts, at));
            if (!there || std::fabs(at.x - killer->x) > 1 || std::fabs(at.y - killer->y) > 1 || std::fabs(at.w - killer->w) > 1 || std::fabs(at.h - killer->h) > 1) {
                Object o = *killer; o.uid = kOwn + m_points++; o.kind = Kind::Hazard;
                m_world.objects.push_back(o); m_world.build();
                shown = true;
            }
        }
        // Where the picture of the level is right but the player died all the same, its middle must not come here again.
        if (!shown) {
            const bool second = last.dual && std::hypot(seen.p2.x - s.p2.x, seen.p2.y - s.p2.y) > std::hypot(seen.p1.x - s.p1.x, seen.p1.y - s.p1.y);
            const float reach = 2.f + std::min(r.flights, 6);
            if (last.dual) { if (!second || !killer) addPoint(s.p1, 1, reach); if (second || !killer) addPoint(s.p2, 2, reach); }
            else addPoint(s.p1, 3, reach);
        }
    }
    if (r.flights >= m_options.tries || !escape(fatal + 1)) m_waits = false; // given up
}

void Prover::passed() {
    auto& r = m_results[m_now];
    r.passed = true; r.changed = m_new;
    Group& g = m_plays[m_now];
    if (m_new && !m_flown.empty()) settle(g);
    m_waits = false;
}

void Prover::settle(Group& g) {
    const std::vector<InputTiming> old = std::move(g.inputs);
    const std::vector<PathPoint> before = std::move(g.path);
    g.inputs.clear(); g.path.clear(); g.events.clear(); g.eventTicks.clear(); g.clicks = 0;
    std::vector<State> states = m_flown;
    State s = states.back();
    while ((int)states.size() <= (int)m_plan.size()) { // what comes behind the end was not flown
        m_free.step(s, m_plan[states.size() - 1], m_section.startTick + (int)states.size() - 1);
        if (s.dead()) break;
        states.push_back(s);
    }
    for (size_t t = 0; t < states.size(); ++t) {
        StepInfo info;
        if (t) { State n = states[t - 1]; m_free.step(n, m_plan[t - 1], m_section.startTick + (int)t - 1, &info); }
        g.path.push_back(pointOf(states[t], info.transitions));
        if (t) g.path.back().button = m_plan[t - 1];
        for (int e = 0; e < info.count; ++e) { g.events.push_back(info.events[e]); g.eventTicks.push_back((int)t - 1); }
    }
    g.steps = std::min(m_end, (int)g.path.size() - 1);
    // How far an input can move with all others as they are.
    auto window = [&](int tick, bool press, int way, int most) {
        int free = 0;
        for (int d = 1; d <= most; ++d) {
            const int from = way < 0 ? tick - d : tick;
            if (from < 0 || from >= (int)states.size()) break;
            State n = states[from];
            bool good = true;
            for (int t = from, end = std::min((int)states.size() - 1, tick + kTps); t < end && good; ++t) {
                const bool moved = way < 0 ? t < tick : t < tick + d;
                m_free.step(n, moved ? (way < 0 ? press : !press) : (bool)m_plan[t], m_section.startTick + t);
                good = !n.dead();
            }
            if (!good) break;
            free = d;
        }
        return free;
    };
    bool was = m_section.start.p1.button;
    std::vector<int> ticks;
    for (int t = 0; t + 1 < (int)g.path.size(); ++t) if ((bool)m_plan[t] != was) { was = m_plan[t]; ticks.push_back(t); }
    for (size_t k = 0; k < ticks.size(); ++k) {
        const int t = ticks[k]; const bool press = m_plan[t];
        g.clicks += press;
        auto same = std::find_if(old.begin(), old.end(), [&](InputTiming const& in) { return in.press == press && std::abs(in.tick - t) <= 3; });
        InputTiming in{t, press, 0, 0, false};
        if (same != old.end()) {
            in = *same; in.tick = t;
            in.early = std::max(0, same->early + t - same->tick); in.late = std::max(0, same->late - (t - same->tick));
        } else {
            in.early = window(t, press, -1, std::min(60, t - (k ? ticks[k - 1] + 1 : 0)));
            in.late = window(t, press, 1, std::min(60, (k + 1 < ticks.size() ? ticks[k + 1] : (int)g.path.size() - 1) - t - 1));
            in.free = in.late >= 60 || in.early + in.late >= 90;
        }
        g.inputs.push_back(in);
    }
}

} // namespace gdp
