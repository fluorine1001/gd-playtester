#include "Search.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <queue>
#include <thread>
#include <unordered_map>

namespace gdp {
namespace {

constexpr int kDead = -1, kGoal = -2;

struct Node {
    Player p1;
    int second = -1;              // index of the second player while dual
    int acts = 0;                 // index of the triggers set off so far
    uint8_t turns = 0;
    int child[2] = {kDead, kDead};
    uint32_t label[2] = {0, 0};   // index into the label table, 0 = nothing happened
    uint32_t livesFor = 0;        // steps the player can still survive, capped
    bool alive = false;           // can reach the end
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
        | (uint64_t)p.buffered << 14 | (uint64_t)p.fresh << 15 | (uint64_t)p.dashing << 16 | (uint64_t)p.onSlope << 18;
    flags |= (uint64_t)p.left << 41 | (uint64_t)p.sideways << 42 | (uint64_t)p.noHold << 43;
    if (p.mode == Mode::Robot && p.rising)
        flags |= (uint64_t)p.robotReleased << 17 | (uint64_t)(p.robotReleased ? 0 : p.robotTime * 40) << 20;
    if (p.mode == Mode::Ship) flags |= (uint64_t)(p.cooldown > 0) << 40; // taps here often come close together
    h = mix(h, flags);
    h = mix(h, (uint64_t)(int64_t)p.floor * 4096 + (p.grounded ? p.surface : 0));
    int recent = 0; // order does not matter
    for (int u : p.used) recent += u * 7919;
    return mix(h, (uint64_t)recent);
}

// Orders the states of one cell; the two extremes of every cell are kept.
double rankOf(State const& s) { return s.p1.vy + 0.05 * s.p1.y; }


bool flyingMode(Mode m) {
    return m == Mode::Ship || m == Mode::Ufo || m == Mode::Wave || m == Mode::Swing;
}

class Finder {
public:
    Finder(Simulator const& sim, Section const& sec, SearchOptions const& opt, Progress const& prog, std::atomic<bool> const* cancel)
        : m_sim(sim), m_sec(sec), m_opt(opt), m_progress(prog), m_cancel(cancel) {}

    SearchResult run() {
        auto t0 = std::chrono::steady_clock::now();
        m_labels.push_back({});
        explore();
        if (!stopped()) {
            prune();
            if (m_result.reachable && !stopped()) { findRoutes(); listGroups(); }
        }
        m_result.cancelled = stopped();
        m_result.nodes = (int)m_nodes.size();
        m_result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        return std::move(m_result);
    }

private:
    Simulator const& m_sim;
    Section const& m_sec;
    SearchOptions const& m_opt;
    Progress const& m_progress;
    std::atomic<bool> const* m_cancel;
    SearchResult m_result;
    std::vector<Node> m_nodes;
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
    uint64_t stateKey(State const& s, float scale, int tick, int dy = 0, int dv = 0, int dx = 0) const {
        uint64_t h = playerKey(s.p1, scale, (uint64_t)s.dual | (uint64_t)s.turns << 1, dy, dv, dx);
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
        m_nodes.emplace_back(); m_layerOf.push_back(layer);
        setState((int)m_nodes.size() - 1, s);
        return (int)m_nodes.size() - 1;
    }
    int tickOf(int n) const { return m_layers[m_layerOf[n]].tick; }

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
    // Held input for several steps at once is precise enough while every state flies smoothly.
    int layerLength(Layer const& l) const {
        int length = m_opt.flyingStep;
        for (int n = l.begin; n < l.end && length > 1; ++n) {
            Mode m = m_nodes[n].p1.mode;
            if (m == Mode::Ufo) length = std::min(length, 2);
            else if (m != Mode::Ship && m != Mode::Swing) length = 1;
        }
        return length;
    }

