#include "Search.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <deque>
#include <tuple>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <queue>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace gdp {
namespace {

constexpr int kDead = -1, kGoal = -2;
constexpr float kExplored = 0.55f, kPruned = 0.6f, kListed = 0.65f; // progress after each part of the work

struct Node {
    Player p1;
    int second = -1;              // index of the second player while dual
    int acts = 0;                 // index of the triggers set off so far
    uint8_t turns = 0;
    int child[2] = {kDead, kDead};
    uint32_t label[2] = {0, 0};   // index into the label table, 0 = nothing happened
    uint32_t livesFor = 0;        // steps the player can still survive, capped
    bool alive = false;           // can reach the end
    uint8_t via = 0;              // the input of `from` that leads here
    int from = -1;                // the state that this one was simulated from
    uint8_t hops = 0;             // bit per input: the button, held since before, makes the player jump again
};

// A vector that never moves its elements, since copying millions of nodes would double the memory.
template <class T> class Blocks {
    static constexpr int kBits = 15;
    std::vector<std::unique_ptr<T[]>> m_blocks;
    size_t m_size = 0;
public:
    size_t size() const { return m_size; }
    T& operator[](size_t i) { return m_blocks[i >> kBits][i & ((1 << kBits) - 1)]; }
    T const& operator[](size_t i) const { return m_blocks[i >> kBits][i & ((1 << kBits) - 1)]; }
    T& add() {
        if (m_size >> kBits == m_blocks.size()) m_blocks.push_back(std::make_unique<T[]>(1 << kBits));
        T& t = (*this)[m_size++];
        return t = T{};
    }
    void shrink(size_t size) { m_size = size; }
};

// The states at one step. The same input is held for `length` steps until the next layer.
struct Layer { int begin = 0, end = 0, tick = 0, length = 1; float scale = 1; std::vector<std::pair<uint64_t, int>> index; };

uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull ^ (h >> 33);
}

uint64_t playerKey(Player const& p, float scale, uint64_t h, int dy = 0, int dv = 0, int dx = 0) {
    const bool flying = p.mode == Mode::Ship || p.mode == Mode::Ufo || p.mode == Mode::Swing;
    const float ys = (flying ? 2.f : 0.5f) * scale, vs = (flying ? 0.4f : 0.2f) * scale;
    h = mix(h, (uint64_t)(int64_t)(std::floor(p.y / ys) + dy));
    h = mix(h, (uint64_t)(int64_t)(p.mode == Mode::Wave ? 0 : std::floor(p.vy / vs) + dv));
    h = mix(h, (uint64_t)(int64_t)(std::floor(p.x / (p.sideways ? 4.5f : 1.5f)) + dx)); // rotation turns every height into a different x
    uint64_t flags = (uint64_t)p.mode | (uint64_t)p.speed << 4 | (uint64_t)p.mini << 8 | (uint64_t)p.flipped << 9
        | (uint64_t)p.grounded << 10 | (uint64_t)p.rising << 11 | (uint64_t)p.boosted << 12 | (uint64_t)p.button << 13
        | (uint64_t)p.buffered << 14 | (uint64_t)p.fresh << 15 | (uint64_t)p.dashing << 16 | (uint64_t)(p.mode == Mode::Ball && p.stood) << 19 | (uint64_t)p.onSlope << 18;
    flags |= (uint64_t)p.left << 41 | (uint64_t)p.sideways << 42 | (uint64_t)p.noHold << 43;
    if (p.mode == Mode::Robot && p.rising)
        flags |= (uint64_t)p.robotReleased << 17 | (uint64_t)(p.robotReleased ? 0 : p.robotTime * 40) << 20;
    h = mix(h, flags);
    h = mix(h, (uint64_t)(int64_t)p.floor * 4096 + (p.grounded ? p.surface : 0));
    int recent = 0; // order does not matter
    for (int u : p.used) recent += u * 7919;
    return mix(h, (uint64_t)recent);
}

// Orders the states of one cell; the two extremes of every cell are kept.
double rankOf(State const& s) { return s.p1.vy + 0.05 * s.p1.y; }


// Jumping, flipping and teleporting as a spider are only means to get somewhere.
bool definesType(EventKind k) { return k == EventKind::Orb || k == EventKind::Pad || k == EventKind::Teleport || k == EventKind::Trigger; }

bool flyingMode(Mode m) {
    return m == Mode::Ship || m == Mode::Ufo || m == Mode::Wave || m == Mode::Swing;
}

class Finder {
public:
    Finder(Simulator const& sim, Section const& sec, SearchOptions const& opt, Progress const& prog, std::atomic<bool> const* cancel)
        : m_sim(sim), m_sec(sec), m_opt(opt), m_progress(prog), m_cancel(cancel) {}

    SearchResult& run(int count) {
        auto t0 = std::chrono::steady_clock::now();
        m_begun = t0;
        m_labels.push_back({});
        while (true) {
            while (!explore() && !stopped()) if (zoom(m_stuck)) rewind(m_from); else if (!refine()) break;
            if (stopped()) break;
            prune();
            if (!m_result.reachable) break;
            findRoutes();
            report(kPruned);
            countTypes();
            report(kListed);
            auto root = std::make_shared<Stage>(); root->bound = m_sets[0].rest;
            m_open = {}; m_open.push(root);
            if (!stopped()) listGroups(count);
            if (!stopped() && m_result.unconfirmed) addProven(std::min(count, (int)m_result.groups.size() + m_result.unconfirmed));
            // None of the plays holds up in the exact simulation: merging lost too much somewhere.
            if (!m_result.groups.empty() || stopped()) break;
            if (!m_strict && m_sim.clickCost > 0) { m_strict = true; rewind(0); }
            else if (zoom(m_lostAt)) rewind(m_from); else if (!refine()) break;
            m_sets.clear(); m_setIds.clear(); m_flooded = m_words = 0; m_result.trap.clear(); m_result.unconfirmed = m_result.listed = 0; m_lostAt = 0;
            for (size_t n = 0; n < m_nodes.size(); ++n) { m_nodes[n].alive = false; m_nodes[n].livesFor = 0; }
        }
        m_result.cancelled = stopped();
        m_result.nodes = (int)m_nodes.size();
        m_result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return m_result;
    }

private:
    Simulator const& m_sim;
    Section const& m_sec;
    SearchOptions const& m_opt;
    Progress const& m_progress;
    std::atomic<bool> const* m_cancel;
    SearchResult m_result;
    Blocks<Node> m_nodes;
    std::vector<Layer> m_layers;
    std::vector<int> m_layerOf;                      // node -> layer
    std::vector<Player> m_seconds;
    std::vector<Activations> m_acts{1};
    std::unordered_map<uint64_t, int> m_actIds;
    std::vector<std::vector<Event>> m_labels;
    std::unordered_map<uint64_t, uint32_t> m_labelIds;

    // Triggers set off so far; the exact time stops to matter once everything has settled.
    uint64_t actsKey(Activations const& a, int tick, int rounding) const {
        uint64_t h = a.count;
        for (int i = 0; i < a.count; ++i)
            h = mix(h, (uint64_t)a.change[i] << 32 | (uint32_t)(std::min(m_sec.startTick + tick - a.tick[i], m_sim.world->changes[a.change[i]].settled) / rounding));
        return h;
    }
    // At first, merged states take the shortest click pause. If all plays then turn out to need faster clicking
    // than allowed, players who may not click yet are kept apart from those who may.
    bool m_strict = false;
    bool tired(Player const& p) const { return (m_strict || p.mode == Mode::Ship) && !m_sim.rested(p); }
    uint64_t stateKey(State const& s, float scale, int tick, int dy = 0, int dv = 0, int dx = 0, int more = 0) const {
        uint64_t h = playerKey(s.p1, scale, (uint64_t)s.dual | (uint64_t)s.turns << 1 | (uint64_t)(tired(s.p1) + more) << 9, dy, dv, dx);
        if (s.dual) h = playerKey(s.p2, scale, h, -dy, -dv, dx);
        return s.acts.count ? mix(h, actsKey(s.acts, tick, 2)) : h;
    }

