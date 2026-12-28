#include "Search.hpp"
#include "Crew.hpp"
#include "Game.hpp"
#include "Reach.hpp"
#include "Region.hpp"
#include <algorithm>
#include <limits>
#include <array>
#include <bit>
#include <deque>
#include <cstddef>
#include <tuple>
#include <type_traits>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <numeric>
#include <atomic>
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
    uint64_t key = 0;             // of the cell this state stands for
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
// New elements are left as they are until someone sets them.
template <class T> class Blocks {
    static constexpr int kBits = 15;
    static_assert(std::is_trivially_destructible_v<T>);
    std::vector<std::unique_ptr<std::byte[]>> m_blocks;
    size_t m_size = 0;
public:
    size_t size() const { return m_size; }
    T& operator[](size_t i) { return reinterpret_cast<T*>(m_blocks[i >> kBits].get())[i & ((1 << kBits) - 1)]; }
    T const& operator[](size_t i) const { return reinterpret_cast<T const*>(m_blocks[i >> kBits].get())[i & ((1 << kBits) - 1)]; }
    void resize(size_t size) {
        m_size = size;
        while (m_blocks.size() << kBits < size) m_blocks.push_back(std::make_unique_for_overwrite<std::byte[]>(sizeof(T) << kBits));
    }
    void shrink(size_t size) { m_size = size; }
};

// The states at one step. The same input is held for `length` steps until the next layer.
struct Layer {
    int begin = 0, end = 0, tick = 0, length = 1; float scale = 1;
    // The living states by everything that must match exactly, then by height and velocity.
    struct Entry { uint64_t rest; int y, v, node; float rank; };
    std::vector<Entry> index;
    struct Range { uint64_t rest = 0; int begin = 0, end = 0; };
    std::vector<Range> ranges;    // a hash table: where the entries with the same `rest` are
    void sort() {
        std::sort(index.begin(), index.end(), [](Entry const& a, Entry const& b) { return a.rest != b.rest ? a.rest < b.rest : a.y != b.y ? a.y < b.y : a.v != b.v ? a.v < b.v : a.node < b.node; });
        size_t count = 0;
        for (size_t i = 0; i < index.size(); ++i) count += !i || index[i - 1].rest != index[i].rest;
        ranges.assign(count ? std::bit_ceil(count * 2) : 0, {});
        for (size_t i = 0, next; i < index.size(); i = next) {
            for (next = i + 1; next < index.size() && index[next].rest == index[i].rest;) ++next;
            size_t slot = index[i].rest >> 32 & (ranges.size() - 1);
            while (ranges[slot].end) slot = (slot + 1) & (ranges.size() - 1);
            ranges[slot] = {index[i].rest, (int)i, (int)next};
        }
    }
    Range find(uint64_t rest) const {
        if (!ranges.empty()) for (size_t slot = rest >> 32 & (ranges.size() - 1); ranges[slot].end; slot = (slot + 1) & (ranges.size() - 1)) if (ranges[slot].rest == rest) return ranges[slot];
        return {};
    }
};

uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull ^ (h >> 33);
}

// std::floor, which is slow without newer processor instructions.
template <class T> int64_t down(T x) { const int64_t i = (int64_t)x; return i - (x < (T)i); }

// The cell a state falls into: height and velocity, and everything else as one number.
bool coasts(Mode m) { return m == Mode::Ship || m == Mode::Ufo || m == Mode::Swing; }
int64_t heightCell(Player const& p, float scale) { return down(p.y / ((coasts(p.mode) ? 2.f : 0.5f) * scale)); }
int64_t velocityCell(Player const& p, float scale) { return p.mode == Mode::Wave ? 0 : down(p.vy / ((coasts(p.mode) ? 0.4f : 0.2f) * scale)); }
uint64_t otherwise(Player const& p, uint64_t h, int dx) {
    h = mix(h, (uint64_t)(down(p.x / (p.sideways ? 4.5f : 1.5f)) + dx)); // rotation turns every height into a different x
    const bool wave = p.mode == Mode::Wave; // it goes on the same whether it slides or flies
    uint64_t flags = (uint64_t)p.mode | (uint64_t)p.speed << 4 | (uint64_t)p.mini << 8 | (uint64_t)p.flipped << 9
        | (uint64_t)(p.grounded && !wave) << 10 | (uint64_t)(p.rising && !wave) << 11 | (uint64_t)(p.boosted && !wave) << 12 | (uint64_t)p.button << 13
        | (uint64_t)p.buffered << 14 | (uint64_t)p.fresh << 15 | (uint64_t)p.dashing << 16 | (uint64_t)(p.mode == Mode::Ball && p.stood) << 19 | (uint64_t)p.onSlope << 18;
    flags |= (uint64_t)p.left << 41 | (uint64_t)p.sideways << 42 | (uint64_t)p.noHold << 43;
    if (p.mode == Mode::Robot && p.rising)
        flags |= (uint64_t)p.robotReleased << 17 | (uint64_t)(p.robotReleased ? 0 : p.robotTime * 40) << 20;
    h = mix(h, flags);
    h = mix(h, (uint64_t)(int64_t)p.floor * 4096 + (p.grounded && !wave ? p.surface : 0));
    uint32_t recent = 0; // order does not matter
    for (int u : p.used) recent += (uint32_t)u * 7919;
    return mix(h, (uint64_t)(int64_t)(int32_t)recent);
}

// Orders the states of one cell; the two extremes of every cell are kept.
double rankOf(Player const& p) { return p.vy + 0.05 * p.y; }
double rankOf(State const& s) { return rankOf(s.p1); }


// Jumping, flipping and teleporting as a spider are only means to get somewhere.
bool definesType(EventKind k) { return k == EventKind::Orb || k == EventKind::Pad || k == EventKind::Teleport || k == EventKind::Trigger || k == EventKind::Portal; }

bool flyingMode(Mode m) {
    return m == Mode::Ship || m == Mode::Ufo || m == Mode::Wave || m == Mode::Swing;
}

class Finder {
public:
    Finder(Simulator const& sim, Section const& sec, SearchOptions const& opt, Progress const& prog, std::atomic<bool> const* cancel)
        : m_sim(sim), m_sec(sec), m_opt(opt), m_progress(prog), m_cancel(cancel) {}

    // Plays that are known to work. They stay as they are in the exploration, whatever is merged around them, so
    // the end is always reached and at least their types are found.
    void guide(std::vector<char> buttons) { m_guides.push_back(std::move(buttons)); }

    SearchResult& run(int count) {
        auto t0 = std::chrono::steady_clock::now();
        m_begun = t0;
        m_labels.push_back({});
        findTwins();
        while (true) {
            while (!explore() && !stopped()) if (zoom(m_stuck)) rewind(m_from); else if (!refine()) break;
            if (stopped()) break;
            prune();
            if (!m_result.reachable) break;
            findRoutes();
            indexStates();
            report(kPruned);
            countTypes();
            report(kListed);
            auto root = std::make_shared<Stage>(); root->bound = m_sets[0].rest;
            m_open = {}; m_open.push(root);
            if (!stopped()) listGroups(count);
            if (!stopped() && (m_result.unconfirmed || !m_open.empty())) addProven(count);
            // None of the plays holds up in the exact simulation: merging lost too much somewhere.
            if (!m_result.groups.empty() || stopped()) break;
            if (!m_strict && m_sim.clickCost > 0) { m_strict = true; rewind(0); }
            else if (zoom(m_lostAt)) rewind(m_from); else if (!refine()) break;
            m_sets.clear(); m_setIds.clear(); m_flooded = m_words = 0; m_result.trap.clear(); m_result.unconfirmed = m_result.listed = 0; m_lostAt = 0; m_tried.clear(); m_skipped.clear(); forget();
            for (size_t n = 0; n < m_nodes.size(); ++n) { m_nodes[n].alive = false; m_nodes[n].livesFor = 0; }
        }
        m_result.cancelled = cancelled();
        if (stopped()) m_result.complete = false;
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
    Crew m_crew{spareCores()};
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
    struct CellOf {
        uint64_t rest; int64_t y, v, y2, v2; bool dual;
        // Neighbouring cells have this in common: a second player is as much lower as the first one is higher.
        uint64_t apart() const { return dual ? mix(mix(rest, (uint64_t)(y + y2)), (uint64_t)(v + v2)) : rest; }
        uint64_t key() const {
            const uint64_t h = mix(mix(rest, (uint64_t)y), (uint64_t)v);
            return dual ? mix(mix(h, (uint64_t)y2), (uint64_t)v2) : h;
        }
    };
    CellOf cellOf(State const& s, float scale, int tick, int dx = 0, int more = 0) const {
        uint64_t h = otherwise(s.p1, (uint64_t)s.dual | (uint64_t)s.turns << 1 | (uint64_t)(tired(s.p1) + more) << 9, dx);
        if (s.dual) h = otherwise(s.p2, h, dx);
        if (s.acts.count) h = mix(h, actsKey(s.acts, tick, 2));
        if (s.shot) if (const uint64_t course = s.shot->course(m_sec.startTick + tick)) h = mix(h, course);
        CellOf c{h, heightCell(s.p1, scale), velocityCell(s.p1, scale), 0, 0, s.dual};
        if (s.dual) { c.y2 = heightCell(s.p2, scale); c.v2 = velocityCell(s.p2, scale); }
        return c;
    }
    uint64_t stateKey(State const& s, float scale, int tick) const { return cellOf(s, scale, tick).key(); }

    void loadState(int n, State& s) const {
        Node const& node = m_nodes[n];
        s.p1 = node.p1; s.turns = node.turns; s.dual = node.second >= 0;
        if (s.dual) s.p2 = m_seconds[node.second];
        if (node.acts || s.acts.count) s.acts = m_acts[node.acts];
    }
    State stateOf(int n) const {
        State s; s.p1 = m_nodes[n].p1; s.turns = m_nodes[n].turns; s.acts = m_acts[m_nodes[n].acts];
        if (m_nodes[n].second >= 0) { s.dual = true; s.p2 = m_seconds[m_nodes[n].second]; }
        return s;
    }
    void setState(int n, State const& s) {
        m_nodes[n].p1 = s.p1; m_nodes[n].turns = s.turns;
        setRest(n, s);
    }
    // The parts that few states have.
    void setRest(int n, State const& s) {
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
    // With the game: the players behind the states of some layers, by step. Always there for the last layer.
    static constexpr int kKept = 32;
    std::map<int, std::vector<ShotPtr>> m_shots;
    int tickOf(int n) const { return m_layers[m_layerOf[n]].tick; }

    std::chrono::steady_clock::time_point m_begun;
    double elapsed() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - m_begun).count(); }
    bool cancelled() const { return m_cancel && m_cancel->load(std::memory_order_relaxed); }
    bool stopped() const { return cancelled() || (m_opt.live && m_opt.live->enough); }
    void report(float f) { if (m_progress) m_progress(f); }

    uint32_t labelOf(std::vector<Event> const& events) { return labelOf(events.data(), (int)events.size()); }
    uint32_t labelOf(Event const* events, int count) {
        if (!count) return 0;
        uint64_t h = 1;
        for (int i = 0; i < count; ++i) { Event const& e = events[i]; h = mix(h, ((uint64_t)e.kind << 32) ^ (uint32_t)e.id); }
        auto [it, added] = m_labelIds.try_emplace(h, (uint32_t)m_labels.size());
        if (added) m_labels.emplace_back(events, events + count);
        return it->second;
    }

    std::vector<std::vector<char>> m_guides;
    std::vector<std::vector<int>> m_guideAt;         // by layer: the state of every guide, -1 where it is over
    int guideInput(size_t g, int tick) const { return tick < (int)m_guides[g].size() ? m_guides[g][tick] : 0; }