    void explore() {
        struct Cell { int low, high; double lowRank, highRank; };
        struct Edge { int node, input; uint64_t key; double rank; uint8_t cooldown; };
        m_nodes.reserve(1 << 20);
        addNode(m_sec.start, 0);
        Layer first; first.end = 1; first.index = {{stateKey(m_sec.start, 1, 0), 0}};
        first.length = layerLength(first);
        m_layers.push_back(first);
        std::unordered_map<uint64_t, Cell> cells;
        std::vector<Edge> edges;
        const float distance = std::fabs(m_sec.endX - m_sec.start.p1.x);
        const float speed = m_sim.physics.xSpeed[m_sec.start.p1.speed] * 60 / kTps;
        const float expected = std::max(60.f, distance / speed); // steps, for the progress bar only
        double best = m_sec.progress(m_sec.start);
        float scale = 1; int bestTick = 0;
        for (int t = 0;; ++t) {
            if ((t & 15) == 0) { if (stopped()) return; report(0.7f * std::min(1.f, m_layers[t].tick / expected)); }
            const Layer cur = m_layers[t];
            if (cur.begin == cur.end || cur.tick >= m_opt.maxTicks) break;
            if ((int)m_nodes.size() > m_opt.maxNodes) { m_result.coarse = true; break; }
            cells.clear(); edges.clear();
            Layer next; next.begin = cur.end; next.scale = scale; next.tick = cur.tick + cur.length;
            std::vector<Event> events;
            for (int n = cur.begin; n < cur.end; ++n) {
                for (int input = 0; input < 2; ++input) {
                    State s = stateOf(n);
                    events.clear();
                    bool goal = false;
                    for (int k = 0; k < cur.length && !s.dead() && !goal; ++k) {
                        StepInfo info;
                        m_sim.step(s, input, m_sec.startTick + cur.tick + k, &info);
                        if (!m_sec.reached(s, -m_opt.quietDistance)) events.insert(events.end(), info.events.begin(), info.events.begin() + info.count);
                        goal = !s.dead() && m_sec.reached(s);
                    }
                    if (s.dead()) continue;
                    m_nodes[n].label[input] = labelOf(events);
                    if (double at = m_sec.progress(s); at > best) { best = at; bestTick = cur.tick; }
                    if (goal) { m_nodes[n].child[input] = kGoal; continue; }
                    const uint64_t key = stateKey(s, scale, next.tick);
                    const double rank = rankOf(s);
                    edges.push_back({n, input, key, rank, s.p1.cooldown});
                    auto it = cells.find(key);
                    if (it == cells.end()) { int c = addNode(s, t + 1); cells.emplace(key, Cell{c, c, rank, rank}); continue; }
                    Cell& c = it->second;
                    if (rank < c.lowRank - 0.01) {
                        if (c.low == c.high) c.low = addNode(s, t + 1); else setState(c.low, s);
                        c.lowRank = rank;
                    } else if (rank > c.highRank + 0.01) {
                        if (c.low == c.high) c.high = addNode(s, t + 1); else setState(c.high, s);
                        c.highRank = rank;
                    }
                }
            }
            for (auto const& e : edges) {
                Cell const& c = cells.at(e.key);
                const int child = e.rank - c.lowRank <= c.highRank - e.rank ? c.low : c.high;
                m_nodes[e.node].child[e.input] = child;
                // Merged states take the shortest click pause, so that no type is lost here. Plays
                // that turn out to need faster clicking fail the exact simulation later.
                Player& kept = m_nodes[child].p1;
                kept.cooldown = std::min(kept.cooldown, e.cooldown);
            }
            next.end = (int)m_nodes.size();
            for (auto const& [key, c] : cells) { next.index.push_back({key, c.low}); if (c.high != c.low) next.index.push_back({key, c.high}); }
            std::sort(next.index.begin(), next.index.end());
            next.length = layerLength(next);
            const int size = next.end - next.begin;
            m_layers.push_back(std::move(next));
            if (size > m_opt.maxLayer) { scale = std::min(scale * 1.2f, 8.f); m_result.coarse |= scale > 3.f; }
            else if (size < m_opt.maxLayer / 2) scale = std::max(1.f, scale / 1.1f);
            if (cur.tick - bestTick > m_opt.stallTicks) break;
        }
        m_result.furthestTick = bestTick;
        m_result.ticks = m_layers.back().tick;
    }

    // ---- 2. pruning --------------------------------------------------------------------------
    void prune() {
        const uint32_t horizon = kTps * 35 / 100;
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
            int fine = 0, lost = 0;
            for (int n = l.begin; n < l.end; ++n)
                if (m_nodes[n].alive) fine++; else if (m_nodes[n].livesFor >= horizon) lost++;
            m_result.trap.resize(l.tick + l.length, fine + lost ? (float)lost / (fine + lost) : 0.f);
        }
    }

    std::vector<int> m_remaining; // fewest events still needed to reach the end

