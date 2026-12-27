#include "Reach.hpp"
#include "Game.hpp"
#include <unordered_map>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <deque>
#include <thread>

namespace gdp {
namespace {

constexpr int kLevels = 8;           // the last one is exact; one with a twin in the one before, see Shot::alike, comes last whatever the others say

uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h = (h ^ h >> 32) * 0xff51afd7ed558ccdull;
    return h ^ h >> 29;
}
int64_t cell(double x, double size) { return (int64_t)std::floor(x / size); }
bool coasts(Mode m) { return m == Mode::Ship || m == Mode::Ufo || m == Mode::Swing; }

// A set of keys that are never removed.
class Keys {
    std::vector<uint64_t> m_slots = std::vector<uint64_t>(1 << 16);
    size_t m_size = 0;
public:
    size_t bytes() const { return m_slots.size() * sizeof(uint64_t); }
    void clear() { m_slots = std::vector<uint64_t>(1 << 16); m_size = 0; }
    bool has(uint64_t key) const {
        key |= !key;
        for (size_t i = key & (m_slots.size() - 1); m_slots[i]; i = (i + 1) & (m_slots.size() - 1)) if (m_slots[i] == key) return true;
        return false;
    }
    void add(uint64_t key) {
        key |= !key;
        if (2 * ++m_size > m_slots.size()) {
            std::vector<uint64_t> old(m_slots.size() * 2);
            old.swap(m_slots);
            for (uint64_t k : old) if (k) put(k);
        }
        put(key);
    }
private:
    void put(uint64_t key) {
        size_t i = key & (m_slots.size() - 1);
        while (m_slots[i] && m_slots[i] != key) i = (i + 1) & (m_slots.size() - 1);
        m_slots[i] = key;
    }
};

// Which states were there before, apart from how tired the finger is. Of two that are otherwise the same bit for bit, the more
// rested one can do whatever the other can, so the other one is not needed.
class Seen {
    struct Slot { uint64_t key = 0; std::array<uint8_t, 8> tired{}; }; // up to four pairs of (strain, wait), each plus one
    std::vector<Slot> m_slots = std::vector<Slot>(1 << 16);
    size_t m_size = 0;
    size_t find(uint64_t key) const {
        size_t i = key & (m_slots.size() - 1);
        while (m_slots[i].key && m_slots[i].key != key) i = (i + 1) & (m_slots.size() - 1);
        return i;
    }
public:
    size_t bytes() const { return m_slots.size() * sizeof(Slot); }
    void clear() { m_slots = std::vector<Slot>(1 << 16); m_size = 0; }
    // False if there was one that is at least as rested.
    bool add(uint64_t key, uint8_t strain, uint8_t wait) {
        key |= !key;
        if (2 * (m_size + 1) > m_slots.size()) {
            std::vector<Slot> old(m_slots.size() * 2);
            old.swap(m_slots);
            for (Slot const& s : old) if (s.key) m_slots[find(s.key)] = s;
        }
        Slot& s = m_slots[find(key)];
        if (!s.key) { s.key = key; ++m_size; }
        int to = -1;
        for (int k = 0; k < 8; k += 2) {
            if (!s.tired[k]) { if (to < 0) to = k; continue; }
            if (s.tired[k] - 1 <= strain && s.tired[k + 1] - 1 <= wait) return false;
            if (strain <= s.tired[k] - 1 && wait <= s.tired[k + 1] - 1) { if (to >= 0) s.tired[to] = 0; to = k; }
        }
        if (to >= 0) { s.tired[to] = strain + 1; s.tired[to + 1] = wait + 1; } // without room it is only not remembered
        return true;
    }
};

uint64_t bits(float x) { return std::bit_cast<uint32_t>(x == 0 ? 0.f : x); }
uint64_t bits(double x) { return std::bit_cast<uint64_t>(x == 0 ? 0. : x); }

// Everything about a player that changes what comes next, bit for bit, without how tired the finger is. With another member in Player, this has to grow.
uint64_t exactly(Player const& p, uint64_t h, bool turned = true) {
    h = mix(h, bits(p.x) | bits(p.y) << 32); h = mix(h, bits(p.vy)); h = mix(h, bits(p.floor) | bits(p.ceil) << 32);
    h = mix(h, bits(p.slopeVy) | bits(p.dash) << 32); h = mix(h, bits(p.robotTime) | bits(turned ? p.turn : 0.f) << 32); h = mix(h, bits(p.anchor));
    for (size_t i = 0; i < p.used.size(); ++i) h = mix(h, (uint64_t)(uint32_t)p.used[i]);
    h = mix(h, (uint64_t)(uint32_t)p.surface | (uint64_t)(uint32_t)p.slope << 32);
    h = mix(h, (uint64_t)p.usedPos | (uint64_t)(uint8_t)p.slopeSide << 24 | (uint64_t)p.settling << 32);
    return h;
}
uint64_t flags(Player const& p) {
    return (uint64_t)p.mode | (uint64_t)p.speed << 4 | (uint64_t)p.mini << 8 | (uint64_t)p.flipped << 9 | (uint64_t)p.grounded << 10 | (uint64_t)p.rising << 11
        | (uint64_t)p.boosted << 12 | (uint64_t)p.button << 13 | (uint64_t)p.buffered << 14 | (uint64_t)p.fresh << 15 | (uint64_t)p.dashing << 16
        | (uint64_t)p.robotReleased << 17 | (uint64_t)p.onSlope << 18 | (uint64_t)p.stood << 19 | (uint64_t)p.left << 20 | (uint64_t)p.sideways << 21
        | (uint64_t)p.noHold << 22 | (uint64_t)p.whirls << 23;
}

// Whether something that never moves shuts the section off from floor to ceiling. This is a proof and no guess: it lets
// the player do far more than possible (any height within `rise` at every step) and only counts places as closed where the
// middle of the player surely dies. Without it an impossible section would be tried in every way there is.
bool walled(Simulator const& sim, Section const& section) {
    constexpr float kCell = 2; constexpr int kSpan = 2; // columns that a step can cross at most
    World const& world = *sim.world; State const& start = section.start;
    if (start.p1.left || start.p1.sideways || section.endLeft || section.endSideways || section.endTurns) return false;
    if (*std::max_element(std::begin(sim.physics.xSpeed), std::end(sim.physics.xSpeed)) * 60 / kTps > kSpan * kCell) return false;
    const float left = start.p1.x, right = section.endX;
    if (right - left < 4 * kCell) return false;
    std::vector<char> loose(world.objects.size());       // moves or can be switched
    for (size_t i = 0; i < world.tracks.size() && i < loose.size(); ++i) loose[i] |= !world.tracks[i].keys.empty();
    for (size_t i = 0; i < world.effects.size() && i < loose.size(); ++i) loose[i] |= !world.effects[i].empty();
    bool mini = start.p1.mini, open = false, leaps = start.p1.mode == Mode::Spider;
    float low = start.p1.floor, high = start.p1.ceil;
    std::vector<Object const*> odd;                      // near these, solids do not always kill
    for (auto const& o : world.objects) {
        if (std::fabs(o.x - (left + right) / 2) > (right - left) / 2 + o.w + 60) continue;
        switch (o.kind) {
            case Kind::Teleport: case Kind::TeleportOrb: case Kind::Rotate: case Kind::Reverse: return false;
            case Kind::Slope: case Kind::SlideBlock: case Kind::HeadBlock: case Kind::FlipBlock: odd.push_back(&o); break;
            case Kind::SizeMini: mini = true; break;
            case Kind::Spider: case Kind::SpiderOrb: case Kind::SpiderPad: leaps = open = true; break;
            case Kind::Cube: case Kind::Ship: case Kind::Ball: case Kind::Ufo: case Kind::Wave: case Kind::Robot: case Kind::Swing: case Kind::Dual: case Kind::Solo: open = true; break;
            default: break;
        }
        if (o.reverse) return false;
    }
    if (open) low = std::min(low, kGroundY);
    low += 4; high -= 4; // the middle never gets closer to them
    if (open || high > 1e4f) { // no limit to rely on: above everything there is always a way
        high = start.p1.y;
        for (auto const& o : world.objects) high = std::max(high, o.y + o.h / 2 + 60);
    }
    if (!(high > low) || high - low > 20000) return false;
    const int columns = (int)std::ceil((right - left) / kCell) + 1, rows = (int)std::ceil((high - low) / kCell) + 1;
    std::vector<char> closed((size_t)columns * rows);
    for (size_t i = 0; i < world.objects.size(); ++i) {
        Object const& o = world.objects[i];
        if (loose[i] || o.held || !(o.players & 1) || o.w <= 0) continue;
        float w = o.w / 2, h = o.h / 2;
        if (o.kind == Kind::Solid && !o.oneWay && !o.oriented) {
            if (std::any_of(odd.begin(), odd.end(), [&](Object const* s) { return std::fabs(s->x - o.x) < (s->w + o.w) / 2 + 60 && std::fabs(s->y - o.y) < (s->h + o.h) / 2 + 60; })) continue;
            w += 1.5f; h += mini ? -2 : 1.5f; // deeper than from where one still gets onto it
        } else if (o.kind == Kind::Forbidden) w += 4, h += 4;
        else if (o.kind == Kind::Hazard && o.radius <= 0) {}
        else continue;
        const float reach = o.oriented ? std::hypot(w, h) : w, tall = o.oriented ? reach : h;
        const int a = std::max(0, (int)std::ceil((o.x - reach - left) / kCell)), b = std::min(columns - 1, (int)std::floor((o.x + reach - left) / kCell) - 1);
        const int c = std::max(0, (int)std::ceil((o.y - tall - low) / kCell)), d = std::min(rows - 1, (int)std::floor((o.y + tall - low) / kCell) - 1);
        const float cosine = std::cos(o.angle), sine = std::sin(o.angle);
        for (int x = a; x <= b; ++x) for (int y = c; y <= d; ++y) {
            if (o.oriented) { // all four corners inside
                bool in = true;
                for (int k = 0; k < 4 && in; ++k) {
                    const float dx = left + (x + (k & 1)) * kCell - o.x, dy = low + (y + (k >> 1)) * kCell - o.y;
                    in = std::fabs(dx * cosine + dy * sine) <= w && std::fabs(dy * cosine - dx * sine) <= h;
                }
                if (!in) continue;
            }
            closed[(size_t)x * rows + y] = 1;
        }
    }
    const int rise = leaps ? rows : (int)(24 / kCell);
    std::vector<char> at((size_t)columns * rows);
    auto spread = [&](int from, int to) { // whatever is within `rise` of what was reached
        char const* a = &at[(size_t)from * rows]; char* b = &at[(size_t)to * rows]; char const* shut = &closed[(size_t)to * rows];
        std::vector<int> count(rows + 1);
        for (int y = 0; y < rows; ++y) count[y + 1] = count[y] + a[y];
        for (int y = 0; y < rows; ++y) if (!shut[y] && !b[y]) b[y] = count[std::min(rows, y + rise + 1)] > count[std::max(0, y - rise)];
    };
    at[std::clamp((int)((start.p1.y - low) / kCell), 0, rows - 1)] = 1;
    for (int x = 0; x < columns; ++x) {
        for (int back = kSpan; back > 0; --back) if (x >= back) spread(x - back, x);
        for (int again = 0; again < 4; ++again) spread(x, x); // the slowest player takes a few steps within a column
        bool any = false;
        for (int back = 0; back < kSpan && back <= x; ++back) any |= std::find(&at[(size_t)(x - back) * rows], &at[(size_t)(x - back) * rows] + rows, 1) != &at[(size_t)(x - back) * rows] + rows;
        if (!any) return true;
    }
    return false;
}

class Search {
public:
    Search(Simulator const& sim, Section const& section, ReachOptions const& options, std::atomic<bool> const* cancel, std::function<void(float)> const& progress)
        : m_sim(sim), m_section(section), m_options(options), m_cancel(cancel), m_progress(progress) {}