    bool guided(int layer) const { return layer < (int)m_guideAt.size() && std::any_of(m_guideAt[layer].begin(), m_guideAt[layer].end(), [](int n) { return n >= 0; }); } // one of them is still on its way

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
        for (auto& [tick, shots] : m_shots) {
            const int begin = m_layers[layerAt(tick)].begin; size_t to = 0;
            for (size_t i = 0; i < shots.size(); ++i) if (place[begin + i] >= 0) { if (to != i) shots[to] = std::move(shots[i]); ++to; }
            shots.resize(to);
        }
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
        for (auto& guides : m_guideAt) for (int& n : guides) if (n >= 0) n = place[n];
        int at = 0;
        for (size_t t = 0; t < m_layers.size(); ++t) { m_layers[t].begin = at; while (at < next && m_layerOf[at] == (int)t) ++at; m_layers[t].end = at; }
        m_nodes.shrink(next); m_layerOf.resize(next);
    }
    static constexpr uint32_t kHorizon = kTps * 35 / 100;
    // Forgets everything from the layer that contains `tick` on.
    void rewind(int tick) {
        int t = std::max(0, layerAt(tick));
        if (m_sim.game) { // to where the game can go on from
            auto it = std::prev(m_shots.upper_bound(m_layers[t].tick));
            t = layerAt(it->first);
            m_shots.erase(std::next(it), m_shots.end());
        }
        m_layers.resize(t + 1); if (!m_guideAt.empty()) m_guideAt.resize(t + 1);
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
        for (size_t g = 0; g < m_guides.size(); ++g) for (int k = 1; k < length; ++k) if (guideInput(g, l.tick + k) != guideInput(g, l.tick)) length = k; // they have to be able to go on
        return length;
    }

    // Explores from the last layer on. Returns whether the end was reached.
    bool explore() {
        struct Cell { int low, high; double lowRank, highRank; };
        if (m_nodes.size() == 0) {
            m_nodes.resize(1); m_layerOf.assign(1, 0); m_nodes[0] = {}; setState(0, m_sec.start);
            Layer first; first.end = 1; m_nodes[0].key = stateKey(m_sec.start, 1, 0);
            m_layers.push_back(first);
            m_layers[0].length = layerLength(first);
            m_guideAt.assign(1, std::vector<int>(m_guides.size(), 0));
            m_shots.clear();
            if (m_sim.game) m_shots[0] = {m_sec.start.shot};
        }
        // What every state of the layer comes to with either input; worked out on all threads, then merged in order.
        // Only what the merging needs is kept together, the rest would only be in the way.
        struct Outcome { uint64_t key; double rank, progress; int killer; uint32_t cell; uint8_t strain, wait, count; bool hop; enum : uint8_t { Lives, Dies, Arrives } fate; };
        std::vector<Outcome> outcomes; std::vector<State> states; std::vector<std::array<Event, 8>> events;
        std::vector<Game::Try> tries; std::vector<int> whose; std::vector<char> helds;
        std::vector<Cell> cells; std::vector<uint32_t> slots; // a hash table that is emptied quickly
        std::vector<uint64_t> cellKeys;
        struct Fresh { int from; uint8_t strain, wait; };     // a new state: the outcome it was, and the shortest click pause of those merged into it
        std::vector<Fresh> fresh;
        const float distance = std::fabs(m_sec.endX - m_sec.start.p1.x);
        const float speed = m_sim.physics.xSpeed[m_sec.start.p1.speed] * 60 / kTps;
        const float expected = std::max(60.f, distance / speed);
        const int usual = (int)std::clamp(m_opt.maxNodes / expected, (float)m_opt.minLayer, (float)m_opt.maxLayer);
        int room = m_opt.maxNodes, fewer = 1;
        std::vector<std::pair<int, int>> pinned;             // the outcomes of the guides, and what becomes of them
        double best = m_sec.progress(m_sec.start);
        int bestTick = 0; float scale = 1; bool reached = false;
        for (int n = m_layers.back().begin; n < m_layers.back().end; ++n)
            if (double at = m_sec.progress(stateOf(n)); at > best) { best = at; bestTick = m_layers.back().tick; }
        for (int t = (int)m_layers.size() - 1;; ++t) {
            if ((t & 15) == 0) { if (stopped()) return false; report(kExplored * std::min(1.f, m_layers[t].tick / expected)); }
            if ((int)m_nodes.size() > room) { compact(); room = std::max(m_opt.maxNodes, (int)m_nodes.size() * 3 / 2); }
            if (m_seconds.size() + m_acts.size() > 2 * m_tidied + 500'000) tidy();
            const Layer cur = m_layers[t];
            if (cur.begin == cur.end || (cur.tick > 3 * expected + 60 * kTps && !guided(t))) break;
            if ((int)m_nodes.size() > 2 * m_opt.maxNodes) { // a known way is followed to its end, with less around it
                m_result.coarse = true;
                fewer = std::min(fewer * 2, 1 << 12); room = (int)m_nodes.size() + m_opt.maxNodes / 8;
            }
            Layer next; next.begin = cur.end; next.tick = cur.tick + cur.length;
            const int level = zoomAt(next.tick), most = std::max(16, std::min(usual << 2 * level, 4 * m_opt.maxLayer) / fewer);
            const float finest = 1.f / (1 << 2 * level);
            scale = level ? std::min(scale, 1.f) : scale;
            scale = std::max(scale, finest);
            const int total = 2 * (cur.end - cur.begin);
            m_work += total / 2;
            if ((int)outcomes.size() < total) { outcomes.resize(total); states.resize(total); events.resize(total); helds.resize(total); }
            auto prepare = [&](int i) {
                Outcome& o = outcomes[i];
                loadState(cur.begin + i / 2, states[i]);
                o.count = 0; o.killer = 0; o.hop = false; o.fate = Outcome::Dies;
            };
            // Notes what a step has led to; false if this is the end.
            auto note = [&](int i, bool held, StepInfo const& info) {
                Outcome& o = outcomes[i]; State const& s = states[i];
                if (held) for (int e = 0; e < info.count; ++e) o.hop |= info.events[e].kind == EventKind::Jump;
                if (info.killer) o.killer = info.killer;
                if (info.count && !m_sec.reached(s, -m_opt.quietDistance))
                    for (int e = 0; e < info.count; ++e) if (definesType(info.events[e].kind) && o.count < (int)events[i].size()) events[i][o.count++] = canonical(info.events[e]);
                o.fate = s.dead() ? Outcome::Dies : m_sec.reached(s) ? Outcome::Arrives : Outcome::Lives;
                return o.fate == Outcome::Lives;
            };
            auto conclude = [&](int i) {
                Outcome& o = outcomes[i]; State const& s = states[i];
                if (o.fate == Outcome::Dies) return;
                o.progress = m_sec.progress(s);
                if (o.fate == Outcome::Lives) { o.key = stateKey(s, scale, next.tick); o.rank = rankOf(s); o.strain = s.p1.strain; o.wait = s.p1.wait; }
            };
            m_crew.run(total / 2, 64, [&](int a, int b) {
                for (int n = cur.begin + a; n < cur.begin + b; ++n) { m_nodes[n].label[0] = m_nodes[n].label[1] = 0; m_nodes[n].hops = 0; }
                for (int i = 2 * a; i < 2 * b; ++i) {
                    prepare(i);
                    if (m_sim.game) continue;
                    const bool input = i & 1; State& s = states[i];
                    for (int k = 0; k < cur.length; ++k) {
                        if (input && !s.p1.button && !m_sim.rested(s.p1)) outcomes[i].killer = -1;
                        StepInfo info;
                        const bool held = input && s.p1.button;
                        m_sim.step(s, input, m_sec.startTick + cur.tick + k, &info);
                        if (!note(i, held, info)) break;
                    }
                    conclude(i);
                }
            });
            if (m_sim.game) {
                auto const& shots = m_shots.at(cur.tick);
                tries.clear(); whose.clear();
                for (int i = 0; i < total; ++i) {
                    State& s = states[i]; bool button = i & 1;
                    if (button && !s.p1.button && !m_sim.rested(s.p1)) outcomes[i].killer = -1;
                    helds[i] = button && s.p1.button;
                    s.shot = shots[i / 2];
                    if (m_sim.press(s, button, m_sec.startTick + cur.tick)) { tries.push_back({&s, button, m_sec.startTick + cur.tick, cur.length, false, s.shot->atlas() && s.shot->atlas()->clickCost == m_sim.clickCost}); whose.push_back(i); }
                }
                m_sim.game->fly(tries.data(), tries.size(), [&](size_t at, int k, StepInfo const& info) {
                    const int i = whose[at]; State& s = states[i];
                    if (!note(i, helds[i], info)) return false;
                    if (k + 1 == cur.length) return true;
                    bool button = i & 1;
                    helds[i] = button && s.p1.button;
                    if (!m_sim.press(s, button, m_sec.startTick + cur.tick + k + 1)) { outcomes[i].fate = Outcome::Dies; return false; }
                    tries[at].button = button;
                    return true;
                });
                if (m_sim.game->closed()) return false;
                m_crew.run(total, 256, [&](int a, int b) { for (int i = a; i < b; ++i) conclude(i); });
            }
            for (int i = 0; i < total; ++i) {
                Outcome const& o = outcomes[i]; const int n = cur.begin + i / 2, input = i & 1;
                if (o.fate == Outcome::Dies) { if (o.killer >= 0 && cur.tick >= bestTick - kTps / 4) m_deaths.push_back({cur.tick, o.killer}); continue; }
                if (o.count) m_nodes[n].label[input] = labelOf(events[i].data(), o.count);
                if (o.hop) m_nodes[n].hops |= 1 << input;
                if (o.progress > best) { best = o.progress; bestTick = cur.tick; }
                if (o.fate == Outcome::Arrives) { m_nodes[n].child[input] = kGoal; reached = true; }
            }
            size_t table = 1024; while (table < (size_t)total * 2) table *= 2;
          again:
            next.scale = scale;
            cells.clear(); cellKeys.clear(); fresh.clear();
            slots.assign(table, 0);
            for (int i = 0; i < total; ++i) {
                Outcome& o = outcomes[i];
                if (o.fate != Outcome::Lives) continue;
                const double rank = o.rank;
                size_t slot = (o.key ^ o.key >> 32) & (table - 1);
                while (slots[slot] && cellKeys[slots[slot] - 1] != o.key) slot = (slot + 1) & (table - 1);
                const double strain = m_strict ? 0.004 * o.strain : 0; // of two alike, the one that has clicked less
                const Fresh mine{i, o.strain, o.wait};
                auto add = [&] { fresh.push_back(mine); return (int)fresh.size() - 1; };
                if (!slots[slot]) {
                    const int c = add();
                    cells.push_back({c, c, rank + strain, rank - strain}); cellKeys.push_back(o.key);
                    slots[slot] = (uint32_t)cells.size();
                    o.cell = (uint32_t)cells.size() - 1;
                    continue;
                }
                o.cell = slots[slot] - 1;
                Cell& c = cells[o.cell];
                if (rank + strain < c.lowRank - 0.01) {
                    if (c.low == c.high) c.low = add(); else fresh[c.low] = mine;
                    c.lowRank = rank + strain;
                } else if (rank - strain > c.highRank + 0.01) {
                    if (c.low == c.high) c.high = add(); else fresh[c.high] = mine;
                    c.highRank = rank - strain;
                }
                // Far too many already: coarser cells it will be.
                if ((int)fresh.size() > 8 * most && scale < kCoarsest) break;
            }
            if (const int size = (int)fresh.size(); size > 2 * most && scale < kCoarsest) {
                scale = std::min(scale * std::clamp(std::sqrt((float)size / most), 1.3f, 4.f), kCoarsest);
                m_crew.run(total, 512, [&](int a, int b) { for (int i = a; i < b; ++i) if (outcomes[i].fate == Outcome::Lives) outcomes[i].key = stateKey(states[i], scale, next.tick); });
                goto again;
            }
            if (const int size = (int)fresh.size(); size > 4 * most) { // even the coarsest cells are too many: only some of them go on
                const int each = (size + 4 * most - 1) / (4 * most);
                for (Cell& c : cells) c.low = c.low % each ? kDead : c.low / each, c.high = c.high % each ? kDead : c.high / each;
                for (int c = 0; c * each < size; ++c) fresh[c] = fresh[c * each];
                fresh.resize((size + each - 1) / each);
                m_result.coarse = true;
            }
            pinned.clear();
            for (size_t g = 0; g < m_guides.size(); ++g) if (const int n = m_guideAt[t][g]; n >= 0) {
                const int i = 2 * (n - cur.begin) + guideInput(g, cur.tick);
                if (outcomes[i].fate != Outcome::Lives || std::any_of(pinned.begin(), pinned.end(), [&](auto& p) { return p.first == i; })) continue;
                pinned.push_back({i, (int)fresh.size()});
                fresh.push_back({i, outcomes[i].strain, outcomes[i].wait});
            }
            m_nodes.resize(next.begin + fresh.size()); m_layerOf.resize(m_nodes.size(), t + 1);
            auto childOf = [&](Outcome const& o) {
                Cell const& c = cells[o.cell];
                const bool low = o.rank - c.lowRank <= c.highRank - o.rank;
                const int first = low ? c.low : c.high;
                return first >= 0 ? first : low ? c.high : c.low;
            };
            if (!m_strict) for (int i = 0; i < total; ++i) if (Outcome const& o = outcomes[i]; o.fate == Outcome::Lives) if (const int c = childOf(o); c >= 0) {
                Fresh& f = fresh[c];
                f.strain = std::min(f.strain, o.strain); f.wait = std::min(f.wait, o.wait);
            }
            m_crew.run((int)fresh.size(), 256, [&](int a, int b) {
                for (int c = a; c < b; ++c) {
                    Fresh const& f = fresh[c]; Node& node = m_nodes[next.begin + c];
                    node = {};
                    node.p1 = states[f.from].p1; node.p1.strain = f.strain; node.p1.wait = f.wait;
                    node.turns = states[f.from].turns; node.key = outcomes[f.from].key;
                    node.from = cur.begin + f.from / 2; node.via = (uint8_t)(f.from & 1);
                }
            });
            m_crew.run(total / 2, 512, [&](int a, int b) {
                for (int i = 2 * a; i < 2 * b; ++i) if (outcomes[i].fate == Outcome::Lives) { const int c = childOf(outcomes[i]); m_nodes[cur.begin + i / 2].child[i & 1] = c >= 0 ? next.begin + c : kDead; }
            });
            for (auto [i, c] : pinned) m_nodes[cur.begin + i / 2].child[i & 1] = next.begin + c;
            if (!m_guides.empty()) {
                auto& at = m_guideAt.emplace_back(m_guides.size(), -1);
                for (size_t g = 0; g < m_guides.size(); ++g) if (const int n = m_guideAt[t][g]; n >= 0)
                    for (auto [i, c] : pinned) if (i == 2 * (n - cur.begin) + guideInput(g, cur.tick)) at[g] = next.begin + c;
            }
            for (int c = 0; c < (int)fresh.size(); ++c) if (State const& s = states[fresh[c].from]; s.dual || s.acts.count) setRest(next.begin + c, s);
            next.end = (int)m_nodes.size();
            if (m_sim.game) {
                auto& shots = m_shots[next.tick]; shots.resize(fresh.size());
                for (size_t c = 0; c < fresh.size(); ++c) shots[c] = states[fresh[c].from].shot; // a guide and a cell can come from the same one
                // Only now and then one is kept, to be able to come back.
                if (cur.tick && cur.tick / kKept == m_layers[t - 1].tick / kKept) m_shots.erase(cur.tick);
                for (int i = 0; i < total; ++i) states[i].shot.reset();
            }
            next.length = layerLength(next);
            const int size = next.end - next.begin;
            m_layers.push_back(std::move(next));
            if (size > most) { scale = std::min(scale * 1.2f, kCoarsest); m_result.coarse |= scale > 3.f; }
            else if (size < most / 2) scale = std::max(finest, scale / 1.1f);
            if (m_deaths.size() > 100'000) std::erase_if(m_deaths, [&](auto const& d) { return d.first < bestTick - kTps / 4; });
            if (cur.tick - bestTick > m_opt.stallTicks && !guided(t + 1)) break;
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

    // The living states of every layer by the cell they stand for, to find them again.
    // What working with whole types needs to know about a state, in little space.
    struct Link { int child[2]; uint32_t label[2]; uint8_t length, button, hops; };
    std::vector<Link> m_links;
    int m_goalFrom = 0;               // the first layer from which the end is one input away
    // Every state was simulated from one of the layer before, so each one that finishes ends a line of states that is a
    // play that works. For every type: the line with the fewest inputs.
    struct Line { int node, input, inputs; };
    // What a play has come past so far. The order does not count, nor does using the same object again right away.
    struct Past {
        uint64_t all = 0; uint32_t last[2] = {0, 0};
        void use(std::vector<Event> const& events) {
            for (Event const& e : events) {
                const uint64_t id = mix((uint64_t)e.kind + 1, (uint64_t)(int64_t)e.id);
                if (e.kind != EventKind::Route) { uint32_t& before = last[e.id < 0]; if (before == (uint32_t)id) continue; before = (uint32_t)id; }
                all += id;
            }
        }
    };
    std::unordered_map<uint64_t, Line> m_lines;
    void findLines() {
        m_lines.clear();
        std::vector<Past> past(m_nodes.size()); std::vector<int> inputs(m_nodes.size(), 0);
        for (int n = 0; n < (int)m_nodes.size(); ++n) {
            Node const& node = m_nodes[n];
            if (node.from >= 0) {
                Node const& from = m_nodes[node.from];
                const uint32_t label = from.label[node.via];
                past[n] = past[node.from];
                if (label) past[n].use(m_labels[label]);
                inputs[n] = inputs[node.from] + (node.via != from.p1.button);
            }
            for (int k = 0; k < 2; ++k) if (node.child[k] == kGoal) {
                const Line line{n, k, inputs[n] + (k != node.p1.button)};
                Past whole = past[n];
                if (node.label[k]) whole.use(m_labels[node.label[k]]);
                auto [it, added] = m_lines.try_emplace(whole.all, line);
                if (!added && line.inputs < it->second.inputs) it->second = line;
            }
        }
    }
    void buttonsOf(Line const& line, std::vector<char>& buttons) const {
        buttons.clear();
        for (int at = line.node, input = line.input;; input = m_nodes[at].via, at = m_nodes[at].from) {
            buttons.insert(buttons.end(), m_layers[m_layerOf[at]].length, (char)input);
            if (m_nodes[at].from < 0) break;
        }
        std::reverse(buttons.begin(), buttons.end());
    }

    void indexStates() {
        findLines(); m_parts.clear(); m_shared = 0;
        m_links.resize(m_nodes.size());
        m_goalFrom = (int)m_layers.size();
        for (size_t n = 0; n < m_nodes.size(); ++n) if (m_nodes[n].child[0] == kGoal || m_nodes[n].child[1] == kGoal) { m_goalFrom = m_layerOf[n]; break; }
        m_crew.run((int)m_nodes.size(), 1 << 14, [&](int a, int b) {
            for (int n = a; n < b; ++n) {
                Node const& node = m_nodes[n]; Link& l = m_links[n];
                for (int k = 0; k < 2; ++k) { l.child[k] = node.alive && usable(node.child[k]) ? node.child[k] : kDead; l.label[k] = node.label[k]; }
                l.length = (uint8_t)m_layers[m_layerOf[n]].length; l.button = node.p1.button; l.hops = node.hops;
            }
        });
        m_crew.run((int)m_layers.size(), 16, [&](int a, int b) {
            for (int t = a; t < b; ++t) {
                Layer& l = m_layers[t]; l.index.clear();
                for (int n = l.begin; n < l.end; ++n) if (m_nodes[n].alive) {
                    Node const& node = m_nodes[n];
                    const State s = stateOf(n);
                    CellOf c = cellOf(s, l.scale, l.tick); // a merged state may have got more rested than its cell says
                    if (c.key() != node.key) if (const CellOf other = cellOf(s, l.scale, l.tick, 0, tired(s.p1) ? -1 : 1); other.key() == node.key) c = other;
                    l.index.push_back({c.apart(), (int)c.y, (int)c.v, n, (float)rankOf(node.p1)});
                }
                l.sort();
            }
        });
    }

    std::vector<int> m_remaining; // fewest events still needed to reach the end

    bool usable(int c) const { return c == kGoal || (c >= 0 && m_nodes[c].alive); }

    // ---- 3a. ways ----------------------------------------------------------------------------------
    // Two plays are of the same type if one can be turned into the other bit by bit: they pass every obstacle on the
    // same side, and they use the same objects (`canonical`, `Stage::use`). When exactly a play gets to an object, or
    // which of two objects side by side comes first, makes no difference.
    //
    // For the sides, the living states of a step are put together by the gap between obstacles they are in. Where such
    // a place splits in two, a play that does not go on where most do gets an event that says past which obstacle.
    // Coming together again needs none.
    static constexpr float kHalfStep = 0.5f;
    // What keeps states apart that no obstacle parts: they cannot be compared.
    uint64_t worldOf(int n, Player const& p) const {
        Node const& node = m_nodes[n];
        uint32_t set = 0;
        for (int i = 0; i < m_acts[node.acts].count; ++i) set |= 1u << m_acts[node.acts].change[i] % 24;
        return (uint64_t)node.turns | (uint64_t)p.left << 8 | (uint64_t)p.sideways << 9 | (uint64_t)set << 16;
    }
    // An empty space between the living states counts like an obstacle if three blocks in a row would fit in there without
    // being in the way of anyone: staying down and jumping high are two ways even where nothing stands in between.
    // Spiders are never in between, so with them it means nothing.
    struct Hole { uint64_t world; float low, high, x, need; int block; }; // `block`: number of the blocks that fit, 0 for none
    using Holes = std::vector<std::vector<Hole>>;   // by layer
    static constexpr float kBlock = 30, kLong = 90;
    static constexpr int kNoObject = 1 << 28;       // from here on, a wall is such a row
    Holes holesOf(bool second) {
        Holes holes(m_layers.size());
        m_crew.run((int)m_layers.size(), 8, [&](int a, int b) {
            struct At { uint64_t world; float y, x, half; bool leaps; };
            std::vector<At> at;
            for (int t = a; t < b; ++t) {
                at.clear();
                for (int n = m_layers[t].begin; n < m_layers[t].end; ++n) if (m_nodes[n].alive && (!second || m_nodes[n].second >= 0)) {
                    Player const& p = second ? m_seconds[m_nodes[n].second] : m_nodes[n].p1;
                    at.push_back({worldOf(n, p), p.y, p.x, p.half(), p.mode == Mode::Spider});
                }
                std::sort(at.begin(), at.end(), [](At const& a, At const& b) { return std::tie(a.world, a.y) < std::tie(b.world, b.y); });
                for (size_t i = 1; i < at.size(); ++i) if (at[i].world == at[i - 1].world && !at[i].leaps && !at[i - 1].leaps)
                    if (const float need = kBlock + at[i].half + at[i - 1].half; at[i].y - at[i - 1].y >= need) holes[t].push_back({at[i].world, at[i - 1].y, at[i].y, (at[i].x + at[i - 1].x) / 2, need, 0});
            }
        });
        int blocks = 0;
        std::vector<Hole*> along;
        for (size_t t = 0; t < holes.size(); ++t) for (Hole& start : holes[t]) {
            float low = start.low, high = start.high; bool fits = false;
            along.assign(1, &start);
            for (size_t u = t + 1; u < holes.size() && !fits; ++u) {
                Hole* next = nullptr; float most = 0;
                for (Hole& h : holes[u]) if (h.world == start.world)
                    if (const float both = std::min(high, h.high) - std::max(low, h.low); both >= std::max(start.need, h.need) && both > most) { most = both; next = &h; }
                if (!next) break;
                along.push_back(next); low = std::max(low, next->low); high = std::min(high, next->high);
                fits = std::fabs(next->x - start.x) >= start.need + kLong - kBlock;
            }
            if (!fits) continue;
            int block = 0;
            for (Hole* h : along) if (h->block) { block = h->block; break; }
            if (!block) block = ++blocks;
            for (Hole* h : along) if (!h->block) h->block = block;
        }
        return holes;
    }

    struct Gap { int id = 0, open = 0, wall = 0; };  // number of the gap, of the open stretch it is in, and the obstacle below it
    // Finds the gaps between obstacles in which the players of `nodes` are. Returns how many there are.
    int gapsOf(std::vector<int> const& nodes, bool second, Layer const& l, std::vector<Hole> const& holes, std::vector<Gap>& gaps) const {
        struct At { float x, y; uint64_t world; int i; };
        std::vector<At> order(nodes.size());
        for (size_t i = 0; i < order.size(); ++i) {
            Player const& p = second ? m_seconds[m_nodes[nodes[i]].second] : m_nodes[nodes[i]].p1;
            order[i] = {p.x, p.y, worldOf(nodes[i], p), (int)i};
        }
        std::sort(order.begin(), order.end(), [](At const& a, At const& b) { return std::tie(a.world, a.x, a.i) < std::tie(b.world, b.x, b.i); });
        struct Wall {
            float y, from, to; int uid; float grade, x, w;
            float at(float px) const { return y + grade * (std::clamp(px, x - w / 2, x + w / 2) - x); }
            bool between(At const& a, At const& b) const { // in the way only if it is so for both
                return std::min(a.x, b.x) >= from && std::max(a.x, b.x) <= to && a.y <= at(a.x) && b.y > at(b.x);
            }
        };
        std::vector<Wall> walls;
        int count = 0, open = 0;
        for (size_t i = 0; i < order.size(); ++open) {
            size_t j = i + 1;
            while (j < order.size() && order[j].world == order[i].world && order[j].x - order[j - 1].x < 20) ++j;
            const int first = nodes[order[i].i];
            Player const& p = second ? m_seconds[m_nodes[first].second] : m_nodes[first].p1;
            const float middle = (order[i].x + order[j - 1].x) / 2;
            const float step = m_sim.physics.xSpeed[p.speed] * 60 / kTps * std::max(l.length, 1) / 2 + kHalfStep;
            const float reach = (order[j - 1].x - order[i].x) / 2 + step;
            walls.clear();
            m_sim.world->nearby(middle, reach, m_sec.startTick + l.tick, m_acts[m_nodes[first].acts], p.sideways, [&](Object const& o) {
                const bool solid = o.kind == Kind::Solid && !o.oneWay, slope = o.kind == Kind::Slope;
                if (!solid && !slope && o.kind != Kind::Hazard && o.kind != Kind::AnimatedHazard && o.kind != Kind::Forbidden) return;
                if (o.kind == Kind::Forbidden && !(o.players & (second ? 2 : 1))) return;
                const float wide = (o.radius > 0 ? o.radius : o.oriented ? (o.w * std::fabs(o.cosine) + o.h * std::fabs(o.sine)) / 2 : o.w / 2) + step;
                if (std::fabs(o.x - middle) > wide + reach) return;
                Wall wall{o.y, o.x - wide, o.x + wide, o.uid, 0, o.x, o.w};
                if (slope) { // the middle of what is solid there
                    wall.grade = (o.slopeUp ? .5f : -.5f) * o.h / o.w;
                    wall.y += (o.slopeCeiling ? .25f : -.25f) * o.h;
                }
                walls.push_back(wall);
            });
            std::sort(walls.begin(), walls.end(), [](Wall const& a, Wall const& b) { return std::tie(a.y, a.uid) < std::tie(b.y, b.uid); });
            const bool level = order[j - 1].x - order[i].x < 1 && std::none_of(walls.begin(), walls.end(), [](Wall const& w) { return w.grade != 0; }); // then one pass over the walls will do
            std::sort(order.begin() + i, order.begin() + j, [](At const& a, At const& b) { return std::tie(a.y, a.i) < std::tie(b.y, b.i); });
            size_t w = 0; ++count; int below = 0;
            for (size_t k = i; k < j; ++k) {
                for (w = level ? w : 0; w < walls.size() && (!level || walls[w].y < order[k].y); ++w)
                    if (k > i && below >= 0 && walls[w].between(order[k - 1], order[k])) { ++count; below = -walls[w].uid - 1; }
                if (k > i && below >= 0) for (Hole const& h : holes)
                    if (h.block && h.world == order[k].world && h.low >= order[k - 1].y && h.high <= order[k].y) { ++count; below = kNoObject + h.block; break; }
                if (below < 0) below = -below;
                gaps[order[k].i] = {count - 1, open, below};
            }
            i = j;
        }
        return count;
    }

    std::vector<Gap> m_gaps[2];       // where the first and the second player of every living state are; id -1 for nowhere
    void findGaps() {
        const bool dual = std::any_of(m_layers.begin(), m_layers.end(), [&](Layer const& l) { return l.end > l.begin && m_nodes[l.begin].second >= 0; }) || !m_seconds.empty();
        for (int q = 0; q < 2; ++q) {
            m_gaps[q].assign(q && !dual ? 0 : m_nodes.size(), Gap{-1, -1, 0});
            if (m_gaps[q].empty()) continue;
            const Holes holes = holesOf(q);
            m_crew.run((int)m_layers.size(), 4, [&](int a, int b) {
                std::vector<int> nodes; std::vector<Gap> found;
                for (int t = a; t < b; ++t) {
                    Layer const& l = m_layers[t];
                    nodes.clear();
                    for (int n = l.begin; n < l.end; ++n) if (m_nodes[n].alive && (!q || m_nodes[n].second >= 0)) nodes.push_back(n);
                    if (nodes.empty()) continue;
                    found.resize(nodes.size());
                    gapsOf(nodes, q, l, holes[t], found);
                    for (size_t i = 0; i < nodes.size(); ++i) m_gaps[q][nodes[i]] = found[i];
                }
            });
        }
    }

    // Orbs and pads that change next to nothing: whoever uses one is where one can be without it, too.
    std::set<std::pair<EventKind, int>> m_idle;
    bool defines(Event const& e) const {
        if (!definesType(e.kind)) return false;
        const Event c = canonical(e);
        return !m_idle.count({c.kind, c.id});
    }
    void findIdle() {
        struct Hit { int from, to; };
        std::map<std::pair<EventKind, int>, std::vector<Hit>> hits;
        for (int n = 0; n < (int)m_nodes.size(); ++n) if (m_nodes[n].alive) for (int k = 0; k < 2; ++k)
            if (const int c = m_nodes[n].child[k]; c >= 0 && m_nodes[c].alive && m_nodes[n].label[k])
                for (Event const& e : m_labels[m_nodes[n].label[k]]) if (e.kind == EventKind::Orb || e.kind == EventKind::Pad) hits[{e.kind, e.id}].push_back({n, c});
        std::vector<std::pair<std::pair<EventKind, int>, std::vector<Hit>>> all(hits.begin(), hits.end());
        std::vector<char> idle(all.size(), 0);
        std::atomic<size_t> next{0};
        m_crew.run((int)all.size(), 1, [&](int, int) { for (size_t i; (i = next++) < all.size();) idle[i] = changesNothing(all[i].first, all[i].second); });
        for (size_t i = 0; i < all.size(); ++i) if (idle[i]) m_idle.insert(all[i].first);
    }
    // Follows the states after a use, and those that go on from the same places without it, for half a second.
    template <class Hits> bool changesNothing(std::pair<EventKind, int> object, Hits const& hits) const {
        constexpr float kMost = 0.2f, kNear = 5; // share of the states that may be elsewhere at any moment; what still is the same place
        const bool second = object.second < 0;
        struct Band { int gap, form; float low, high; };
        std::vector<Band> bands;
        std::vector<int> with, without, on;
        auto isUse = [&](uint32_t label) { for (Event const& e : m_labels[label]) if (e.kind == object.first && e.id == object.second) return true; return false; };
        auto unique = [](std::vector<int>& v) { std::sort(v.begin(), v.end()); v.erase(std::unique(v.begin(), v.end()), v.end()); };
        auto player = [&](int n) -> Player const& { return second ? m_seconds[m_nodes[n].second] : m_nodes[n].p1; };
        auto formOf = [](Player const& p) { return (int)p.mode | p.mini << 4 | (p.flipped && p.mode != Mode::Ball && p.mode != Mode::Spider && p.mode != Mode::Swing) << 5 | p.speed << 6; };
        const int until = m_layers[m_layerOf[hits.back().from]].tick + kTps / 2;
        size_t i = 0;
        for (int t = m_layerOf[hits.front().from]; t + 1 < (int)m_layers.size() && m_layers[t].tick < until; ++t) {
            on.clear();
            for (int n : with) for (int c : m_nodes[n].child) if (c >= 0 && m_nodes[c].alive) on.push_back(c);
            for (; i < hits.size() && m_layerOf[hits[i].from] == t; ++i) { on.push_back(hits[i].to); without.push_back(hits[i].from); }
            unique(on); with.swap(on);
            unique(without); on.clear();
            for (int n : without) for (int k = 0; k < 2; ++k) if (const int c = m_nodes[n].child[k]; c >= 0 && m_nodes[c].alive && !isUse(m_nodes[n].label[k])) on.push_back(c);
            unique(on); without.swap(on);
            bands.clear();
            auto bandOf = [&](int n) -> Band* { for (Band& b : bands) if (b.gap == m_gaps[second][n].id && b.form == formOf(player(n))) return &b; return nullptr; };
            for (int n : without) if (m_gaps[second][n].id >= 0) {
                const float y = player(n).y;
                if (Band* b = bandOf(n)) { b->low = std::min(b->low, y); b->high = std::max(b->high, y); }
                else bands.push_back({m_gaps[second][n].id, formOf(player(n)), y, y});
            }
            int all = 0, off = 0;
            for (int n : with) if (m_gaps[second][n].id >= 0) {
                const float y = player(n).y; Band const* b = bandOf(n);
                ++all; off += !b || y < b->low - kNear || y > b->high + kNear;
            }
            if (off > kMost * all) return false;
        }
        return true;
    }

    static void sorted(std::vector<Event>& events) { std::sort(events.begin(), events.end(), [](Event const& a, Event const& b) { return std::tie(a.kind, a.id) < std::tie(b.kind, b.id); }); }
    void findRoutes() {
        const int layers = (int)m_layers.size();
        findGaps();
        findIdle();
        // Only what sets a play apart stays; the ways of an earlier try are gone.
        std::vector<uint32_t> kept(m_labels.size());
        for (uint32_t l = 0, all = (uint32_t)m_labels.size(); l < all; ++l) {
            auto events = m_labels[l];
            std::erase_if(events, [&](Event const& e) { return e.kind == EventKind::Route || m_idle.count({e.kind, e.id}); });
            sorted(events);
            kept[l] = labelOf(events);
        }
        struct Mark { int node, input; Event event; };
        std::vector<std::vector<Mark>> marks(layers);
        m_crew.run(layers, 4, [&](int a, int b) {
            std::map<std::tuple<int, int, int>, int> ways; // from a gap, to an open stretch, to a gap in it: how many
            for (int t = a; t < b; ++t) {
                for (int n = m_layers[t].begin; n < m_layers[t].end; ++n) for (uint32_t& l : m_nodes[n].label) l = kept[l];
                for (int q = 0; q < 2 && t + 1 < layers; ++q) {
                    auto const& gaps = m_gaps[q];
                    if (gaps.empty()) continue;
                    auto each = [&](auto&& f) {
                        for (int n = m_layers[t].begin; n < m_layers[t].end; ++n) if (gaps[n].id >= 0)
                            for (int k = 0; k < 2; ++k) if (const int c = m_nodes[n].child[k]; c >= 0 && gaps[c].id >= 0) f(n, k, c, gaps[n], gaps[c]);
                    };
                    ways.clear();
                    bool splits = false;
                    std::tuple<int, int, int> last{-1, -1, -1}; int* count = nullptr; // the next one is mostly the same
                    each([&](int, int, int, Gap const& from, Gap const& to) {
                        if (const std::tuple<int, int, int> way{from.id, to.open, to.id}; way != last) { last = way; count = &ways[way]; }
                        ++*count;
                    });
                    for (auto it = ways.begin(), before = it; it != ways.end(); before = it++)
                        splits |= it != before && std::get<0>(it->first) == std::get<0>(before->first) && std::get<1>(it->first) == std::get<1>(before->first);
                    if (!splits) continue;
                    each([&](int n, int k, int c, Gap const& from, Gap const& to) {
                        // The gaps this one could go on to, from below; the one most go to needs no event.
                        auto it = ways.lower_bound({from.id, to.open, 0}); const auto lowest = it; auto most = it;
                        for (; it != ways.end() && std::get<0>(it->first) == from.id && std::get<1>(it->first) == to.open; ++it) if (it->second > most->second) most = it;
                        if (std::get<2>(most->first) == to.id || m_sec.reached(stateOf(c), -m_opt.quietDistance)) return;
                        int id = to.wall * 2 + 1;
                        if (std::get<2>(lowest->first) == to.id) id = wallAbove(t + 1, q, to) * 2; // under all of them
                        marks[t].push_back({n, k, {EventKind::Route, q ? -id - 1 : id}});
                    });
                }
            }
        });
        for (auto const& list : marks) for (Mark const& m : list) {
            auto events = m_labels[m_nodes[m.node].label[m.input]];
            events.push_back(m.event);
            sorted(events);
            m_nodes[m.node].label[m.input] = labelOf(events);
        }
        for (auto& gaps : m_gaps) gaps = {};
    }
    int wallAbove(int layer, int q, Gap const& gap) const {
        for (int n = m_layers[layer].begin; n < m_layers[layer].end; ++n) if (m_gaps[q][n].id == gap.id + 1) return m_gaps[q][n].wall;
        return 0;
    }

    // Objects next to each other that do the same are one: whoever gets to one could as well have got to the other.
    std::unordered_map<int, int> m_twins;
    void findTwins() {
        std::map<std::tuple<int, int, int>, std::vector<Object const*>> firsts; // by kind and place
        for (Object const& o : m_sim.world->objects) {
            const bool portal = (o.kind >= Kind::GravityUp && o.kind <= Kind::Cube) || o.kind == Kind::Ball || o.kind == Kind::SizeNormal || o.kind == Kind::SizeMini || o.kind == Kind::Ufo
                || o.kind == Kind::Wave || o.kind == Kind::Robot || o.kind == Kind::Spider || o.kind == Kind::Swing || o.kind == Kind::GravityToggle || o.kind == Kind::Speed || o.kind == Kind::Dual || o.kind == Kind::Solo;
            if (!portal && ((!isOrb(o.kind) && !isPad(o.kind)) || o.hasExit || o.change >= 0)) continue;
            constexpr float cell = 150, player = 30;
            const int cx = (int)std::floor(o.x / cell), cy = (int)std::floor(o.y / cell);
            Object const* twin = nullptr;
            for (int dx = -1; dx <= 1 && !twin; ++dx) for (int dy = -1; dy <= 1 && !twin; ++dy) {
                auto it = firsts.find({(int)o.kind, cx + dx, cy + dy});
                if (it == firsts.end()) continue;
                // More than half of the places that touch one touch the other. Portals may also be put together to a longer one.
                const float most = portal ? 1.f : .5f;
                for (Object const* f : it->second) {
                    const float ox = std::fabs(f->x - o.x) / (o.w + player), oy = std::fabs(f->y - o.y) / (o.h + player);
                    if (std::min(ox, oy) < .5f && std::max(ox, oy) < most && f->flipped == o.flipped && f->speed == o.speed
                        && f->reverse == o.reverse && f->dashAngle == o.dashAngle && f->noBounds == o.noBounds) { twin = f; break; }
                }
            }
            if (twin) { auto it = m_twins.find(twin->uid); m_twins[o.uid] = it != m_twins.end() ? it->second : twin->uid; }
            if (!twin || portal) firsts[{(int)o.kind, cx, cy}].push_back(&o);
            if (o.kind == Kind::Speed) m_forBoth.insert(o.uid);
        }
    }
    std::unordered_set<int> m_forBoth; // what works for both players, whoever touches it
    Event canonical(Event e) const {
        const bool second = e.id < 0;
        int uid = second ? -e.id - 1 : e.id;
        const bool both = m_forBoth.count(uid);
        if (auto it = m_twins.find(uid); it != m_twins.end()) uid = it->second;
        return {e.kind, second && !both ? -uid - 1 : uid};
    }

    // ---- 3b. listing the types -------------------------------------------------------------------
    // All states a play can be in between two events, as a bitmap over the states. Children always come after
    // their parents, so one pass over the bitmap collects them. Different beginnings that lead to the same
    // states share one set: the sets form a graph without cycles whose paths are the types of play.
    // Two events in either order are the same type, so both orders lead on to one set. Only one of them is an arc, which
    // knows the other: `via` is the set between them if they come the other way round, `both` the label of both at once.
    struct Arc { uint32_t label; int target; double cost; int via = -1; uint32_t both = 0; }; // target kGoal: the play ends here
    struct Flood {
        int id = 0;
        int first = 0, size = 0;      // word at which the bitmap starts; number of states
        std::vector<uint64_t> bits;
        std::vector<int> before;      // states in earlier words

        bool has(int n) const { const int w = (n >> 6) - first; return w >= 0 && w < (int)bits.size() && bits[w] >> (n & 63) & 1; }
        int indexOf(int n) const { const int w = (n >> 6) - first; return before[w] + std::popcount(bits[w] & ((1ull << (n & 63)) - 1)); }
        template <class F> void each(F&& f) const { // in ascending order
            for (size_t w = 0; w < bits.size(); ++w) for (uint64_t b = bits[w]; b; b &= b - 1) f(((first + (int)w) << 6) + std::countr_zero(b));
        }
        template <class F> void eachBackwards(F&& f) const {
            for (size_t w = bits.size(); w-- > 0;) for (uint64_t b = bits[w]; b;) { const int i = 63 - std::countl_zero(b); b ^= 1ull << i; f(((first + (int)w) << 6) + i); }
        }
    };
    struct Set {
        std::vector<int> entry;       // states right after the event that opened this set
        std::shared_ptr<Flood> flood;
        std::vector<Arc> found, arcs; // as they are, and with the order of events left out
        bool expanded = false, merged = false;
        double types = 0, rest = 0;   // number of ways to go on, cost of the cheapest one
        int size() const { return flood ? flood->size : 0; }
    };
    int m_floods = 0;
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
        Set& set = m_sets[id];
        if (set.expanded) return;
        set.expanded = true; set.flood = std::make_shared<Flood>();
        Flood& s = *set.flood;
        s.id = ++m_floods;
        s.first = set.entry.front() >> 6;
        auto add = [&](int n) { const size_t w = (n >> 6) - s.first; if (w >= s.bits.size()) s.bits.resize(w + 1); s.bits[w] |= 1ull << (n & 63); };
        for (int n : set.entry) add(n);
        std::unordered_map<uint32_t, std::vector<std::pair<int, int>>> exits; // label -> (layer, state after)
        bool finishes = false;
        for (size_t w = 0; w < s.bits.size(); ++w) {
            for (uint64_t done = 0; const uint64_t open = s.bits[w] & ~done;) { // children may land in the same word
                done |= open & -open;
                const int n = ((s.first + (int)w) << 6) + std::countr_zero(open);
                Link const& node = m_links[n];
                ++s.size;
                for (int k = 0; k < 2; ++k) {
                    const int c = node.child[k];
                    if (c == kDead) continue;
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
        set.found = std::move(arcs);
    }
    uint64_t keyOf(uint32_t label) const { return pastOf(m_labels[label]); }

    // Expands a set and lets the orders of any two events that can follow it come together again.
    void open(int id) {
        expand(id);
        Set& s = m_sets[id];
        if (s.merged) return;
        s.merged = true; s.arcs = s.found;
        const int count = (int)s.arcs.size();
        if (count < 2 || count > 64) return;
        std::vector<std::vector<Arc>> next(count);
        std::vector<char> changed(count, 0), gone(count, 0);
        std::vector<uint64_t> keys(count);
        for (int i = 0; i < count; ++i) {
            keys[i] = keyOf(s.arcs[i].label);
            if (s.arcs[i].label && s.arcs[i].target != kGoal) { expand(s.arcs[i].target); next[i] = m_sets[s.arcs[i].target].found; }
        }
        auto find = [&](int i, uint32_t label, bool goal) { for (int k = 0; k < (int)next[i].size(); ++k) if (next[i][k].label == label && (next[i][k].target == kGoal) == goal) return k; return -1; };
        for (int i = 0; i < count; ++i) for (int j = i + 1; j < count; ++j) for (bool goal : {false, true}) {
            const uint32_t a = s.arcs[i].label, b = s.arcs[j].label;
            if (!a || !b || a == b) continue;
            const int one = find(i, b, goal), other = find(j, a, goal);
            if (one < 0 && other < 0) continue;
            int both = -1;
            for (int k = 0; k < count && both < 0; ++k) if (s.arcs[k].label && !gone[k] && (s.arcs[k].target == kGoal) == goal && keys[k] == keys[i] + keys[j]) both = k;
            if ((one < 0 || other < 0) && both < 0) continue;
            Arc& stays = one >= 0 ? next[i][one] : next[j][other];
            changed[one >= 0 ? i : j] = 1;
            if (!goal) {
                std::vector<int> entry = m_sets[stays.target].entry;
                auto with = [&](int set) { entry.insert(entry.end(), m_sets[set].entry.begin(), m_sets[set].entry.end()); };
                if (one >= 0 && other >= 0) with(next[j][other].target);
                if (both >= 0) with(s.arcs[both].target);
                std::sort(entry.begin(), entry.end());
                entry.erase(std::unique(entry.begin(), entry.end()), entry.end());
                stays.target = setOf(std::move(entry));
            }
            if (both >= 0) { stays.both = s.arcs[both].label; gone[both] = 1; }
            if (one >= 0 && other >= 0) { stays.via = j; next[j].erase(next[j].begin() + other); changed[j] = 1; }
        }
        // Both at once, or one after the other but never the other way round.
        for (int both = 0; both < count; ++both) if (s.arcs[both].label && !gone[both]) for (int i = 0; i < count && !gone[both]; ++i) if (i != both) for (Arc& a : next[i]) {
            const bool goal = s.arcs[both].target == kGoal;
            if (!a.label || a.both || (a.target == kGoal) != goal || keys[i] + keyOf(a.label) != keys[both]) continue;
            if (!goal) {
                std::vector<int> entry; auto const &x = m_sets[a.target].entry, &y = m_sets[s.arcs[both].target].entry;
                std::set_union(x.begin(), x.end(), y.begin(), y.end(), std::back_inserter(entry));
                a.target = setOf(std::move(entry));
            }
            a.both = s.arcs[both].label; gone[both] = changed[i] = 1;
            break;
        }
        for (int i = count - 1; i >= 0; --i) if (changed[i]) { // later ones first: `via` always is one of them
            uint64_t h = mix(0x5e75, (uint64_t)s.arcs[i].target);
            for (Arc& a : next[i]) {
                if (a.via >= 0) a.via = s.arcs[a.via].target;
                for (uint64_t v : {(uint64_t)a.label, (uint64_t)(uint32_t)a.target, (uint64_t)(uint32_t)a.via, (uint64_t)a.both}) h = mix(h, v);
            }
            auto [it, added] = m_setIds.try_emplace(h, (int)m_sets.size());
            if (added) {
                Set copy = m_sets[s.arcs[i].target];
                copy.found = std::move(next[i]); copy.arcs.clear(); copy.merged = false;
                m_sets.push_back(std::move(copy));
            }
            s.arcs[i].target = it->second;
            if (m_sets[it->second].found.empty()) gone[i] = 1;
        }
        size_t kept = 0;
        for (int i = 0; i < count; ++i) if (!gone[i]) s.arcs[kept++] = s.arcs[i];
        s.arcs.resize(kept);
    }

    // Counts the types without listing them: every set is worked out once, however many plays pass through it.
    void countTypes() {
        constexpr size_t kMostSets = 60'000, kMostStates = 30'000'000;
        m_result.counted = true;
        std::vector<std::pair<int, size_t>> stack{{setOf({0}), 0}};
        std::vector<char> done;
        for (int turn = 0; !stack.empty(); ++turn) {
            auto& [id, next] = stack.back();
            if ((turn & 63) == 0 && stopped()) return;
            if (!m_sets[id].merged) {
                if (m_sets.size() > kMostSets || m_flooded > kMostStates || m_words > kMostWords) { m_result.counted = false; stack.pop_back(); continue; } // counts as one
                open(id);
            }
            Set& s = m_sets[id];
            done.resize(m_sets.size());
            while (next < s.arcs.size() && (s.arcs[next].target == kGoal || done[s.arcs[next].target])) ++next;
            if (next < s.arcs.size()) { const int target = s.arcs[next++].target; stack.push_back({target, 0}); continue; }
            double types = 0, rest = 1e18, twice = 0, most = 1;
            auto after = [&](int set, uint32_t label) { // types that go on from there with `label`
                double all = 0;
                if (set != kGoal) for (auto const& b : m_sets[set].arcs) if (b.label == label) all += b.target == kGoal ? 1 : m_sets[b.target].types;
                return all;
            };
            for (size_t i = 0; i < s.arcs.size(); ++i) {
                Arc const& a = s.arcs[i];
                const double here = a.target == kGoal ? 1 : m_sets[a.target].types;
                types += here; most = std::max(most, here);
                rest = std::min(rest, a.cost + (a.target == kGoal ? 0 : m_sets[a.target].rest));
                if (!a.label) continue;
                // The same two events in the other order, or the same object twice, are no other type.
                if (const double again = after(a.target, a.label); again > 0) twice += std::min(again, here - again);
                for (size_t k = i + 1; k < s.arcs.size(); ++k) if (Arc const& b = s.arcs[k]; b.label && b.label != a.label)
                    if (const double one = after(a.target, b.label); one > 0) twice += std::min(one, after(b.target, a.label));
            }
            types = std::max(most, types - std::max(0., twice));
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
        int via = -1; uint32_t both = 0; // of the arc that led here
        double cost = 0, bound = 0;   // so far, and of the best type that starts like this
        Past past; bool late = false;
    };
    static uint64_t pastOf(std::vector<Event> const& type) { Past p; p.use(type); return p.all; }
    using StagePtr = std::shared_ptr<Stage>;
    struct Worse { bool operator()(StagePtr const& a, StagePtr const& b) const { return a->bound > b->bound; } };
    std::priority_queue<StagePtr, std::vector<StagePtr>, Worse> m_open;

    // Merging can make a stretch look possible that no exact play gets through, and with it every type that contains it.
    // So a step from one stage to the next where plays keep failing, and that none has got through, is avoided.
    struct Tried { int failed = 0; bool passed = false; };
    std::unordered_map<uint64_t, Tried> m_tried;
    std::vector<StagePtr> m_skipped;
    std::unordered_set<uint64_t> m_starts, m_found;    // beginnings and types seen so far
    std::vector<StagePtr> m_later;                    // beginnings that differ from another one in the order only
    std::unordered_map<uint64_t, std::vector<StagePtr>> m_others; // the same for whole types
    void forget() { m_starts.clear(); m_found.clear(); m_later.clear(); m_others.clear(); }
    // True for a type that was not there yet.
    bool isNew(StagePtr const& s) {
        if (m_found.insert(s->past.all).second) return true;
        if (auto& others = m_others[s->past.all]; others.size() < 3) others.push_back(s);
        return false;
    }
    static uint64_t stepOf(Stage const& s) { return mix(mix(s.parent->set, s.label), (uint64_t)s.set); }
    bool hopeless(Stage const& s) const {
        if (m_tried.empty() || !s.parent) return false;
        auto it = m_tried.find(stepOf(s));
        return it != m_tried.end() && !it->second.passed && it->second.failed >= 4;
    }
    bool doomed(Stage const* s) const {
        for (; s && s->parent; s = s->parent.get()) if (hopeless(*s)) return true;
        return false;
    }
    // `got`: how many stages the play got through.
    void learn(Stage const* last, int got) {
        std::vector<Stage const*> chain;
        for (; last->parent; last = last->parent.get()) chain.push_back(last);
        std::reverse(chain.begin(), chain.end());
        for (int i = 0; i < (int)chain.size() && i <= got; ++i) {
            Tried& t = m_tried[stepOf(*chain[i])];
            if (i < got) t.passed = true; else ++t.failed;
        }
    }

    // Finds the next types with the least to do, best first.
    void listTypes(size_t count, std::vector<StagePtr>& found) {
        size_t since = 0;             // stages opened since the last type was found
        while ((!m_open.empty() || !m_later.empty()) && found.size() < count) {
            if (m_open.empty()) { m_later.back()->late = true; m_open.push(std::move(m_later.back())); m_later.pop_back(); }
            StagePtr s = m_open.top(); m_open.pop();
            if (hopeless(*s) || (s->set == kGoal && doomed(s.get()))) { m_skipped.push_back(s); continue; }
            if (s->set == kGoal) { if (isNew(s)) found.push_back(s); continue; }
            if (!s->late && !m_starts.insert(s->past.all).second) { m_later.push_back(s); continue; }
            if (stopped()) return;
            if (m_words > 2 * kMostWords) break;
            // Long sections have so many equally good beginnings that the end would never come into sight:
            // from time to time one of them is taken straight to the end.
            for (const bool dive = ++since > 3000; ;) {
                open(s->set);
                StagePtr on;
                for (auto const& a : m_sets[s->set].arcs) {
                    auto c = std::make_shared<Stage>();
                    c->parent = s; c->set = a.target; c->label = a.label; c->via = a.via; c->both = a.both; c->cost = s->cost + a.cost;
                    c->bound = c->cost + (a.target == kGoal ? 0 : m_sets[a.target].rest);
                    c->past = s->past; c->past.use(m_labels[a.label]);
                    if (hopeless(*c)) { m_skipped.push_back(c); continue; }
                    if (dive && (!on || c->bound < on->bound)) std::swap(c, on);
                    if (c) m_open.push(c);
                }
                if (!on || stopped()) break;
                if (on->set == kGoal) { if (isNew(on)) found.push_back(on); since = 2900; break; }
                s = on;
            }
            if (!found.empty() && elapsed() > m_opt.maxSeconds / 2) break;
        }
    }

    // The stages that a play with these labels goes through, null if there are none.
    StagePtr chainOf(std::vector<uint32_t> const& labels, StagePtr from = nullptr, size_t i = 0) {
        if (!from) from = std::make_shared<Stage>();
        if (i == labels.size()) return from->set == kGoal ? from : nullptr;
        if (from->set == kGoal) return nullptr;
        auto along = [&](StagePtr const& s, Arc const& a) {
            auto next = std::make_shared<Stage>();
            next->parent = s; next->set = a.target; next->label = a.label; next->via = a.via; next->both = a.both;
            next->past = s->past; next->past.use(m_labels[a.label]);
            return next;
        };
        open(from->set);
        const auto arcs = m_sets[from->set].arcs;
        for (Arc const& a : arcs) if (a.label == labels[i]) if (auto end = chainOf(labels, along(from, a), i + 1)) return end;
        for (Arc const& a : arcs) if (a.target != kGoal && a.label != labels[i]) { // the other way round, or both at once
            const bool turned = i + 1 < labels.size() && a.label == labels[i + 1];
            open(a.target);
            const auto after = m_sets[a.target].arcs;
            for (Arc const& b : after) if ((turned && b.label == labels[i] && b.via >= 0) || (b.both && b.both == labels[i]))
                if (auto end = chainOf(labels, along(along(from, a), b), i + (b.both == labels[i] ? 1 : 2))) return end;
        }
        return nullptr;
    }
    // The line of states with the fewest inputs that is of this type.
    StagePtr lineOf(StagePtr const& type, std::vector<char>& buttons) {
        auto it = m_lines.find(type->past.all);
        if (it == m_lines.end()) return nullptr;
        std::vector<uint32_t> labels{m_nodes[it->second.node].label[it->second.input]}; // the last one also says that the play is over
        for (int at = it->second.node; m_nodes[at].from >= 0; at = m_nodes[at].from)
            if (const uint32_t label = m_nodes[m_nodes[at].from].label[m_nodes[at].via]) labels.push_back(label);
        std::reverse(labels.begin(), labels.end());
        buttonsOf(it->second, buttons);
        return chainOf(labels);
    }
    // How much there is to do in a play: every input counts one, and the more the tighter it is.
    static double toil(Group const& g) {
        constexpr double kNoise = 5; // steps
        double all = 0; int tick = 0; bool held = false; size_t e = 0;
        for (auto const& in : g.inputs) {
            for (; e < g.events.size() && g.eventTicks[e] < in.tick; ++e) all += 2 * (held && g.eventTicks[e] > tick && g.events[e].kind == EventKind::Jump); // jumps made by holding on
            all += 1 - std::log(std::max(1e-9, std::erf(in.window() / 2. / (kNoise * std::sqrt(2.)))));
            held = in.press; tick = in.tick;
        }
        return all;
    }

    // Works out a play for the next types.
    void listGroups(int count) {
        struct Try { StagePtr type; Group group; bool known = false; int got = 0; StagePtr line; std::vector<char> buttons; };
        std::deque<Try> tries; bool futile = false;
        size_t done = 0; int good = 0;
        // Returns how many of `todo` were worked out before `until`.
        auto solveAll = [&](std::vector<Try*> const& todo, double until, bool hard) {
            size_t largest = 1;       // states of the biggest type; every thread holds one type in memory
            for (Try* t : todo) { size_t n = 0; for (Stage const* s = t->type->parent.get(); s; s = s->parent.get()) n += m_sets[s->set].size(); largest = std::max(largest, n); }
            const size_t most = std::clamp<size_t>(30'000'000 / largest, 1, std::clamp(std::thread::hardware_concurrency(), 1u, 16u));
            std::atomic<size_t> next{0}, finished{0};
            auto one = [&] {
                const size_t i = next++;
                if (i >= todo.size() || stopped() || (elapsed() > until && (hard || finished > 0))) return false;
                Try& t = *todo[i];
                t.known = solve(t.type, t.group, nullptr, hard, &t.got);
                if (Group other; t.line && works(t.buttons) && solve(t.line, other, &t.buttons) && (!t.known || !t.group.exact || toil(other) < toil(t.group))) { t.group = std::move(other); t.known = true; }
                ++finished;
                return true;
            };
            std::vector<std::thread> threads;
            for (size_t i = 1; i < std::min(most, todo.size()); ++i) threads.emplace_back([&] { while (one()) {} });
            while (one()) if (!hard) report(kListed + (1 - kListed) * std::min(1.f, float(good + finished) / count)); // this thread works too, and is the one that reports
            for (auto& t : threads) t.join();
            for (Try* t : todo) if (t->known) { good += t->group.exact; learn(t->type.get(), t->got); }
            return (size_t)finished;
        };
        // Types whose play got lost are made up for by others, for as long as everything up to there took.
        const double until = std::max<double>(m_opt.maxSeconds, elapsed() + 1); // the first ones are worked out in any case
        while (good < count && !(m_open.empty() && m_later.empty()) && !stopped() && elapsed() < until) {
            std::vector<StagePtr> found;
            listTypes(std::clamp(count - good, 4, 16), found); // few at a time, to learn from them
            if (found.empty()) break;
            std::vector<Try*> todo;
            for (auto& f : found) { tries.emplace_back().type = std::move(f); todo.push_back(&tries.back()); }
            for (Try* t : todo) t->line = lineOf(t->type, t->buttons);
            done += solveAll(todo, m_opt.maxSeconds, false);
            // Merging players who are tired with those who are not has lost too much: `run` tries again without that.
            if ((futile = !good && tries.size() >= 32 && !m_strict && m_sim.clickCost > 0)) break;
            if ((int)tries.size() >= 4 * count) break; // merging has lost most of them here, `addProven` knows others
        }
        // If that is not enough, they get a wider search themselves, and so do the ones that were avoided.
        m_result.unconfirmed += (int)m_skipped.size();
        if (good < count && !futile && !stopped()) {
            const double most = m_opt.maxSeconds;
            for (auto& t : m_skipped) m_open.push(std::move(t));
            m_skipped.clear(); m_tried.clear();
            std::vector<StagePtr> found;
            if (elapsed() < most) listTypes(count - good, found);
            std::vector<Try*> lost;
            for (auto& t : tries) if (t.known && !t.group.exact && (int)lost.size() < count) lost.push_back(&t);
            for (size_t i = 0, all = lost.size(); i < all; ++i) if (auto it = m_others.find(lost[i]->type->past.all); it != m_others.end())
                for (auto& other : it->second) found.push_back(std::move(other));
            for (auto& f : found) { tries.emplace_back().type = std::move(f); lost.push_back(&tries.back()); }
            if (!lost.empty()) solveAll(lost, most, true);
        }
        std::unordered_set<uint64_t> shown;
        for (auto& t : tries) if (t.known && t.group.exact && (int)m_result.groups.size() < count && shown.insert(t.type->past.all).second) m_result.groups.push_back(std::move(t.group));
        for (auto& t : tries) m_result.unconfirmed += t.known && !t.group.exact && shown.insert(t.type->past.all).second;
        m_result.complete = m_open.empty() && m_later.empty() && !stopped() && done == tries.size();
        m_result.listed += (int)m_found.size();
        if (m_result.complete) m_result.types = (double)m_found.size();
        m_result.types = std::max(m_result.types, (double)m_result.groups.size());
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
            const StagePtr stage = chainOf(labels); // the same type as a chain of sets
            if (!stage) continue;
            buttons.clear();
            for (int at = n, input = k;; input = m_nodes[at].via, at = m_nodes[at].from) {
                buttons.insert(buttons.end(), m_layers[m_layerOf[at]].length, (char)input);
                if (m_nodes[at].from < 0) break;
            }
            std::reverse(buttons.begin(), buttons.end());
            if (!works(buttons)) continue;
            Group g;
            if (!solve(stage, g, &buttons)) continue;
            const bool known = std::any_of(m_result.groups.begin(), m_result.groups.end(), [&](Group const& o) { return pastOf(o.type) == pastOf(g.type); });
            if (known) continue;
            m_result.groups.push_back(std::move(g));
            if (m_result.unconfirmed) --m_result.unconfirmed;
        }
    }

    // ---- 4. a comfortable play for one type -------------------------------------------------------
    struct Vertex { double value = 0; int node; int next[2] = {kDead, kDead}; int8_t aim = -1; uint8_t length = 1, button = 0, hops = 0; }; // the small ones are copies of what the node says
    // From bit kPlace on, a `next` says through which exit it leaves the stage, starting from 1; 0 if it does not.
    static constexpr int kPlace = 29, kPlaceMask = (1 << kPlace) - 1;
    // One stage of a type, worked out. It depends only on what comes after it, so types that end alike share it.
    struct Part {
        Set const* set = nullptr;
        struct Exit { uint32_t label; std::shared_ptr<Part const> to; }; // null: the goal; without a label: just by getting there
        std::vector<Exit> exits;
        bool ends() const { return std::any_of(exits.begin(), exits.end(), [](Exit const& e) { return !e.to; }); }
        std::vector<Vertex> vertices;             // in the order of the set
        int from = 0; std::vector<double> top;    // from layer `from` on: the best value there, here or in what comes after
        double topAt(int layer) const { return layer < from ? 0 : layer - from < (int)top.size() ? top[layer - from] : 0; }
    };
    using PartPtr = std::shared_ptr<Part const>;
    std::unordered_map<uint64_t, PartPtr> m_parts; std::mutex m_partsMutex;
    size_t m_shared = 0;                          // vertices in m_parts
    // Types are worked out on several threads; everything marked thread_local is scratch space for one type.
    inline static thread_local std::vector<PartPtr> m_stages;
    inline static thread_local std::vector<std::array<int, 3>> m_leads; // the stage behind every exit
    // A vertex of the type: its stage and its place there. kDead and kGoal stand for themselves.
    using Id = int64_t;
    static Id idOf(int stage, int place) { return (Id)stage << 32 | (uint32_t)place; }
    static int stageOf(Id v) { return (int)(v >> 32); }
    static Vertex const& vertex(Id v) { return m_stages[v >> 32]->vertices[(uint32_t)v]; }
    static Id nextOf(Id v, int input) {
        const int to = vertex(v).next[input];
        return to < 0 ? to : idOf(to >> kPlace ? m_leads[stageOf(v)][(to >> kPlace) - 1] : stageOf(v), to & kPlaceMask);
    }

    // Plays `buttons` and cuts them off at the end of the section.
    bool works(std::vector<char>& buttons) const {
        State s = m_sec.start; size_t used = 0;
        while (used < buttons.size() && !s.dead() && !m_sec.reached(s)) { m_sim.step(s, buttons[used], m_sec.startTick + (int)used); ++used; }
        buttons.resize(used);
        return !s.dead() && m_sec.reached(s);
    }

    // `known`: a play of this type that is already there. `hard`: the first try has failed. `got`: how many stages were passed.
    bool solve(StagePtr const& last, Group& g, std::vector<char> const* known = nullptr, bool hard = false, int* got = nullptr) {
        g = {};
        std::vector<StagePtr> chain;
        for (StagePtr s = last; s; s = s->parent) chain.push_back(s);
        std::reverse(chain.begin(), chain.end());
        const int steps = (int)chain.size() - 1;             // the goal opens no stage
        for (int i = 1; i <= steps; ++i)
            if (chain[i]->label) for (auto const& e : m_labels[chain[i]->label]) g.type.push_back(e);

        // The stages one after the other. Where two events can also come the other way round, the stage between them then
        // stands next to the usual one.
        struct Way { uint32_t label; int to; };              // to -1: the goal
        struct Place { int set, step, expected; std::vector<Way> ways; };
        std::vector<Place> places; std::vector<int> at(steps + 1, -1), beside(steps + 1, -1);
        auto objects = [&](uint32_t label) { int n = 0; for (auto const& e : m_labels[label]) n += e.kind != EventKind::Route; return n; };
        for (int i = 0, expected = 0; i < steps; ++i) {
            if (i) expected += objects(chain[i]->label);
            at[i] = (int)places.size(); places.push_back({chain[i]->set, i, expected, {}});
            if (i && chain[i + 1]->via >= 0) { beside[i] = (int)places.size(); places.push_back({chain[i + 1]->via, i, expected - objects(chain[i]->label) + objects(chain[i + 1]->label), {}}); }
        }
        for (int i = 0; i < steps; ++i) {
            places[at[i]].ways.push_back({chain[i + 1]->label, at[i + 1]});
            if (beside[i] >= 0) places[beside[i]].ways.push_back({chain[i]->label, at[i + 1]});
            if (i + 1 < steps && beside[i + 1] >= 0) places[at[i]].ways.push_back({chain[i + 2]->label, beside[i + 1]});
            if (i + 1 < steps && chain[i + 2]->both) places[at[i]].ways.push_back({chain[i + 2]->both, at[i + 2]});
        }
        const int stages = (int)places.size();
        m_expected.assign(stages, 0); m_stages.assign(stages, nullptr); m_leads.assign(stages, {-1, -1, -1});
        std::vector<uint64_t> ids(stages);
        for (int i = stages - 1; i >= 0; --i) {
            Place const& p = places[i];
            m_expected[i] = p.expected;
            std::vector<Part::Exit> exits;
            ids[i] = mix(0x57a6e, (uint64_t)m_sets[p.set].flood->id);
            for (size_t k = 0; k < p.ways.size(); ++k) {
                m_leads[i][k] = p.ways[k].to;
                exits.push_back({p.ways[k].label, p.ways[k].to < 0 ? nullptr : m_stages[p.ways[k].to]});
                ids[i] = mix(mix(ids[i], p.ways[k].label), p.ways[k].to < 0 ? 1 : ids[p.ways[k].to]);
            }
            m_stages[i] = partOf(ids[i], m_sets[p.set], std::move(exits));
        }
        if (m_stages[0]->vertices.empty() || m_stages[0]->vertices[0].value <= 0) return false;
        const Id start = 0;

        std::vector<char> buttons;
        if (known) buttons = *known;
        g.exact = known || (!hard && play(m_sec.start, start, buttons)) || (hard && (play(m_sec.start, start, buttons) || beam(m_sec.start, start, buttons, 40) || beam(m_sec.start, start, buttons, 400)));
        if (got) *got = g.exact ? steps : places[m_reached].step;
        if (!g.exact) {
            for (int seen = m_lostAt; seen < (int)buttons.size() && !m_lostAt.compare_exchange_weak(seen, (int)buttons.size());) {}
            return true;
        }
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
    // x to the power of 0.9995, for x up to 1.
    static double faded(double x) {
        const uint64_t bits = std::bit_cast<uint64_t>(x);
        const double m = std::bit_cast<double>((bits & 0xfffffffffffffull) | 0x3ff0000000000000ull), t = (m - 1) / (m + 1);
        const double log = 0.6931471805599453 * ((int)(bits >> 52) - 1023) + 2 * t * (1 + t * t / 3 + t * t * t * t / 5);
        const double d = -0.0005 * log;
        return x * (1 + d * (1 + d / 2));
    }
    // `most`: no state that a click can lead to is worth more.
    static void evaluate(Part const& part, Vertex& x, double most) {
        auto valueOf = [](Part const& p, int to) { return to == kGoal ? 1.0 : to < 0 ? 0.0 : to >> kPlace ? p.exits[(to >> kPlace) - 1].to->vertices[to & kPlaceMask].value : p.vertices[to].value; };
        const int b = x.button;
        // Jumping on while the button is held is as much to do as another click.
        const double keep = valueOf(part, x.next[b]) * (x.hops >> b & 1 ? kEffort * kEffort : 1);
        if (keep >= kEffort * most) { x.value = faded(keep); x.aim = -1; return; }
        double aim = 0, bestShare = 0; int bestAt = -1;
        Vertex const* at = &x; Part const* p = &part;
        const double enough = keep / kEffort;
        double left = most;           // what the rest could still add
        for (int j = 0, hops = 0; j <= 2 * kReach; ++hops) {
            double weight = 0;
            for (int k = 0; k < at->length; ++k, ++j) if (j <= 2 * kReach) weight += noise()[j];
            const double share = weight * valueOf(*p, at->next[!b]);
            aim += share;
            if (share > bestShare) { bestShare = share; bestAt = hops; }
            left -= weight * most;
            if (aim + left < enough) { x.value = faded(keep); x.aim = -1; return; }
            int to = at->next[b];
            if (to < 0) { if (to == kGoal) for (; j <= 2 * kReach; ++j) aim += noise()[j]; break; }
            if (to >> kPlace) { p = p->exits[(to >> kPlace) - 1].to.get(); to &= kPlaceMask; }
            at = &p->vertices[to];
        }
        aim *= kEffort; // the play shown should do nothing unnecessary, but not depend on a single step for that
        // Things far ahead fade out. Otherwise the chances of a long part would become too small to compare.
        x.value = faded(std::max(keep, aim));
        x.aim = (int8_t)(keep >= aim ? -1 : bestAt);
    }

    // Works out the stage that is in `set` and is left through `exits`, or finds it among those worked out before.
    PartPtr partOf(uint64_t id, Set const& set, std::vector<Part::Exit>&& exits) {
        Flood const& flood = *set.flood;
        {
            std::lock_guard lock(m_partsMutex);
            if (auto it = m_parts.find(id); it != m_parts.end()) return it->second;
        }
        auto made = std::make_shared<Part>();
        Part& part = *made;
        part.set = &set; part.exits = std::move(exits); part.vertices.resize(flood.size);
        part.from = m_layerOf[set.entry.front()];
        part.top.assign(m_layers.size() + 1 - part.from, 0);
        for (auto const& e : part.exits) if (e.to) for (size_t i = 0; i < part.top.size(); ++i) part.top[i] = std::max(part.top[i], e.to->topAt(part.from + (int)i));
        int layer = -1; double most = 0;
        int v = flood.size;
        flood.eachBackwards([&](int n) {
            Vertex& x = part.vertices[--v];
            x.node = n;
            Link const& node = m_links[n];
            x.length = node.length; x.button = node.button; x.hops = node.hops;
            bool open = false;
            for (int k = 0; k < 2; ++k) {
                const int c = node.child[k];
                if (c == kDead) continue;
                int to = kDead; double value = 0;
                if (!node.label[k] && c != kGoal) { to = flood.indexOf(c); value = part.vertices[to].value; }
                else for (size_t e = 0; e < part.exits.size(); ++e) if (auto const& exit = part.exits[e]; exit.label == node.label[k] && (c == kGoal) == !exit.to) {
                    if (c == kGoal) { to = kGoal; value = 1; break; }
                    if (!exit.to->set->flood->has(c)) continue;
                    const int place = exit.to->set->flood->indexOf(c);
                    if (const double there = exit.to->vertices[place].value; there > value) { value = there; to = place | (int)(e + 1) << kPlace; }
                }
                if (value > 0) { x.next[k] = to; open = true; } // never towards a state that is lost for this type
            }
            if (!open) return;
            if (m_layerOf[n] != layer) {
                layer = m_layerOf[n]; most = 0;
                for (int l = 1; l <= 2 * kReach + 1; ++l) most = std::max(most, part.topAt(layer + l));
                if (layer + 2 * kReach + 1 >= (int)m_layers.size() || m_goalFrom <= layer + 2 * kReach) most = 1;
            }
            evaluate(part, x, most);
            double& top = part.top[layer - part.from];
            top = std::max(top, x.value);
        });
        std::lock_guard lock(m_partsMutex);
        if (m_shared + flood.size > kMostShared) { m_parts.clear(); m_shared = 0; }
        auto [it, added] = m_parts.try_emplace(id, std::move(made));
        if (added) m_shared += flood.size;
        return it->second;
    }
    static constexpr size_t kMostShared = 20'000'000;

    int layerAt(int tick) const {
        auto it = std::upper_bound(m_layers.begin(), m_layers.end(), tick, [](int t, Layer const& l) { return t < l.tick; });
        return (int)(it - m_layers.begin()) - 1;
    }

    // Vertex that stands for an exactly simulated state, or -1. `tick` must be a layer boundary.
    // `close`: also accept neighbouring cells.
    Id lookup(State const& s, int tick, int stage, bool close = true) const {
        const int at = layerAt(tick);
        if (at < 0 || m_layers[at].tick != tick) return -1;
        Layer const& l = m_layers[at];
        const double rank = rankOf(s);
        Part const& part = *m_stages[stage]; Flood const& flood = *part.set->flood;
        Id best = -1; double bestScore = 1e9;
        // The best state up to `reach` cells away.
        auto find = [&](Layer::Range in, int64_t y, int64_t v, int reach, double penalty) {
            const auto end = l.index.begin() + in.end;
            auto it = std::lower_bound(l.index.begin() + in.begin, end, y - reach, [](Layer::Entry const& e, int64_t y) { return e.y < y; });
            for (; it != end && it->y <= y + reach; ++it) {
                if (std::abs(it->v - v) > reach) continue;
                const double score = penalty + std::fabs(it->rank - rank);
                if (score >= bestScore || !flood.has(it->node)) continue;
                const int place = flood.indexOf(it->node);
                if (part.vertices[place].value > 0) { bestScore = score; best = idOf(stage, place); }
            }
        };
        // A more rested player can do all that a more tired one can.
        const int rest = (m_strict || s.p1.mode == Mode::Ship) && !tired(s.p1);
        Layer::Range in[2][3];
        const CellOf cell = cellOf(s, l.scale, tick);
        in[0][1] = l.find(cell.apart());
        find(in[0][1], cell.y, cell.v, 0, 0);
        if (rest) in[1][1] = l.find(cellOf(s, l.scale, tick, 0, 1).apart());
        if (rest && best < 0) find(in[1][1], cell.y, cell.v, 0, 0);
        if (best >= 0 || !close) return best;
        for (int more = 0; more <= rest; ++more) for (int dx : {-1, 1}) in[more][dx + 1] = l.find(cellOf(s, l.scale, tick, dx, more).apart());
        // Merging may have moved the stored state across a cell border, or in a jump or fall to the
        // one a step earlier or later.
        for (int late : {0, 1, -1}) {
            int64_t y = cell.y, v = cell.v;
            if (late) {
                if (flyingMode(s.p1.mode) || s.p1.grounded || s.dual) break;
                Player moved = s.p1;
                moved.y += (float)(late * s.p1.vy * 0.225);
                moved.vy -= late * 0.216 * s.p1.dir() * (s.p1.mode == Mode::Ball || s.p1.mode == Mode::Spider ? 0.6 : 1);
                y = heightCell(moved, l.scale); v = velocityCell(moved, l.scale);
            }
            for (int dx : {0, -1, 1}) {
                for (int more = 0; more <= rest; ++more) find(in[more][dx + 1], y, v, 1, 1);
                if (best >= 0) return best;
            }
        }
        return best;
    }

    // Plays the policy on the exact simulation and looks the state up again at every layer, so
    // merging errors cannot add up. Returns whether the end (or `limit` steps) was reached.
    struct Mark { State s; Id at; size_t length; };
    inline static thread_local std::vector<Mark> m_trail;   // where `play` has come through
    bool follow(State s, Id at, std::vector<char>& buttons, int limit = 1 << 30, bool marks = false) {
        int wait = -1;
        while ((int)buttons.size() < limit) {
            if (marks) m_trail.push_back({s, at, buttons.size()});
            Vertex const& v = vertex(at);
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
                    Game::ahead = l.length - i;
                    m_sim.step(moved, k, m_sec.startTick + l.tick + i);
                    buttons.push_back((char)k);
                }
                alive = !moved.dead();
                if (!alive) buttons.resize(buttons.size() - l.length > buttons.size() ? 0 : buttons.size() - l.length);
            }
            if (!alive) return false;
            s = moved;
            if (m_sec.reached(s)) return true;
            const Id next = nextOf(at, k);
            if (next == kGoal) { // the merged state was a little further along: coast to the end
                for (int i = 0; i < 12 && !s.dead(); ++i) {
                    if (m_sec.reached(s)) return true;
                    m_sim.step(s, k, m_sec.startTick + l.tick + l.length + i);
                    buttons.push_back((char)k);
                }
                return !s.dead() && m_sec.reached(s);
            }
            const int stage = stageOf(next), tick = l.tick + l.length;
            Id real = lookup(s, tick, stage);
            for (int d : {-1, 1, -2, 2}) if (real < 0 && stage + d >= 0 && stage + d < (int)m_stages.size()) real = lookup(s, tick, stage + d);
            at = real >= 0 ? real : next;
        }
        return true;
    }

    // The same, but where that fails, a wider search from some way before finds a way past.
    bool play(State const& from, Id start, std::vector<char>& buttons, int limit = 1 << 30) {
        m_trail.clear(); buttons.clear();
        m_reached = 0;
        State s = from; Id at = start;
        std::vector<char> rest;
        for (int repairs = 0; !follow(s, at, buttons, limit, true); ++repairs) {
            m_reached = std::max(m_reached, stageOf(m_trail.back().at));
            if (repairs == 40) return false;
            const size_t failed = m_trail.back().length;
            bool past = false;
            for (size_t back = 40;; back *= 3) {
                while (m_trail.size() > 1 && m_trail.back().length + back > failed) m_trail.pop_back();
                const Mark mark = m_trail.back();
                rest.clear();
                if ((past = beam(mark.s, mark.at, rest, 12, std::min((size_t)limit, failed + 40) - mark.length))) {
                    buttons.resize(mark.length); buttons.insert(buttons.end(), rest.begin(), rest.end());
                    s = m_end.s; at = m_end.at;
                    break;
                }
                if (m_trail.size() == 1) break;
            }
            if (!past) return false;
            if (m_sec.reached(s)) return true;
        }
        return true;
    }

    // Fallback for long, tight parts: carries several exact plays along and keeps the ones the
    // policy rates best.
    inline static thread_local int m_reached = 0;           // the furthest stage of the last search for a play
    inline static thread_local Mark m_end;                  // where the last wide search has ended
    bool beam(State const& from, Id startVertex, std::vector<char>& buttons, size_t width = 40, int limit = 1 << 30) {
        struct Item { State s; Id vertex; int history; double value; };
        struct Step { int previous; char button; int length; };
        std::vector<Step> steps;
        std::vector<Item> now{{from, startVertex, -1, 1}}, next;
        std::vector<std::pair<double, int>> order;
        auto trace = [&](int history) {
            buttons.clear();
            for (int h = history; h >= 0; h = steps[h].previous) buttons.insert(buttons.end(), steps[h].length, steps[h].button);
            std::reverse(buttons.begin(), buttons.end());
        };
        const bool wide = width > 100;   // one play for every state of the graph
        std::unordered_set<Id> taken;
        const int first = m_layerOf[vertex(startVertex).node];
        for (int layer = first; layer < (int)m_layers.size() && !now.empty(); ++layer) {
            Layer const& l = m_layers[layer];
            if (l.tick - m_layers[first].tick >= limit) { trace(now[0].history); m_end = {now[0].s, now[0].vertex, 0}; return true; }
            next.clear();
            for (auto const& it : now) for (int k = 0; k < 2; ++k) {
                Item n = it;
                int used = 0;
                for (; used < l.length && !n.s.dead() && !m_sec.reached(n.s); ++used) Game::ahead = l.length - used, m_sim.step(n.s, k, m_sec.startTick + l.tick + used);
                if (n.s.dead()) continue;
                steps.push_back({it.history, (char)k, used});
                n.history = (int)steps.size() - 1;
                const int stage = stageOf(it.vertex);
                if (m_sec.reached(n.s)) {
                    if (!m_stages[stage]->ends()) continue;
                    trace(n.history); m_end = {n.s, -1, 0};
                    return true;
                }
                const Id planned = nextOf(it.vertex, k);
                n.vertex = -1;
                if (planned >= 0) n.vertex = lookup(n.s, l.tick + l.length, stageOf(planned));
                if (n.vertex < 0) n.vertex = lookup(n.s, l.tick + l.length, stage);
                double trust = 1;
                if (n.vertex < 0 && planned >= 0) { n.vertex = planned; trust = 0.9; } // merging has moved it further than one cell
                if (n.vertex < 0) continue;
                n.value = vertex(n.vertex).value * trust;
                m_reached = std::max(m_reached, stageOf(n.vertex));
                next.push_back(n);
            }
            order.resize(next.size());
            for (size_t i = 0; i < next.size(); ++i) order[i] = {next[i].value, (int)i};
            std::sort(order.begin(), order.end(), [](auto const& a, auto const& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
            // Drop near copies, keep the best.
            now.clear(); taken.clear();
            for (auto const& [_, index] : order) {
                Item const& n = next[index];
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
    inline static thread_local std::vector<int> m_counts;   // per step: events that define the type so far
    inline static thread_local std::vector<int> m_stageAt;  // per step: the stage of the play
    // Simulates `buttons` and notes what happens; everything before step `from` is known to be the same as last time.
    void record(std::vector<char> const& buttons, Group& g, size_t from = 0) {
        auto point = [&](State const& s, int transitions) {
            g.path.push_back({s.p1.worldX(), s.p1.worldY(), s.p2.worldX(), s.p2.worldY(), s.p1.mode, s.dual, s.p1.button, s.p1.mini, s.p1.flipped, s.p1.speed, transitions});
        };
        if (!from || m_states.size() <= from || g.path.size() <= from) {
            from = 0;
            m_states.assign(1, m_sec.start); m_counts.assign(1, 0);
            g.path.clear(); g.inputs.clear(); g.events.clear(); g.eventTicks.clear(); g.clicks = g.steps = 0;
            point(m_sec.start, 0);
        } else {
            m_states.resize(from + 1); m_counts.resize(from + 1); g.path.resize(from + 1);
            while (!g.inputs.empty() && g.inputs.back().tick >= (int)from) { g.clicks -= g.inputs.back().press; g.inputs.pop_back(); }
            while (!g.eventTicks.empty() && g.eventTicks.back() >= (int)from) { g.eventTicks.pop_back(); g.events.pop_back(); }
            if (g.steps > (int)from) g.steps = 0;
        }
        State s = m_states[from];
        for (size_t i = from; i < buttons.size(); ++i) {
            const uint8_t lock = m_sim.world->lockAt(m_sec.startTick + (int)i);
            const bool down = buttons[i] && !((lock & 1) && (!s.dual || (lock & 2)));
            if (down != s.p1.button) {
                g.inputs.push_back({(int)i, down, 0, 0, false});
                g.clicks += down;
            }
            StepInfo info;
            Game::ahead = same(buttons, i);
            m_sim.step(s, buttons[i], m_sec.startTick + (int)i, &info);
            int count = m_counts.back(); const bool quiet = m_sec.reached(s, -m_opt.quietDistance);
            for (int e = 0; e < info.count; ++e) { g.events.push_back(info.events[e]); g.eventTicks.push_back((int)i); count += !quiet && defines(info.events[e]); }
            m_counts.push_back(count);
            point(s, info.transitions);
            m_states.push_back(s);
            if (!g.steps && m_sec.reached(s, -m_opt.beyondEnd)) g.steps = (int)i + 1;
        }
    }
    // Finds the stage of the play at every step after `from`.
    void locate(size_t from) {
        from = std::min(from, m_stageAt.size());
        int stage = from ? m_stageAt[from - 1] : 0;
        m_stageAt.resize(m_states.size());
        for (size_t i = from; i < m_states.size(); ++i) {
            if (const int at = layerAt((int)i); m_layers[at].tick == (int)i && lookup(m_states[i], (int)i, stage) < 0)
                {
                    for (int up = stage + 1; up < std::min(stage + 6, (int)m_stages.size()); ++up) if (lookup(m_states[i], (int)i, up) >= 0) { stage = up; break; }
                    while (stage + 1 < (int)m_stages.size() && m_expected[stage] < m_counts[i]) ++stage; // out of sight for a while
                }
            m_stageAt[i] = stage;
        }
    }

    // Timing window: how far one input can move, with everything before it unchanged and
    // everything after it free to adapt within the same type of play.
    // On the way, short taps that a player would not need are left out and inputs are moved to the middle of their window.
    // After such a change only the next part is planned again, and more of it when the measuring gets there. If the play
    // turns out not to reach the end that way, the last one that does is taken back and left as it is up to there.
    void measure(std::vector<char>& buttons, Group& g) {
        constexpr int kAhead = 360, kNeeds = 200, kTap = 90;
        record(buttons, g); m_stageAt.clear(); locate(0);
        std::vector<char> good; std::vector<InputTiming> done; size_t goodDone = 0;
        bool whole = true;
        int fixed = 0, budget = 80;   // before step `fixed` nothing is changed any more
        auto change = [&](std::vector<char>&& to, size_t from) {
            buttons = std::move(to);
            record(buttons, g, from); locate(from + 1);
            std::copy(done.begin(), done.begin() + std::min(done.size(), g.inputs.size()), g.inputs.begin());
        };
        for (size_t k = 0;; ++k) {
            while (!whole && (k >= g.inputs.size() || g.inputs[k].tick + kNeeds > (int)buttons.size())) {
                const int from = (int)buttons.size();
                std::vector<char> rest, more = buttons;
                bool found = false;
                for (int d : {0, 1, -1, 2, -2}) {
                    const int stage = m_stageAt.back() + d; const Id v = stage < 0 || stage >= (int)m_stages.size() ? -1 : lookup(m_states.back(), from, stage);
                    if (v < 0) continue;
                    rest.clear();
                    if ((found = play(m_states.back(), v, rest, kAhead))) break;
                }
                if (!found) { // take it all back
                    done.resize(std::min(done.size(), goodDone)); k = done.size();
                    change(std::move(good), 0); m_stageAt.clear(); locate(0);
                    whole = true; fixed = from;
                    break;
                }
                more.insert(more.end(), rest.begin(), rest.end());
                change(std::move(more), from);
                whole = m_sec.reached(m_states.back());
            }
            if (k >= g.inputs.size()) break;
            const InputTiming at = g.inputs[k];
            if (at.tick >= fixed && k + 1 < g.inputs.size() && g.inputs[k + 1].tick - at.tick <= kTap && budget-- > 0) {
                // Skip both inputs: hold the old button until the second one, then plan on from there.
                InputTiming hold = at; hold.press = !at.press;
                auto shorter = moveInput(buttons, hold, at.tick, g.inputs[k + 1].tick, kAhead);
                const int to = (int)std::min(shorter.size(), buttons.size());
                if (!shorter.empty() && effort(shorter, at.tick, to) < effort(buttons, at.tick, to)) {
                    if (whole) { good = buttons; goodDone = k; }
                    done.resize(k);
                    change(std::move(shorter), at.tick);
                    whole = m_sec.reached(m_states.back());
                    --k; continue;
                }
            }
            measureOne(buttons, g, k);
            done.resize(k); done.push_back(g.inputs[k]);
            const InputTiming in = g.inputs[k];
            int middle = in.tick + (in.late - in.early) / 2;
            // To the middle of its window, or half the way, as long as that needs no other inputs later on.
            std::vector<char> moved;
            // Best with all others as they are, or together with the next one, so that a tap stays a tap.
            const int length = k + 1 < g.inputs.size() ? g.inputs[k + 1].tick - in.tick : 0;
            for (int tries = 0; tries < 6 && moved.empty(); ++tries) {
                if (tries == 3) middle = (in.tick + middle) / 2;
                const int from = std::min(in.tick, middle), by = middle - in.tick;
                if (from < fixed || std::abs(by) < 3) break;
                if (tries % 3 < 2) {
                    const int next = tries % 3 * by; // of the next input
                    if (length ? by >= length + next || (k + 2 < g.inputs.size() && g.inputs[k + 1].tick + next >= g.inputs[k + 2].tick) : next || middle >= (int)buttons.size()) continue;
                    moved = withMoved(buttons, in, middle, next);
                    if (!rejoins(moved, from, std::max(in.tick, middle) + (next ? length : 0), true)) moved.clear();
                } else moved = moveInput(buttons, in, middle, 0, kAhead, false);
                const int to = (int)std::min(moved.size(), buttons.size());
                if (!moved.empty() && effort(moved, from, to) > effort(buttons, from, to)) moved.clear();
            }
            if (moved.empty()) continue;
            std::vector<char> before = buttons;
            const size_t from = std::min(in.tick, middle);
            done.pop_back();
            change(std::move(moved), from);
            if (k < g.inputs.size() && g.inputs[k].tick == middle && g.inputs[k].press == in.press) {
                if (whole) { good = std::move(before); goodDone = k; }
                whole = m_sec.reached(m_states.back());
                InputTiming& m = g.inputs[k];
                m.early = in.early + middle - in.tick; m.late = in.late - (middle - in.tick); m.free = in.free;
                done.push_back(m);
            } else { change(std::move(before), from); g.inputs[k] = in; done.push_back(in); }
        }
        if (!g.steps) g.steps = (int)buttons.size();
    }

    // Steps until the next layer.
    int toLayer(int tick) const { const int l = layerAt(tick); return m_layers[l].tick + m_layers[l].length - tick; }
    // For how long the button stays as it is.
    static int same(std::vector<char> const& buttons, size_t from) {
        size_t to = from + 1;
        while (to < buttons.size() && to < from + 16 && buttons[to] == buttons[from]) ++to;
        return (int)(to - from);
    }
    // The play with one input moved, and the next one by `next` steps. All others are left as they are.
    static std::vector<char> withMoved(std::vector<char> buttons, InputTiming const& in, int at, int next = 0) {
        int turn = in.tick;
        while (turn < (int)buttons.size() && (bool)buttons[turn] == in.press) ++turn;
        for (int t = turn + std::min(next, 0); t < turn; ++t) buttons[t] = !in.press;
        for (int t = turn; t < std::min(turn + next, (int)buttons.size()); ++t) buttons[t] = in.press;
        for (int t = in.tick; t < at; ++t) buttons[t] = !in.press;
        for (int t = at; t <= std::max(at, in.tick - 1); ++t) buttons[t] = in.press;
        return buttons;
    }
    // Whether such a play, changed between two steps, comes back to where it was. `tired`: also within the click limit.
    bool rejoins(std::vector<char> const& buttons, int from, int last, bool tired) const {
        auto alike = [](Player const& a, Player const& b) {
            return std::fabs(a.x - b.x) < 0.5f && std::fabs(a.y - b.y) < 0.5f && std::fabs(a.vy - b.vy) < 0.1 && a.mode == b.mode && a.flipped == b.flipped && a.mini == b.mini && a.speed == b.speed
                && a.button == b.button && a.grounded == b.grounded && a.dashing == b.dashing;
        };
        int t = from, count = m_counts[t];
        State s = m_states[t];
        if (!tired) s.p1.strain = s.p1.wait = 0;
        for (const int end = tired ? (int)buttons.size() : std::min<int>(last + kTps, (int)buttons.size()); t < end; ++t) {
            State const& was = m_states[t];
            if (t > last && alike(s.p1, was.p1) && s.dual == was.dual && (!s.dual || alike(s.p2, was.p2)) && s.acts.count == was.acts.count) {
                if (count != m_counts[t]) return false;
                if (!tired || (s.p1.strain <= was.p1.strain && s.p1.wait <= was.p1.wait)) return true;
            }
            StepInfo info; Game::ahead = std::min(same(buttons, t), end - t); m_sim.step(s, buttons[t], m_sec.startTick + t, &info);
            if (s.dead()) return false;
            if (m_sec.reached(s)) return tired && t + 1 == end && count == m_counts.back();
            if (!m_sec.reached(s, -m_opt.quietDistance)) for (int e = 0; e < info.count; ++e) count += defines(info.events[e]);
        }
        return tired && count == m_counts.back() && alike(s.p1, m_states.back().p1);
    }
    // The same play with one input moved and everything after it planned again; empty if it fails. With `ahead`,
    // that many steps after the move are enough.
    // `mend`: also if that takes a wider search.
    std::vector<char> moveInput(std::vector<char> const& buttons, InputTiming const& in, int to, int holdUntil = 0, int ahead = 1 << 29, bool mend = true) {
        int t = std::min(in.tick, to);
        State s = m_states[t];
        int count = m_counts[t];
        std::vector<char> out(buttons.begin(), buttons.begin() + t), rest;
        auto run = [&](bool b) {
            StepInfo info; Game::ahead = b != in.press ? to - t : toLayer(t); m_sim.step(s, b, m_sec.startTick + t, &info); out.push_back(b); ++t;
            if (!m_sec.reached(s, -m_opt.quietDistance)) for (int e = 0; e < info.count; ++e) count += defines(info.events[e]);
            return !s.dead() && !m_sec.reached(s);
        };
        while (t < to) if (!run(!in.press)) return {};
        if (!run(in.press)) return {};
        while (t < m_layers.back().tick && (t < holdUntil || m_layers[layerAt(t)].tick != t)) if (!run(in.press)) return {};
        for (int stage = (int)m_stages.size() - 1; stage >= 0; --stage) {
            if ((size_t)stage < m_expected.size() && count != m_expected[stage]) continue; // not the events of exactly these stages
            const Id v = lookup(s, t, stage);
            if (v < 0) continue;
            rest.clear();
            if (!(mend ? play(s, v, rest, ahead) : follow(s, v, rest, ahead))) continue;
            out.insert(out.end(), rest.begin(), rest.end());
            return out;
        }
        return {};
    }

    // Inputs between two steps, with every jump made by holding on counted like a click.
    int effort(std::vector<char> const& buttons, int from, int to) const {
        State s = m_states[from]; int n = 0;
        for (int i = from; i < to; ++i) {
            const bool held = s.p1.button;
            StepInfo info; Game::ahead = std::min(same(buttons, i), to - i); m_sim.step(s, buttons[i], m_sec.startTick + i, &info);
            n += (bool)buttons[i] != held;
            if (held) for (int e = 0; e < info.count; ++e) n += 2 * (info.events[e].kind == EventKind::Jump);
        }
        return n;
    }

    inline static thread_local std::vector<int> m_expected; // events (without routes) done at the start of each stage

    void measureOne(std::vector<char> const& buttons, Group& g, size_t k) {
        const int kMax = 60;
        std::vector<char> scratch;
        std::vector<int> const& stageAt = m_stageAt;
        {
            InputTiming& in = g.inputs[k];
            const int lo = k ? g.inputs[k - 1].tick + 1 : 0;
            auto works = [&](int at) {
                if (rejoins(withMoved(buttons, in, at), std::min(at, in.tick), std::max(at, in.tick), false)) return true;
                // State just before the earlier of the two timings, then hold until `at`.
                int t = std::min(at, in.tick);
                State s = m_states[t];
                // The click limit is about what a play needs, not about how exactly it must be timed.
                s.p1.strain = s.p1.wait = 0;
                for (; t < at; ++t) { Game::ahead = at - t; m_sim.step(s, !in.press, m_sec.startTick + t); if (s.dead()) return false; if (m_sec.reached(s)) return true; }
                m_sim.step(s, in.press, m_sec.startTick + t);
                if (s.dead()) return false;
                if (m_sec.reached(s)) return true;
                ++t;
                for (; t < m_layers.back().tick && m_layers[layerAt(t)].tick != t; ++t) {
                    Game::ahead = toLayer(t); m_sim.step(s, in.press, m_sec.startTick + t);
                    if (s.dead()) return false;
                    if (m_sec.reached(s)) return true;
                }
                auto joins = [&](State const& from, int at, bool close) {
                    const int around = stageAt[std::min<size_t>(at, stageAt.size() - 1)];
                    for (int d : {0, 1, -1, 2, -2}) {
                        int stage = around + d;
                        if (stage < 0 || stage >= (int)m_stages.size()) continue;
                        const Id v = lookup(from, at, stage, close);
                        if (v < 0) continue;
                        scratch.clear();
                        if (follow(from, v, scratch, 40)) return true; // confirm on the exact simulation
                    }
                    return false;
                };
                if (joins(s, t, true)) return true;
                // A state that merging left out may still get back to known ones a little later.
                std::vector<State> now{s}, next;
                for (int layer = layerAt(t), turn = 0; turn < 12 && layer + 1 < (int)m_layers.size() && !now.empty(); ++layer, ++turn) {
                    Layer const& l = m_layers[layer];
                    next.clear();
                    for (State const& from : now) for (int k = 0; k < 2; ++k) {
                        State n = from;
                        for (int i = 0; i < l.length && !n.dead() && !m_sec.reached(n); ++i) Game::ahead = l.length - i, m_sim.step(n, k, m_sec.startTick + l.tick + i);
                        if (n.dead()) continue;
                        if (m_sec.reached(n)) return true;
                        const bool copy = std::any_of(next.begin(), next.end(), [&](State const& o) { return std::fabs(o.p1.y - n.p1.y) < 1 && std::fabs(o.p1.vy - n.p1.vy) < 0.2 && o.p1.button == n.p1.button; });
                        if (!copy && next.size() < 8) next.push_back(n);
                    }
                    std::swap(now, next);
                    if (turn % 3 == 2) for (State const& n : now) if (joins(n, l.tick + l.length, false)) return true;
                }
                return false;
            };
            // Most timings can be judged by whether the state right after them is a known one. How far they reach is
            // then confirmed by playing on, halving the distance as long as that fails.
            auto known = [&](int at) {
                int t = std::min(at, in.tick);
                State s = m_states[t];
                s.p1.strain = s.p1.wait = 0;
                for (; t < at; ++t) { Game::ahead = at - t; m_sim.step(s, !in.press, m_sec.startTick + t); if (s.dead() || m_sec.reached(s)) return false; }
                do { Game::ahead = toLayer(t); m_sim.step(s, in.press, m_sec.startTick + t); ++t; if (s.dead() || m_sec.reached(s)) return false; }
                while (t < m_layers.back().tick && m_layers[layerAt(t)].tick != t);
                const int around = stageAt[std::min<size_t>(t, stageAt.size() - 1)];
                for (int d : {0, 1, -1, 2, -2}) if (around + d >= 0 && around + d < (int)m_stages.size() && lookup(s, t, around + d, false) >= 0) return true;
                return false;
            };
            auto reach = [&](int way, int most) {
                int reached = 0, sure = 0;
                while (reached < most) {
                    const int at = in.tick + way * (reached + 1);
                    if (known(at)) { ++reached; continue; }
                    if (!works(at)) break;
                    sure = ++reached;
                }
                for (int bad = reached + 1; sure < reached; reached = (sure + bad) / 2) if (works(in.tick + way * reached)) sure = reached; else bad = reached;
                return sure;
            };
            in.early = reach(-1, std::min(kMax, in.tick - lo));
            in.late = reach(1, std::min(kMax, (int)buttons.size() - 2 - in.tick));
            in.free = in.late >= kMax || in.early + in.late >= kMax * 3 / 2;
        }
    }
};

} // namespace

// Inputs as a play to look at, without anything worked out.
static Group plainly(std::vector<char> const& buttons, Simulator const& sim, Section const& section) {
    Group g; State s = section.start; int transitions = 0;
    auto put = [&] { g.path.push_back({s.p1.worldX(), s.p1.worldY(), s.p2.worldX(), s.p2.worldY(), s.p1.mode, s.dual, s.p1.button, s.p1.mini, s.p1.flipped, s.p1.speed, transitions}); };
    put();
    for (size_t t = 0; t < buttons.size() && !s.dead(); ++t) {
        if (buttons[t] != s.p1.button) { g.inputs.push_back({(int)t, buttons[t] != 0, 0, 0, false}); g.clicks += buttons[t]; }
        StepInfo info;
        sim.step(s, buttons[t], section.startTick + (int)t, &info);
        for (int e = 0; e < info.count; ++e) {
            g.events.push_back(info.events[e]); g.eventTicks.push_back((int)t);
            if (definesType(info.events[e].kind)) g.type.push_back(info.events[e]);
        }
        transitions = info.transitions;
        put();
    }
    g.steps = (int)g.path.size() - 1;
    return g;
}

// How far every input can move without the play ending within a quarter of a second after it, all others left as they are.
static void measure(Group& g, std::vector<char> const& buttons, Simulator const& sim, Section const& section, std::atomic<bool> const* cancel) {
    constexpr int kFar = 24, kAfter = kTps / 4;
    std::vector<State> kept; // the last ones before the input
    State s = section.start; int at = 0;
    for (size_t i = 0; i < g.inputs.size() && !(cancel && *cancel); ++i) {
        InputTiming& in = g.inputs[i];
        if (in.early || in.late || in.free) continue; // known already
        const int next = i + 1 < g.inputs.size() ? g.inputs[i + 1].tick : (int)buttons.size();
        const int most = i ? std::min(kFar, in.tick - g.inputs[i - 1].tick - 1) : std::min(kFar, in.tick);
        const int first = in.tick - most;
        while (at < first) { sim.step(s, buttons[at], section.startTick + at); ++at; }
        kept.assign(1, s);
        for (State t = s; at + (int)kept.size() - 1 < std::min(next, in.tick + kFar);) { // with the input put off
            const int now = at + (int)kept.size() - 1;
            sim.step(t, now < in.tick ? (bool)buttons[now] : !in.press, section.startTick + now);
            if (t.dead() || section.reached(t)) break;
            kept.push_back(t);
        }
        auto works = [&](int to) {
            if (to < first || to - first >= (int)kept.size() || to >= next) return false;
            State t = kept[to - first];
            for (int now = to; now < std::min((int)buttons.size(), in.tick + kAfter); ++now) {
                sim.step(t, now < next ? in.press : (bool)buttons[now], section.startTick + now);
                if (section.reached(t)) return true;
                if (t.dead()) return false;
            }
            return true;
        };
        while (in.early < most && works(in.tick - in.early - 1)) ++in.early;
        while (in.late < kFar && works(in.tick + in.late + 1)) ++in.late;
        in.free = in.early + in.late >= 2 * kFar - 2;
    }
}

// ---- types along a way -------------------------------------------------------------------------------
//
// In a long section the number of types says nothing: with two ways past each of 40 places there are 2^40 of them. What
// matters is where the ways part, and each of these places can be looked at by itself:
//
//   1. The way is gone along in windows. All types of a window, from the state that the way has at its beginning, are found as
//      in a short section. The easiest one that can go on becomes part of the way.
//   2. Every other type is led back to the way, or to the end on its own, by the search that misses none.
//
// So the work grows with the length and not with the number of combinations, and every play that comes out is a whole one
// that differs from the way in one place. The windows overlap; a type belongs to the one in whose first part it parts from the way.
class Alongside {
    static constexpr int kWindow = 3 * kTps, kStride = 2 * kTps;
    Simulator const& m_sim; Section const& m_sec; SearchOptions const& m_opt; std::atomic<bool> const* m_cancel;
    std::vector<char> m_way; std::vector<State> m_states;             // m_states[t] is before step t
    std::vector<InputTiming> m_known;                                 // of the inputs of the way, as far as they have been measured
    struct Other { int at; std::vector<char> buttons; std::vector<InputTiming> inputs; State end; bool done = false; };
    std::vector<Other> m_others;
    struct Tail { int at; State from; std::vector<char> buttons; }; // a way from there to the end
    mutable std::vector<Tail> m_tails; mutable int m_reused = 0;
    SearchResult m_result;
    double m_spent[4] = {}; long long m_steps[4] = {}; // on the windows, going on from their plays, leading the others on, timings
    template <class F> auto during(int what, F&& f) {
        const auto begin = std::chrono::steady_clock::now(); const long long steps = m_sim.game ? m_sim.game->steps() : 0;
        struct End { std::function<void()> f; ~End() { f(); } } end{[&] {
            m_spent[what] += std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count(); if (m_sim.game) m_steps[what] += m_sim.game->steps() - steps; }};
        return f();
    }

    bool stopped() const { return (m_cancel && *m_cancel) || (m_opt.live && m_opt.live->enough); }
    static std::vector<char> buttonsOf(Group const& g) { std::vector<char> b; for (size_t i = 1; i < g.path.size() && (int)i <= g.steps; ++i) b.push_back(g.path[i].button); return b; }
    // Goes on with these inputs from step `at`; the states before each step from there on, up to the one after the last.
    bool replay(State s, int at, std::vector<char> const& buttons, std::vector<State>& to) const {
        to.assign(1, s);
        for (size_t t = 0; t < buttons.size(); ++t) {
            size_t same = t + 1; while (same < buttons.size() && same < t + 16 && buttons[same] == buttons[t]) ++same;
            Game::ahead = (int)(same - t);
            m_sim.step(s, buttons[t], m_sec.startTick + at + (int)t);
            if (s.dead()) break;
            to.push_back(s);
        }
        Game::ahead = 1;
        return !s.dead();
    }
    // The inputs from step `at` to the end of the section. `gone`: there is no way on, or none for which 0.1 units more or less in
    // height do not matter (0.5 with two `levels`) if `left` is not 0. A ship that is going to crash can be in more states than anybody could try.
    std::vector<char> lead(State const& s, int at, long long tries, bool& gone, long long& left, int levels = 2) const {
        std::vector<State> states;
        if (at < (int)m_way.size()) {
            std::vector<char> rest(m_way.begin() + at, m_way.end());
            if (replay(s, at, rest, states) && m_sec.reached(states.back())) return rest;
        }
        // What has worked from a place like this one often works from here.
        std::vector<std::pair<double, Tail const*>> alike;
        for (auto const& t : m_tails) if (t.at == at) if (const double d = apart(s, t.from); d < 1) alike.push_back({d, &t});
        std::sort(alike.begin(), alike.end());
        for (size_t i = 0; i < std::min<size_t>(alike.size(), 6) && !stopped(); ++i)
            if (replay(s, at, alike[i].second->buttons, states) && m_sec.reached(states.back())) { ++m_reused; return alike[i].second->buttons; }
        Section from = m_sec; from.start = s; from.startTick = m_sec.startTick + at;
        const Along along{&m_states, &m_way, at};
        ReachOptions o; o.along = &along; o.tries = tries; o.levels = levels; o.memory = size_t(400) << 20;
        const ReachResult r = reach(m_sim, from, o, m_opt.live ? &m_opt.live->enough : m_cancel);
        gone = r.verdict == ReachResult::Verdict::Impossible; left = r.left;
        // How tired the finger is multiplies the states of a dead end, and hardly ever is it what ends the play. If there is no way
        // for a finger that never tires, there is none for this one; and that is proven much sooner.
        if (r.verdict == ReachResult::Verdict::Stopped && tries > 20'000 && m_sim.clickCost > 0 && !stopped()) {
            Simulator tireless = m_sim; tireless.clickCost = 0;
            from.start.p1.strain = from.start.p1.wait = 0;
            const ReachResult t = reach(tireless, from, o, m_opt.live ? &m_opt.live->enough : m_cancel);
            gone = t.verdict == ReachResult::Verdict::Impossible; left = t.left;
        }
        if (r.verdict != ReachResult::Verdict::Found) return {};
        m_tails.push_back({at, s, r.buttons});
        return r.buttons;
    }
    // How far two states are from each other, more than 1 if one says nothing about the other.
    static double apart(State const& a, State const& b) {
        if (a.dual != b.dual || a.turns != b.turns) return 2;
        double most = 0;
        for (auto [p, q] : {std::pair{&a.p1, &b.p1}, std::pair{&a.p2, &b.p2}}) {
            if (p->mode != q->mode || p->flipped != q->flipped || p->mini != q->mini || p->speed != q->speed) return 2;
            most = std::max({most, std::fabs(p->y - q->y) / 6., std::fabs(p->vy - q->vy) / 1.5, std::fabs(p->x - q->x) / 6.});
            if (!a.dual) break;
        }
        return most;
    }
    // The step at which one play does something else than the other one; -1 if they are the same.
    static int parts(Group const& a, Group const& b) {
        std::vector<std::pair<Event, int>> x, y;
        for (auto [g, to] : {std::pair{&a, &x}, std::pair{&b, &y}}) for (size_t e = 0; e < g->events.size(); ++e) if (definesType(g->events[e].kind)) to->push_back({g->events[e], g->eventTicks[e]});
        for (size_t e = 0; e < std::max(x.size(), y.size()); ++e) {
            if (e >= x.size()) return y[e].second;
            if (e >= y.size()) return x[e].second;
            if (!(x[e].first == y[e].first)) return std::min(x[e].second, y[e].second);
        }
        for (size_t t = 0; t < std::min(a.path.size(), b.path.size()); ++t) if (std::fabs(a.path[t].y - b.path[t].y) > 30 || std::fabs(a.path[t].x - b.path[t].x) > 30) return (int)t;
        return -1;
    }
    Group whole(std::vector<char> const& buttons, std::vector<InputTiming> const& own) const {
        Group g = plainly(buttons, m_sim, m_sec);
        // What comes after the end only shows that the play goes on from there.
        std::vector<State> states;
        replay(m_sec.start, 0, buttons, states);
        for (size_t t = 0; t < states.size(); ++t) if (m_sec.reached(states[t], -m_opt.beyondEnd)) { g.steps = (int)t; break; }
        std::erase_if(g.inputs, [&](InputTiming const& in) { return in.tick >= g.steps; });
        g.clicks = (int)std::count_if(g.inputs.begin(), g.inputs.end(), [](InputTiming const& in) { return in.press; });
        for (auto& in : g.inputs) for (auto const* list : {&own, &m_known}) {
            auto it = std::find_if(list->begin(), list->end(), [&](InputTiming const& k) { return k.tick == in.tick && k.press == in.press; });
            if (it != list->end()) { in = *it; break; }
        }
        measure(g, buttons, m_sim, m_sec, m_cancel);
        g.exact = true;
        return g;
    }

public:
    Alongside(Simulator const& sim, Section const& section, SearchOptions const& options, std::atomic<bool> const* cancel, std::vector<char> way, std::vector<State> states)
        : m_sim(sim), m_sec(section), m_opt(options), m_cancel(cancel), m_way(std::move(way)), m_states(std::move(states)) {}

    SearchResult run(Progress const& progress) {
        const auto begin = std::chrono::steady_clock::now();
        if (m_states.size() != m_way.size() + 1) replay(m_sec.start, 0, m_way, m_states);
        m_result.reachable = true;
        for (int at = 0; !stopped(); at += kStride) {
            const float share = 1.f / m_way.size();
            window(at, [&](float f) { if (progress) progress(0.8f * share * (at + f * kStride)); });
            if (m_opt.live) m_opt.live->types = 1 + (int)m_others.size();
            if (at + kWindow >= (int)m_way.size()) break;
        }
        m_result.groups.push_back(during(3, [&] { return whole(m_way, {}); }));
        // A little effort for each at first, and more for the ones that are left. When all are settled that easily, once more
        // and finer for those that have not been proven to end.
        int left = (int)m_others.size(), unproven = 0;
        for (int levels : {2, 3}) {
            unproven = 0;
            std::vector<Other*> open;
            for (auto& o : m_others) if (!o.done) open.push_back(&o);
            const float from = levels == 2 ? 0.8f : 0.9f; const size_t all = open.size();
            for (long long tries = 20'000; !open.empty() && !stopped(); tries *= 4) for (size_t i = 0; i < open.size() && !stopped();) {
                left = (int)open.size() + unproven;
                if (m_opt.live) m_opt.live->open = left;
                const int verdict = settle(*open[i], tries, levels);
                if (verdict < 0) { ++i; continue; }
                unproven += verdict == 0;
                open[i]->done = verdict > 0;
                open.erase(open.begin() + i);
                if (m_opt.live) m_opt.live->types = (int)m_result.groups.size();
                if (progress) progress(from + 0.1f * (all - open.size()) / all);
            }
            left = (int)open.size();
            if (stopped()) break;
        }
        m_result.unconfirmed = (int)left + unproven;
        m_result.types = (double)m_result.groups.size();
        m_result.complete = !m_result.unconfirmed && !stopped() && !m_result.coarse;
        m_result.cancelled = m_cancel && *m_cancel;
        m_result.furthestTick = m_result.ticks = (int)m_way.size(); m_result.furthestX = m_states.back().p1.x;
        m_result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        char text[400];
        std::snprintf(text, sizeof text, "windows %.1f s %lld steps, going on %.1f s %lld, %zu others %.1f s %lld (%d with a known end), timings %.1f s %lld",
            m_spent[0], m_steps[0], m_spent[1], m_steps[1], m_others.size(), m_spent[2], m_steps[2], m_reused, m_spent[3], m_steps[3]);
        m_result.course = text;
        return std::move(m_result);
    }

private:
    // 1: led to the end, or it cannot be; 0: it cannot, but only as far as `levels` tell; -1: open.
    int settle(Other const& o, long long tries, int levels) {
        bool gone = false; long long untried = 0;
        const auto rest = during(2, [&] { return lead(o.end, o.at + (int)o.buttons.size(), tries, gone, untried, levels); });
        if (rest.empty()) return !gone ? -1 : untried ? 0 : 1;
        std::vector<char> buttons(m_way.begin(), m_way.begin() + o.at);
        buttons.insert(buttons.end(), o.buttons.begin(), o.buttons.end()); buttons.insert(buttons.end(), rest.begin(), rest.end());
        Group g = during(3, [&] { return whole(buttons, o.inputs); });
        const bool known = std::any_of(m_result.groups.begin(), m_result.groups.end(), [&](Group const& other) { return parts(g, other) < 0; });
        if (!known && (int)m_result.groups.size() < std::max(m_opt.maxGroups, 500)) m_result.groups.push_back(std::move(g)); // they are as many as there are places, not combinations
        return 1;
    }
    static std::vector<Event> triggers(Group const& g) { std::vector<Event> e; for (auto const& v : g.events) if (definesType(v.kind)) e.push_back(v); return e; }
    // Leaves out clicks that could come at any time and are not needed, unless the play without them is one of the others.
    void simplify(Group& g, Section const& w, std::vector<Group> const& all) const {
        for (size_t i = 0; i < g.inputs.size() && !stopped();) {
            const InputTiming press = g.inputs[i];
            auto buttons = buttonsOf(g);
            if (!press.press || !press.free || press.tick >= (int)buttons.size()) { ++i; continue; }
            const bool held = i + 1 == g.inputs.size(); // to the end
            std::fill(buttons.begin() + press.tick, held ? buttons.end() : buttons.begin() + std::min<int>(g.inputs[i + 1].tick, (int)buttons.size()), 0);
            Group without = plainly(buttons, m_sim, w);
            if ((int)without.path.size() <= (int)buttons.size() || triggers(without) != triggers(g)
                || std::any_of(all.begin(), all.end(), [&](Group const& other) { return &other != &g && parts(without, other) < 0; })) { ++i; continue; }
            without.inputs = g.inputs; without.inputs.erase(without.inputs.begin() + i, without.inputs.begin() + i + (held ? 1 : 2));
            without.exact = g.exact; without.steps = g.steps; without.clicks = g.clicks - 1;
            g = std::move(without);
        }
    }
    void window(int at, Progress const& progress) {
        const int to = std::min(at + kWindow, (int)m_way.size());
        const bool last = to == (int)m_way.size();
        Section w = m_sec; w.start = m_states[at]; w.startTick = m_sec.startTick + at;
        SearchOptions o = m_opt; o.maxNodes = 1'000'000; o.maxLayer = o.minLayer = 300; o.maxGroups = std::min(m_opt.maxGroups, 24);
        if (!last) {
            Player const& p = m_states[to].p1;
            w.endX = p.x; w.endLeft = p.left; w.endSideways = p.sideways; w.endTurns = m_states[to].turns;
            o.beyondEnd = 0; o.quietDistance = 0;
            if (w.reached(w.start)) return; // stands still
        }
        Finder finder(m_sim, w, o, progress, m_cancel);
        finder.guide({m_way.begin() + at, m_way.begin() + to});
        SearchResult r = during(0, [&] { return std::move(finder.run(o.maxGroups)); });
        during(0, [&] { for (auto& g : r.groups) simplify(g, w, r.groups); });
        const int committed = last ? to - at : kStride;
        m_result.nodes += r.nodes; m_result.coarse |= r.coarse || !r.complete;
        m_result.trap.resize(at); for (int t = 0; t < committed && t < (int)r.trap.size(); ++t) m_result.trap.push_back(r.trap[t]);
        if (stopped()) return;
        // The easiest one that goes on.
        int best = -1;
        std::vector<std::vector<State>> flown(r.groups.size());
        for (int i = 0; i < (int)r.groups.size(); ++i) {
            const auto buttons = buttonsOf(r.groups[i]);
            if (!replay(m_states[at], at, buttons, flown[i])) { flown[i].clear(); continue; }
            if (best >= 0) continue;
            bool gone = false; long long untried = 0;
            const auto rest = during(1, [&] { return lead(flown[i].back(), at + (int)buttons.size(), 20'000, gone, untried); });
            if (rest.empty()) continue;
            best = i;
            m_way.resize(at); m_way.insert(m_way.end(), buttons.begin(), buttons.end()); m_way.insert(m_way.end(), rest.begin(), rest.end());
            std::vector<State> states;
            replay(State(m_states[at]), at, {m_way.begin() + at, m_way.end()}, states);
            m_states.resize(at); m_states.insert(m_states.end(), states.begin(), states.end());
            std::erase_if(m_known, [&](InputTiming const& in) { return in.tick >= at; });
            for (InputTiming in : r.groups[i].inputs) if (in.tick < committed) { in.tick += at; m_known.push_back(in); }
        }
        const Group mine = best >= 0 ? r.groups[best] : [&] { Section s = w; return plainly({m_way.begin() + at, m_way.begin() + std::min(to, (int)m_way.size())}, m_sim, s); }();
        for (int i = 0; i < (int)r.groups.size(); ++i) if (i != best && !flown[i].empty()) {
            const int where = parts(r.groups[i], mine);
            if (where < 0 || where >= committed) continue; // the same, or the next window's
            Other other{at, buttonsOf(r.groups[i]), r.groups[i].inputs, flown[i].back()};
            for (auto& in : other.inputs) in.tick += at;
            m_others.push_back(std::move(other));
        }
    }
};

constexpr int kTogether = 50; // manners of playing that go on together at first, see regions
static SearchResult findIn(Simulator const& sim, Section const& section, SearchOptions const& options, Progress const& progress, std::atomic<bool> const* cancel, Regions const* known);

SearchResult findPlays(Simulator const& sim, Section const& section, SearchOptions const& options,
                       Progress const& progress, std::atomic<bool> const* cancel) {
    if (!options.atlas || !sim.game || options.every > 0 || options.regions || options.look > 0) return findIn(sim, section, options, progress, cancel, nullptr);
    // Everything the game would say first, and then the search in that.
    float shown = 0;
    const Regions all = regions(sim, section, options.beyondEnd, cancel, [&](float f) { if (progress) progress(shown = std::max(shown, 0.7f * f)); }, -1, options.live.get());
    if (options.live) options.live->farthest = 0;
    if (!all.complete || (all.through && all.buttons.empty())) { // or it is not exact enough here to fly a way by it
        if (cancel && *cancel) { SearchResult none; none.cancelled = true; none.attempt = plainly({0}, sim, section); return none; }
        SearchResult r = findIn(sim, section, options, [&](float f) { if (progress && f > shown) progress(shown = f); }, cancel, nullptr);
        r.seconds += all.forward + all.backward + all.flight;
        r.course = "without an atlas (" + all.text() + "); " + r.course;
        return r;
    }
    if (!all.through) return findIn(sim, section, options, [&](float f) { if (progress && f > shown) progress(shown = f); }, cancel, &all);
    Section mapped = section; mapped.start = all.start;
    const long long asked = sim.game->steps(), looked = sim.game->looked();
    SearchResult r = findIn(sim, mapped, options, [&](float f) { f = 0.7f + 0.3f * f; if (progress && f > shown) progress(shown = f); }, cancel, &all);
    r.seconds += all.forward + all.backward + all.flight; r.known = all.start; r.trap = all.trap;
    // An atlas is exact except for rounding. What is shown is what the game makes of the inputs.
    auto kinds = [](Group const& g) { // up to the end
        std::vector<Event> all;
        for (size_t i = 0; i < g.events.size() && g.eventTicks[i] < g.steps; ++i) { all.push_back(g.events[i]); if (!definesType(all.back().kind)) all.back().id = 0; }
        return all;
    };
    int lost = 0; const size_t count = r.groups.size();
    for (size_t i = 0; i < r.groups.size() && !(cancel && *cancel);) {
        Group& g = r.groups[i]; std::vector<char> buttons;
        for (int t = 0; t < g.steps; ++t) buttons.push_back(g.path[t + 1].button);
        Group real = plainly(buttons, sim, section);
        if (real.steps == g.steps && kinds(real) == kinds(g)) {
            std::copy(real.path.begin(), real.path.end(), g.path.begin());
            std::copy_n(real.events.begin(), kinds(real).size(), g.events.begin()); // which block a jump begins on is not kept in an atlas
            ++i;
        }
        else { ++lost; r.groups.erase(r.groups.begin() + i); }
    }
    if (r.groups.empty() && count && !all.buttons.empty()) { r.groups.push_back(plainly(all.buttons, sim, section)); r.groups[0].exact = true; }
    if (lost) { r.unconfirmed += lost; r.complete = false; }
    char text[160]; std::snprintf(text, sizeof text, "; %zu of %zu plays are the same in the game, %lld steps of the game after the atlas, %lld looked up; ", count - lost, count, sim.game->steps() - asked, sim.game->looked() - looked);
    r.course += text + all.text();
    return r;
}

static SearchResult findIn(Simulator const& sim, Section const& section, SearchOptions const& options,
                           Progress const& progress, std::atomic<bool> const* cancel, Regions const* known) {
    if (options.every > 0) { SearchResult counted; counted.course = every(sim, section, options.every, cancel).text(); counted.attempt = plainly({0}, sim, section); return counted; }
    if (options.regions) {
        const Regions all = regions(sim, section, 0, cancel, progress, options.narrow);
        SearchResult r; r.course = all.text(); r.reachable = all.through; r.attempt = plainly(all.buttons.empty() ? std::vector<char>{0} : all.buttons, sim, section);
        if (!all.buttons.empty()) { r.groups.push_back(r.attempt); r.groups[0].exact = true; }
        return r;
    }
    float shown = 0, from = 0, share = 1;
    const Progress tell = [&](float f) { if (float at = from + share * f; progress && at > shown) progress(shown = at); }; // never goes back
    // First of all one way, by a search that misses none (Reach.hpp). It alone decides whether there is a way.
    share = 0.5f;
    ReachOptions one; one.further = options.beyondEnd; one.live = options.live.get(); one.look = options.look;
    ReachResult way; std::vector<State> path; // the states of the way: as long as they are there, the game does not have to fly it again
    if (known && known->through && !known->buttons.empty()) { way.verdict = ReachResult::Verdict::Found; way.buttons = known->buttons; way.further = known->further; }
    else {
        // In the real game, whole ranges at once; without it, or where that cannot be put into ranges, play by play.
        Regions all;
        if (known) all = *known;
        else if (sim.game && options.look <= 0) all = regions(sim, section, options.beyondEnd, cancel, tell, kTogether, options.live.get());
        way.seconds = all.forward + all.backward + all.flight; way.states = all.manners; way.course = all.why.empty() ? all.text() : "";
        if (all.through && !all.buttons.empty()) { way.verdict = ReachResult::Verdict::Found; way.buttons = all.buttons; way.further = all.further; path = std::move(all.path); }
        else if (all.complete && !all.through) {
            way.verdict = ReachResult::Verdict::Impossible; way.buttons = all.nearly; way.furthestTick = (int)all.nearly.size();
            State at = section.start; int tick = section.startTick;
            for (char b : way.buttons) { sim.step(at, b, tick++); if (at.dead()) break; }
            way.furthestX = at.p1.x;
            if (!at.dead()) for (int b : {0, 1}) { State next = at; StepInfo info; sim.step(next, b, tick, &info); if (next.dead() && info.killer) way.blocker = info.killer; }
        }
        else if (!(cancel && *cancel)) way = reach(sim, section, one, cancel, tell);
    }
    if (way.verdict != ReachResult::Verdict::Found) {
        SearchResult none;
        none.cancelled = way.verdict == ReachResult::Verdict::Stopped;
        none.complete = none.counted = !none.cancelled;
        none.nodes = (int)std::min<long long>(way.states, 1 << 30); none.ticks = none.furthestTick = way.furthestTick; none.furthestX = way.furthestX;
        none.blocker = way.blocker; none.seconds = way.seconds;
        none.attempt = plainly(way.buttons, sim, section); none.course = way.course;
        if (options.look > 0) return none;
        if (!none.cancelled && sim.clickCost > 0) { // is it only a matter of clicking faster?
            Simulator tireless = sim; tireless.clickCost = 0;
            ReachOptions quick; quick.tries = 3'000'000;
            from = shown; share = 1 - from;
            if (sim.game) { const Regions r = regions(tireless, section, 0, cancel, tell, kTogether); none.tooFast = r.through && !r.buttons.empty(); none.seconds += r.forward + r.backward + r.flight; if (r.complete) { return none; } }
            const ReachResult r = reach(tireless, section, quick, cancel, tell);
            none.tooFast = r.verdict == ReachResult::Verdict::Found; none.seconds += r.seconds;
        }
        return none;
    }
    if (options.look > 0) {
        SearchResult r; r.reachable = true; r.course = way.course; r.seconds = way.seconds; r.furthestTick = way.furthestTick; r.furthestX = way.furthestX;
        r.groups.push_back(plainly(way.buttons, sim, section)); r.groups[0].exact = true;
        return r;
    }
    // Then everything around it, sorted into types.
    if (options.live) { options.live->states = way.states; options.live->took = (float)way.seconds; options.live->found = true; }
    from = shown; share = 1 - from;
    Section s = section;
    const float beyond = way.further ? options.beyondEnd : 0;
    s.endX += s.endLeft ? -beyond : beyond;
    SearchOptions all = options; all.beyondEnd = beyond; all.quietDistance = options.quietDistance + beyond;
    if (sim.game) all.maxNodes = std::min(all.maxNodes, 2'000'000); // a step of the game takes some 20 us, and there is only one game
    if (all.maxSeconds <= 0) all.maxSeconds = std::numeric_limits<double>::infinity();
    if ((int)way.buttons.size() > all.whole) {
        SearchResult result = Alongside(sim, s, all, cancel, way.buttons, std::move(path)).run(tell);
        result.seconds += way.seconds;
        char text[80]; std::snprintf(text, sizeof text, "first way %.1f s, ", way.seconds);
        result.course = text + result.course;
        return result;
    }
    Finder finder(sim, s, all, tell, cancel);
    finder.guide(way.buttons);
    SearchResult result = std::move(finder.run(options.maxGroups));
    if (result.groups.empty()) { result.groups.push_back(plainly(way.buttons, sim, section)); measure(result.groups[0], way.buttons, sim, section, cancel); result.groups[0].exact = true; result.coarse = true; result.types = std::max(result.types, 1.); result.complete = false; }
    result.reachable = true; result.seconds += way.seconds;
    return result;
}

} // namespace gdp