    bool usable(int c) const { return c == kGoal || (c >= 0 && m_nodes[c].alive); }

    // ---- 3a. routes of flying modes ------------------------------------------------------------
    // Living states of a step are clustered by height. When a cluster splits around an obstacle,
    // the steps leading into each part get a route label.
    void findRoutes() {
        const float kGap = 15.f;
        const int kPersist = 12;   // a split must last this many layers to count as a different route
        std::vector<int> cluster(m_nodes.size(), -1);
        struct Cluster { int layer; std::vector<int> next, prev; int size = 0; };
        std::vector<Cluster> clusters;
        std::vector<int> order;
        for (int t = 0; t < (int)m_layers.size(); ++t) {
            order.clear();
            for (int n = m_layers[t].begin; n < m_layers[t].end; ++n)
                if (m_nodes[n].alive && flyingMode(m_nodes[n].p1.mode)) order.push_back(n);
            std::sort(order.begin(), order.end(), [&](int a, int b) { return m_nodes[a].p1.y < m_nodes[b].p1.y; });
            for (size_t i = 0; i < order.size(); ++i) {
                if (i == 0 || m_nodes[order[i]].p1.y - m_nodes[order[i - 1]].p1.y > kGap)
                    clusters.push_back({t, {}, {}, 0});
                cluster[order[i]] = (int)clusters.size() - 1;
                clusters.back().size++;
            }
        }
        auto link = [](std::vector<int>& v, int x) { if (std::find(v.begin(), v.end(), x) == v.end()) v.push_back(x); };
        for (int n = 0; n < (int)m_nodes.size(); ++n) {
            if (cluster[n] < 0) continue;
            for (int c : m_nodes[n].child)
                if (c >= 0 && cluster[c] >= 0) { link(clusters[cluster[n]].next, cluster[c]); link(clusters[cluster[c]].prev, cluster[n]); }
        }
        // Only splits whose branches stay apart are routes.
        auto lasting = [&](Cluster const& from) {
            std::vector<std::vector<int>> branch;
            for (int c : from.next) branch.push_back({c});
            for (int k = 0; k < kPersist; ++k) {
                for (auto& b : branch) {
                    std::vector<int> n;
                    for (int c : b) for (int d : clusters[c].next) link(n, d);
                    if (n.empty()) return true;
                    b = n;
                }
                for (size_t i = 0; i < branch.size(); ++i)
                    for (size_t j = i + 1; j < branch.size(); ++j)
                        for (int c : branch[i]) if (std::find(branch[j].begin(), branch[j].end(), c) != branch[j].end()) return false;
            }
            return true;
        };
        std::vector<char> splits(clusters.size(), 0);
        for (size_t c = 0; c < clusters.size(); ++c) splits[c] = clusters[c].next.size() > 1 && lasting(clusters[c]);
        for (int n = 0; n < (int)m_nodes.size(); ++n) {
            if (cluster[n] < 0 || !splits[cluster[n]]) continue;
            for (int i = 0; i < 2; ++i) {
                int c = m_nodes[n].child[i];
                if (c < 0 || cluster[c] < 0) continue;
                auto const& siblings = clusters[cluster[n]].next;
                std::vector<int> byHeight = siblings; // cluster ids of one layer already ascend with height
                std::sort(byHeight.begin(), byHeight.end());
                int rank = (int)(std::find(byHeight.begin(), byHeight.end(), cluster[c]) - byHeight.begin());
                auto events = m_labels[m_nodes[n].label[i]];
                events.push_back({EventKind::Route, clusters[cluster[n]].layer * 16 + rank});
                m_nodes[n].label[i] = labelOf(events);
            }
        }
    }

    // ---- 3b. listing the types -------------------------------------------------------------------
    struct Stage {
        std::vector<int> entry;       // states right after the event that opened this stage
        std::shared_ptr<Stage> parent;
        uint32_t label = 0;
        double cost = 0;              // so far
        double bound = 0;             // cost of the best type that starts like this
        bool goal = false;
        int depth = 0;
    };
    using StagePtr = std::shared_ptr<Stage>;

    // Types are worked out on several threads; everything marked thread_local is scratch space for one type.
    inline static thread_local std::vector<int> m_mark;
    inline static thread_local int m_stamp = 0;