    ReachResult run() {
        const auto begin = std::chrono::steady_clock::now();
        const float distance = std::max(60.f, std::fabs(m_section.endX - m_section.start.p1.x));
        m_usual = (int)(1.5f * distance / (m_sim.physics.xSpeed[0] * 60 / kTps)) + 10 * kTps;
        m_limit = 4 * m_usual;
        State start = m_section.start;
        if (!m_sim.game) start.shot.reset();
        add(start, -1, false, 0, 0);
        while (m_result.verdict == ReachResult::Verdict::Stopped) {
            if (m_cancel && *m_cancel) break;
            if (m_options.tries && m_result.states > m_options.tries) break;
            if (m_options.look > 0 && std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count() > m_options.look) break;
            if (!m_first.empty() && m_result.states > m_enough) { m_result.buttons = m_first; m_result.verdict = ReachResult::Verdict::Found; break; }
            if ((++m_rounds & 255) == 0) {
                if (used() > m_options.memory) relieve();
                if (m_progress) m_progress(std::clamp(std::fabs(m_result.furthestX - m_section.start.p1.x) / distance, 0.f, 1.f));
            }
            if (m_options.live) { m_options.live->states = m_result.states; m_options.live->farthest = m_result.furthestTick; }
            pick();
            if (m_batch.empty() && m_cut) { m_cut = false; m_limit *= 2; m_seen.clear(); m_batch.push_back(0); } // once more from the start, and further
            if (m_batch.empty()) { // nothing is left that has not been tried
                m_result.verdict = m_first.empty() ? ReachResult::Verdict::Impossible : ReachResult::Verdict::Found;
                m_result.buttons = m_first; m_result.left = m_open;
                break;
            }
            if (m_alone) alone(m_batch[0]); else expand();
        }
        if (m_sim.game && m_sim.game->closed() && m_result.verdict == ReachResult::Verdict::Impossible) m_result.verdict = ReachResult::Verdict::Stopped;
        if (m_result.verdict != ReachResult::Verdict::Found) m_result.buttons = inputsOf(m_furthest);
        int most = 0;
        for (auto const& [uid, count] : m_killers) if (count > most) { most = count; m_result.blocker = uid; }
        m_result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        if (m_options.look > 0) m_result.course = told();
        return m_result;
    }

private:
    // For `look`: which kinds of player there have been and how far each has come, what the last steps before the furthest one
    // were like, and what has ended the plays there.
    struct Range { double low = 1e18, high = -1e18; void add(double v) { low = std::min(low, v); high = std::max(high, v); } };
    struct Sort { long long states = 0; int first = 0, last = 0; float x = 0; Range y; };   // `x` and `y` at the last step
    struct Moment { long long states = 0, deaths = 0; Range x, y, vy; std::unordered_map<int, std::pair<long long, Range>> killers; };
    std::unordered_map<uint64_t, Sort> m_sorts; std::vector<Moment> m_moments; long long m_expanded[8] = {};
    void look(State const& s, int tick) {
        Player const& p = s.p1;
        const uint64_t kind = (uint64_t)p.mode | (uint64_t)p.mini << 8 | (uint64_t)p.flipped << 9 | (uint64_t)s.dual << 10 | (uint64_t)p.speed << 11 | (uint64_t)p.left << 14 | (uint64_t)p.sideways << 15 | (uint64_t)s.acts.count << 16;
        auto [it, added] = m_sorts.try_emplace(kind);
        Sort& sort = it->second; ++sort.states;
        if (added || tick < sort.first) sort.first = tick;
        if (tick > sort.last) { sort.last = tick; sort.y = {}; sort.x = p.x; }
        if (tick == sort.last) sort.y.add(p.y);
        Moment& m = moment(tick); ++m.states; m.x.add(p.x); m.y.add(p.y); m.vy.add(p.vy);
    }
    Moment& moment(int tick) { if ((int)m_moments.size() <= tick) m_moments.resize(tick + 256); return m_moments[tick]; }
    void ended(State const& before, int killer, int tick) { Moment& m = moment(tick); ++m.deaths; auto& [n, y] = m.killers[killer]; ++n; y.add(before.p1.y); }
    std::string told() const {
        std::string out; char text[320];
        auto say = [&](auto const&... all) { std::snprintf(text, sizeof text, all...); out += text; };
        say("%lld states in %.1f s, furthest step %d at x %.1f, memory ran out %d times\n", m_result.states, m_result.seconds, m_result.furthestTick, m_result.furthestX, m_result.relieved);
        for (int l = 0; l < kLevels; ++l) say("fineness %d: %lld tried, %lld waiting\n", l, m_expanded[l], m_count[l]);
        std::vector<std::pair<uint64_t, Sort>> sorts(m_sorts.begin(), m_sorts.end());
        std::sort(sorts.begin(), sorts.end(), [](auto const& a, auto const& b) { return a.second.last > b.second.last; });
        for (size_t i = 0; i < sorts.size() && i < 60; ++i) {
            auto const& [k, s] = sorts[i];
            say("%s%s%s%s%s%s speed %d, %d triggers: %lld states, steps %d to %d, there at x %.1f y %.2f to %.2f\n", modeName((Mode)(k & 255)), k >> 8 & 1 ? " mini" : "", k >> 9 & 1 ? " flipped" : "", k >> 10 & 1 ? " dual" : "",
                k >> 14 & 1 ? " left" : "", k >> 15 & 1 ? " sideways" : "", (int)(k >> 11 & 7), (int)(k >> 16 & 255), s.states, s.first, s.last, s.x, s.y.low, s.y.high);
        }
        // Coarsely all along, to see where it gets narrow, and every step at the end.
        const int last = m_result.furthestTick;
        for (int t = 0; t <= last + 1 && t < (int)m_moments.size(); t += t < last - 80 ? 40 : 1) {
            Moment const& m = m_moments[t];
            if (!m.states && !m.deaths) continue;
            say("step %d: %lld states, x %.1f to %.1f, y %.2f to %.2f, vy %.2f to %.2f; %lld end", t, m.states, m.x.low, m.x.high, m.y.low, m.y.high, m.vy.low, m.vy.high, m.deaths);
            for (auto const& [uid, all] : m.killers) say(" [%d: %lld from y %.2f to %.2f]", uid, all.first, all.second.low, all.second.high);
            out += '\n';
        }
        return out;
    }