    State stateOf(int n) const {
        State s; s.p1 = m_nodes[n].p1; s.turns = m_nodes[n].turns; s.acts = m_acts[m_nodes[n].acts];
        if (m_nodes[n].second >= 0) { s.dual = true; s.p2 = m_seconds[m_nodes[n].second]; }
        return s;
    }
    void setState(int n, State const& s) {
        m_nodes[n].p1 = s.p1; m_nodes[n].turns = s.turns;
        if (!s.acts.count) m_nodes[n].acts = 0;
        else if (!(m_acts[m_nodes[n].acts] == s.acts)) {
            uint64_t h = 0;
            for (int i = 0; i < s.acts.count; ++i) h = mix(h, (uint64_t)s.acts.change[i] << 32 | (uint32_t)s.acts.tick[i]);
            auto [it, added] = m_actIds.try_emplace(h, (int)m_acts.size());
            if (added) m_acts.push_back(s.acts);
            m_nodes[n].acts = it->second;
        }
        if (!s.dual) { m_nodes[n].second = -1; return; }
        if (m_nodes[n].second < 0) { m_nodes[n].second = (int)m_seconds.size(); m_seconds.push_back(s.p2); }
        else m_seconds[m_nodes[n].second] = s.p2;
    }
    int addNode(State const& s, int layer) {
        m_nodes.add(); m_layerOf.push_back(layer);
        setState((int)m_nodes.size() - 1, s);
        return (int)m_nodes.size() - 1;
    }
    int tickOf(int n) const { return m_layers[m_layerOf[n]].tick; }