    // Everything reachable from `entry` without a new event.
    std::vector<int> flood(std::vector<int> const& entry) {
        if (m_mark.size() != m_nodes.size()) m_mark.assign(m_nodes.size(), 0);
        ++m_stamp;
        std::vector<int> out;
        for (int n : entry) if (m_mark[n] != m_stamp) { m_mark[n] = m_stamp; out.push_back(n); }
        for (size_t i = 0; i < out.size(); ++i) {
            Node const& node = m_nodes[out[i]];
            for (int k = 0; k < 2; ++k) {
                int c = node.child[k];
                if (node.label[k] == 0 && c >= 0 && m_nodes[c].alive && m_mark[c] != m_stamp) { m_mark[c] = m_stamp; out.push_back(c); }
            }
        }
        return out;
    }

    void listGroups() {
        auto worse = [](StagePtr const& a, StagePtr const& b) { return a->bound > b->bound; };
        std::priority_queue<StagePtr, std::vector<StagePtr>, decltype(worse)> open(worse);
        auto root = std::make_shared<Stage>(); root->entry = {0};
        open.push(root);
        std::vector<StagePtr> found;
        int expansions = 0;
        while (!open.empty() && (int)found.size() < m_opt.maxGroups && expansions < m_opt.maxExpansions) {
            StagePtr s = open.top(); open.pop();
            if (s->goal) { found.push_back(s); continue; }
            if ((++expansions & 15) == 0) { if (stopped()) return; report(0.75f + 0.1f * found.size() / m_opt.maxGroups); }
            std::unordered_map<uint32_t, std::vector<std::pair<int, int>>> exits; // label -> (tick, state after)
            bool finishes = false;
            for (int n : flood(s->entry)) {
                Node const& node = m_nodes[n];
                for (int k = 0; k < 2; ++k) {
                    if (!usable(node.child[k])) continue;
                    if (node.label[k] == 0) finishes |= node.child[k] == kGoal;
                    else exits[node.label[k]].push_back({m_layerOf[n], node.child[k]});
                }
            }
            auto child = [&](uint32_t label, double cost) {
                auto c = std::make_shared<Stage>();
                c->parent = s; c->label = label; c->cost = c->bound = s->cost + cost; c->depth = s->depth + 1;
                return c;
            };
            if (finishes) { auto g = child(0, 0); g->goal = true; open.push(g); }
            for (auto& [label, list] : exits) {
                std::sort(list.begin(), list.end());
                // A pause in the possible timings separates two types.
                for (size_t i = 0; i < list.size();) {
                    size_t j = i + 1; int ticks = 1; bool ends = list[i].second == kGoal;
                    while (j < list.size() && list[j].first - list[j - 1].first <= 2) {
                        ticks += list[j].first != list[j - 1].first; ends |= list[j].second == kGoal; ++j;
                    }
                    // The first few types are the ones with the fewest clicks and the widest timings.
                    auto c = child(label, 1.0 + 2.0 / (ticks * m_layers[list[i].first].length));
                    for (size_t k = i; k < j; ++k) if (list[k].second >= 0) c->entry.push_back(list[k].second);
                    std::sort(c->entry.begin(), c->entry.end());
                    c->entry.erase(std::unique(c->entry.begin(), c->entry.end()), c->entry.end());
                    c->bound = c->cost;
                    if (ends) { auto g = std::make_shared<Stage>(*c); g->goal = true; open.push(g); }
                    int rest = 1 << 20;
                    for (int n : c->entry) rest = std::min(rest, m_remaining[n]);
                    c->bound += rest;
                    if (!c->entry.empty()) open.push(c);
                    i = j;
                }
            }
        }
        m_result.complete = open.empty();
        std::vector<Group> solved(found.size());
        std::vector<char> known(found.size(), 0);
        std::atomic<size_t> next{0}, done{0};
        auto work = [&] {
            m_mark.clear();
            for (size_t i; (i = next++) < found.size() && !stopped();) {
                known[i] = solve(found[i], solved[i]);
                report(0.85f + 0.15f * ++done / found.size());
            }
        };
        const size_t helpers = std::min<size_t>(std::clamp(std::thread::hardware_concurrency(), 2u, 8u) - 1, found.size());
        std::vector<std::thread> threads;
        for (size_t i = 1; i < helpers; ++i) threads.emplace_back(work);
        work();
        for (auto& t : threads) t.join();
        for (size_t i = 0; i < found.size(); ++i) {
            if (!known[i]) continue;
            if (solved[i].exact) m_result.groups.push_back(std::move(solved[i])); else ++m_result.unconfirmed;
        }
    }