    static constexpr int kBatch = 16;
    struct Node { int from, tick, slot, second, acts; uint8_t turns; bool input; };
    Simulator const& m_sim; Section const& m_section; ReachOptions const& m_options; std::atomic<bool> const* m_cancel; std::function<void(float)> const& m_progress;
    ReachResult m_result;
    std::deque<Node> m_nodes;
    // The states of nodes, as long as there is room. `m_slots` and `m_shots` go together.
    std::deque<Player> m_slots; std::vector<ShotPtr> m_shots; std::vector<int> m_free;
    std::vector<Activations> m_acts{1}; std::unordered_map<uint64_t, int> m_actIds;
    Keys m_keys;                                      // cells of the levels before the last
    Seen m_seen;
    std::vector<std::vector<int>> m_waiting[kLevels]; // by level and step
    int m_top[kLevels] = {}, m_late[kLevels] = {};         // the last step where any wait, up to the usual length; the first one after it
    long long m_open = 0, m_count[kLevels] = {}; int m_front = 0, m_usual = 0, m_furthest = 0; double m_best = -1e18;
    unsigned m_rounds = 0; int m_spacing = 64; bool m_alone = false, m_cut = false; int m_limit = 0; // steps, when nodes are searched by themselves
    std::vector<int> m_batch;
    std::unordered_map<int, int> m_killers;