    std::chrono::steady_clock::time_point m_begun;
    double elapsed() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - m_begun).count(); }
    bool stopped() const { return m_cancel && m_cancel->load(std::memory_order_relaxed); }
    void report(float f) { if (m_progress) m_progress(f); }

    uint32_t labelOf(std::vector<Event> const& events) {
        if (events.empty()) return 0;
        uint64_t h = 1;
        for (auto const& e : events) h = mix(h, ((uint64_t)e.kind << 32) ^ (uint32_t)e.id);
        auto [it, added] = m_labelIds.try_emplace(h, (uint32_t)m_labels.size());
        if (added) m_labels.push_back(events);
        return it->second;
    }

    // ---- 1. exploration ----------------------------------------------------------------------
    // Tight spots are looked at again in finer detail, starting a little before them, and everything
    // that was found up to there is kept.
    struct Zoom { int from, to, level, tries; };
    std::vector<Zoom> m_zooms;
    int m_from = 0;                   // where the last request for more detail starts
    long long m_work = 0;
    std::vector<std::pair<int, int>> m_deaths;       // (step, killer) close to the furthest point
    int m_detail = 0, m_whole = 0;    // detail of the whole section; the best one tried so far
    static constexpr int kDeepest = 3;
    static constexpr float kCoarsest = 16;

    int zoomAt(int tick) const {
        int level = m_detail;
        for (auto const& z : m_zooms) if (tick >= z.from && tick < z.to) level = std::max(level, z.level);
        return level;
    }
    // Asks for more detail before `tick`. False if everything reasonable has been tried there.
    bool zoom(int tick) {
        if (m_work > m_opt.maxWork || elapsed() > m_opt.maxSeconds) return false;
        for (auto& z : m_zooms) if (std::abs(z.to - kTps / 4 - tick) <= kTps / 8) {
            if (z.tries >= kDeepest || (z.from == 0 && z.level == 3)) return false;
            ++z.tries;
            z.level = std::min(z.level + 1, 3);
            z.from = std::max(0, tick - (kTps / 2 << 2 * z.tries));
            z.to = std::max(z.to, tick + kTps / 4);
            m_from = z.from;
            if (m_from == 0) m_whole = std::max(m_whole, z.level);
            return true;
        }
        m_from = std::max(0, tick - kTps / 2);
        m_zooms.push_back({m_from, tick + kTps / 4, 1, 0});
        return true;
    }
    // The way through may have been lost long before the point where the last wrong one ends. Then the whole
    // section is explored again in more detail.
    bool refine() {
        m_detail = std::max(m_detail, m_whole);
        if (m_detail >= 3 || m_opt.maxWork <= 1 || elapsed() > m_opt.maxSeconds / 2) return false;
        ++m_detail; m_zooms.clear(); m_work = 0;
        rewind(0);
        m_lostBefore.clear();
        return true;
    }
    // Drops the states that lead nowhere to make room for more.
    std::vector<int> m_lostBefore;    // per layer: dropped states that had looked fine
    // Drops the second players and trigger lists that no node refers to any more.
    void tidy() {
        std::vector<Player> seconds; std::vector<Activations> acts{1};
        std::vector<int> moved(m_acts.size(), 0);
        for (int n = 0; n < (int)m_nodes.size(); ++n) {
            Node& node = m_nodes[n];
            if (node.second >= 0) { seconds.push_back(m_seconds[node.second]); node.second = (int)seconds.size() - 1; }
            if (!node.acts) continue;
            int& to = moved[node.acts];
            if (!to) { to = (int)acts.size(); acts.push_back(m_acts[node.acts]); }
            node.acts = to;
        }
        std::erase_if(m_actIds, [&](auto& e) { e.second = moved[e.second]; return !e.second; });
        m_seconds = std::move(seconds); m_acts = std::move(acts);
        m_tidied = m_seconds.size() + m_acts.size();
    }
    size_t m_tidied = 0;

    void compact() {
        const int total = (int)m_nodes.size(), kept = m_layers.back().begin;
        std::vector<int> place(total, kDead);
        for (int n = total - 1; n >= 0; --n) {
            Node& node = m_nodes[n];
            bool keep = n >= kept; uint32_t lives = 0;
            for (int c : node.child) if (c == kGoal) { keep = true; } else if (c >= 0) { keep |= place[c] >= 0; lives = std::max(lives, m_nodes[c].livesFor + m_layers[m_layerOf[n]].length); }
            node.livesFor = std::min(lives, kHorizon);
            if (keep) place[n] = 0;
        }
        m_lostBefore.resize(m_layers.size());
        int next = 0;
        for (int n = 0; n < total; ++n) {
            if (place[n] < 0) { m_lostBefore[m_layerOf[n]] += m_nodes[n].livesFor >= kHorizon; continue; }
            place[n] = next;
            if (next != n) { m_nodes[next] = m_nodes[n]; m_layerOf[next] = m_layerOf[n]; }
            ++next;
        }
        for (int n = 0; n < next; ++n) {
            if (m_nodes[n].from >= 0) m_nodes[n].from = place[m_nodes[n].from];
            for (int& c : m_nodes[n].child) if (c >= 0) c = place[c];
        }
        for (auto& l : m_layers) {
            std::erase_if(l.index, [&](auto& e) { e.second = place[e.second]; return e.second < 0; });
        }
        int at = 0;
        for (size_t t = 0; t < m_layers.size(); ++t) { m_layers[t].begin = at; while (at < next && m_layerOf[at] == (int)t) ++at; m_layers[t].end = at; }
        m_nodes.shrink(next); m_layerOf.resize(next);
    }
    static constexpr uint32_t kHorizon = kTps * 35 / 100;
    // Forgets everything from the layer that contains `tick` on.
    void rewind(int tick) {
        const int t = std::max(0, layerAt(tick));
        m_layers.resize(t + 1);
        if ((int)m_lostBefore.size() > t + 1) m_lostBefore.resize(t + 1);
        m_nodes.shrink(m_layers[t].end); m_layerOf.resize(m_layers[t].end);
        for (int n = m_layers[t].begin; n < m_layers[t].end; ++n) m_nodes[n].child[0] = m_nodes[n].child[1] = kDead;
        m_layers[t].length = layerLength(m_layers[t]);
        m_deaths.clear();
    }

    // Held input for several steps at once is precise enough while every state flies smoothly.
    int layerLength(Layer const& l) const {
        int length = std::max(1, m_opt.flyingStep >> zoomAt(l.tick));
        for (int n = l.begin; n < l.end && length > 1; ++n) {
            Mode m = m_nodes[n].p1.mode;
            if (m == Mode::Ufo) length = std::min(length, 2);
            else if (m != Mode::Ship && m != Mode::Swing) length = 1;
        }
        return length;
    }

    // Explores from the last layer on. Returns whether the end was reached.
    bool explore() {
        struct Cell { int low, high; double lowRank, highRank; };
        struct Edge { int node, input; uint64_t key; double rank; uint8_t strain, wait; };
        if (m_nodes.size() == 0) {
            addNode(m_sec.start, 0);
            Layer first; first.end = 1; first.index = {{stateKey(m_sec.start, 1, 0), 0}};
            m_layers.push_back(first);
            m_layers[0].length = layerLength(first);
        }
        std::unordered_map<uint64_t, Cell> cells;
        std::vector<Edge> edges;
        const float distance = std::fabs(m_sec.endX - m_sec.start.p1.x);
        const float speed = m_sim.physics.xSpeed[m_sec.start.p1.speed] * 60 / kTps;
        const float expected = std::max(60.f, distance / speed);
        const int usual = (int)std::clamp(m_opt.maxNodes / expected, (float)m_opt.minLayer, (float)m_opt.maxLayer);
        int room = m_opt.maxNodes;
        double best = m_sec.progress(m_sec.start);
        int bestTick = 0; float scale = 1; bool reached = false;
        for (int n = m_layers.back().begin; n < m_layers.back().end; ++n)
            if (double at = m_sec.progress(stateOf(n)); at > best) { best = at; bestTick = m_layers.back().tick; }
        for (int t = (int)m_layers.size() - 1;; ++t) {
            if ((t & 15) == 0) { if (stopped()) return false; report(kExplored * std::min(1.f, m_layers[t].tick / expected)); }
            if ((int)m_nodes.size() > room) { compact(); room = std::max(m_opt.maxNodes, (int)m_nodes.size() * 3 / 2); }
            if (m_seconds.size() + m_acts.size() > 2 * m_tidied + 500'000) tidy();
            const Layer cur = m_layers[t];
            if (cur.begin == cur.end || cur.tick > 3 * expected + 60 * kTps) break;
            if ((int)m_nodes.size() > 2 * m_opt.maxNodes) { m_result.coarse = true; break; }
            cells.clear(); edges.clear();
            Layer next; next.begin = cur.end; next.tick = cur.tick + cur.length;
            const int level = zoomAt(next.tick), most = std::min(usual << 2 * level, 4 * m_opt.maxLayer);
            const float finest = 1.f / (1 << 2 * level);
            scale = level ? std::min(scale, 1.f) : scale;
            scale = std::max(scale, finest);
            std::vector<Event> events;
          again:
            next.scale = scale;
            m_work += cur.end - cur.begin;
            for (int n = cur.begin; n < cur.end; ++n) {
                for (int input = 0; input < 2; ++input) {
                    State s = stateOf(n);
                    events.clear();
                    bool goal = false, hop = false; int killer = 0;
                    for (int k = 0; k < cur.length && !s.dead() && !goal; ++k) {
                        if (input && !s.p1.button && !m_sim.rested(s.p1)) killer = -1;
                        StepInfo info;
                        const bool held = input && s.p1.button;
                        m_sim.step(s, input, m_sec.startTick + cur.tick + k, &info);
                        if (held) for (int e = 0; e < info.count; ++e) hop |= info.events[e].kind == EventKind::Jump;
                        if (info.killer) killer = info.killer;
                        if (!m_sec.reached(s, -m_opt.quietDistance)) for (int e = 0; e < info.count; ++e) if (definesType(info.events[e].kind)) events.push_back(info.events[e]);
                        goal = !s.dead() && m_sec.reached(s);
                    }
                    if (s.dead()) { if (killer >= 0 && cur.tick >= bestTick - kTps / 4) m_deaths.push_back({cur.tick, killer}); continue; }
                    m_nodes[n].label[input] = labelOf(events);
                    m_nodes[n].hops |= hop << input;
                    if (double at = m_sec.progress(s); at > best) { best = at; bestTick = cur.tick; }
                    if (goal) { m_nodes[n].child[input] = kGoal; reached = true; continue; }
                    const uint64_t key = stateKey(s, scale, next.tick);
                    const double rank = rankOf(s);
                    edges.push_back({n, input, key, rank, s.p1.strain, s.p1.wait});
                    auto keep = [&](int c) { m_nodes[c].from = n; m_nodes[c].via = (uint8_t)input; return c; };
                    const double strain = m_strict ? 0.004 * s.p1.strain : 0; // of two alike, the one that has clicked less
                    auto it = cells.find(key);
                    if (it == cells.end()) { int c = keep(addNode(s, t + 1)); cells.emplace(key, Cell{c, c, rank + strain, rank - strain}); continue; }
                    Cell& c = it->second;
                    if (rank + strain < c.lowRank - 0.01) {
                        if (c.low == c.high) c.low = addNode(s, t + 1); else setState(c.low, s);
                        keep(c.low);
                        c.lowRank = rank + strain;
                    } else if (rank - strain > c.highRank + 0.01) {
                        if (c.low == c.high) c.high = addNode(s, t + 1); else setState(c.high, s);
                        keep(c.high);
                        c.highRank = rank - strain;
                    }
                }
            }
            if (const int size = (int)m_nodes.size() - next.begin; size > 2 * most && scale < kCoarsest) {
                scale = std::min(scale * std::clamp(std::sqrt((float)size / most), 1.3f, 4.f), kCoarsest);
                m_nodes.shrink(next.begin); m_layerOf.resize(next.begin);
                cells.clear(); edges.clear();
                goto again;
            }
            for (auto const& e : edges) {
                Cell const& c = cells.at(e.key);
                const int child = e.rank - c.lowRank <= c.highRank - e.rank ? c.low : c.high;
                m_nodes[e.node].child[e.input] = child;
                if (m_strict) continue;
                Player& kept = m_nodes[child].p1;
                kept.strain = std::min(kept.strain, e.strain); kept.wait = std::min(kept.wait, e.wait);
            }
            next.end = (int)m_nodes.size();
            for (auto const& [key, c] : cells) { next.index.push_back({key, c.low}); if (c.high != c.low) next.index.push_back({key, c.high}); }
            std::sort(next.index.begin(), next.index.end());
            next.length = layerLength(next);
            const int size = next.end - next.begin;
            m_layers.push_back(std::move(next));
            if (size > most) { scale = std::min(scale * 1.2f, kCoarsest); m_result.coarse |= scale > 3.f; }
            else if (size < most / 2) scale = std::max(finest, scale / 1.1f);
            if (m_deaths.size() > 100'000) std::erase_if(m_deaths, [&](auto const& d) { return d.first < bestTick - kTps / 4; });
            if (cur.tick - bestTick > m_opt.stallTicks) break;
        }
        if (best >= m_best) {
            m_best = best; m_result.furthestTick = bestTick;
            m_result.furthestX = (float)std::fabs(std::remainder(best, 1e6));
            std::unordered_map<int, int> count;
            m_result.blocker = 0;
            for (auto const& [tick, killer] : m_deaths) if (tick >= bestTick - 3 && killer && ++count[killer] > count[m_result.blocker]) m_result.blocker = killer;
        }
        m_stuck = bestTick;
        m_result.ticks = m_layers.back().tick;
        return reached;
    }
    double m_best = -1e18;            // progress at the furthest point
    int m_stuck = 0;                  // step at which the last exploration ended
    std::atomic<int> m_lostAt{0};     // furthest step at which a play failed the exact simulation

    // ---- 2. pruning --------------------------------------------------------------------------
    void prune() {
        const uint32_t horizon = kHorizon;
        m_remaining.assign(m_nodes.size(), 1 << 20);
        for (int n = (int)m_nodes.size() - 1; n >= 0; --n) {
            Node& node = m_nodes[n];
            const uint32_t length = m_layers[m_layerOf[n]].length;
            for (int k = 0; k < 2; ++k) {
                const int c = node.child[k];
                if (c == kDead) continue;
                if (c == kGoal) { node.alive = true; node.livesFor = horizon; }
                else {
                    node.alive |= m_nodes[c].alive;
                    node.livesFor = std::max(node.livesFor, std::min(horizon, m_nodes[c].livesFor + length));
                }
                m_remaining[n] = std::min(m_remaining[n], (c == kGoal ? 0 : m_remaining[c]) + (node.label[k] != 0));
            }
        }
        m_result.reachable = m_nodes[0].alive;
        // Trap share: states that look fine for the next third of a second but are already lost.
        for (auto const& l : m_layers) {
            const size_t t = &l - m_layers.data();
            int fine = 0, lost = t < m_lostBefore.size() ? m_lostBefore[t] : 0;
            for (int n = l.begin; n < l.end; ++n)
                if (m_nodes[n].alive) fine++; else if (m_nodes[n].livesFor >= horizon) lost++;
            m_result.trap.resize(l.tick + l.length, fine + lost ? (float)lost / (fine + lost) : 0.f);
        }
    }

    std::vector<int> m_remaining; // fewest events still needed to reach the end

    bool usable(int c) const { return c == kGoal || (c >= 0 && m_nodes[c].alive); }

    // ---- 3a. ways ----------------------------------------------------------------------------------
    // Two plays are of the same type if one can be turned into the other bit by bit: at no time is there an
    // obstacle between them, and they are always in the same situation (mode, size, speed, gravity, triggers).
    // So the living states of a step are put together by situation and by the gap between obstacles they are
    // in. Such a place usually goes on at the next step; whenever a play changes over to another one, that is
    // part of its type.
    uint64_t situationOf(int n) const {
        auto of = [](Player const& p) {
            const bool own = p.mode == Mode::Ball || p.mode == Mode::Spider || p.mode == Mode::Swing; // turns gravity by clicking
            return (uint64_t)p.mode | (uint64_t)p.speed << 4 | (uint64_t)p.mini << 8 | (uint64_t)(p.flipped && !own) << 9 | (uint64_t)p.left << 10 | (uint64_t)p.sideways << 11;
        };
        Node const& node = m_nodes[n];
        uint64_t h = of(node.p1) | (uint64_t)node.turns << 16;
        if (node.second >= 0) h |= (of(m_seconds[node.second]) | 1ull << 12) << 24;
        uint32_t set = 0;
        for (int i = 0; i < m_acts[node.acts].count; ++i) set |= 1u << m_acts[node.acts].change[i] % 24;
        return h | (uint64_t)set << 40;
    }
    // Numbers the gaps between obstacles in which the players of `nodes` are.
    void gapsOf(std::vector<int> const& nodes, bool second, Layer const& l, std::vector<int>& gap) {
        auto player = [&](int n) -> Player const& { return second ? m_seconds[m_nodes[n].second] : m_nodes[n].p1; };
        std::vector<int> order(nodes.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = (int)i;
        std::sort(order.begin(), order.end(), [&](int a, int b) { return player(nodes[a]).x < player(nodes[b]).x; });
        int count = 0;
        std::vector<std::pair<float, float>> walls; // height and distance of what is in the way
        for (size_t i = 0; i < order.size();) {
            size_t j = i + 1;
            while (j < order.size() && player(nodes[order[j]]).x - player(nodes[order[j - 1]]).x < 20) ++j;
            Player const& p = player(nodes[order[i]]);
            const float to = player(nodes[order[j - 1]]).x, middle = (p.x + to) / 2;
            const float reach = (to - p.x) / 2 + m_sim.physics.xSpeed[p.speed] * 60 / kTps * std::max(l.length, 1) / 2 + 0.5f;
            walls.clear();
            m_sim.world->nearby(middle, reach, m_sec.startTick + l.tick, m_acts[m_nodes[nodes[order[i]]].acts], p.sideways, [&](Object const& o) {
                const bool solid = o.kind == Kind::Solid && !o.oneWay, slope = o.kind == Kind::Slope;
                if (!solid && !slope && o.kind != Kind::Hazard && o.kind != Kind::AnimatedHazard && o.kind != Kind::Forbidden) return;
                const float wide = o.radius > 0 ? o.radius : o.oriented ? (o.w * std::fabs(std::cos(o.angle)) + o.h * std::fabs(std::sin(o.angle))) / 2 : o.w / 2;
                if (std::fabs(o.x - middle) > wide + reach) return;
                walls.push_back({slope ? o.y + (o.slopeCeiling ? .3f : -.3f) * o.h : o.y, 0.f});
            });
            std::sort(walls.begin(), walls.end());
            std::sort(order.begin() + i, order.begin() + j, [&](int a, int b) { return player(nodes[a]).y < player(nodes[b]).y; });
            size_t w = 0; ++count;
            for (size_t k = i; k < j; ++k) {
                const float y = player(nodes[order[k]]).y; const size_t before = w;
                while (w < walls.size() && walls[w].first < y) ++w;
                if (k > i && w != before) ++count;
                gap[order[k]] = count;
            }
            i = j;
        }
    }

    void findRoutes() {
        struct Place { int id = 0; std::unordered_map<int, int> next, prev; };
        std::vector<int> place(m_nodes.size(), -1), nodes, pairs, first, second;
        std::vector<int> layerStart;                // first place of every layer
        std::vector<Place> places;
        for (auto const& l : m_layers) {
            layerStart.push_back((int)places.size());
            nodes.clear(); pairs.clear();
            for (int n = l.begin; n < l.end; ++n) if (m_nodes[n].alive) { nodes.push_back(n); if (m_nodes[n].second >= 0) pairs.push_back(n); }
            first.assign(nodes.size(), 0); second.assign(pairs.size(), 0);
            gapsOf(nodes, false, l, first);
            if (!pairs.empty()) gapsOf(pairs, true, l, second);
            std::map<std::tuple<uint64_t, int, int>, int> ids;
            for (size_t i = 0, k = 0; i < nodes.size(); ++i) {
                const int other = m_nodes[nodes[i]].second >= 0 ? second[k++] : 0;
                auto [it, added] = ids.try_emplace({situationOf(nodes[i]), first[i], other}, (int)places.size());
                if (added) places.emplace_back();
                place[nodes[i]] = it->second;
            }
        }
        for (int n = 0; n < (int)m_nodes.size(); ++n) if (place[n] >= 0)
            for (int c : m_nodes[n].child) if (c >= 0 && place[c] >= 0) { ++places[place[n]].next[place[c]]; ++places[place[c]].prev[place[n]]; }
        auto most = [](std::unordered_map<int, int> const& links) {
            int best = -1, count = 0;
            for (auto [p, c] : links) if (c > count || (c == count && p < best)) { best = p; count = c; }
            return best;
        };
        int ids = 0;
        for (int p = 0; p < (int)places.size(); ++p) { // parents come first
            const int from = most(places[p].prev);
            places[p].id = from >= 0 && most(places[from].next) == p ? places[from].id : ++ids;
        }
        // Going over from one place to another at one obstacle is not the same as doing so at a later one.
        struct Crossing { int layer, id; };
        std::map<std::pair<int, int>, Crossing> crossings;
        for (int n = 0; n < (int)m_nodes.size(); ++n) {
            if (place[n] < 0) continue;
            for (int i = 0; i < 2; ++i) {
                const int c = m_nodes[n].child[i];
                if (c < 0 || place[c] < 0 || places[place[c]].id == places[place[n]].id) continue;
                if (m_sec.reached(stateOf(c), -m_opt.quietDistance)) continue;
                auto events = m_labels[m_nodes[n].label[i]];
                const int to = places[place[c]].id;
                auto [at, added] = crossings.try_emplace({places[place[n]].id, to}, Crossing{m_layerOf[n], to});
                if (!added && m_layerOf[n] > at->second.layer + 1) at->second.id = ++ids;
                at->second.layer = m_layerOf[n];
                events.push_back({EventKind::Route, at->second.id});
                m_nodes[n].label[i] = labelOf(events);
            }
        }
    }

    // ---- 3b. listing the types -------------------------------------------------------------------
    // All states a play can be in between two events, as a bitmap over the states. Children always come after
    // their parents, so one pass over the bitmap collects them. Different beginnings that lead to the same
    // states share one set: the sets form a graph without cycles whose paths are the types of play.
    struct Arc { uint32_t label; int target; double cost; };   // target kGoal: the play ends here
    struct Set {
        std::vector<int> entry;       // states right after the event that opened this set
        int first = 0, size = 0;      // word at which the bitmap starts; number of states
        std::vector<uint64_t> bits;
        std::vector<int> before;      // states in earlier words
        std::vector<Arc> arcs;
        bool expanded = false;
        double types = 0, rest = 0;   // number of ways to go on, cost of the cheapest one

        bool has(int n) const { const int w = (n >> 6) - first; return w >= 0 && w < (int)bits.size() && bits[w] >> (n & 63) & 1; }
        int indexOf(int n) const { const int w = (n >> 6) - first; return before[w] + std::popcount(bits[w] & ((1ull << (n & 63)) - 1)); }
        template <class F> void each(F&& f) const { // in ascending order
            for (size_t w = 0; w < bits.size(); ++w) for (uint64_t b = bits[w]; b; b &= b - 1) f(((first + (int)w) << 6) + std::countr_zero(b));
        }
        template <class F> void eachBackwards(F&& f) const {
            for (size_t w = bits.size(); w-- > 0;) for (uint64_t b = bits[w]; b;) { const int i = 63 - std::countl_zero(b); b ^= 1ull << i; f(((first + (int)w) << 6) + i); }
        }
    };
    std::deque<Set> m_sets;
    std::unordered_map<uint64_t, int> m_setIds;
    size_t m_flooded = 0;             // states visited while building sets
    size_t m_words = 0;               // what their bitmaps take
    static constexpr size_t kMostWords = 60'000'000;

    int setOf(std::vector<int> entry) { // sorted
        uint64_t h = entry.size();
        for (int n : entry) h = mix(h, (uint64_t)n);
        auto [it, added] = m_setIds.try_emplace(h, (int)m_sets.size());
        if (added) {
            m_sets.emplace_back(); m_sets.back().entry = std::move(entry);
            int rest = 1 << 20;
            for (int n : m_sets.back().entry) rest = std::min(rest, m_remaining[n]);
            m_sets.back().rest = rest; m_sets.back().types = 1;
        }
        return it->second;
    }

    void expand(int id) {
        Set& s = m_sets[id];
        s.expanded = true;
        s.first = s.entry.front() >> 6;
        auto add = [&](int n) { const size_t w = (n >> 6) - s.first; if (w >= s.bits.size()) s.bits.resize(w + 1); s.bits[w] |= 1ull << (n & 63); };
        for (int n : s.entry) add(n);
        std::unordered_map<uint32_t, std::vector<std::pair<int, int>>> exits; // label -> (layer, state after)
        bool finishes = false;
        for (size_t w = 0; w < s.bits.size(); ++w) {
            for (uint64_t done = 0; const uint64_t open = s.bits[w] & ~done;) { // children may land in the same word
                done |= open & -open;
                const int n = ((s.first + (int)w) << 6) + std::countr_zero(open);
                Node const& node = m_nodes[n];
                ++s.size;
                for (int k = 0; k < 2; ++k) {
                    const int c = node.child[k];
                    if (!usable(c)) continue;
                    if (node.label[k]) exits[node.label[k]].push_back({m_layerOf[n], c});
                    else if (c == kGoal) finishes = true;
                    else add(c);
                }
            }
        }
        m_flooded += s.size; m_words += s.bits.size();
        s.before.resize(s.bits.size());
        for (size_t w = 1; w < s.bits.size(); ++w) s.before[w] = s.before[w - 1] + std::popcount(s.bits[w - 1]);

        std::vector<Arc> arcs;
        if (finishes) arcs.push_back({0, kGoal, 0});
        for (auto& [label, list] : exits) {
            std::sort(list.begin(), list.end());
            {
                const size_t i = 0, j = list.size(); int ticks = 1; bool ends = list[0].second == kGoal;
                for (size_t k = 1; k < j; ++k) { ticks += list[k].first != list[k - 1].first; ends |= list[k].second == kGoal; }
                // The first few types are the ones with the fewest clicks and the widest timings.
                const double cost = 1.0 + 2.0 / (ticks * m_layers[list[i].first].length);
                if (ends) arcs.push_back({label, kGoal, cost});
                std::vector<int> entry;
                for (size_t k = i; k < j; ++k) if (list[k].second >= 0) entry.push_back(list[k].second);
                std::sort(entry.begin(), entry.end());
                entry.erase(std::unique(entry.begin(), entry.end()), entry.end());
                if (!entry.empty()) arcs.push_back({label, setOf(std::move(entry)), cost});
            }
        }
        std::sort(arcs.begin(), arcs.end(), [](Arc const& a, Arc const& b) { return std::tie(a.cost, a.label, a.target) < std::tie(b.cost, b.label, b.target); });
        s.arcs = std::move(arcs);
    }

    // Counts the types without listing them: every set is worked out once, however many plays pass through it.
    void countTypes() {
        constexpr size_t kMostSets = 60'000, kMostStates = 600'000'000;
        m_result.counted = true;
        std::vector<std::pair<int, size_t>> stack{{setOf({0}), 0}};
        std::vector<char> done;
        for (int turn = 0; !stack.empty(); ++turn) {
            auto& [id, next] = stack.back();
            if ((turn & 63) == 0 && stopped()) return;
            if (!m_sets[id].expanded) {
                if (m_sets.size() > kMostSets || m_flooded > kMostStates || m_words > kMostWords) { m_result.counted = false; stack.pop_back(); continue; } // counts as one
                expand(id);
            }
            Set& s = m_sets[id];
            done.resize(m_sets.size());
            while (next < s.arcs.size() && (s.arcs[next].target == kGoal || done[s.arcs[next].target])) ++next;
            if (next < s.arcs.size()) { const int target = s.arcs[next++].target; stack.push_back({target, 0}); continue; }
            double types = 0, rest = 1e18;
            for (auto const& a : s.arcs) {
                types += a.target == kGoal ? 1 : m_sets[a.target].types;
                rest = std::min(rest, a.cost + (a.target == kGoal ? 0 : m_sets[a.target].rest));
            }
            s.types = types; s.rest = rest; done[id] = 1;
            stack.pop_back();
        }
        m_result.types = m_sets[0].types;
    }

    // A type, as the last of a chain of steps from one set to the next. The cheapest come first.
    struct Stage {
        std::shared_ptr<Stage> parent;
        int set = 0;                  // kGoal: the play is over
        uint32_t label = 0;           // the event that led here
        double cost = 0, bound = 0;   // so far, and of the best type that starts like this
    };
    using StagePtr = std::shared_ptr<Stage>;
    struct Worse { bool operator()(StagePtr const& a, StagePtr const& b) const { return a->bound > b->bound; } };
    std::priority_queue<StagePtr, std::vector<StagePtr>, Worse> m_open;

    // Works out the next types.
    void listGroups(int count) {
        std::vector<StagePtr> found;
        size_t since = 0;             // stages opened since the last type was found
        while (!m_open.empty() && (int)found.size() < count) {
            StagePtr s = m_open.top(); m_open.pop();
            if (s->set == kGoal) { found.push_back(s); continue; }
            if (stopped()) return;
            if (m_words > 2 * kMostWords) break;
            // Long sections have so many equally good beginnings that the end would never come into sight:
            // from time to time one of them is taken straight to the end.
            for (const bool dive = ++since > 3000; ;) {
                if (!m_sets[s->set].expanded) expand(s->set);
                StagePtr on;
                for (auto const& a : m_sets[s->set].arcs) {
                    auto c = std::make_shared<Stage>();
                    c->parent = s; c->set = a.target; c->label = a.label; c->cost = s->cost + a.cost;
                    c->bound = c->cost + (a.target == kGoal ? 0 : m_sets[a.target].rest);
                    if (dive && (!on || c->bound < on->bound)) std::swap(c, on);
                    if (c) m_open.push(c);
                }
                if (!on || stopped()) break;
                if (on->set == kGoal) { found.push_back(on); since = 2900; break; }
                s = on;
            }
            if (!found.empty() && elapsed() > m_opt.maxSeconds / 2) break;
        }
        std::vector<Group> solved(found.size());
        std::vector<char> known(found.size(), 0);
        std::atomic<size_t> next{0}, done{0};
        auto late = [&] { return stopped() || (elapsed() > m_opt.maxSeconds && done > 0); };
        size_t largest = 1;           // states of the biggest type; every thread holds one type in memory
        for (auto const& f : found) { size_t n = 0; for (Stage const* s = f->parent.get(); s; s = s->parent.get()) n += m_sets[s->set].size; largest = std::max(largest, n); }
        auto work = [&] {
            for (size_t i; (i = next++) < found.size() && !late();) {
                known[i] = solve(found[i], solved[i]);
                ++done;
            }
        };
        const size_t helpers = std::min<size_t>(std::max<size_t>(1, 30'000'000 / largest), std::min<size_t>(std::clamp(std::thread::hardware_concurrency(), 2u, 8u) - 1, found.size()));
        std::vector<std::thread> threads;
        for (size_t i = 1; i < helpers; ++i) threads.emplace_back(work);
        while (true) { // this thread works too, and is the one that reports
            const size_t i = next++;
            if (i >= found.size() || late()) break;
            known[i] = solve(found[i], solved[i]);
            report(kListed + (1 - kListed) * ++done / found.size());
        }
        for (auto& t : threads) t.join();
        for (size_t i = 0; i < found.size(); ++i) {
            if (known[i] && solved[i].exact) m_result.groups.push_back(std::move(solved[i])); else m_result.unconfirmed += known[i];
        }
        m_result.complete = m_open.empty() && !stopped() && done == found.size();
        m_result.listed += (int)found.size();
    }

    // Every state was simulated from one of the layer before (only click pauses are merged), so the states that reach the end stand for plays
    // that work exactly. They fill in for types whose own play got lost by merging.
    void addProven(int count) {
        std::set<std::vector<uint32_t>> seen;
        std::vector<uint32_t> labels; std::vector<char> buttons;
        for (int n = (int)m_nodes.size() - 1; n >= 0 && (int)m_result.groups.size() < count; --n) for (int k = 0; k < 2; ++k) {
            if (m_nodes[n].child[k] != kGoal || (int)m_result.groups.size() >= count) continue;
            if (stopped() || (elapsed() > m_opt.maxSeconds && !m_result.groups.empty())) return;
            labels.assign(1, m_nodes[n].label[k]); // the last one also says that the play is over
            for (int at = n; m_nodes[at].from >= 0; at = m_nodes[at].from)
                if (const uint32_t label = m_nodes[m_nodes[at].from].label[m_nodes[at].via]) labels.push_back(label);
            std::reverse(labels.begin(), labels.end());
            if (!seen.insert(labels).second) continue;
            // The same type as a chain of sets.
            auto stage = std::make_shared<Stage>(); bool fits = true;
            for (size_t i = 0; i < labels.size() && fits; ++i) {
                if (!m_sets[stage->set].expanded) expand(stage->set);
                fits = false;
                for (auto const& a : m_sets[stage->set].arcs) if (a.label == labels[i] && (a.target == kGoal) == (i + 1 == labels.size())) {
                    auto next = std::make_shared<Stage>();
                    next->parent = stage; next->set = a.target; next->label = a.label;
                    stage = next; fits = true; break;
                }
            }
            if (!fits) continue;
            buttons.clear();
            for (int at = n, input = k;; input = m_nodes[at].via, at = m_nodes[at].from) {
                buttons.insert(buttons.end(), m_layers[m_layerOf[at]].length, (char)input);
                if (m_nodes[at].from < 0) break;
            }
            std::reverse(buttons.begin(), buttons.end());
            State s = m_sec.start; size_t used = 0;
            while (used < buttons.size() && !s.dead() && !m_sec.reached(s)) { m_sim.step(s, buttons[used], m_sec.startTick + (int)used); ++used; }
            if (s.dead() || !m_sec.reached(s)) continue;
            buttons.resize(used);
            Group g;
            if (!solve(stage, g, &buttons)) continue;
            const bool known = std::any_of(m_result.groups.begin(), m_result.groups.end(), [&](Group const& o) { return o.type == g.type; });
            if (known) continue;
            m_result.groups.push_back(std::move(g));
            if (m_result.unconfirmed) --m_result.unconfirmed;
        }
    }

    // ---- 4. a comfortable play for one type -------------------------------------------------------
    struct Vertex { int node, stage; int next[2] = {kDead, kDead}; int aim = -1; double value = 0; };
    // Types are worked out on several threads; everything marked thread_local is scratch space for one type.
    inline static thread_local std::vector<Vertex> m_graph;
    struct Slice { Set const* set; int begin; };  // the vertices of one stage, in the order of its set
    inline static thread_local std::vector<Slice> m_stages;
    static int vertexOf(int stage, int node) { Slice const& s = m_stages[stage]; return s.set->has(node) ? s.begin + s.set->indexOf(node) : kDead; }

    // `known`: a play of this type that is already there.
    bool solve(StagePtr const& last, Group& g, std::vector<char> const* known = nullptr) {
        std::vector<StagePtr> chain;
        for (StagePtr s = last; s; s = s->parent) chain.push_back(s);
        std::reverse(chain.begin(), chain.end());
        const bool endsOnEvent = last->label != 0;           // the last event also crosses the finish
        const int stages = (int)chain.size() - 1;            // the goal opens no stage
        m_stages.clear();
        int size = 0;
        for (int i = 0; i < stages; ++i) { m_stages.push_back({&m_sets[chain[i]->set], size}); size += m_stages.back().set->size; }
        m_graph.assign(size, {});
        for (int i = 1; i <= stages; ++i)
            if (chain[i]->label) for (auto const& e : m_labels[chain[i]->label]) g.type.push_back(e);

        m_expected.assign(1, 0);
        for (int i = 1; i < stages; ++i) {
            int count = m_expected.back();
            for (auto const& e : m_labels[chain[i]->label]) count += e.kind != EventKind::Route;
            m_expected.push_back(count);
        }

        for (int stage = stages - 1; stage >= 0; --stage) {
            Slice const& here = m_stages[stage];
            const uint32_t leaves = chain[stage + 1]->label;
            int v = here.begin + here.set->size;
            here.set->eachBackwards([&](int n) {
                Vertex& x = m_graph[--v];
                x.node = n; x.stage = stage;
                Node const& node = m_nodes[n];
                bool open = false;
                for (int k = 0; k < 2; ++k) {
                    const int c = node.child[k];
                    if (!usable(c)) continue;
                    int to = kDead;
                    if (!node.label[k]) to = c == kGoal ? (stage == stages - 1 && !endsOnEvent ? kGoal : kDead) : here.begin + here.set->indexOf(c);
                    else if (node.label[k] == leaves) {
                        if (stage == stages - 1) to = c == kGoal ? kGoal : kDead;
                        else if (c >= 0) {
                            Slice const& after = m_stages[stage + 1];
                            if (std::binary_search(after.set->entry.begin(), after.set->entry.end(), c)) to = after.begin + after.set->indexOf(c);
                        }
                    }
                    if (to != kDead && valueOf(to) > 0) { x.next[k] = to; open = true; } // never towards a state that is lost for this type
                }
                if (open) evaluate(x);
            });
        }
        if (m_graph.empty() || m_graph[0].value <= 0) return false;
        const int start = 0;

        std::vector<char> buttons;
        if (known) buttons = *known;
        g.exact = known || follow(m_sec.start, start, buttons) || beam(m_sec.start, start, buttons) || beam(m_sec.start, start, buttons, 400);
        if (!g.exact) {
            for (int seen = m_lostAt; seen < (int)buttons.size() && !m_lostAt.compare_exchange_weak(seen, (int)buttons.size());) {}
            return true;
        }
        simplify(buttons, g);
        measure(buttons, g);
        return true;
    }

    // Value of a state: chance that a player with some timing noise finishes from here when
    // aiming as well as possible. Following it keeps every input in the middle of its window.
    static constexpr int kReach = 10;
    static constexpr double kEffort = 0.7; // what an input costs, besides its risk
    static double const* noise() {
        static const auto table = [] {
            std::array<double, 2 * kReach + 1> t{}; double sum = 0;
            for (int i = 0; i <= 2 * kReach; ++i) sum += t[i] = std::exp(-0.5 * (i - kReach) * (i - kReach) / 16.0);
            for (auto& v : t) v /= sum;
            return t;
        }();
        return table.data();
    }
    double valueOf(int v) const { return v == kGoal ? 1.0 : v < 0 ? 0.0 : m_graph[v].value; }
    void evaluate(Vertex& x) {
        const int b = m_nodes[x.node].p1.button;
        // Jumping on while the button is held is as much to do as another click.
        const double keep = valueOf(x.next[b]) * (m_nodes[x.node].hops >> b & 1 ? kEffort * kEffort : 1);
        double aim = 0, bestShare = 0; int bestAt = -1;
        Vertex const* at = &x;
        for (int j = 0, hops = 0; j <= 2 * kReach; ++hops) {
            double weight = 0;
            for (int k = 0; k < m_layers[m_layerOf[at->node]].length; ++k, ++j) if (j <= 2 * kReach) weight += noise()[j];
            const double share = weight * valueOf(at->next[!b]);
            aim += share;
            if (share > bestShare) { bestShare = share; bestAt = hops; }
            if (at->next[b] < 0) { if (at->next[b] == kGoal) for (; j <= 2 * kReach; ++j) aim += noise()[j]; break; }
            at = &m_graph[at->next[b]];
        }
        aim *= kEffort; // the play shown should do nothing unnecessary, but not depend on a single step for that
        // Things far ahead fade out. Otherwise the chances of a long part would become too small to compare.
        x.value = std::pow(std::max(keep, aim), 0.9995);
        x.aim = keep >= aim ? -1 : bestAt;
    }

    int layerAt(int tick) const {
        auto it = std::upper_bound(m_layers.begin(), m_layers.end(), tick, [](int t, Layer const& l) { return t < l.tick; });
        return (int)(it - m_layers.begin()) - 1;
    }

    // Vertex that stands for an exactly simulated state, or -1. `tick` must be a layer boundary.
    int lookup(State const& s, int tick, int stage) const {
        const int at = layerAt(tick);
        if (at < 0 || m_layers[at].tick != tick) return -1;
        Layer const& l = m_layers[at];
        const double rank = rankOf(s);
        int best = -1; double bestScore = 1e9;
        auto find = [&](uint64_t key, double penalty) {
            for (auto it = std::lower_bound(l.index.begin(), l.index.end(), std::make_pair(key, -1)); it != l.index.end() && it->first == key; ++it) {
                const int v = vertexOf(stage, it->second);
                if (v < 0 || m_graph[v].value <= 0) continue;
                const double score = penalty + std::fabs(rankOf(stateOf(it->second)) - rank);
                if (score < bestScore) { bestScore = score; best = v; }
            }
        };
        // A more rested player can do all that a more tired one can.
        const int rest = !tired(s.p1);
        for (int more = 0; more <= rest && best < 0; ++more) find(stateKey(s, l.scale, tick, 0, 0, 0, more), 0);
        if (best >= 0) return best;
        // Merging may have moved the stored state across a cell border, or in a jump or fall to the
        // one a step earlier or later.
        for (int late : {0, 1, -1}) {
            State moved = s;
            if (late) {
                if (flyingMode(s.p1.mode) || s.p1.grounded || s.dual) break;
                moved.p1.y += (float)(late * s.p1.vy * 0.225);
                moved.p1.vy -= late * 0.216 * s.p1.dir() * (s.p1.mode == Mode::Ball || s.p1.mode == Mode::Spider ? 0.6 : 1);
            }
            for (int dx : {0, -1, 1}) {
                for (int dy = -1; dy <= 1; ++dy) for (int dv = -1; dv <= 1; ++dv) for (int more = 0; more <= rest; ++more) find(stateKey(moved, l.scale, tick, dy, dv, dx, more), 1);
                if (best >= 0) return best;
            }
        }
        return best;
    }

    // Plays the policy on the exact simulation and looks the state up again at every layer, so
    // merging errors cannot add up. Returns whether the end (or `limit` steps) was reached.
    bool follow(State s, int vertex, std::vector<char>& buttons, int limit = 1 << 30) {
        int wait = -1;
        while ((int)buttons.size() < limit) {
            Vertex const& v = m_graph[vertex];
            Layer const& l = m_layers[m_layerOf[v.node]];
            const int b = s.p1.button;
            if (wait < 0) wait = v.aim;
            int k = wait == 0 ? !b : b;
            if (wait >= 0) --wait;
            if (v.next[k] == kDead) { k = !k; wait = -1; if (v.next[k] == kDead) return false; }
            // The stored neighbour may survive an input that kills the exact state, so try both.
            State moved; bool alive = false;
            for (int attempt = 0; attempt < 2 && !alive; ++attempt) {
                if (attempt) { k = !k; wait = -1; if (v.next[k] == kDead) return false; }
                moved = s;
                for (int i = 0; i < l.length && !moved.dead() && !m_sec.reached(moved); ++i) {
                    m_sim.step(moved, k, m_sec.startTick + l.tick + i);
                    buttons.push_back((char)k);
                }
                alive = !moved.dead();
                if (!alive) buttons.resize(buttons.size() - l.length > buttons.size() ? 0 : buttons.size() - l.length);
            }
            if (!alive) return false;
            s = moved;
            if (m_sec.reached(s)) return true;
            const int next = v.next[k];
            if (next == kGoal) { // the merged state was a little further along: coast to the end
                for (int i = 0; i < 12 && !s.dead(); ++i) {
                    if (m_sec.reached(s)) return true;
                    m_sim.step(s, k, m_sec.startTick + l.tick + l.length + i);
                    buttons.push_back((char)k);
                }
                return !s.dead() && m_sec.reached(s);
            }
            const int stage = m_graph[next].stage, tick = l.tick + l.length;
            int real = lookup(s, tick, stage);
            if (real < 0 && stage > 0) real = lookup(s, tick, stage - 1);
            if (real < 0 && stage + 1 < (int)m_stages.size()) real = lookup(s, tick, stage + 1);
            vertex = real >= 0 ? real : next;
        }
        return true;
    }

    // Fallback for long, tight parts: carries several exact plays along and keeps the ones the
    // policy rates best.
    bool beam(State const& from, int startVertex, std::vector<char>& buttons, size_t width = 40) {
        struct Item { State s; int vertex; int history; double value; };
        struct Step { int previous; char button; int length; };
        std::vector<Step> steps;
        std::vector<Item> now{{from, startVertex, -1, 1}}, next;
        const bool wide = width > 100;   // one play for every state of the graph
        std::unordered_set<int> taken;
        for (int layer = m_layerOf[m_graph[startVertex].node]; layer < (int)m_layers.size() && !now.empty(); ++layer) {
            Layer const& l = m_layers[layer];
            next.clear();
            for (auto const& it : now) for (int k = 0; k < 2; ++k) {
                Item n = it;
                int used = 0;
                for (; used < l.length && !n.s.dead() && !m_sec.reached(n.s); ++used) m_sim.step(n.s, k, m_sec.startTick + l.tick + used);
                if (n.s.dead()) continue;
                steps.push_back({it.history, (char)k, used});
                n.history = (int)steps.size() - 1;
                const int stage = m_graph[it.vertex].stage;
                if (m_sec.reached(n.s)) {
                    if (stage < (int)m_stages.size() - 1) continue;
                    buttons.clear();
                    for (int h = n.history; h >= 0; h = steps[h].previous) buttons.insert(buttons.end(), steps[h].length, steps[h].button);
                    std::reverse(buttons.begin(), buttons.end());
                    return true;
                }
                const int planned = m_graph[it.vertex].next[k];
                n.vertex = -1;
                if (planned >= 0) n.vertex = lookup(n.s, l.tick + l.length, m_graph[planned].stage);
                if (n.vertex < 0) n.vertex = lookup(n.s, l.tick + l.length, stage);
                if (n.vertex < 0) continue;
                n.value = m_graph[n.vertex].value;
                next.push_back(n);
            }
            std::sort(next.begin(), next.end(), [](Item const& a, Item const& b) { return a.value > b.value; });
            // Drop near copies, keep the best.
            now.clear(); taken.clear();
            for (auto const& n : next) {
                bool copy = wide && !taken.insert(n.vertex).second;
                if (wide) { if (!copy) now.push_back(n); if (now.size() >= width) break; continue; }
                for (auto const& o : now) copy |= std::fabs(o.s.p1.y - n.s.p1.y) < 0.3f && std::fabs(o.s.p1.vy - n.s.p1.vy) < 0.05 && o.s.p1.button == n.s.p1.button && o.vertex == n.vertex;
                if (!copy) now.push_back(n);
                if (now.size() >= width) break;
            }
        }
        return false;
    }

    inline static thread_local std::vector<State> m_states;
    void record(std::vector<char> const& buttons, Group& g) {
        State s = m_sec.start;
        m_states.assign(1, s);
        auto point = [&](int transitions) {
            g.path.push_back({s.p1.worldX(), s.p1.worldY(), s.p2.worldX(), s.p2.worldY(), s.p1.mode, s.dual, s.p1.button, s.p1.mini, s.p1.flipped, s.p1.speed, transitions});
        };
        g.path.clear(); g.inputs.clear(); g.events.clear(); g.eventTicks.clear(); g.clicks = g.steps = 0;
        point(0);
        bool button = s.p1.button;
        for (size_t i = 0; i < buttons.size(); ++i) {
            if ((bool)buttons[i] != button) {
                button = buttons[i];
                g.inputs.push_back({(int)i, button, 0, 0, false});
                g.clicks += button;
            }
            StepInfo info;
            m_sim.step(s, button, m_sec.startTick + (int)i, &info);
            for (int e = 0; e < info.count; ++e) { g.events.push_back(info.events[e]); g.eventTicks.push_back((int)i); }
            point(info.transitions);
            m_states.push_back(s);
            if (!g.steps && m_sec.reached(s, -m_opt.beyondEnd)) g.steps = (int)i + 1;
        }
        if (!g.steps) g.steps = (int)buttons.size();
    }

    // Timing window: how far one input can move, with everything before it unchanged and
    // everything after it free to adapt within the same type of play.
    // Inputs are moved to the middle of their window on the way.
    void measure(std::vector<char>& buttons, Group& g) {
        record(buttons, g);
        std::vector<InputTiming> done;
        for (size_t k = 0; k < g.inputs.size(); ++k) {
            measureOne(buttons, g, k);
            const InputTiming in = g.inputs[k];
            const int middle = in.tick + (in.late - in.early) / 2;
            if (std::abs(middle - in.tick) >= 3) {
                auto moved = moveInput(buttons, g.inputs[k], middle);
                if (!moved.empty()) {
                    done.assign(g.inputs.begin(), g.inputs.begin() + k);
                    record(moved, g);
                    if (k < g.inputs.size() && g.inputs[k].tick == middle) {
                        buttons = std::move(moved);
                        std::copy(done.begin(), done.end(), g.inputs.begin());
                        InputTiming& m = g.inputs[k];
                        m.early = in.early + middle - in.tick; m.late = in.late - (middle - in.tick); m.free = in.free;
                    } else { record(buttons, g); std::copy(done.begin(), done.end(), g.inputs.begin()); g.inputs[k] = in; }
                }
            }
        }
    }

    // The same play with one input moved and everything after it planned again; empty if it fails.
    std::vector<char> moveInput(std::vector<char> const& buttons, InputTiming const& in, int to, int holdUntil = 0) {
        int t = std::min(in.tick, to);
        State s = m_states[t];
        std::vector<char> out(buttons.begin(), buttons.begin() + t), rest;
        auto run = [&](bool b) { m_sim.step(s, b, m_sec.startTick + t); out.push_back(b); ++t; return !s.dead() && !m_sec.reached(s); };
        while (t < to) if (!run(!in.press)) return {};
        if (!run(in.press)) return {};
        while (t < m_layers.back().tick && (t < holdUntil || m_layers[layerAt(t)].tick != t)) if (!run(in.press)) return {};
        for (int stage = (int)m_stages.size() - 1; stage >= 0; --stage) {
            int v = lookup(s, t, stage);
            if (v < 0 || !sameProgress(out, stage)) continue;
            rest.clear();
            if (!follow(s, v, rest) && !beam(s, v, rest, 8)) continue;
            out.insert(out.end(), rest.begin(), rest.end());
            return out;
        }
        return {};
    }

    // Inputs, with every jump made by holding on counted like a click.
    static size_t effort(Group const& g) {
        size_t n = g.inputs.size();
        for (size_t k = 0; k < g.events.size(); ++k) if (g.events[k].kind == EventKind::Jump && g.eventTicks[k] > 0 && g.path[g.eventTicks[k]].button) n += 2;
        return n;
    }

    // Removes short taps that a player would not need.
    void simplify(std::vector<char>& buttons, Group& g) {
        record(buttons, g);
        int budget = 80;
        for (size_t k = 0; k + 1 < g.inputs.size() && budget > 0;) {
            const InputTiming a = g.inputs[k], b = g.inputs[k + 1];
            if (b.tick - a.tick > 90) { ++k; continue; }
            --budget;
            // Skip both inputs: hold the old button until `b`, then plan the rest again.
            InputTiming hold = a; hold.press = !a.press;
            auto shorter = moveInput(buttons, hold, a.tick, b.tick);
            const size_t before = effort(g);
            if (!shorter.empty()) {
                record(shorter, g);
                if (effort(g) < before) { buttons = std::move(shorter); continue; }
                record(buttons, g);
            }
            ++k;
        }
    }

    // Whether the inputs so far have produced the events of exactly `stage` stages.
    bool sameProgress(std::vector<char> const& buttons, int stage) {
        return m_expected.size() <= (size_t)stage || countEvents(buttons) == m_expected[stage];
    }
    int countEvents(std::vector<char> const& buttons) {
        State s = m_sec.start; int count = 0;
        for (size_t i = 0; i < buttons.size(); ++i) {
            StepInfo info; m_sim.step(s, buttons[i], m_sec.startTick + (int)i, &info);
            if (!m_sec.reached(s, -m_opt.quietDistance)) for (int e = 0; e < info.count; ++e) count += definesType(info.events[e].kind);
        }
        return count;
    }
    inline static thread_local std::vector<int> m_expected; // events (without routes) done at the start of each stage

    void measureOne(std::vector<char> const& buttons, Group& g, size_t k) {
        const int kMax = 60;
        std::vector<char> scratch;
        std::vector<int> stageAt(buttons.size() + 1, 0);
        { // stage of the play at every step
            int stage = 0;
            for (size_t i = 0; i <= buttons.size(); ++i) {
                if (const int at = layerAt((int)i); m_layers[at].tick == (int)i && lookup(m_states[i], (int)i, stage) < 0)
                    for (int up = stage + 1; up < std::min(stage + 4, (int)m_stages.size()); ++up) if (lookup(m_states[i], (int)i, up) >= 0) { stage = up; break; }
                stageAt[i] = stage;
            }
        }
        {
            InputTiming& in = g.inputs[k];
            const int lo = k ? g.inputs[k - 1].tick + 1 : 0;
            auto works = [&](int at) {
                // State just before the earlier of the two timings, then hold until `at`.
                int t = std::min(at, in.tick);
                State s = m_states[t];
                // The click limit is about what a play needs, not about how exactly it must be timed.
                s.p1.strain = s.p1.wait = 0;
                for (; t < at; ++t) { m_sim.step(s, !in.press, m_sec.startTick + t); if (s.dead()) return false; if (m_sec.reached(s)) return true; }
                m_sim.step(s, in.press, m_sec.startTick + t);
                if (s.dead()) return false;
                if (m_sec.reached(s)) return true;
                ++t;
                for (; t < m_layers.back().tick && m_layers[layerAt(t)].tick != t; ++t) {
                    m_sim.step(s, in.press, m_sec.startTick + t);
                    if (s.dead()) return false;
                    if (m_sec.reached(s)) return true;
                }
                auto joins = [&](State const& from, int at) {
                    const int around = stageAt[std::min<size_t>(at, stageAt.size() - 1)];
                    for (int d : {0, 1, -1}) {
                        int stage = around + d;
                        if (stage < 0 || stage >= (int)m_stages.size()) continue;
                        int v = lookup(from, at, stage);
                        if (v < 0) continue;
                        scratch.clear();
                        if (follow(from, v, scratch, 40)) return true; // confirm on the exact simulation
                    }
                    return false;
                };
                if (joins(s, t)) return true;
                // A state that merging left out may still get back to known ones a little later.
                std::vector<State> now{s}, next;
                for (int layer = layerAt(t), turn = 0; turn < 24 && layer + 1 < (int)m_layers.size() && !now.empty(); ++layer, ++turn) {
                    Layer const& l = m_layers[layer];
                    next.clear();
                    for (State const& from : now) for (int k = 0; k < 2; ++k) {
                        State n = from;
                        for (int i = 0; i < l.length && !n.dead() && !m_sec.reached(n); ++i) m_sim.step(n, k, m_sec.startTick + l.tick + i);
                        if (n.dead()) continue;
                        if (m_sec.reached(n)) return true;
                        const bool copy = std::any_of(next.begin(), next.end(), [&](State const& o) { return std::fabs(o.p1.y - n.p1.y) < 1 && std::fabs(o.p1.vy - n.p1.vy) < 0.2 && o.p1.button == n.p1.button; });
                        if (!copy && next.size() < 24) next.push_back(n);
                    }
                    std::swap(now, next);
                    if (turn % 6 == 5) for (State const& n : now) if (joins(n, l.tick + l.length)) return true;
                }
                return false;
            };
            while (in.early < kMax && in.tick - in.early - 1 >= lo && works(in.tick - in.early - 1)) ++in.early;
            while (in.late < kMax && in.tick + in.late + 1 < (int)buttons.size() && works(in.tick + in.late + 1)) ++in.late;
            in.free = in.late >= kMax || in.early + in.late >= kMax * 3 / 2;
        }
    }
};

} // namespace

SearchResult findPlays(Simulator const& sim, Section const& section, SearchOptions const& options,
                       Progress const& progress, std::atomic<bool> const* cancel) {
    // Several searches can be necessary; the progress of all of them together never goes back.
    float shown = 0, from = 0, share = 1;
    const Progress tell = [&](float f) { if (float at = from + share * f; progress && at > shown) progress(shown = at); };
    auto search = [&](Simulator const& with, float beyond, float endX, int count, SearchOptions opt) {
        Section s = section; s.endX = endX + (s.endLeft ? -beyond : beyond);
        opt.beyondEnd = beyond;
        opt.quietDistance = options.quietDistance + beyond;
        return Finder(with, s, opt, tell, cancel).run(count);
    };
    SearchOptions first = options;
    if (first.maxSeconds <= 0) first.maxSeconds = std::min(180.f, 30 + std::fabs(section.endX - section.start.p1.x) / (60 * sim.physics.xSpeed[section.start.p1.speed]));
    // Look a little past the end, so that finishes that die right after it do not count. If that
    // is impossible, use the plain end.
    SearchResult best = search(sim, options.beyondEnd, section.endX, options.maxGroups, first);
    double seconds = best.seconds;
    auto good = [&] { return !best.groups.empty() || best.cancelled; };
    if (!good() && (best.reachable || (best.furthestX - section.endX) * (section.endLeft ? -1 : 1) > -options.beyondEnd)) {
        from = shown; share = 0.9f - from;
        SearchResult r = search(sim, 0, section.endX, options.maxGroups, first);
        seconds += r.seconds;
        if (!r.groups.empty() || r.furthestTick >= best.furthestTick) best = std::move(r);
    }
    if (!good()) {
        SearchOptions quick = first;
        quick.maxWork /= 4; quick.maxSeconds /= 4;
        if (sim.clickCost > 0) { // is it only a matter of clicking faster?
            from = shown; share = 0.95f - from;
            Simulator tireless = sim; tireless.clickCost = 0;
            SearchResult r = search(tireless, 0, section.endX, 1, quick);
            seconds += r.seconds;
            best.tooFast = !r.groups.empty();
            best.cancelled |= r.cancelled;
        }
        if (!section.endSideways && !section.endTurns && !best.cancelled) { // show how far one gets
            from = shown; share = 1 - from;
            quick.maxWork = 1;
            for (float back : {5.f, 60.f, 300.f}) {
                const float x = best.furthestX - (section.endLeft ? -back : back);
                if ((x - section.start.p1.x) * (section.endLeft ? -1 : 1) <= 0) break;
                SearchResult r = search(sim, 0, x, 1, quick);
                seconds += r.seconds;
                if (r.groups.empty()) continue;
                best.attempt = std::move(r.groups[0]);
                break;
            }
        }
    }
    best.seconds = seconds;
    return best;
}

} // namespace gdp