    // ---- 4. a comfortable play for one type -------------------------------------------------------
    struct Vertex { int node, stage; int next[2] = {kDead, kDead}; double value = 0; int aim = -1; };
    inline static thread_local std::vector<Vertex> m_graph;
    inline static thread_local std::vector<std::unordered_map<int, int>> m_vertexOf; // per stage: node -> vertex

    bool solve(StagePtr const& last, Group& g) {
        std::vector<StagePtr> chain;
        for (StagePtr s = last; s; s = s->parent) chain.push_back(s);
        std::reverse(chain.begin(), chain.end());
        const bool endsOnEvent = last->label != 0;           // the last event also crosses the finish
        const int stages = (int)chain.size() - 1;            // the goal marker opens no stage
        m_graph.clear(); m_vertexOf.assign(stages, {});
        for (int i = 0; i < stages; ++i)
            for (int n : flood(chain[i]->entry)) { m_vertexOf[i][n] = (int)m_graph.size(); m_graph.push_back({n, i}); }
        for (int i = 1; i <= stages; ++i)
            if (chain[i]->label) for (auto const& e : m_labels[chain[i]->label]) g.events.push_back(e);

        m_expected.assign(1, 0);
        for (int i = 1; i < stages; ++i) {
            int count = m_expected.back();
            for (auto const& e : m_labels[chain[i]->label]) count += e.kind != EventKind::Route;
            m_expected.push_back(count);
        }

        std::vector<int> order(m_graph.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = (int)i;
        std::sort(order.begin(), order.end(), [&](int a, int b) { return m_graph[a].node > m_graph[b].node; });
        for (int v : order) {
            Vertex& x = m_graph[v];
            Node const& node = m_nodes[x.node];
            for (int k = 0; k < 2; ++k) {
                int c = node.child[k];
                if (!usable(c)) continue;
                int stage = x.stage;
                if (node.label[k]) {
                    ++stage;
                    if (stage > stages || chain[stage]->label != node.label[k]) continue;
                    if (stage == stages) { if (endsOnEvent && c == kGoal) x.next[k] = kGoal; continue; }
                    if (c >= 0 && !std::binary_search(chain[stage]->entry.begin(), chain[stage]->entry.end(), c)) continue;
                }
                if (c == kGoal) { if (stage == stages - 1 && !endsOnEvent) x.next[k] = kGoal; continue; }
                auto it = m_vertexOf[stage].find(c);
                if (it != m_vertexOf[stage].end()) x.next[k] = it->second;
            }
            evaluate(x);
        }
        auto start = m_vertexOf[0].find(0);
        if (start == m_vertexOf[0].end() || m_graph[start->second].value <= 0) return false;

        std::vector<char> buttons;
        g.exact = follow(m_sec.start, start->second, buttons) || beam(start->second, buttons);
        if (!g.exact) return true;
        simplify(buttons, g);
        measure(buttons, g);
        return true;
    }

    // Value of a state: chance that a player with some timing noise finishes from here when
    // aiming as well as possible. Following it keeps every input in the middle of its window.
    static constexpr int kReach = 10;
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
        const double keep = valueOf(x.next[b]);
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
        aim *= 0.97; // between equal options, prefer fewer inputs
        x.value = std::max(keep, aim);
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
                auto v = m_vertexOf[stage].find(it->second);
                if (v == m_vertexOf[stage].end() || m_graph[v->second].value <= 0) continue;
                const double score = penalty + std::fabs(rankOf(stateOf(it->second)) - rank);
                if (score < bestScore) { bestScore = score; best = v->second; }
            }
        };
        find(stateKey(s, l.scale, tick), 0);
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
                for (int dy = -1; dy <= 1; ++dy) for (int dv = -1; dv <= 1; ++dv) find(stateKey(moved, l.scale, tick, dy, dv, dx), 1);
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
            if (real < 0 && stage + 1 < (int)m_vertexOf.size()) real = lookup(s, tick, stage + 1);
            vertex = real >= 0 ? real : next;
        }
        return true;
    }

    // Fallback for long, tight parts: carries several exact plays along and keeps the ones the
    // policy rates best.
    bool beam(int startVertex, std::vector<char>& buttons) {
        struct Item { State s; int vertex; int history; double value; };
        struct Step { int previous; char button; int length; };
        std::vector<Step> steps;
        std::vector<Item> now{{m_sec.start, startVertex, -1, 1}}, next;
        for (int layer = 0; layer < (int)m_layers.size() && !now.empty(); ++layer) {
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
                    if (stage < (int)m_vertexOf.size() - 1) continue;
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
            now.clear();
            for (auto const& n : next) {
                bool copy = false;
                for (auto const& o : now) copy |= std::fabs(o.s.p1.y - n.s.p1.y) < 0.3f && std::fabs(o.s.p1.vy - n.s.p1.vy) < 0.05 && o.s.p1.button == n.s.p1.button && o.vertex == n.vertex;
                if (!copy) now.push_back(n);
                if (now.size() >= 40) break;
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
        g.path.clear(); g.inputs.clear(); g.eventTicks.clear(); g.clicks = g.steps = 0;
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
            for (int e = 0; e < info.count; ++e) g.eventTicks.push_back((int)i);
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
        for (int stage = (int)m_vertexOf.size() - 1; stage >= 0; --stage) {
            int v = lookup(s, t, stage);
            if (v < 0 || !sameProgress(out, stage)) continue;
            rest.clear();
            if (!follow(s, v, rest)) continue;
            out.insert(out.end(), rest.begin(), rest.end());
            return out;
        }
        return {};
    }

    // Removes short taps that a player would not need.
    void simplify(std::vector<char>& buttons, Group& g) {
        record(buttons, g);
        int budget = 80;
        for (size_t k = 0; k + 1 < g.inputs.size() && budget > 0;) {
            const InputTiming a = g.inputs[k], b = g.inputs[k + 1];
            if (b.tick - a.tick > 30) { ++k; continue; }
            --budget;
            // Skip both inputs: hold the old button until `b`, then plan the rest again.
            InputTiming hold = a; hold.press = !a.press;
            auto shorter = moveInput(buttons, hold, a.tick, b.tick);
            const size_t before = g.inputs.size();
            if (!shorter.empty()) {
                record(shorter, g);
                if (g.inputs.size() < before) { buttons = std::move(shorter); continue; }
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
            if (!m_sec.reached(s, -m_opt.quietDistance)) count += info.count;
        }
        return count;
    }
    inline static thread_local std::vector<int> m_expected; // events (without routes) done at the start of each stage

    void measureOne(std::vector<char> const& buttons, Group& g, size_t k) {
        const int kMax = 60;
        std::vector<char> scratch;
        std::vector<int> stageAt(buttons.size() + 1, 0);
        { // stage of the play at every step
            size_t e = 0; int stage = 0;
            for (size_t i = 0; i <= buttons.size(); ++i) {
                stageAt[i] = stage;
                bool any = false;
                while (e < g.eventTicks.size() && g.eventTicks[e] == (int)i) { any = true; ++e; }
                stage += any;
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
                s.p1.cooldown = 0;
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
                const int around = stageAt[std::min<size_t>(t, stageAt.size() - 1)];
                for (int d : {0, 1, -1}) {
                    int stage = around + d;
                    if (stage < 0 || stage >= (int)m_vertexOf.size()) continue;
                    int v = lookup(s, t, stage);
                    if (v < 0) continue;
                    scratch.clear();
                    if (follow(s, v, scratch, 40)) return true; // confirm on the exact simulation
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
    // Look a little past the end, so that finishes that die right after it do not count. If that
    // is impossible, use the plain end. If nothing is found, search again in finer detail.
    SearchOptions opt = options;
    SearchResult best; double seconds = 0;
    for (int pass = 0; pass < 3; ++pass) {
        for (float beyond : {options.beyondEnd, 0.f}) {
            Section s = section; s.endX += s.endLeft ? -beyond : beyond;
            opt.beyondEnd = beyond;
            opt.quietDistance = options.quietDistance + beyond;
            SearchResult r = Finder(sim, s, opt, progress, cancel).run();
            seconds += r.seconds;
            const bool done = !r.groups.empty() || r.cancelled;
            if (r.furthestTick >= best.furthestTick || done) best = std::move(r);
            best.seconds = seconds;
            if (done) return best;
        }
        if (!best.coarse && opt.flyingStep == 1) break;
        opt.flyingStep = std::max(1, opt.flyingStep / 2);
        opt.maxLayer *= 2;
    }
    return best;
}

} // namespace gdp