    std::vector<char> inputsOf(int n) const {
        std::vector<char> inputs;
        for (; m_nodes[n].from >= 0; n = m_nodes[n].from) inputs.push_back(m_nodes[n].input);
        std::reverse(inputs.begin(), inputs.end());
        return inputs;
    }
    std::vector<char> m_tried; // steps at which going on like the known play has been tried
    bool rejoined(State const& s, int from, std::vector<char> const& rest, int tick) {
        Along const& a = *m_options.along;
        const size_t at = a.from + tick;
        if (at >= a.buttons->size() || (at < m_tried.size() && m_tried[at])) return false;
        State const& was = (*a.states)[at];
        auto alike = [](Player const& p, Player const& q) {
            return std::fabs(p.x - q.x) < 0.5f && std::fabs(p.y - q.y) < 1 && std::fabs(p.vy - q.vy) < 0.25 && p.mode == q.mode && p.flipped == q.flipped && p.mini == q.mini && p.speed == q.speed && p.grounded == q.grounded;
        };
        if (!alike(s.p1, was.p1) || s.dual != was.dual || (s.dual && !alike(s.p2, was.p2)) || s.turns != was.turns) return false;
        m_tried.resize(a.buttons->size()); m_tried[at] = 1;
        State t = s;
        for (size_t k = at; k < a.buttons->size(); ++k) {
            size_t same = k + 1; while (same < a.buttons->size() && same < k + 16 && (*a.buttons)[same] == (*a.buttons)[k]) ++same;
            Game::ahead = (int)(same - k);
            m_sim.step(t, (*a.buttons)[k], m_section.startTick + tick + (int)(k - at));
            if (t.dead() || m_section.reached(t)) break;
        }
        Game::ahead = 1;
        if (t.dead() || !m_section.reached(t)) return false;
        m_result.buttons = inputsOf(from);
        m_result.buttons.insert(m_result.buttons.end(), rest.begin(), rest.end());
        m_result.buttons.insert(m_result.buttons.end(), a.buttons->begin() + at, a.buttons->end());
        m_result.furthestTick = tick; m_result.verdict = ReachResult::Verdict::Found;
        return true;
    }
    // Whether this state ends the search. The way to it: the inputs to node `from`, then `rest`.
    bool arrived(State const& s, int from, std::vector<char> const& rest, int tick) {
        if (!m_section.reached(s)) return m_options.along && rejoined(s, from, rest, tick);
        const bool further = m_section.reached(s, m_options.further);
        if (!further && !m_first.empty()) return false;
        auto way = inputsOf(from); way.insert(way.end(), rest.begin(), rest.end());
        m_result.furthestTick = tick; m_result.furthestX = s.p1.x;
        if (!further) { m_first = std::move(way); m_enough = 2 * m_result.states + 200'000; return false; } // it may still die right after the end
        m_result.buttons = std::move(way); m_result.further = true; m_result.verdict = ReachResult::Verdict::Found;
        return true;
    }
    std::vector<char> m_first; long long m_enough = 0; // a way that is only known to reach the end itself

    int store(Player const& p, ShotPtr shot) {
        int slot;
        if (m_free.empty()) { slot = (int)m_slots.size(); m_slots.push_back(p); if (m_sim.game) m_shots.push_back(std::move(shot)); }
        else { slot = m_free.back(); m_free.pop_back(); m_slots[slot] = p; if (m_sim.game) m_shots[slot] = std::move(shot); }
        return slot;
    }
    void drop(int n) {
        Node& node = m_nodes[n];
        for (int* slot : {&node.slot, &node.second}) if (*slot >= 0) { if (m_sim.game) m_shots[*slot].reset(); m_free.push_back(*slot); *slot = -1; }
    }
    // The state of a node. If it was given up, the inputs since the last one that is still there lead to it again.
    State stateOf(int n) {
        std::vector<char> inputs;
        int at = n;
        for (; m_nodes[at].slot < 0; at = m_nodes[at].from) inputs.push_back(m_nodes[at].input);
        Node const& node = m_nodes[at];
        State s; s.p1 = m_slots[node.slot]; s.turns = node.turns; s.acts = m_acts[node.acts];
        if (node.second >= 0) { s.dual = true; s.p2 = m_slots[node.second]; }
        if (m_sim.game) s.shot = m_shots[node.slot];
        for (size_t k = inputs.size(); k-- > 0;) m_sim.step(s, inputs[k], m_section.startTick + m_nodes[n].tick - (int)k - 1);
        return s;
    }

    // ---- memory ------------------------------------------------------------------------------------
    size_t used() const {
        return m_nodes.size() * (sizeof(Node) + 2 * sizeof(int)) + (m_slots.size() - m_free.size()) * (sizeof(Player) + (m_sim.game ? 1400 : 0)) + m_keys.bytes() + m_seen.bytes() + m_acts.size() * (sizeof(Activations) + 48);
    }
    void relieve() {
        ++m_result.relieved;
        // 1. States follow from the inputs. Only one at every so many steps stays, and the start.
        m_spacing = std::min(m_spacing * 2, 1 << 20);
        for (int n = 1; n < (int)m_nodes.size(); ++n) if (m_nodes[n].tick % m_spacing) drop(n);
        // 2. What was there before: forgetting it repeats work, but loses nothing.
        if (m_keys.bytes() + m_seen.bytes() > m_options.memory / 4) { m_keys.clear(); m_seen.clear(); }
        // 3. Too many nodes even so: from now on each waiting one is searched by itself.
        if (used() > m_options.memory / 4 * 3) m_alone = true;
    }
    // Depth first from one node on, with nothing kept but the way there and a small memory of what was there before.
    void alone(int n) {
        struct Step { State s; int tried = 0; };
        std::vector<Step> way{{stateOf(n)}};
        const int first = m_nodes[n].tick;
        std::vector<char> inputs;
        while (!way.empty()) {
            if ((++m_result.states & 1023) == 0 && m_cancel && *m_cancel) return;
            Step& at = way.back();
            const int tick = first + (int)way.size() - 1;
            if (at.tried == 2) { way.pop_back(); if (!inputs.empty()) inputs.pop_back(); continue; }
            if (tick >= m_limit) { m_cut = true; at.tried = 2; continue; }
            const bool input = at.tried++ != at.s.p1.button;
            State s = at.s;
            m_sim.step(s, input, m_section.startTick + tick);
            if (s.dead()) continue;
            if (m_section.reached(s) || m_options.along) { auto rest = inputs; rest.push_back(input); if (arrived(s, n, rest, tick + 1)) return; }
            if (m_seen.bytes() > std::max<size_t>(m_options.memory / 8, 1 << 22)) m_seen.clear();
            std::array<uint64_t, kLevels> keys; keysOf(s, tick + 1, keys);
            if (!m_seen.add(keys[kLevels - 1], s.p1.strain, s.p1.wait)) continue;
            inputs.push_back(input); way.push_back({std::move(s)});
        }
    }

    // ---- expanding ---------------------------------------------------------------------------------
    // Both inputs from every state of the batch. All of them are at the same step.
    void expand() {
        State states[2 * kBatch]; StepInfo infos[2 * kBatch]; bool lives[2 * kBatch];
        const int count = (int)m_batch.size(), tick = m_nodes[m_batch[0]].tick, now = m_section.startTick + tick;
        for (int i = 0; i < count; ++i) {
            states[2 * i] = stateOf(m_batch[i]);
            if (const double p = m_section.progress(states[2 * i]); p > m_best) { m_best = p; m_furthest = m_batch[i]; m_result.furthestTick = tick; m_result.furthestX = states[2 * i].p1.x; m_killers.clear(); }
            states[2 * i + 1] = states[2 * i];
            if (m_options.look > 0) look(states[2 * i], tick);
        }
        auto inputOf = [&](int i) { return (i & 1) != m_button[i / 2]; }; // first the button as it is
        for (int i = 0; i < count; ++i) m_button[i] = states[2 * i].p1.button;
        m_result.states += count;
        if (!m_sim.game) for (int i = 0; i < 2 * count; ++i) { m_sim.step(states[i], inputOf(i), now, &infos[i]); lives[i] = !states[i].dead(); }
        else {
            Game::Try tries[2 * kBatch]; int whose[2 * kBatch], n = 0;
            // Where every step is known, so is what gets through; without a play to come back to, how far the others get is of interest, too.
            auto const* atlas = states[0].shot->atlas(); const bool through = m_options.along && atlas && atlas->clickCost == m_sim.clickCost;
            for (int i = 0; i < 2 * count; ++i) {
                bool button = inputOf(i);
                lives[i] = m_sim.press(states[i], button, now);
                if (lives[i]) { whose[n] = i; tries[n++] = {&states[i], button, now, 1, true, through}; }
            }
            m_sim.game->fly(tries, n, [&](size_t k, int, StepInfo const& info) { infos[whose[k]] = info; return true; });
            for (int k = 0; k < n; ++k) lives[whose[k]] = !states[whose[k]].dead();
        }
        for (int i = 0; i < 2 * count; ++i) {
            const int from = m_batch[i / 2];
            if (!lives[i] && m_options.look > 0) ended(stateOf(from), infos[i].killer, tick);
            if (!lives[i]) { if (infos[i].killer && tick + 3 >= m_result.furthestTick) ++m_killers[infos[i].killer]; continue; }
            if (arrived(states[i], from, {inputOf(i)}, tick + 1)) return;
            const int off = (i & 1) && coasts(states[i].p1.mode) && now % 4 ? (now % 2 ? 2 : 1) : 0; // a finer rhythm is a finer level
            add(states[i], from, inputOf(i), tick + 1, off);
        }
    }
    bool m_button[kBatch] = {};

    // The cell of a state on a level. Each level tells apart whatever the ones before it do.
    void keysOf(State const& s, int tick, std::array<uint64_t, kLevels>& keys) const {
        uint64_t h = mix(0x51ed27, (uint64_t)tick | (uint64_t)s.dual << 32 | (uint64_t)s.turns << 40);
        h = mix(h, flags(s.p1)); if (s.dual) h = mix(h, flags(s.p2));
        for (int i = 0; i < s.acts.count; ++i) h = mix(h, s.acts.change[i]);
        auto rough = [&](Player const& p) {
            h = mix(h, (uint64_t)cell(p.x, p.sideways ? 4.5 : 1.5)); h = mix(h, bits(p.floor));
            uint64_t used = 0; for (int u : p.used) used += (uint64_t)(uint32_t)u * 0x9E3779B97F4A7C15ull;
            h = mix(h, used);
            if (p.mode == Mode::Robot && p.rising) h = mix(h, (uint64_t)(p.robotTime * 40));
        };
        rough(s.p1); if (s.dual) rough(s.p2);
        if (coasts(s.p1.mode)) h = mix(h, m_sim.rested(s.p1));
        double fine = 1;
        for (int l = 0; l < kLevels - 2; ++l, fine /= 4) {
            uint64_t k = h;
            auto place = [&](Player const& p) {
                k = mix(k, (uint64_t)cell(p.y, (coasts(p.mode) ? 2 : 0.5) * fine));
                if (p.mode != Mode::Wave) k = mix(k, (uint64_t)cell(p.vy, (coasts(p.mode) ? 0.4 : 0.2) * fine));
                if (l) { k = mix(k, (uint64_t)cell(p.x, 1.5 * fine)); if (m_sim.world->tilted) k = mix(k, (uint64_t)cell(p.turn, fine)); }
            };
            place(s.p1); if (s.dual) place(s.p2);
            if (l) for (int i = 0; i < s.acts.count; ++i) k = mix(k, (uint64_t)s.acts.tick[i] >> std::max(0, 3 - l));
            if (l == 1) k = mix(k, m_sim.rested(s.p1)); else if (l == 2) k = mix(k, (uint64_t)s.p1.wait); else if (l > 2) k = mix(k, (uint64_t)s.p1.wait << 8 | s.p1.strain);
            keys[l] = mix(k, l);
        }
        uint64_t a = exactly(s.p1, h, false); if (s.dual) a = exactly(s.p2, a, false);
        if (s.shot) a = mix(mix(a, s.shot->alike()), s.shot->course(m_section.startTick + tick));
        for (int i = 0; i < s.acts.count; ++i) a = mix(a, (uint64_t)s.acts.tick[i]);
        keys[kLevels - 2] = mix(mix(a, (uint64_t)s.p1.wait << 8 | s.p1.strain), kLevels - 2);
        uint64_t e = exactly(s.p1, h); if (s.dual) e = exactly(s.p2, e);
        if (s.shot) e = mix(e, s.shot->exact()); // with the game: everything it keeps, not only what is known here
        for (int i = 0; i < s.acts.count; ++i) e = mix(e, (uint64_t)s.acts.tick[i]);
        keys[kLevels - 1] = mix(e, kLevels);
    }

    // Puts a state in line unless it was there before. `least`: the first level at which it may count.
    bool add(State const& s, int from, bool input, int tick, int least) {
        std::array<uint64_t, kLevels> keys;
        keysOf(s, tick, keys);
        if (!m_seen.add(keys[kLevels - 1], s.p1.strain, s.p1.wait)) return false;
        int level = 0;
        if (m_keys.has(keys[kLevels - 2])) level = kLevels - 1;
        while (level < kLevels - 1 && m_keys.has(keys[level])) ++level;
        level = std::max(level, least);
        for (int l = level; l < kLevels - 1; ++l) m_keys.add(keys[l]);
        const int n = (int)m_nodes.size();
        int acts = 0;
        if (s.acts.count) {
            uint64_t h = s.acts.count;
            for (int i = 0; i < s.acts.count; ++i) h = mix(h, (uint64_t)s.acts.change[i] << 32 | (uint32_t)s.acts.tick[i]);
            auto [it, added] = m_actIds.try_emplace(h, (int)m_acts.size());
            if (added) m_acts.push_back(s.acts);
            acts = it->second;
        }
        const int slot = store(s.p1, s.shot), second = s.dual ? store(s.p2, nullptr) : -1;
        m_nodes.push_back({from, tick, slot, second, acts, s.turns, input});
        auto& waiting = m_waiting[level];
        if ((int)waiting.size() <= tick) waiting.resize(tick + 256);
        waiting[tick].push_back(n);
        if (tick <= m_usual) m_top[level] = std::max(m_top[level], tick); else m_late[level] = m_late[level] ? std::min(m_late[level], tick) : tick;
        ++m_open; ++m_count[level];
        m_front = std::max(m_front, std::min(tick, m_usual)); // what `pick` measures distances from
        return true;
    }

    // The cheapest states in line, all at the same step.
    void pick() {
        m_batch.clear();
        if (!m_open || (m_options.levels && !m_cut && !std::any_of(m_count, m_count + std::min(m_options.levels, kLevels), [](long long n) { return n > 0; }))) return;
        int best = -1, at = 0; double least = 1e300;
        for (int l = 0; l < kLevels; ++l) {
            auto& waiting = m_waiting[l];
            if (waiting.empty()) continue;
            int& top = m_top[l];
            top = std::min(top, (int)waiting.size() - 1);
            while (top > 0 && waiting[top].empty()) --top;
            if (!waiting[top].empty()) if (const double cost = 3.0 * l + std::log2(1 + (m_front - top) / 30.0); cost < least) { least = cost; best = l; at = top; }
            // Beyond the usual length, as in a loop, the earliest first: nobody may run away for ever.
            int& late = m_late[l];
            if (!late) continue;
            while (late < (int)waiting.size() && waiting[late].empty()) ++late;
            if (late >= (int)waiting.size()) { late = 0; continue; }
            if (const double cost = 3.0 * l + 4.0 * late / m_usual; cost < least) { least = cost; best = l; at = late; }
        }
        auto& list = m_waiting[best][at];
        const int count = m_alone ? 1 : std::min<int>(m_sim.game ? kBatch : 1, (int)list.size());
        m_batch.assign(list.end() - count, list.end());
        list.resize(list.size() - count); m_open -= count;
        m_count[best] -= count; m_expanded[best] += count;
        m_result.level = std::max(m_result.level, best);
    }
};

} // namespace

ReachResult reach(Simulator const& sim, Section const& section, ReachOptions const& options, std::atomic<bool> const* cancel, std::function<void(float)> const& progress) {
    // The proof knows how the simulation treats solids, not how the game does.
    if (sim.game || !walled(sim, section)) return Search(sim, section, options, cancel, progress).run();
    ReachOptions some = options; // only to show how far one gets
    some.tries = options.tries ? std::min(options.tries, 200'000LL) : 200'000; 
    ReachResult r = Search(sim, section, some, cancel, progress).run();
    if (r.verdict == ReachResult::Verdict::Stopped && !(cancel && *cancel)) r.verdict = ReachResult::Verdict::Impossible;
    return r;
}

Every every(Simulator const& sim, Section const& section, int most, std::atomic<bool> const* cancel) {
    const auto begin = std::chrono::steady_clock::now();
    constexpr int kDead = -1, kThere = -2;
    struct Next { int to[2]; };
    std::vector<std::vector<Next>> graph;
    std::vector<State> now{section.start}, next;
    if (!sim.game) now[0].shot.reset();
    Every r;
    for (int tick = 0; !now.empty(); ++tick) {
        r.width.push_back((int)now.size());
        if ((int)now.size() > most || (cancel && *cancel)) break;
        std::unordered_map<uint64_t, int> known; known.reserve(2 * now.size());
        auto& links = graph.emplace_back(now.size()); next.clear();
        for (size_t first = 0; first < now.size() && !(cancel && *cancel); first += 16) {
            const int count = (int)std::min<size_t>(16, now.size() - first);
            State states[32]; bool lives[32]; Game::Try tries[32]; int n = 0;
            for (int i = 0; i < 2 * count; ++i) {
                states[i] = now[first + i / 2];
                if (!sim.game) { sim.step(states[i], i & 1, section.startTick + tick); continue; }
                bool button = i & 1;
                if ((lives[i] = sim.press(states[i], button, section.startTick + tick))) tries[n++] = {&states[i], button, section.startTick + tick, 1, true};
                else states[i].p1.dead = true;
            }
            if (sim.game) sim.game->fly(tries, n, [](size_t, int, StepInfo const&) { return true; });
            r.steps += 2 * count;
            for (int i = 0; i < 2 * count; ++i) {
                State& s = states[i]; int& to = links[first + i / 2].to[i & 1];
                if (s.dead()) { to = kDead; continue; }
                if (section.reached(s)) { to = kThere; continue; }
                uint64_t h = mix(flags(s.p1), (uint64_t)s.dual | (uint64_t)s.turns << 8 | (uint64_t)s.p1.strain << 16 | (uint64_t)s.p1.wait << 24);
                h = exactly(s.p1, h, false); if (s.dual) h = exactly(s.p2, mix(h, flags(s.p2)), false);
                for (int k = 0; k < s.acts.count; ++k) h = mix(h, (uint64_t)s.acts.change[k] << 32 | (uint32_t)s.acts.tick[k]);
                if (s.shot) h = mix(mix(h, s.shot->alike()), s.shot->course(section.startTick + tick + 1));
                auto [it, fresh] = known.try_emplace(h, (int)next.size());
                if (fresh) next.push_back(std::move(s));
                to = it->second;
            }
        }
        now.swap(next);
    }
    r.complete = now.empty() && !(cancel && *cancel);
    if (r.complete) { // from the back: how many inputs lead from each state to the end, as value * 2^exponent
        std::vector<double> after, ways; int exponent = 0;
        for (size_t t = graph.size(); t-- > 0; after.swap(ways)) {
            ways.assign(graph[t].size(), 0); double top = 0; int alive = 0;
            for (size_t i = 0; i < ways.size(); ++i) {
                for (int to : graph[t][i].to) ways[i] += to == kThere ? std::ldexp(1., -exponent) : to == kDead ? 0 : after[to];
                top = std::max(top, ways[i]); alive += ways[i] > 0;
            }
            r.useful += alive; r.crowd = std::max(r.crowd, alive);
            if (top > 1e100) { const int e = std::ilogb(top); for (double& w : ways) w = std::ldexp(w, -e); exponent += e; }
        }
        r.inputs = after[0] > 0 ? std::log10(after[0]) + exponent * std::log10(2.) : -1;
    }
    r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    return r;
}

std::string Every::text() const {
    std::string out = "every play: " + std::to_string(steps) + " steps, ";
    char part[160];
    if (complete) std::snprintf(part, sizeof part, "10^%.1f inputs get through, %lld useful states, at most %d at one step", inputs, useful, crowd);
    else std::snprintf(part, sizeof part, "stopped at step %zu", width.size());
    out += part; std::snprintf(part, sizeof part, ", %.1f s; states", seconds); out += part;
    const size_t every = std::max<size_t>(1, width.size() / 40);
    for (size_t i = 0; i < width.size(); i += every) out += " " + std::to_string(i) + ":" + std::to_string(width[i]);
    return out + " last:" + std::to_string(width.empty() ? 0 : width.back());
}

} // namespace gdp
