#include "Region.hpp"
#include "Game.hpp"
#include "Crew.hpp"
#include <algorithm>
#include <numeric>
#include <bit>
#include <chrono>
#include <cstdio>
#include <memory>
#include <span>
#include <tuple>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace gdp {
namespace {

constexpr int kDead = -1;
constexpr float kFine = 2e-4f;       // how exactly an edge is known
constexpr float kRound = 1e-4f;      // what adding and taking away again may change a place on a line by
// Heights are the very numbers that the game has, to the last bit. A wave comes back to the same ones again and again, also to those at which
// something ends, so nothing may be rounded. That works because all numbers between two powers of two are equally far apart: there a
// step adds the same to each of them, and taking it away again leads back exactly. So no range is taken for one across a power of two.
float above(float y) { return std::nextafter(y, 1e30f); }
float below(float y) { return std::nextafter(y, -1e30f); }
int grid(float y) { return y == 0 ? 0 : (std::ilogb(y) + 200) * (y < 0 ? -1 : 1); }
constexpr float kNext = 2e-3f;       // at most between two heights that are next to each other
constexpr float kJoin = 12;           // ranges closer than this are looked at as one
constexpr int kMostManners = 100'000; // at one step, until it is known how many the game has
constexpr size_t kMostSamples = 240; // for one range of heights

// A map that is gone through in the order in which things have been put in. Some keys come from where objects lie in the memory, which is
// another place each time the game is started, and what the search does must not depend on that.
template <class V> class Ordered {
    std::unordered_map<uint64_t, size_t> m_at; std::deque<std::pair<uint64_t, V>> m_all;
public:
    V& operator[](uint64_t k) { const auto [it, fresh] = m_at.try_emplace(k, m_all.size()); if (fresh) m_all.emplace_back(std::piecewise_construct, std::forward_as_tuple(k), std::forward_as_tuple()); return m_all[it->second].second; }
    V& at(uint64_t k) { return m_all[m_at.at(k)].second; }
    V const& at(uint64_t k) const { return m_all[m_at.at(k)].second; }
    auto begin() { return m_all.begin(); }
    auto end() { return m_all.end(); }
};

uint64_t mix(uint64_t h, uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); h = (h ^ h >> 32) * 0xff51afd7ed558ccdull; return h ^ h >> 29; }

struct Range { float lo, hi; };
bool even(Range at, float by) { return grid(at.lo) == grid(at.hi) && grid(at.lo + by) == grid(at.hi + by); }
// The same is added to all of them, and can be taken away again.
bool clean(Range at, float by) { return even(at, by) && grid(at.lo + by) == grid(at.lo) && (at.lo + by) - at.lo == by; }
// The powers of two that a step of up to `reach` from somewhere in there may lead across. Close to 0 they are too many to be told apart.
template <class F> void edgesOfGrid(Range at, float reach, F const& f) {
    for (float edge = 4; edge < 1e6f; edge *= 2) for (float y : {edge, -edge}) if (y >= at.lo - reach && y <= at.hi + reach) f(y);
    if (at.lo - reach < 4 && at.hi + reach > -4) f(0.f);
}
bool nearGrid(Range at, float reach) { bool any = false; edgesOfGrid(at, reach, [&](float) { any = true; }); return any; }
// Heights that a finger can bring a player to, and how tired it is there at least, as in Player.
struct Tired { float lo, hi; int strain, wait; };
// A range of heights that goes on alike: to manner `to`, `by` further up, or all of it to the height `by`. `info`: what happens in the step.
struct Piece {
    float lo, hi; double by; int to; int info : 31, fixed : 1;
    // Where that leads: rounded once, as in the game. The heights that lead to one from there on, or up to there.
    float at(float y) const { return (float)(fixed ? by : y + by); }
    float from(float to) const { float y = (float)(to - by); for (int i = 0; i < 4 && at(y) < to; ++i) y = above(y); for (int i = 0; i < 4 && at(below(y)) >= to; ++i) y = below(y); return y; }
    float upTo(float to) const { float y = (float)(to - by); for (int i = 0; i < 4 && at(y) > to; ++i) y = below(y); for (int i = 0; i < 4 && at(above(y)) <= to; ++i) y = above(y); return y; }
};

// By how long the finger still has to wait (0 to 7 steps): one more than the most strain that still gets through; 0 for none.
struct Finger {
    std::array<uint8_t, 8> most{};
    bool operator==(Finger const&) const = default;
    bool any() const { return std::any_of(most.begin(), most.end(), [](uint8_t m) { return m; }); }
    void join(Finger const& o) { for (size_t i = 0; i < most.size(); ++i) most[i] = std::max(most[i], o.most[i]); }
    Finger rests() const {
        Finger f;
        for (size_t w = 0; w < most.size(); ++w) { const int m = most[w ? w - 1 : 0]; f.most[w] = (uint8_t)(m ? std::min(m + 1, 255) : 0); }
        return f;
    }
    Finger clicks(int cost) const {
        Finger f;
        if (cost <= 0) { f.most.fill(most[0]); return f; }
        const int m = most[std::max(cost / 3 - 1, 0)] - cost + 1;
        f.most[0] = (uint8_t)std::clamp(m, 0, 2 * cost + 1);
        return f;
    }
};
struct Region { float lo, hi; Finger finger; };

// Two players, or gameplay that is turned, need more than a height. What can be reached with one set of inputs is still a line: some
// of the four coordinates move along with one number, the others are fixed to it. They are, in this order, across and along for the
// first player, then for the second one. The number is the first that moves.
using Places = std::array<float, 4>;
Places placesOf(State const& s) { return {s.p1.y, s.p1.x, s.dual ? s.p2.y : 0, s.dual ? s.p2.x : 0}; }
void put(State& s, Places const& at) { s.p1.y = at[0]; s.p1.x = at[1]; if (s.dual) { s.p2.y = at[2]; s.p2.x = at[3]; } }
bool plain(State const& s) { return !s.dual && !s.p1.sideways; }
struct Line {
    uint8_t moves = 1; Places at{}; // one point of it
    int lead() const { return std::countr_zero((unsigned)moves); }
    Places to(float u) const { Places p = at; const float by = u - at[lead()]; for (int c = 0; c < 4; ++c) if (moves >> c & 1) p[c] = c == lead() ? u : at[c] + by; return p; }
};
constexpr int kLoose = 1 << 28; // a sample's next manner is not known before it is known on which line it is

struct Manner {
    bool lined = false; Line line;   // more than a height
    State state;                     // one of them; without a shot if it has not been needed yet, then it is put together from these
    ShotPtr origin; std::shared_ptr<Game::Trail const> since; std::shared_ptr<State const> example; std::shared_ptr<State const> now;
    uint64_t loose = 0, behind = 0, stance = 0;
    std::vector<Range> at; std::vector<Tired> tired; // `tired`: only for one way
    std::vector<Piece> pieces[2];
    bool clicks = false;             // the button is not down yet
    std::shared_ptr<Game::Words const> over; int met = 0; // what else those taken for the same with it had, see Search::twins; `met`: on a line, whether that is set
    int id = 0; bool ready = false;  // its place in the layer; `ready`: put together for this step
};

struct Sample { float y, to; int next, info = 0, held = -1; }; // `held`: the state after it, if a height is not enough

// How far from the middle of a player objects are met: all of it, the parts that die in a block, and how deep it may be in one to land.
std::array<float, 4> sizes(Player const& p) { const float half = p.half(); return {half, p.mini ? 2.7f : 4.5f, half * .3f, half - 10}; }

// Heights at which something may change for this player, who will be at `x` along the level. `tilted`: where that is not at the top or the bottom of an object.
void edges(World const& world, Player const& p, float x, int tick, Activations const& acts, float lo, float hi, std::vector<float>& out, std::vector<Range>& tilted) {
    out.clear(); tilted.clear();
    const float half = p.half(), core = half * .3f;
    int last[64]; size_t n = 0;
    auto see = [&](Object const& o) {
        for (size_t i = 0; i < std::min<size_t>(n, 64); ++i) if (last[i] == o.uid) return;
        last[n++ % 64] = o.uid;
        if (o.kind == Kind::Slope || o.radius > 0 || o.oriented) { const float h = World::tall(o) + half + 1; tilted.push_back({o.y - h, o.y + h}); }
        for (float r : sizes(p)) { out.push_back(o.y + o.h / 2 + r); out.push_back(o.y - o.h / 2 - r); }
        // Only touched by a corner, the tip of a slope or the side of a circle leaves no more than a thin strip, so its borders are worked out.
        auto strip = [&](float from, float to) { for (float r : {half, core}) { out.push_back(from - r); out.push_back(to + r); } };
        if (o.kind == Kind::Slope) {
            const float rise = o.h / o.w;
            for (float along : {half, -half, core, -core, 0.f}) { const float at = std::clamp((x + along - o.x) / o.w, -.5f, .5f) * o.h; strip(o.y - at, o.y + at); strip(o.y + at, o.y - at); }
            // How far the middle is from the surface, also where that would go on, and where the middle leaves the box.
            for (float r : {half, core}) { const float away = r * std::sqrt(1 + rise * rise); for (float y : {o.y + (x - o.x) * rise, o.y - (x - o.x) * rise}) { out.push_back(y + away); out.push_back(y - away); } }
            out.push_back(o.y + o.h / 2); out.push_back(o.y - o.h / 2);
        } else if (o.radius > 0) {
            for (float r : {half, core}) if (const float off = std::max(0.f, std::fabs(x - o.x) - r); off < o.radius) { const float up = std::sqrt(o.radius * o.radius - off * off); out.push_back(o.y + up + r); out.push_back(o.y - up - r); }
            for (float r : {o.radius, o.radius + half, o.radius + core}) if (const float off = x - o.x; std::fabs(off) < r) { const float up = std::sqrt(r * r - off * off); out.push_back(o.y + up); out.push_back(o.y - up); }
        } else if (o.oriented) {
            // Both are turned. Where the middle of the player may be, seen from the middle of the object, is a shape with these corners.
            for (float turn : p.mode == Mode::Wave ? std::array{0.f, .785398f, 1.107149f} : std::array{0.f, .785398f, p.turn}) for (float way : {turn, -turn}) {
                std::array<std::pair<float, float>, 16> all; int n = 0;
                auto corner = [](int k, float w, float h, float angle) {
                    const float u = (k == 0 || k == 3 ? -.5f : .5f) * w, v = (k < 2 ? -.5f : .5f) * h;
                    return std::pair{u * std::cos(angle) - v * std::sin(angle), u * std::sin(angle) + v * std::cos(angle)};
                };
                for (int a = 0; a < 4; ++a) for (int b = 0; b < 4; ++b) { auto const [u, v] = corner(a, o.w, o.h, o.angle); auto const [d, e] = corner(b, 2 * half, 2 * half, way); all[n++] = {u + d, v + e}; }
                float low = 1e9f, high = -1e9f; const float at = x - o.x;
                for (int a = 0; a < 16; ++a) for (int b = 0; b < a; ++b) {
                    auto const [u, v] = all[a]; auto const [d, e] = all[b];
                    if ((u - at) * (d - at) >= 0) continue;
                    const float y = v + (e - v) * (at - u) / (d - u); low = std::min(low, y); high = std::max(high, y);
                }
                if (low <= high) for (float y : {low, high}) { out.push_back(o.y + y); out.push_back(o.y - y); } // whichever way it is turned
            }
        }
    };
    for (float y = lo; ; y += 15) { world.around(p.x, std::min(y, hi), tick, acts, p.sideways, see); if (y >= hi) break; }
    for (float r : {half, half * 2, 15.f}) { out.push_back(p.floor + r); out.push_back(p.ceil - r); }
}

// Takes a range apart by what a player there can touch in the next step: 0 nothing, 1 only the ground or the ceiling, 2 objects.
struct Zone { Range at; int touch; };
void zones(World const& world, Player const& p, int tick, Activations const& acts, Range range, std::vector<Zone>& out) {
    out.clear();
    const float half = p.half(), apart = 5, high = std::fabs(p.vy) / 4 + 6; // the fastest step, a jump, and a little more
    static thread_local std::vector<Range> met; met.clear();
    auto see = [&](Object const& o) {
        if (o.kind == Kind::Decoration) return;
        const float size = o.oriented ? half * 1.42f : half, w = World::extent(o) + size + apart, h = World::tall(o) + size + high; // what is turned meets a turned player
        if (std::fabs(o.x - p.x) < w && o.y + h > range.lo && o.y - h < range.hi) met.push_back({o.y - h, o.y + h});
    };
    for (float y = range.lo; ; y += 15) { world.around(p.x, std::min(y, range.hi), tick, acts, p.sideways, see); if (y >= range.hi) break; }
    std::sort(met.begin(), met.end(), [](Range a, Range b) { return a.lo < b.lo; });
    // The ground keeps some modes further away than their size.
    const float room = std::max(half, 15.f) + high, low = p.floor + room, top = p.ceil - room;
    auto free = [&](float lo, float hi) { // no object between these
        if (lo < low) { const float to = std::min(hi, low); out.push_back({{lo, to}, 1}); if (to >= hi) return; lo = to; }
        if (lo > top) { out.push_back({{lo, hi}, 1}); return; }
        const float to = std::min(hi, top);
        if (to > lo || (to >= hi && lo == hi)) out.push_back({{lo, to}, 0});
        if (hi > to) out.push_back({{to, hi}, 1});
    };
    float at = range.lo; bool open = true; // `open`: nothing has been said about `at` yet
    for (size_t i = 0; i < met.size();) {
        Range one = met[i++];
        while (i < met.size() && met[i].lo <= one.hi) one.hi = std::max(one.hi, met[i++].hi);
        const float lo = std::max(one.lo, range.lo), hi = std::min(one.hi, range.hi);
        if (lo > at) free(at, lo);
        out.push_back({{lo, hi}, 2}); at = hi; open = false;
    }
    if (at < range.hi || open) free(at, range.hi);
}

void unite(std::vector<Range>& all) {
    std::sort(all.begin(), all.end(), [](Range a, Range b) { return a.lo < b.lo; });
    size_t n = 0;
    for (Range r : all) {
        if (n && r.lo - all[n - 1].hi < kJoin) all[n - 1].hi = std::max(all[n - 1].hi, r.hi); else all[n++] = r;
    }
    all.resize(n);
}

// At each height only those that no other one is less tired than. Nothing is put together that is not the same: that a finger of one play
// has waited longer and that of another one has clicked less does not mean that there is one that has done both.
void least(std::vector<Tired>& all) {
    if (all.size() < 2) return;
    std::vector<float> cuts;
    for (auto const& t : all) { cuts.push_back(t.lo); cuts.push_back(t.hi); }
    std::sort(cuts.begin(), cuts.end()); cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    std::sort(all.begin(), all.end(), [](Tired const& a, Tired const& b) { return a.lo < b.lo; });
    std::vector<Tired> out; std::vector<Tired const*> open, front; std::vector<size_t> last, now; size_t next = 0; // `last`: those that end at this cut
    for (size_t i = 0; i < cuts.size(); ++i) for (int part = 0; part < 2; ++part) { // the point itself, and up to the next one
        const float a = cuts[i], b = part ? i + 1 < cuts.size() ? cuts[i + 1] : a : a;
        if (part && b == a) continue;
        while (next < all.size() && all[next].lo <= a) open.push_back(&all[next++]);
        std::erase_if(open, [&](Tired const* t) { return t->hi < b; });
        front.clear(); now.clear();
        for (auto t : open) {
            if (std::any_of(front.begin(), front.end(), [&](auto o) { return o->strain <= t->strain && o->wait <= t->wait; })) continue;
            std::erase_if(front, [&](auto o) { return t->strain <= o->strain && t->wait <= o->wait; });
            front.push_back(t);
        }
        for (auto t : front) {
            const auto same = std::find_if(last.begin(), last.end(), [&](size_t k) { return (out[k].hi == a || above(out[k].hi) == a) && out[k].strain == t->strain && out[k].wait == t->wait; });
            if (same != last.end()) { out[*same].hi = b; now.push_back(*same); }
            else if (part || std::none_of(last.begin(), last.end(), [&](size_t k) { return out[k].hi == a && out[k].strain <= t->strain && out[k].wait <= t->wait; })) { now.push_back(out.size()); out.push_back({a, b, t->strain, t->wait}); }
        }
        // A single height at the edge of a range that is no more tired is part of it.
        if (part) for (size_t k : last) if (out[k].lo == out[k].hi && std::any_of(front.begin(), front.end(), [&](auto t) { return t->strain <= out[k].strain && t->wait <= out[k].wait; })) out[k].hi = out[k].lo - 1;
        last.swap(now);
    }
    std::erase_if(out, [](Tired const& t) { return t.hi < t.lo; });
    std::sort(out.begin(), out.end(), [](Tired const& a, Tired const& b) { return a.lo < b.lo; });
    all = std::move(out);
}

// One layer over another: at each height the best of all.
void best(std::vector<Region>& all) {
    if (all.size() < 2) return;
    std::vector<float> cuts;
    for (auto const& r : all) { cuts.push_back(r.lo); cuts.push_back(r.hi); }
    std::sort(cuts.begin(), cuts.end()); cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    std::sort(all.begin(), all.end(), [](Region const& a, Region const& b) { return a.lo < b.lo; });
    std::vector<Region> out; std::vector<Region const*> open; size_t next = 0;
    for (size_t i = 0; i < cuts.size(); ++i) for (int part = 0; part < 2; ++part) { // the height itself, and up to the next one
        const float a = cuts[i], b = part ? i + 1 < cuts.size() ? cuts[i + 1] : a : a;
        if (part && b == a) continue;
        while (next < all.size() && all[next].lo <= a) open.push_back(&all[next++]);
        std::erase_if(open, [&](Region const* r) { return r->hi < b; });
        Finger f; for (auto r : open) f.join(r->finger);
        if (!f.any()) continue;
        const bool on = !out.empty() && (out.back().hi == a || above(out.back().hi) == a);
        if (on && out.back().finger == f) { out.back().hi = b; continue; }
        if (part && on && out.back().hi == a && out.back().lo == a) { Finger g = f; g.join(out.back().finger); if (g == f) { out.back() = {a, b, f}; continue; } }
        if (!part && on && out.back().hi == a) { Finger g = f; g.join(out.back().finger); if (g == out.back().finger) continue; }
        out.push_back({a, b, f});
    }
    all = std::move(out);
}

// The most tired finger at a height, and how far it is to the edge of the region.
std::pair<bool, float> inside(std::span<Region const> all, float y, Player const& p, float off = 0) {
    auto good = [&](Region const& g) { return g.finger.most[std::min<size_t>(p.wait, 7)] > p.strain; };
    for (size_t i = 0; i < all.size(); ++i) {
        if (y < all[i].lo - off || y > all[i].hi + off || !good(all[i])) continue;
        float lo = all[i].lo, hi = all[i].hi;
        for (size_t k = i; k-- > 0 && above(all[k].hi) >= lo && good(all[k]);) lo = all[k].lo;
        for (size_t k = i + 1; k < all.size() && all[k].lo <= above(hi) && good(all[k]); ++k) hi = all[k].hi;
        return {true, std::min(y - lo, hi - y)};
    }
    return {false, 0.f};
}

// All layers, kept small: lists of all manners of a step in one piece, with where each begins.
struct Map : Atlas, std::enable_shared_from_this<Map> {
    struct Layer {
        std::vector<uint64_t> keys; std::vector<Player> players; std::vector<int> acts; std::vector<uint8_t> turns; std::vector<char> clicks;
        std::vector<Piece> pieces; std::vector<uint32_t> first{0};   // of manner i with the button up or down: 2 * i + button
        std::vector<Region> wins; std::vector<uint32_t> firstWin{0};
        struct Lined { Line line; bool dual; Player second; uint64_t loose; Player first; uint8_t turns; };
        std::vector<uint8_t> past;                                   // in place of `players`, for one way only: whether the end is reached, and by how much
        std::vector<Lined> lined; std::vector<int> lineOf;          // empty as long as heights are enough
        Lined const* lines(size_t i) const { return i < lineOf.size() && lineOf[i] >= 0 ? &lined[lineOf[i]] : nullptr; }
        float x = 0;
        std::span<Piece const> of(size_t i, bool b) const { return {pieces.data() + first[2 * i + b], first[2 * i + b + 1] - first[2 * i + b]}; }
        std::span<Region const> winsOf(size_t i) const { return firstWin.size() > i + 1 ? std::span<Region const>{wins.data() + firstWin[i], firstWin[i + 1] - firstWin[i]} : std::span<Region const>{}; }
    };
    std::vector<Layer> layers; std::vector<StepInfo> infos; std::vector<Activations> acts;
    int startTick = 0;

    struct At : Shot {
        std::shared_ptr<Map const> map; int step, manner; float y;
        At(std::shared_ptr<Map const> m, int step, int manner, float y) : map(std::move(m)), step(step), manner(manner), y(y) {}
        uint64_t exact() const override { return mix((uint64_t)(uint32_t)step << 32 | (uint32_t)manner, std::bit_cast<uint32_t>(y)); }
        Atlas const* atlas() const override { return map.get(); }
    };
    static Piece const* at(std::span<Piece const> all, float y) {
        Piece const* best = nullptr; float off = 5 * kFine; // of an edge that is known this exactly, either side will do
        for (Piece const& p : all) {
            const float d = std::max({p.lo - y, y - p.hi, 0.f});
            if (d < off) { off = d; best = &p; if (d == 0) break; }
        }
        return best;
    }
    void step(State& s, bool button, int tick, bool through, StepInfo& info) const override {
        info = {};
        auto const& from = static_cast<At const&>(*s.shot);
        const size_t t = from.step; (void)tick;
        s.p1.button = button;
        Piece const* p = t + 1 < layers.size() ? at(layers[t].of(from.manner, button), from.y) : nullptr;
        if (!p) { s.p1.dead = true; return; }
        info = infos[p->info];
        const float y = p->at(from.y);
        Layer const& next = layers[t + 1];
        if (p->to == kDead) { if (layers[t].lines(from.manner)) { s.p1.dead = true; return; } s.p1.y = y; if (next.x != 0) s.p1.x = next.x; s.p1.dead = true; return; }
        const uint8_t strain = s.p1.strain, wait = s.p1.wait;
        s.p1 = next.players[p->to]; s.p1.y = y; s.p1.strain = strain; s.p1.wait = wait;
        s.turns = next.turns[p->to]; s.acts = acts[next.acts[p->to]]; s.dual = false;
        if (auto const* l = next.lines(p->to)) { s.dual = l->dual; s.p2 = l->second; s.p2.button = button; put(s, l->line.to(y)); }
        if (through && !inside(next.winsOf(p->to), y, s.p1).first) { s.p1.dead = true; info.killer = 0; }
        s.shot = std::make_shared<At>(from.map, (int)t + 1, p->to, y);
    }
};

class Search {
    using Clock = std::chrono::steady_clock;
    Simulator const& m_sim; Section const& m_sec; std::atomic<bool> const* m_cancel; std::function<void(float)> const& m_progress;
    const float m_further;
    std::shared_ptr<Map> m_map = std::make_shared<Map>(); std::vector<Map::Layer>& m_layers = m_map->layers;
    std::unordered_map<uint64_t, int> m_infos, m_acts;
    int infoOf(StepInfo const& i) {
        uint64_t h = mix((uint64_t)i.killer, (uint64_t)i.transitions << 2 | (uint64_t)i.turned << 1 | (uint64_t)i.turnedOnClick);
        for (int k = 0; k < i.count; ++k) h = mix(h, (uint64_t)i.events[k].kind << 32 | (uint32_t)i.events[k].id);
        auto [it, fresh] = m_infos.try_emplace(h, (int)m_map->infos.size());
        if (fresh) m_map->infos.push_back(i);
        return it->second;
    }
    int actsOf(Activations const& a) {
        uint64_t h = (uint64_t)a.count;
        for (int k = 0; k < a.count; ++k) h = mix(h, (uint64_t)a.change[k] << 32 | (uint32_t)a.tick[k]);
        auto [it, fresh] = m_acts.try_emplace(h, (int)m_map->acts.size());
        if (fresh) m_map->acts.push_back(a);
        return it->second;
    }
    std::vector<Manner> m_now, m_next; std::unordered_map<uint64_t, int> m_known;

    struct Known { struct Part { Piece piece; std::shared_ptr<State const> after; uint64_t loose = 0, stance = 0; std::vector<int> wrote; }; std::vector<Part> parts; mutable int used = 0;
        // Between which heights that holds where nothing is met: it has been asked at both. The game has limits of its own there, too, like how high up a level goes.
        // `tried`: what sorts of differences have made none to it, in order, see Game::sorts.
        float lo = 1, hi = 0; std::vector<uint64_t> tried; }; // `used`: when last

    // ---- whether plays taken for the same are the same -------------------------------------------------------
    //
    // Which of all the game keeps about a player decides how a play goes on is not known for sure, and what is missing in the keys
    // would only show where a level makes use of it. So nothing is taken for granted. When two plays become one manner, what they differ in is kept
    // with it for as long as no step writes over it. Whenever something new happens to such a manner, the game takes the step a second time, with those
    // values put in. If that goes otherwise, it is found out which of them it was; from then on it tells plays apart, and the search
    // begins anew. In the open it is tried ever more rarely for the same thing.
    using Over = std::shared_ptr<Game::Words const>;
    struct Twin { State from, to; bool button, lined; uint64_t key; Over over; };
    std::vector<Twin> m_twins; std::unordered_set<uint64_t> m_shown; std::unordered_map<uint64_t, int> m_shows;
    static bool same(State const& a, State const& b) {
        if (a.dead() || b.dead()) return a.dead() == b.dead();
        auto one = [](Player const& p, Player const& q) {
            return bits(p.x) == bits(q.x) && bits(p.y) == bits(q.y) && p.vy == q.vy && p.mode == q.mode && p.speed == q.speed && p.mini == q.mini && p.flipped == q.flipped && p.grounded == q.grounded
                && p.left == q.left && p.sideways == q.sideways && p.dashing == q.dashing && p.onSlope == q.onSlope && bits(p.floor) == bits(q.floor) && bits(p.ceil) == bits(q.ceil);
        };
        return a.dual == b.dual && one(a.p1, b.p1) && (!a.dual || one(a.p2, b.p2));
    }
    uint64_t keyOfEnd(State const& s, bool lined, int tick) const { return s.dead() ? 0 : lined || !plain(s) ? kindOf(s, tick) : keyOf(s, tick); }
    // What `m` was joined with and still has after this step. If what happens in it is new for any of that, it is tried.
    Over goesOn(Manner const& m, float y, Shot const& before, State const& s, bool button, StepInfo const& info, uint64_t key, bool touching) {
        if (!m.over) return {};
        uint64_t h = (uint64_t)m.state.p1.mode | (uint64_t)button << 4 | (uint64_t)m.state.p1.button << 5 | (uint64_t)m.state.p1.grounded << 6 | (uint64_t)m.state.p1.onSlope << 7 | (uint64_t)m.state.p1.mini << 8
            | (uint64_t)m.state.p1.flipped << 9 | (uint64_t)m.state.dual << 10 | (uint64_t)s.dead() << 11;
        if (!s.dead()) h |= (uint64_t)s.p1.mode << 12 | (uint64_t)s.p1.grounded << 16 | (uint64_t)s.p1.onSlope << 17 | (uint64_t)s.p1.mini << 18 | (uint64_t)s.p1.flipped << 19 | (uint64_t)s.dual << 20 | (uint64_t)s.p1.dashing << 21
            | (uint64_t)s.p1.speed << 22 | (uint64_t)(bits(s.p1.floor) != bits(m.state.p1.floor)) << 26;
        for (int k = 0; k < info.count; ++k) h = mix(h, (uint64_t)info.events[k].kind << 1 | (uint64_t)(info.events[k].id < 0));
        if (!s.dead() && s.p1.grounded && !m.state.p1.grounded) h = mix(h, (uint64_t)(uint32_t)s.p1.surface); // coming down on each block is something of its own
        else if (s.dead()) h = mix(h, (uint64_t)(uint32_t)info.killer);
        // Where something can be touched it is always tried: once it was only one in twenty such steps that showed the difference.
        const uint64_t what = touching ? mix(mix((uint64_t)(uintptr_t)&m, (uint64_t)bits(y) << 1 | (uint64_t)button), 0x77) : h;
        if (m_shown.insert(mix(what, (uint64_t)(uintptr_t)m.over.get())).second) {
            bool wanted = touching;
            for (auto const& [w, v] : *m.over) { const int n = ++m_shows[mix(h, (uint64_t)w)]; wanted |= n <= 3 || std::has_single_bit((unsigned)n); }
            if (wanted) { State from = m.state; if (m.lined) put(from, m.line.to(y)); else from.p1.y = y; from.shot = std::const_pointer_cast<Shot>(before.shared_from_this()); m_twins.push_back({std::move(from), s, button, m.lined || !plain(s), key, m.over}); }
        }
        if (s.dead()) return {};
        Game::Words left = *m.over; m_sim.game->kept(before, *s.shot, left);
        return left.size() == m.over->size() ? m.over : left.empty() ? Over{} : std::make_shared<Game::Words const>(std::move(left));
    }
    // What the game is given for a manner. One that is put together is made only once in a step; where it is does not matter here.
    std::unordered_map<Manner const*, ShotPtr> m_faces;
    std::unordered_map<int, ShotPtr> m_nextFaces;
    Shot const* face(Manner const& m) {
        if (m.state.shot) return m.state.shot.get();
        const bool next = !m_next.empty() && &m >= m_next.data() && &m < m_next.data() + m_next.size();
        auto& known = next ? m_nextFaces[(int)(&m - m_next.data())] : m_faces[&m];
        if (!known) known = shotOf(m, m.state.p1.y);
        return known.get();
    }
    std::unordered_map<uint64_t, Over> m_overs;                    // of this step: most manners have the same as others
    static constexpr size_t kMostWords = 96;
    // `more` on top of what `over` has. Of each member one other value is enough: it is tried again and again. `mine`: what the manner itself has.
    Over with(Over over, Game::Words more, Shot const* mine = nullptr) {
        if (over && mine && !more.empty()) {
            Game::Words fuller = *over; m_sim.game->fill(*mine, fuller, more);
            if (fuller != *over) over = std::make_shared<Game::Words const>(std::move(fuller));
        }
        if (over) std::erase_if(more, [&](auto const& o) { return std::any_of(over->begin(), over->end(), [&](auto const& p) { return p.first == o.first; }); });
        if (more.empty() || (over && over->size() >= kMostWords)) return over;
        if (over) more.insert(more.end(), over->begin(), over->end());
        std::stable_sort(more.begin(), more.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        more.erase(std::unique(more.begin(), more.end(), [](auto const& a, auto const& b) { return a.first == b.first; }), more.end());
        uint64_t h = more.size(); for (auto const& [w, v] : more) h = mix(mix(h, (uint64_t)w), v);
        auto& known = m_overs[h];
        if (!known) known = std::make_shared<Game::Words const>(std::move(more));
        return known;
    }
    // One more that is taken for the same as `m`, or the first one.
    void joins(Manner& m, bool fresh, Shot const& shot, Over const& over) {
        if (fresh) { m.over = over; return; }
        Shot const* mine = face(m);
        if (!mine || (m.over && m.over->size() >= kMostWords)) return;
        Game::Words more; if (mine != &shot) m_sim.game->differs(*mine, shot, more);
        if (over && over != m.over) more.insert(more.end(), over->begin(), over->end());
        m.over = with(m.over, std::move(more), mine);
    }
    std::vector<int> wrote(Shot const& before, Shot const& after) const {
        Game::Words all; m_sim.game->differs(before, after, all);
        std::vector<int> out; for (auto const& o : all) out.push_back(o.first);
        return out;
    }
    static Game::Words own(Over const& over) { return over ? *over : Game::Words{}; }
    // A step that is taken over from another play leaves this one with what that one had. So whatever it had itself, and the step does not write, is one of the values to be tried.
    Over taken(Known::Part const& part, Manner const& from, Manner const& to) {
        auto written = [&](auto const& o) { return std::binary_search(part.wrote.begin(), part.wrote.end(), o.first); };
        Over over = from.over;
        if (over && std::any_of(over->begin(), over->end(), written)) { Game::Words left = *over; std::erase_if(left, written); over = left.empty() ? Over{} : with({}, std::move(left)); }
        Shot const *mine = face(from), *other = face(to);
        if (!mine || !other) return over;
        Game::Words more; m_sim.game->differs(*other, *mine, more); std::erase_if(more, written);
        // Its own values come first: what they were joined with is less likely to be what the game has in the end.
        if (more.size() >= kMostWords || !over) return with({}, std::move(more));
        return with(over, std::move(more), other);
    }
    // How a play goes on with some of these values put in, for `steps` steps with the button like that, and later the other way.
    std::vector<State> flown(Twin const& t, std::span<std::pair<int, uint64_t> const> words, int tick, int steps, int change, uint64_t only = ~0ull) {
        std::vector<State> out; State s = t.from;
        if (!words.empty()) s.shot = m_sim.game->overlaid(*s.shot, words.data(), words.size(), only);
        if (!s.shot) return out;
        bool button = t.button;
        for (int k = 0; k < steps && !stopped();) {
            const int n = k < change ? std::min(steps, change) - k : steps - k;
            Game::Try one{&s, button, tick + k, n, false};
            m_sim.game->fly(&one, 1, [&](size_t, int, StepInfo const&) { State now = s; now.shot.reset(); out.push_back(std::move(now)); return true; });
            if (s.dead()) break;
            k += n; button = !button;
        }
        return out;
    }
    static bool same(std::vector<State> const& a, std::vector<State> const& b) { return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](State const& p, State const& q) { return same(p, q); }); }
    std::unordered_map<uint64_t, int> m_renames; Game::Words m_apart; // of this step
    // False if something has been learned from it.
    bool twins(int tick) {
        constexpr int kLong = 48;
        m_renames.clear();
        for (Twin const& t : m_twins) {
            if (stopped()) return false;
            ++r.twins;
            State s = t.from; s.shot = m_sim.game->overlaid(*s.shot, t.over->data(), t.over->size());
            if (!s.shot) continue;
            Game::Try one{&s, t.button, tick, 1, true};
            m_sim.game->fly(&one, 1, [](size_t, int, StepInfo const&) { return true; });
            if (stopped()) return false;
            int steps = 1, change = 1;
            if (same(s, t.to)) {
                if (keyOfEnd(s, t.lined, tick + 1) == t.key) continue;
                // It has another name now, as what it has kept counts from here on. That may be more careful than it has to be.
                // Seeing whether it is means long flights, so for much the same thing that is done ever more rarely.
                uint64_t h = (uint64_t)s.p1.mode | (uint64_t)t.button << 4 | (uint64_t)s.p1.grounded << 5 | (uint64_t)s.p1.onSlope << 6 | (uint64_t)s.p1.mini << 7 | (uint64_t)s.p1.flipped << 8 | (uint64_t)s.dual << 9;
                if (t.to.shot && s.shot) { m_sim.game->differs(*t.to.shot, *s.shot, m_apart); for (auto const& [w, v] : m_apart) h = mix(h, (uint64_t)w); }
                if (const int n = ++m_renames[h]; n > 3 && !std::has_single_bit((unsigned)n)) { ++r.renamed; continue; }
                bool alike = true;
                if ((t.to.p1.x - m_sec.endX) * t.to.p1.ahead() < -kLong * 4)
                    for (int c : {kLong, 1, 12}) { if (!same(flown(t, *t.over, tick, kLong, c), flown(t, {}, tick, kLong, c))) { steps = kLong; change = c; alike = false; break; } }
                if (alike) { ++r.renamed; continue; }
            }
            const auto right = flown(t, {}, tick, steps, change);
            auto differs = [&](std::span<std::pair<int, uint64_t> const> words, uint64_t only = ~0ull) { return !same(flown(t, words, tick, steps, change, only), right); };
            const std::span<std::pair<int, uint64_t> const> all(*t.over);
            struct Found { int word; uint64_t bits, other; }; // `bits`: which of it
            std::vector<Found> found;
            for (size_t i = 0; i < all.size(); ++i) if (differs(all.subspan(i, 1))) {
                // Several members may share a word. Only those that make the difference by themselves, or all if none does.
                uint64_t bits = 0; const auto members = m_sim.game->members(all[i].first);
                if (members.size() > 1) for (uint64_t m : members) if (differs(all.subspan(i, 1), m)) bits |= m;
                found.push_back({all[i].first, bits ? bits : ~0ull, all[i].second});
            }
            if (found.empty() && differs(all)) { // only together: the one that makes the difference when they are put in one after the other
                size_t lo = 0, hi = all.size();
                while (hi - lo > 1) { const size_t mid = (lo + hi) / 2; (differs(all.first(mid)) ? hi : lo) = mid; }
                found.push_back({all[hi - 1].first, ~0ull, all[hi - 1].second});
            }
            if (stopped()) return false;
            bool fresh = false;
            for (auto const& [w, bits, other] : found) if (m_sim.game->tell(w, bits, *t.from.shot, other)) { fresh = true; r.learned.push_back(m_sim.game->called(w, bits)); }
            if (fresh) { r.why = "more tells plays apart than was known"; r.again = true; return false; }
            ++r.puzzling; // the same step has ended in two ways
        }
        return true;
    }
    Regions r;

    // Steps of the game that hold for every place where nothing can be touched.
    std::unordered_map<uint64_t, Known> m_table; int m_turn = 0;
    void use(Known const& k) const { std::atomic_ref(k.used).store(m_turn, std::memory_order_relaxed); }
    // What nobody has needed for a while is asked again if it should be needed after all.
    void forget() {
        constexpr int kOld = 480; constexpr size_t kMostKnown = 60'000;
        if (++m_turn % 16 == 0) std::erase_if(m_last, [&](auto const& l) { return l.second.used < m_turn - 4; }); // only good for the next step
        r.table = std::max(r.table, m_table.size());
        int old = m_turn - kOld;
        if (most && m_turn % 8 == 0 && m_table.size() > kMostKnown) { // only the half that was needed last
            std::vector<int> used; used.reserve(m_table.size());
            for (auto const& k : m_table) used.push_back(k.second.used);
            std::nth_element(used.begin(), used.end() - kMostKnown / 2, used.end());
            old = std::max(old, std::min(used[used.size() - kMostKnown / 2], m_turn - 2));
        } else if (m_turn % 120) return;
        std::erase_if(m_table, [&](auto const& k) { return k.second.used < old; });
    }
    // One step of the game at this moment for all plays that are equally far along.
    struct First { std::shared_ptr<State const> after; uint64_t course = 0; };
    std::unordered_map<uint64_t, First> m_first;

    std::unordered_map<uint64_t, float> m_moved; // how far those that move alike have gone in a step of the game that met nothing
    std::unordered_map<uint64_t, float> m_goes; float m_ahead = 0; // where they are after this step; how far the last one went
    float goes(Manner const& m, bool button) const { const auto it = m_goes.find(along(m.state, button)); return it != m_goes.end() ? it->second : m.state.p1.x + m_ahead; }
    struct End { float y; State state; int to; };
    std::vector<Over> m_heldOver;
    std::vector<State> m_held; std::unordered_map<uint64_t, int> m_kinds; // of this step, for lines
    struct Job { int from; bool button; Range at; std::vector<Sample> samples, more; int touch = 2; uint64_t key = 0, shape = 0; bool done = false; uint64_t id = 0; std::vector<End> ends; float by = 0;
        float moves = 0; bool sure = false; // how far it goes, see `aim`
        bool told = false;    // by two others, see `tell`
        bool begun = false;   // it is known where to look for edges
        int quick = 0;        // one step was enough, as another one has told what the whole range does: 1 moves along, 2 all to one height, 3 dies
        std::vector<std::pair<float, float>> hints; // where an edge may be, and how exactly that is known
        bool tried = false;   // what it was joined with has made no difference to this step before, only the heights are new
        bool leads = false;   // finds the edges for others
        int level = 0;        // how often edges have been looked for
        bool trusted = false; // that nothing changes in between other than where it did for another one
        // A single height: one step is enough.
        bool point() const { return at.lo == at.hi; }
    };
    struct Ask { int from; bool button; float y; int to = kDead; float at = 0; Job* job = nullptr; int info = 0, held = -1; };
    std::vector<Ask> m_asks;
    uint64_t m_jobs = 0; // each has a number of its own: the place in the memory is soon used by another one
    Crew m_crew{std::min(3, spareCores())};

    // Objects that are turned meet the player's box as that is turned. So before one can be reached plays only go on as one if they are turned
    // alike, too. Two that fly alike are soon turned alike: of what they differ by, only so much is left after each step, as measured in the game.
    // So the further away such an object still is, the less it takes; far enough from it, nothing. A square turns by the same in each step until
    // it lands, so for that it is as fine from the beginning.
    std::array<std::vector<Range>, 2> m_tilts; // along the level, for gameplay as usual and turned
    void findTilts() {
        constexpr float kSize = 40;
        for (int k = 0; k < 2; ++k) {
            auto& all = m_tilts[k];
            for (auto const& t : m_sim.world->tilts[k]) all.push_back({t.from - kSize, t.to + kSize});
            std::sort(all.begin(), all.end(), [](Range a, Range b) { return a.lo < b.lo; });
            size_t n = 0; for (Range r : all) if (n && r.lo <= all[n - 1].hi) all[n - 1].hi = std::max(all[n - 1].hi, r.hi); else all[n++] = r;
            all.resize(n);
        }
    }
    static bool square(Player const& p) { return p.mode == Mode::Cube || p.mode == Mode::Ball; } // the same after a quarter of a turn
    // Into how many parts a turn is taken apart here; 1: it does not count.
    int partsOf(Player const& p) const {
        auto const& all = m_tilts[p.sideways];
        if (all.empty()) return 1;
        const auto it = std::lower_bound(all.begin(), all.end(), p.x, [](Range r, float x) { return r.hi < x; });
        float away = it == all.end() ? 1e9f : std::max(0.f, it->lo - p.x);
        if (m_sim.world->revisits && it != all.begin()) away = std::min(away, p.x - it[-1].hi);
        if (square(p)) return away < 220 ? m_bounded ? 64 : 512 : 1;
        // Everything at once would be too much if it was told apart as finely as for one way. A degree moves an edge by less than a tenth of a unit; what
        // is found is flown in the game, and that there is nothing is only said after a search that is finer.
        const double fine = m_bounded ? 1.4 : .15;
        const double steps = away / std::max(m_sim.speeds.x[p.speed] * 60 / kTps, .1f), left = p.mode == Mode::Wave ? 15. / 16 : .9625;
        return steps > 250 ? 1 : (int)std::bit_ceil((unsigned)std::max(1., 360 / fine * std::pow(left, steps))); // in halves, so that what is learned holds for a while
    }
    uint64_t turnOf(Player const& p) const {
        const int parts = partsOf(p);
        if (parts <= 1) return 0;
        const double whole = square(p) ? 1.5707963267948966 : 6.283185307179586; double part = std::fmod(p.turn, whole) / whole; if (part < 0) part += 1;
        return (uint64_t)((long long)(part * parts + .5) % parts) + 1;
    }
    uint64_t turnOf(State const& s) const { const uint64_t a = turnOf(s.p1), b = s.dual ? turnOf(s.p2) : 0; return a | b << 32; }
    uint64_t keyOf(State const& s, uint64_t loose, uint64_t behind, uint64_t course) const { return keyOf(s, loose, behind, course, turnOf(s)); }
    static uint64_t keyOf(State const& s, uint64_t loose, uint64_t behind, uint64_t course, uint64_t turn) {
        const uint64_t key = mix(mix(mix(sceneOf(s, bits(s.p1.x)), loose), behind), course);
        return turn ? mix(key, turn) : key;
    }
    // What the level is like for this one, apart from `course`.
    static uint64_t sceneOf(State const& s, uint64_t h) {
        h = mix(h, (uint64_t)s.p1.button | (uint64_t)s.turns << 8);
        for (int k = 0; k < s.acts.count; ++k) h = mix(h, (uint64_t)s.acts.change[k] << 32 | (uint32_t)s.acts.tick[k]);
        return mix(h, bits(s.p1.floor) | (uint64_t)bits(s.p1.ceil) << 32);
    }
    uint64_t keyOf(State const& s, int tick) const { return keyOf(s, s.shot->loose(), s.shot->behind(s.p1.x), s.shot->course(tick)); }
    static uint64_t along(State const& s, bool button) {
        uint64_t h = mix(bits(s.p1.x), (uint64_t)s.p1.speed | (uint64_t)s.turns << 8 | (uint64_t)(button != s.p1.button) << 16);
        for (int k = 0; k < s.acts.count; ++k) h = mix(h, (uint64_t)s.acts.change[k] << 32 | (uint32_t)s.acts.tick[k]);
        return h;
    }
    // On a line, without where it is.
    uint64_t kindOf(State const& s, int tick) const {
        State t = s; t.p1.x = 0; t.p1.turn = t.p2.turn = 0;
        if (s.dual) t.p1.floor += 3 * s.p2.floor, t.p1.ceil += 3 * s.p2.ceil;
        return mix(keyOf(t, s.shot->loose(), s.shot->behind(s.p1.x), s.shot->course(tick)), turnOf(s));
    }
    int settle(State const& s, uint8_t moves, int tick) {
        Line l{moves, placesOf(s)};
        uint64_t key = mix(kindOf(s, tick), moves);
        for (int c = 0; c < 4; ++c) if (c != l.lead()) key = mix(key, (uint64_t)std::llround((moves >> c & 1 ? (double)l.at[c] - l.at[l.lead()] : l.at[c]) * (c & 1 ? 128 : 512)));
        const auto [at, fresh] = place(key, tick);
        if (fresh) { auto& m = m_next[at]; m.lined = true; m.line = l; m.clicks = !s.p1.button; m.origin = s.shot; m.state = s; }
        return at;
    }
    std::pair<int, bool> place(uint64_t key, int tick) {
        const auto it = m_known.try_emplace(key, (int)m_next.size());
        const int at = it.first->second;
        if (it.second) { m_layers[tick - m_sec.startTick].keys.push_back(key); m_next.emplace_back(); m_next.back().id = at; }
        return {at, !std::exchange(m_next[at].ready, true)};
    }
    int settle(State&& s, int tick) {
        const uint64_t loose = s.shot->loose(), behind = s.shot->behind(s.p1.x);
        const uint64_t key = keyOf(s, loose, behind, s.shot->course(tick));
        return settle(std::move(s), loose, behind, key, tick);
    }
    int settle(State&& s, uint64_t loose, uint64_t behind, uint64_t key, int tick, bool* first = nullptr) {
        const auto [at, fresh] = place(key, tick);
        if (first) *first = fresh;
        if (fresh) { auto& m = m_next[at]; m.clicks = !s.p1.button; m.loose = loose; m.behind = behind; m.stance = s.shot->stance(); m.origin = s.shot; m.state = std::move(s); }
        return at;
    }
    // The end of another player's step as this one's.
    State carried(Known::Part const& part, Manner const& from, First const& first) const {
        State s = from.state;
        s.p1 = part.after->p1; s.p1.x = first.after->p1.x; s.p1.y = part.piece.at(from.state.p1.y);
        s.p1.used = from.state.p1.used; s.p1.usedPos = from.state.p1.usedPos; s.p1.strain = s.p1.wait = 0; s.acts = first.after->acts;
        return s;
    }
    int carry(Known::Part const& part, Manner const& from, bool button, int tick, First const& first) {
        State s = carried(part, from, first);
        const uint64_t behind = from.origin->behind(s.p1.x);
        const auto [at, fresh] = place(keyOf(s, part.loose, behind, from.origin->course(tick + 1)), tick + 1);
        if (fresh) {
            auto& m = m_next[at];
            m.clicks = !s.p1.button; m.loose = part.loose; m.behind = behind; m.stance = part.stance; m.origin = from.origin; m.example = part.after; m.now = first.after;
            m.since = button == from.state.p1.button ? from.since : std::make_shared<Game::Trail const>(tick, button, from.since);
            s.shot.reset(); m.state = std::move(s); m.met = 0; m.over = taken(part, from, m);
        } else m_next[at].over = with(m_next[at].over, own(taken(part, from, m_next[at])), face(m_next[at]));
        return at;
    }
    // This manner at a height, for the game.
    ShotPtr shotOf(Manner const& m, float y) const {
        if (m.lined) return y == m.line.at[m.line.lead()] ? m.state.shot : m_sim.game->moved(m.state, m.line.to(y));
        if (!m.state.shot) return m_sim.game->made(*m.origin, *m.example, *m.now, y, m.since.get());
        return y == m.state.p1.y ? m.state.shot : m_sim.game->lifted(m.state, y);
    }
    bool stopped() const { return m_cancel && *m_cancel; }

    // Every question goes to the game, many at once. Several threads make them ready and read the answers, so that the game always has
    // something to do; what the answers mean is then settled in order, so that the result does not depend on which came first.
    struct Answer { State state; ShotPtr from; StepInfo info; uint64_t loose = 0, behind = 0, key = 0; bool asked = false, odd = false; };
    std::vector<Answer> m_answers;
    void fetch(size_t first, int from, int to, int tick) {
        constexpr int kMany = 128;
        Game::Try tries[kMany]; int which[kMany];
        for (; from < to && !stopped(); from += kMany) {
            int n = 0;
            for (int i = from; i < std::min(from + kMany, to); ++i) {
                Ask const& a = m_asks[first + i]; Manner const& m = m_now[a.from]; Answer& w = m_answers[i];
                w.asked = w.odd = false;
                State& s = w.state;
                s = m.state; if (m.lined) put(s, m.line.to(a.y)); else s.p1.y = a.y;
                s.shot = shotOf(m, a.y);
                if (!s.shot) { w.odd = true; continue; }
                w.from = s.shot;
                bool button = a.button;
                if (!m_sim.press(s, button, tick)) continue;
                which[n] = i; tries[n++] = {&s, button, tick, 1, true};
            }
            m_sim.game->fly(tries, n, [&](size_t k, int, StepInfo const& info) { m_answers[which[k]].info = info; return true; });
            if (stopped()) return;
            for (int k = 0; k < n; ++k) {
                Answer& w = m_answers[which[k]]; State const& s = w.state;
                w.asked = true;
                if (s.dead()) continue;
                w.loose = s.shot->loose(); w.behind = s.shot->behind(s.p1.x);
                w.key = m_now[m_asks[first + which[k]].from].lined || !plain(s) ? kindOf(s, tick + 1) : keyOf(s, w.loose, w.behind, s.shot->course(tick + 1));
            }
        }
    }
    bool ask(int tick) {
        constexpr size_t kMost = 4096;
        for (size_t first = 0; first < m_asks.size() && !stopped(); first += kMost) {
            const int count = (int)std::min(kMost, m_asks.size() - first);
            if (m_answers.size() < (size_t)count) m_answers.resize(count);
            m_crew.run(count, 48, [&](int from, int to) { fetch(first, from, to, tick); });
            if (stopped()) return false;
            for (int k = 0; k < count; ++k) {
                Answer& w = m_answers[k];
                if (w.odd) { r.why = "something here depends on the height itself"; return false; }
                if (!w.asked) continue;
                ++r.asked;
                Ask& a = m_asks[first + k]; State& s = w.state;
                a.info = infoOf(w.info); a.at = s.p1.y;
                const Over over = goesOn(m_now[a.from], a.y, *w.from, s, a.button, w.info, s.dead() ? 0 : w.key, !a.job
                    // Of a range the ends and the first with each outcome; those in between only tell where that changes.
                    || (!a.job->tried && (a.y == a.job->at.lo || (a.y == a.job->at.hi && a.job->touch) || m_shown.insert(mix(mix(a.job->id ? a.job->id : a.job->id = ++m_jobs, s.dead() ? (uint64_t)(uint32_t)w.info.killer : w.key), 0x99)).second)));
                if (s.dead()) continue;
                m_goes[along(m_now[a.from].state, a.button)] = s.p1.x; m_ahead = s.p1.x - m_now[a.from].state.p1.x;
                s.p1.strain = s.p1.wait = 0;
                if (m_now[a.from].lined || !plain(s)) {
                    a.to = kLoose + m_kinds.try_emplace(w.key, (int)m_kinds.size()).first->second;
                    a.held = (int)m_held.size(); m_held.push_back(std::move(s)); m_heldOver.push_back(over);
                    continue;
                }
                if (a.job && a.job->key) {
                    Manner const& m = m_now[a.from];
                    if (auto& first = m_first[along(m.state, a.button)]; !first.after) {
                        State before = m.state; before.shot = w.from; first.course = m.origin->course(tick);
                        if (m_sim.game->usual(before, s, tick)) first.after = std::make_shared<State const>(s);
                    }
                    if (!m_table.contains(a.job->key)) a.job->ends.push_back({a.y, s, kDead});
                }
                { const ShotPtr shot = s.shot; bool fresh;
                a.to = settle(std::move(s), w.loose, w.behind, w.key, tick + 1, &fresh); joins(m_next[a.to], fresh, *shot, over); }
                if (a.job && !a.job->ends.empty() && a.job->ends.back().y == a.y) a.job->ends.back().to = a.to;
            }
        }
        return !stopped();
    }

    // How far it has gone, before that was rounded to a height: between these. All that go alike have some of it in common. It may be right in
    // the middle between two heights; then every other one is rounded up, and it takes two next to each other to see that.
    struct Went { double lo, hi; bool any() const { return lo <= hi; } double by() const { return (lo + hi) / 2; } Went both(Went o) const { return {std::max(lo, o.lo), std::min(hi, o.hi)}; } };
    static Went went(Sample const& s) { return {((double)below(s.to) + s.to) / 2 - s.y, ((double)above(s.to) + s.to) / 2 - s.y}; }
    static bool shifts(Sample const& a, Sample const& b) { return went(a).both(went(b)).any(); }
    static bool stays(Sample const& a, Sample const& b) { return b.to == a.to; }
    // For each coordinate whether it can have moved along (1) or stayed (2); 0 if one has done neither.
    using Kinds = std::array<uint8_t, 4>;
    bool kinds(Sample const& a, Sample const& b, Kinds& out) const {
        if (a.held < 0 || b.held < 0) { out = {(uint8_t)(shifts(a, b) | stays(a, b) << 1), 3, 3, 3}; return out[0]; }
        const Places p = placesOf(m_held[a.held]), q = placesOf(m_held[b.held]);
        for (int c = 0; c < 4; ++c) {
            const float off = std::max(1e-3f, std::fabs(p[c]) * 2.5e-7f);
            out[c] = (uint8_t)((std::fabs((q[c] - p[c]) - (b.y - a.y)) <= off) | (std::fabs(q[c] - p[c]) <= off) << 1);
            if (!out[c]) return false;
        }
        return true;
    }
    bool alike(Sample const& a, Sample const& b) const { Kinds k; return a.next == b.next && (a.next == kDead || (a.info == b.info && kinds(a, b, k))); }

    std::vector<Piece> pieces(std::vector<Sample> const& s, int tick) {
        std::vector<Piece> out;
        for (size_t i = 0; i < s.size();) {
            size_t end = i + 1; Kinds kind{3, 3, 3, 3}; Went gone = went(s[i]);
            for (; end < s.size() && alike(s[end - 1], s[end]); ++end) {
                if (s[i].next == kDead) continue;
                Kinds now;
                if (!kinds(s[i], s[end], now)) break;
                bool same = true;
                for (int c = 0; c < 4; ++c) same &= (now[c] &= kind[c]) != 0;
                Went both = gone;
                if (same && s[i].held < 0 && now[0] & 1) if (both = gone.both(went(s[end])); !both.any()) same = now[0] &= 2; // pairs may go alike, but not all of them
                if (!same) break;
                kind = now; if (kind[0] & 1) gone = both;
            }
            Sample const &a = s[i], &b = s[end - 1];
            if (a.held >= 0) out.push_back(lined(a, b, kind, tick));
            else {
                const bool fixed = kind[0] == 2;
                out.push_back({a.y, b.y, fixed ? a.to : a.next == kDead ? a.to - a.y : gone.by(), a.next, a.info, fixed});
            }
            const bool joined = end < s.size() && end - i > 1 && alike(s[end - 1], s[end]);
            i = joined ? end - 1 : end; // they meet in that height
        }
        return out;
    }
    // Now it is known what moves along, and with it which line it is.
    Piece lined(Sample const& a, Sample const& b, Kinds const& kind, int tick) {
        State s = m_held[a.held];
        uint8_t moves = 0;
        for (int c = 0; c < 4; ++c) if (kind[c] == 1) moves |= (uint8_t)(1 << c);
        const bool fixed = !moves; // or a single point, which can be seen as one of any line
        if (fixed) moves = s.dual ? 5 : 1;
        const int lead = std::countr_zero((unsigned)moves);
        const float from = placesOf(s)[lead], to = placesOf(m_held[b.held])[lead];
        const ShotPtr shot = s.shot; const size_t known = m_next.size();
        const int next = plain(s) && moves == 1 ? settle(std::move(s), tick + 1) : settle(s, moves, tick + 1);
        if (auto& m = m_next[next]; m.lined) { if ((size_t)next >= known || !m.met) { m.over = m_heldOver[a.held]; m.met = 1; } else joins(m, false, *shot, m_heldOver[a.held]); } else if (!m.over) m.over = m_heldOver[a.held];
        return {a.y, b.y, fixed ? (from + to) / 2 : (float)(((double)from - a.y + to - b.y) / 2), next, a.info, fixed};
    }

    // All of it is at the end.
    bool there(Manner const& m) const {
        if (!m.lined) return m_sec.reached(m.state, m_further);
        State s = m.state;
        for (float u : {m.at.front().lo, m.at.back().hi}) { put(s, m.line.to(u)); if (!m_sec.reached(s, m_further)) return false; }
        return true;
    }
    bool step(int tick) {
        World const& world = *m_sim.world;
        std::vector<Job> jobs; std::vector<Zone> parts;
        forget();
        if (m_moved.size() > 200'000) m_moved.clear();
        m_first.clear(); m_goes.clear(); m_held.clear(); m_heldOver.clear(); m_kinds.clear(); m_twins.clear(); m_shown.clear(); m_sorts.clear(); m_overs.clear(); m_faces.clear(); m_nextFaces.clear();
        // Of each group that moves on alike, one is asked first; it answers for the time and the way along the level.
        for (int i = 0; i < (int)m_now.size(); ++i) {
            Manner& m = m_now[i];
            unite(m.at);
            if (there(m)) continue;
            if (m.lined) {
                for (Range all : m.at) for (int b = 0; b < 2; ++b) { Job j; j.from = i; j.button = b; j.at = all; jobs.push_back(std::move(j)); }
                continue;
            }
            const uint64_t loose = mix(mix(m.loose, bits(m.state.p1.floor) | (uint64_t)bits(m.state.p1.ceil) << 32), mix(turnOf(m.state), (uint64_t)partsOf(m.state.p1))); // so what is learned leaves it turned as it would be
            const float reach = std::fabs(m.state.p1.vy) / 4 + 6;   // no step goes further
            for (Range all : m.at) { zones(world, m.state.p1, tick, m.state.acts, all, parts);
                // Where nothing is met, only the heights around a power of two are looked at more closely.
                for (size_t n = parts.size(), i = 0; i < n; ++i) if (parts[i].touch == 0 && nearGrid(parts[i].at, reach)) {
                    std::vector<Range> close; const Range r = parts[i].at;
                    edgesOfGrid(r, reach, [&](float y) { const float wide = y == 0 ? reach + 4 : reach; close.push_back({std::max(r.lo, y - wide), std::min(r.hi, y + wide)}); });
                    std::sort(close.begin(), close.end(), [](Range a, Range b) { return a.lo < b.lo; });
                    float at = r.lo; bool begun = false;
                    auto put = [&](Range g, int touch) { if (!begun) parts[i] = {g, touch}; else parts.push_back({g, touch}); begun = true; };
                    for (Range g : close) { if (g.lo > at) put({at, g.lo}, 0); if (g.hi > at || !begun) put({std::max(at, g.lo), g.hi}, 1); at = std::max(at, g.hi); }
                    if (at < r.hi) put({at, r.hi}, 0);
                }
                for (auto const& [range, touch] : parts) {
                for (int b = 0; b < 2; ++b) {
                    if (b && m.clicks && !m.tired.empty() && std::none_of(m.tired.begin(), m.tired.end(), [&](Tired const& t) { return t.hi >= range.lo && t.lo <= range.hi && rested(t); })) continue;
                    Job j; j.from = i; j.button = b; j.at = range;
                    j.touch = touch;
                    if (j.touch == 2) { if (plain(m.state) && !j.point()) j.key = mix(mix(loose, (uint64_t)b << 1), (uint64_t)grid(range.lo)); }
                    else {
                        j.key = mix(loose, (uint64_t)b << 1 | (uint64_t)j.touch);
                        if (j.touch) j.key = mix(j.key, bits(range.lo) | (uint64_t)bits(range.hi) << 32);
                        else j.key = mix(j.key, (uint64_t)grid(range.lo));
                        m_first.try_emplace(along(m.state, b));
                    }
                    jobs.push_back(std::move(j));
                }
            } }
        }
        for (int stage = 0, last = 1; stage <= last; ++stage) {
            // First what has to be asked anyway, and one for each group that has nothing of that; the rest is looked up, or asked.
            std::unordered_map<uint64_t, bool> covered;
            for (auto& j : jobs) {
                if (j.done || !j.samples.empty() || (stage == 0 && j.touch == 2)) continue; // how far one goes in the open tells where to look for edges
                Manner const& m = m_now[j.from];
                const uint64_t group = j.touch < 2 ? along(m.state, j.button) : 0;
                auto known = j.touch < 2 ? m_table.find(j.key) : m_table.end();
                if (known != m_table.end() && !holds(j, known->second)) { j.tried = tried(j, known->second); known = m_table.end(); }
                if (known != m_table.end() && stage > 0) {
                    auto const& first = m_first[group];
                    if (first.after && look(j, known->second, first, tick)) continue;
                } else if (known != m_table.end() && stage == 0) {
                    if (!covered.try_emplace(group, true).second) continue;
                }
                if (j.touch < 2 && known == m_table.end()) covered.try_emplace(group, true);
                if (j.touch == 0) { j.more = {{j.at.lo, 0, 0}, {above(j.at.lo), 0, 0}}; if (j.at.hi > above(j.at.lo)) j.more.push_back({j.at.hi, 0, 0}); }
                else if (j.point()) j.more = {{j.at.lo, 0, 0}};
                else j.more = {{j.at.lo, 0, 0}, {j.at.hi, 0, 0}};
                if (j.touch && j.more.size() == 2 && !m.lined && !((bits(j.at.lo) ^ bits(j.at.hi)) & 1)) settle(j, {above(j.at.lo)});
                if (j.touch && j.more.size() > 1 && !m.lined && nearGrid(j.at, std::fabs(m.state.p1.vy) / 4 + 6)) { // which way it is rounded beyond a power of two is shown by two next to each other
                    std::vector<float> ys{above(j.at.lo), below(j.at.hi)};
                    edgesOfGrid(j.at, 0, [&](float y) { for (float at : {y, below(y), below(below(y)), below(below(below(y))), below(below(below(below(y)))), above(y)}) ys.push_back(at); /* what lies in the middle between two is rounded to the even one: four in a row show that */ });
                    settle(j, std::move(ys));
                }
            }
            if (!ask(jobs, tick)) return false;
            // Nobody dies where there is nothing, and all go on alike. If not, there is something after all, and it is looked for like anywhere else.
            for (auto& j : jobs) if (j.touch == 0 && std::any_of(j.samples.begin(), j.samples.end(), [&](Sample const& s) { return s.next == kDead || !alike(j.samples[0], s) || !shifts(j.samples[0], s); })) { j.touch = 2; j.tried = false; j.key = 0; j.samples.clear(); j.ends.clear(); ++r.unseen; last = stage + 1; }
            if (last < 1) last = 1;
            for (auto& j : jobs) if (j.touch < 2 && !j.samples.empty()) { if (stage == 0) learn(j, tick); spread(j, tick); }
            if (stage == 0) for (auto& j : jobs) if (j.touch == 0 && !m_now[j.from].lined && (j.done || !j.samples.empty())) {
                auto const& all = j.done ? m_now[j.from].pieces[j.button] : piecesOf(j, tick);
                for (Piece const& p : all) if (p.to != kDead && !p.fixed && p.lo <= j.at.lo && j.at.lo <= p.hi) m_moved[movesOf(m_now[j.from], j.button)] = (float)p.by;
            }
        }
        for (auto& j : jobs) {
            if (j.samples.empty()) continue;
            auto& where = r.spent[m_now[j.from].lined ? 5 : j.touch < 2 ? 0 : j.point() ? 1 : j.trusted ? 3 : j.leads ? 2 : 4]; ++where.first; where.second += (long long)j.samples.size();
            auto& to = m_now[j.from].pieces[j.button];
            for (Piece const& p : piecesOf(j, tick)) add(to, p);
        }
        // On a line, where one piece ends and another one begins is only known so exactly. Neither forward nor back may anything get lost between them.
        for (auto& m : m_now) if (m.lined) for (auto& all : m.pieces) {
            std::sort(all.begin(), all.end(), [](Piece const& a, Piece const& b) { return a.lo < b.lo; });
            for (size_t i = 1; i < all.size(); ++i) if (const float gap = all[i].lo - all[i - 1].hi; gap > 0 && gap < kNext) all[i].lo = all[i - 1].hi = all[i - 1].hi + gap / 2;
        }
        if (Game::study && !check(jobs, tick)) return false;
        return twins(tick);
    }
    bool rested(Tired const& t) const { return m_sim.clickCost <= 0 || (t.wait == 0 && t.strain <= 2 * m_sim.clickCost); }
    // Where all of this step leads for a finger, once its pieces are known.
    void tire() {
        const int cost = std::max(m_sim.clickCost, 0);
        for (auto& m : m_next) m.at.clear();
        for (auto const& m : m_now) for (int b = 0; b < 2; ++b) for (Piece const& p : m.pieces[b]) if (p.to != kDead) for (Tired t : m.tired) {
            float lo = std::max(p.lo, t.lo), hi = std::min(p.hi, t.hi);
            if (hi < lo - (m.lined ? kRound : 0)) continue;
            if (hi < lo) lo = hi = (lo + hi) / 2;
            if (b && m.clicks) { if (!rested(t)) continue; t.strain += cost; t.wait = cost / 3; }
            t.strain = std::max(t.strain - 1, 0); t.wait = std::max(t.wait - 1, 0);
            t.lo = p.at(lo), t.hi = p.at(hi);
            m_next[p.to].tired.push_back(t);
        }
    }
    // Single heights far apart, as a wave or a UFO comes to, may be thousands. Only so many go on: the longest ranges, and of the others some
    // everywhere. What is left is given back. They must not be put together, for between them are heights that nobody can come to.
    static std::vector<Tired> split(std::vector<Tired>& all, size_t most) {
        if (all.size() <= most) return {};
        std::vector<int> order(all.size()); std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return all[a].hi - all[a].lo > all[b].hi - all[b].lo; });
        std::vector<char> goes(all.size(), 0); size_t n = 0;
        for (; n < most / 2; ++n) goes[order[n]] = 1;
        for (size_t i = 0, left = most - n; i < left; ++i) goes[i * all.size() / left] = 1;
        std::vector<Tired> now, later;
        for (size_t i = 0; i < all.size(); ++i) (goes[i] ? now : later).push_back(all[i]);
        all = std::move(now);
        return later;
    }
    static void heights(Manner& m) { m.at.clear(); for (Tired const& t : m.tired) m.at.push_back({t.lo, t.hi}); unite(m.at); }
    void add(std::vector<Piece>& to, Piece const& p) {
        to.push_back(p); ++r.pieces;
        if (p.to >= 0) m_next[p.to].at.push_back({p.at(p.lo), p.at(p.hi)});
    }
    static uint32_t bits(float f) { return std::bit_cast<uint32_t>(f); }
    std::vector<Piece> piecesOf(Job const& j, int tick) {
        if (j.touch) {
            auto all = pieces(j.samples, tick);
            if ((j.point() || j.quick) && all.size() == 1) {
                Piece& p = all[0]; Sample const& s = j.samples[0];
                p.lo = j.at.lo; p.hi = j.at.hi;
                if (p.to != kDead && !p.fixed && j.quick != 1) { p.fixed = true; p.by = s.to; }
            }
            return all;
        }
        Sample const& s = j.samples[0];
        Went gone = went(s); for (auto const& o : j.samples) if (const Went both = gone.both(went(o)); both.any()) gone = both;
        return {{j.at.lo, j.at.hi, gone.by(), s.next, s.info, false}};
    }
    // Remembers what has been asked, if it can be used elsewhere.
    void learn(Job const& j, int tick) {
        if (j.touch == 2 || m_table.contains(j.key)) return;
        Known k;
        for (Piece const& p : piecesOf(j, tick)) {
            if (p.to == kDead) { k.parts.push_back({p, {}, 0, 0, {}}); continue; }
            const auto end = std::find_if(j.ends.begin(), j.ends.end(), [&](auto const& e) { return e.to == p.to && e.y >= p.lo && e.y <= p.hi; });
            if (end == j.ends.end()) return;
            State before = m_now[j.from].state;
            before.shot = shotOf(m_now[j.from], end->y);
            if (!before.shot || !m_sim.game->usual(before, end->state, tick)) return;
            k.parts.push_back({p, std::make_shared<State const>(end->state), end->state.shot->loose(), end->state.shot->stance(), wrote(*before.shot, *end->state.shot)});
        }
        k.used = m_turn; m_table.emplace(j.key, std::move(k));
    }
    // Whether what is known can be taken for all of this one, with everything that it was joined with.
    bool holds(Job const& j, Known const& k) const {
        return (j.touch != 0 || (k.lo <= j.at.lo && j.at.hi <= k.hi)) && tried(j, k);
    }
    bool tried(Job const& j, Known const& k) const {
        auto const& all = sortsOf(m_now[j.from]);
        return std::includes(k.tried.begin(), k.tried.end(), all.begin(), all.end());
    }
    mutable std::unordered_map<Manner const*, std::vector<uint64_t>> m_sorts; // of this step
    std::vector<uint64_t> const& sortsOf(Manner const& m) const {
        static const std::vector<uint64_t> none;
        if (!m.over) return none;
        const auto [it, fresh] = m_sorts.try_emplace(&m);
        if (fresh) if (Shot const* mine = const_cast<Search*>(this)->face(m)) m_sim.game->sorts(*mine, *m.over, it->second);
        return it->second;
    }
    // Makes it hold for this one as well, which has been asked. One that goes on otherwise is asked every time.
    void spread(Job const& j, int tick) {
        const auto it = m_table.find(j.key);
        if (it == m_table.end() || j.touch == 2 || j.samples.empty()) return;
        Known& k = it->second; Manner const& m = m_now[j.from];
        if (j.touch == 0 && !(k.lo <= j.at.lo && j.at.hi <= k.hi)) {
            const auto f = m_first.find(along(m.state, j.button));
            if (k.parts.size() != 1 || k.parts[0].piece.to == kDead || f == m_first.end() || !f->second.after || m.origin->course(tick) != f->second.course) return;
            const int to = freely({&k.parts[0], &f->second}, m, tick);
            for (auto const& s : j.samples) if (s.next == kDead || s.next != to || s.to != k.parts[0].piece.at(s.y)) { ++r.unlike; return; }
            ++r.spread;
            if (k.lo > k.hi) k.lo = j.at.lo, k.hi = j.at.hi; else k.lo = std::min(k.lo, j.at.lo), k.hi = std::max(k.hi, j.at.hi);
        }
        for (uint64_t w : sortsOf(m)) if (const auto at = std::lower_bound(k.tried.begin(), k.tried.end(), w); at == k.tried.end() || *at != w) k.tried.insert(at, w);
    }
    bool look(Job& j, Known const& k, First const& first, int tick) {
        use(k);
        Manner const& from = m_now[j.from];
        if (from.origin->course(tick) != first.course) return false;
        for (auto const& part : k.parts) {
            Piece p = part.piece;
            if (j.touch == 0) { p.lo = j.at.lo; p.hi = j.at.hi; }
            if (p.to != kDead) p.to = carry(part, from, j.button, tick, first);
            add(m_now[j.from].pieces[j.button], p);
        }
        j.done = true; ++r.taken;
        return true;
    }
    struct Same { Range at; int kind; }; // between two edges, in heights after the step; `kind` as in Job::quick
    struct Edges { std::vector<Job*> all; std::vector<Range> seen; std::vector<Same> same; std::vector<float> before, after, next; int used = 0; }; // in heights before and after the step; `next`: where they may be a step later

    // A step among objects that did nothing but move the player along, over a whole range, is one that holds where there are none.
    void learnFree(Job const& j, int tick) {
        if (j.touch != 2 || !j.key || j.samples.empty() || m_table.contains(j.key)) return;
        for (size_t i = 0; i < j.samples.size(); ++i) {
            Sample const& a = j.samples[i];
            if (a.next == kDead || a.info || grid(a.y) != grid(j.at.lo) || grid(a.to) != grid(a.y)) continue;
            if (j.quick ? j.quick != 1 : i + 1 >= j.samples.size() || !alike(a, j.samples[i + 1]) || !shifts(a, j.samples[i + 1])) continue;
            Went gone = went(a); bool twice = false, moves = j.quick == 1; // both ways it may be rounded have been seen; all have moved, not come to one height
            for (size_t k = i + 1; k < j.samples.size() && alike(j.samples[k - 1], j.samples[k]) && grid(j.samples[k].y) == grid(a.y) && grid(j.samples[k].to) == grid(a.to); ++k) {
                const Went both = gone.both(went(j.samples[k]));
                if (!both.any()) break;
                gone = both; twice |= (bits(j.samples[k].y) ^ bits(a.y)) & 1; moves |= j.samples[k].y - a.y >= .01f;
            }
            if (!twice || !moves) continue;
            const auto end = std::find_if(j.ends.begin(), j.ends.end(), [&](auto const& e) { return e.to == a.next && e.y == a.y; });
            if (end == j.ends.end()) continue;
            State before = m_now[j.from].state;
            before.shot = shotOf(m_now[j.from], a.y);
            if (!before.shot || !m_sim.game->usual(before, end->state, tick)) continue;
            Known k; k.parts.push_back({{0, 0, gone.by(), a.next, 0, false}, std::make_shared<State const>(end->state), end->state.shot->loose(), end->state.shot->stance(), wrote(*before.shot, *end->state.shot)});
            k.used = m_turn; m_table.emplace(j.key, std::move(k));
            return;
        }
    }
    struct Free { Known::Part const* part; First const* first; };
    // How this one goes on where nothing is met, if that is known.
    Free freeOf(Job const& j, int tick) const {
        if (!j.key || j.touch != 2) return {};
        Manner const& m = m_now[j.from];
        const auto k = m_table.find(j.key); const auto f = m_first.find(along(m.state, j.button));
        if (k == m_table.end() || k->second.parts.size() != 1 || k->second.parts[0].piece.to == kDead || f == m_first.end() || !f->second.after || m.origin->course(tick) != f->second.course) return {};
        use(k->second);
        return {&k->second.parts[0], &f->second};
    }

    // Where that leads, if anyone has been there yet.
    int freely(Free const& free, Manner const& m, int tick) const {
        const State s = carried(*free.part, m, *free.first);
        const auto it = m_known.find(keyOf(s, free.part->loose, m.origin->behind(s.p1.x), m.origin->course(tick + 1)));
        return it == m_known.end() ? kDead : it->second;
    }

    // Where the outcome changes depends on where a step ends, not on how fast it came there. That is not taken for granted: if one that
    // moves less and one that moves more have met the same in the same place, so does one in between. Then nothing is left to ask where
    // it dies or meets nothing, and one step is enough where it lands.
    struct Told {
        Range at; int kind, info; bool start = false, stop = false; // `start` and `stop`: its ends have to be asked
        // Which heights are asked. Only the middle surely lies in it, so what the ends say is compared with that.
        std::array<std::pair<float, bool>, 4> asks() const { const float m = (at.lo + at.hi) / 2; return {{{at.lo, start}, {m, kind < 3}, {above(m), kind == 1 && m < at.hi}, {at.hi, stop}}}; }
    }; // in heights after the step; `kind` as in Job::quick, or 4: meets nothing
    struct Witness { float by; std::vector<Told> parts; };
    struct Group { std::vector<Witness> all; std::vector<std::pair<Job*, std::vector<Sample>>> waits; };
    void hear(Group& g, Job const& j, int tick) {
        const Free free = freeOf(j, tick);
        if (!free.part || j.quick || j.samples.size() < 2 || !clean(j.at, (float)free.part->piece.by)) return;
        const int next = freely(free, m_now[j.from], tick);
        Witness w{(float)free.part->piece.by, {}};
        for (Piece const& p : piecesOf(j, tick)) {
            const bool none = p.to != kDead && p.to == next && !p.fixed && !p.info && p.by == w.by;
            w.parts.push_back({{p.lo + w.by, p.hi + w.by}, p.to == kDead ? 3 : none ? 4 : p.fixed ? 2 : 1, p.info});
        }
        g.all.insert(std::upper_bound(g.all.begin(), g.all.end(), w.by, [](float by, Witness const& o) { return by < o.by; }), std::move(w));
    }
    static constexpr float kGap = 3 * kFine, kClose = .1f; // how far an edge may be off for another one; in how far they move in a step
    static bool tell(Group const& g, Range at, float by, std::vector<Told>& out) {
        out.clear();
        if (!clean(at, by)) return false;
        auto part = [](Witness const& w, float from) -> Told const* {
            const auto it = std::lower_bound(w.parts.begin(), w.parts.end(), from, [](Told const& t, float y) { return t.at.hi < y; });
            return it != w.parts.end() && it->at.lo <= from ? &*it : nullptr;
        };
        const auto more = std::lower_bound(g.all.begin(), g.all.end(), by - 1e-4f, [](Witness const& w, float by) { return w.by < by; });
        const auto less = std::upper_bound(g.all.begin(), g.all.end(), by + 1e-4f, [](float by, Witness const& w) { return by < w.by; });
        const float end = at.hi + by;
        for (float from = at.lo + by; ;) {
            Told const *a = nullptr, *b = nullptr;
            float under = 0, over = 0; // how much less and more they move
            for (auto it = less; it != g.all.begin() && !a;) if (a = part(*--it, from); a) under = it->by * by > 0 ? by - it->by : kClose;
            for (auto it = more; it != g.all.end() && !b; ++it) if (b = part(*it, from); b) over = it->by * by > 0 ? it->by - by : kClose;
            // The slowest and the fastest at a height have no other beyond them. One that is almost like them will do,
            // unless it goes the other way: only who comes down lands.
            const float apart = a ? under : over;
            const bool alone = !a != !b && (a ? under : over) < kClose;
            if (alone && !a) a = b;
            if (alone && !b) b = a;
            if (!a || !b || a->kind != b->kind || (a->kind != 3 && a->info != b->info)) return false;
            const float lo = from, hi = std::min({end, a->at.hi, b->at.hi});
            if (!out.empty() && out.back().at.hi >= hi - by) return false;
            out.push_back({{lo - by, hi - by}, a->kind, a->info});
            // Where something begins or ends may lie a little elsewhere for it, so that is asked, on both sides.
            out.back().start = alone && a->at.lo > lo - apart - kGap; out.back().stop = alone && a->at.hi < hi + apart + kGap;
            if (hi >= end) return true;
            from = above(hi);
        }
    }
    // Says for as many of those that wait as possible how they go on, and has a few more asked wherever it cannot be said yet.
    bool tellAll(std::vector<Job>& jobs, int tick, Ordered<Edges>& found, Ordered<Group>& groups) {
        std::vector<Told> parts;
        struct Open { Group* group; size_t wait; std::vector<Told> parts; size_t first; }; std::vector<Went> ways;
        for (int round = 0; round < 10; ++round) {
            std::vector<Open> open; std::vector<Job*> chosen;
            m_asks.clear();
            for (auto& [k, g] : groups) {
                struct Lost { size_t wait; float by; Range at; };
                std::vector<Lost> lost;
                for (size_t i = 0; i < g.waits.size(); ++i) {
                    Job& j = *g.waits[i].first;
                    if (j.told) continue; // it has been said once, and was wrong
                    const Free free = freeOf(j, tick);
                    if (!free.part) continue;
                    const float by = (float)free.part->piece.by;
                    if (!tell(g, j.at, by, parts)) { lost.push_back({i, by, {j.at.lo + by, j.at.hi + by}}); continue; }
                    j.told = true;
                    open.push_back({&g, i, parts, m_asks.size()});
                    for (Told const& t : parts) for (auto const& [y, wanted] : t.asks()) if (wanted) m_asks.push_back({j.from, j.button, y, kDead, 0, &j});
                }
                if (lost.size() < 4) continue;
                // At each height the slowest and the fastest first.
                std::stable_sort(lost.begin(), lost.end(), [](Lost const& a, Lost const& b) { return a.by < b.by; });
                std::vector<char> taken(lost.size());
                for (int way = 0; way < 2; ++way) {
                    std::vector<Range> covered; // apart from each other, in order
                    for (size_t n = 0; n < lost.size(); ++n) {
                        const size_t i = way ? lost.size() - 1 - n : n; const Range at = lost[i].at;
                        float left = at.hi - at.lo;
                        const auto from = std::lower_bound(covered.begin(), covered.end(), at.lo, [](Range const& c, float y) { return c.hi < y; });
                        auto to = from; Range all = at;
                        for (; to != covered.end() && to->lo <= at.hi; ++to) { left -= std::min(to->hi, at.hi) - std::max(to->lo, at.lo); all = {std::min(all.lo, to->lo), std::max(all.hi, to->hi)}; }
                        if (left <= .25f * (at.hi - at.lo)) continue;
                        covered.insert(covered.erase(from, to), all);
                        if (!taken[i]) { taken[i] = 1; auto& [j, more] = g.waits[lost[i].wait]; j->more = std::move(more); chosen.push_back(j); }
                    }
                }
            }
            if (!ask(tick)) return false;
            std::unordered_set<Job*> gone(chosen.begin(), chosen.end());
            for (auto const& o : open) {
                Job& j = *o.group->waits[o.wait].first;
                Manner const& m = m_now[j.from]; const Free free = freeOf(j, tick);
                size_t k = o.first; bool right = true; std::vector<Ask const*> of; ways.clear();
                for (Told const& t : o.parts) {
                    Ask const* one = nullptr; Went way{-1e9, 1e9};
                    for (auto const& [y, wanted] : t.asks()) if (wanted) {
                        Ask const& a = m_asks[k++];
                        if (t.kind == 3) right &= a.to == kDead;
                        else if (t.kind == 4) right &= a.to != kDead && a.to == freely(free, m, tick) && a.at == free.part->piece.at(a.y);
                        else right &= a.to != kDead && a.info == t.info && (!one || (a.to == one->to && (t.kind == 2 ? a.at == one->at : (way = way.both(went({a.y, a.at, a.to}))).any())));
                        if (t.kind == 1 && !one && a.to != kDead) way = went({a.y, a.at, a.to});
                        if (t.kind == 2 && a.to == freely(free, m, tick) && a.at == free.part->piece.at(a.y)) right = false; // it went by
                        one = &a;
                    }
                    of.push_back(one); ways.push_back(way);
                }
                if (!right) { ++r.untold; continue; }
                auto& out = m_now[j.from].pieces[j.button];
                for (size_t i = 0; i < of.size(); ++i) {
                    Told const& t = o.parts[i];
                    if (t.kind == 3) add(out, {t.at.lo, t.at.hi, 0, kDead, t.info, false});
                    else if (t.kind == 4) { const int to = carry(*free.part, m, j.button, tick, *free.first); add(out, {t.at.lo, t.at.hi, free.part->piece.by, to, 0, false}); }
                    else { Ask const& a = *of[i]; add(out, {t.at.lo, t.at.hi, t.kind == 2 ? a.at : ways[i].by(), a.to, a.info, t.kind == 2}); }
                }
                j.done = true; ++r.told; r.toldAsked += (long long)(k - o.first);
                if (Game::study) for (Told const& t : o.parts) m_told.push_back({j.from, j.button, t.at});
                gone.insert(&j);
            }
            for (auto& [k, g] : groups) std::erase_if(g.waits, [&](auto const& w) { return gone.contains(w.first); });
            if (chosen.empty()) break;
            if (!ask(jobs, tick, &found)) return false;
            for (Job* j : chosen) learnFree(*j, tick);
            for (Job* j : chosen) hear(groups[shapeOf(*j)], *j, tick);
        }
        return true;
    }
    struct Spoken { int from; bool button; Range at; };
    std::vector<Spoken> m_told; // what the game is asked about with `study`

    // Whether the game would have said the same: of what was looked up, and in between where nothing was asked.
    bool check(std::vector<Job> const& jobs, int tick) {
        m_asks.clear();
        for (auto const& j : jobs) if (j.begun && !m_now[j.from].lined) {
            if (j.quick) for (float y : {j.at.lo, j.at.hi}) m_asks.push_back({j.from, j.button, y});
            for (size_t i = 0; i + 1 < j.samples.size(); ++i) {
                const float a = j.samples[i].y, b = j.samples[i + 1].y; const int parts = (int)std::ceil((b - a) / 4);
                if (b - a > .1f) for (int c = 1; c < std::max(parts, 2); ++c) m_asks.push_back({j.from, j.button, a + (b - a) * c / std::max(parts, 2)});
            }
        } else if (j.told && j.done) { // below
        } else if (j.done) {
            if (j.point()) m_asks.push_back({j.from, j.button, j.at.lo});
            else for (float y : {j.at.lo, j.at.hi}) m_asks.push_back({j.from, j.button, y});
        }
        for (auto const& t : m_told) { const int parts = std::max(1, (int)std::ceil((t.at.hi - t.at.lo) / 4)); for (int c = 0; c <= parts; ++c) m_asks.push_back({t.from, t.button, std::min(t.at.lo + (t.at.hi - t.at.lo) * c / parts, t.at.hi)}); }
        m_told.clear();
        if (!ask(tick)) return false;
        for (auto const& a : m_asks) {
            ++r.checked;
            // Where two pieces meet, either will do.
            Piece const* p = nullptr; bool right = false;
            for (auto const& q : m_now[a.from].pieces[a.button]) if (q.lo <= a.y && a.y <= q.hi) { p = &q; right |= q.to == a.to && a.to == kDead; right |= q.to == a.to && std::fabs(q.at(a.y) - a.at) <= (m_now[a.from].lined ? 2e-3f : 0); }
            if (right || (!p && a.to == kDead)) continue;
            if (++r.wrong <= 5) {
                char text[240]; Player const& b = m_now[a.from].state.p1;
                std::snprintf(text, sizeof text, " [step %d, mode %d, button %d, x %.3f y %.4f vy %.4f: to %d at %.4f, the game %d at %.4f]", tick - m_sec.startTick, (int)b.mode, (int)a.button, b.x, a.y, b.vy, p ? p->to : kDead, p ? p->at(a.y) : 0.f, a.to, a.at);
                r.odd += text;
            }
        }
        for (auto& m : m_next) if (m.ready && m.at.empty()) m.at.push_back({m.state.p1.y, m.state.p1.y});
        return true;
    }

    // Where the outcome changes is a matter of where the player and the objects are, and hardly of how fast it moves. So among those of
    // one shape at one place, as few as cover all heights find the edges, and the others only look right there. The edges of a flat
    // side also stay where they were a step before, and those of a slope move on evenly.
    std::unordered_map<uint64_t, Edges> m_last;
    // Only in the same level, and what has been used already has no edges any more.
    static uint64_t shape(Manner const& m, bool button, Range at, int tick) {
        Player const& p = m.state.p1; const bool all = m.state.dual || p.mode == Mode::Spider;
        return mix(mix(mix(sceneOf(m.state, m.stance), m.origin->course(tick)), m.origin->around(p.x, all ? -1e30f : at.lo, all ? 1e30f : at.hi)), (uint64_t)p.mode | (uint64_t)p.mini << 4 | (uint64_t)p.flipped << 5 | (uint64_t)p.grounded << 6 | (uint64_t)button << 7 | (uint64_t)p.speed << 8 | (uint64_t)(p.vy > 0) << 16 | (uint64_t)(p.vy < 0) << 17 | (uint64_t)slow(p) << 18);
    }
    bool tilted(Player const& p, Range at, Activations const& acts, int tick) const {
        bool any = false; const float half = p.half() * 1.42f + 5, high = std::fabs(p.vy) / 4 + half;
        auto see = [&](Object const& o) {
            if (!o.oriented || o.kind == Kind::Decoration) return;
            const float h = World::tall(o) + high; any |= std::fabs(o.x - p.x) < World::extent(o) + half && o.y + h > at.lo && o.y - h < at.hi;
        };
        for (float y = at.lo; !any; y += 15) { m_sim.world->around(p.x, std::min(y, at.hi), tick, acts, p.sideways, see); if (y >= at.hi) break; }
        return any;
    }
    uint64_t shapeOf(Job const& j) const { return mix(j.shape, bits(m_now[j.from].state.p1.x)); }
    // May turn around within the step. Whether one comes up or down decides what it meets, so these are never taken to be like others.
    static bool slow(Player const& p) { return std::fabs(p.vy) < .3f; }
    // How far it goes in this step where nothing is met, if the game has shown that for one that moves alike. It is never worked out.
    void aim(Job& j, int tick) const {
        Manner const& m = m_now[j.from];
        const Free free = freeOf(j, tick); const auto seen = m_moved.find(movesOf(m, j.button));
        j.sure = free.part || seen != m_moved.end();
        j.moves = free.part ? (float)free.part->piece.by : j.sure ? seen->second : 0;
    }
    uint64_t movesOf(Manner const& m, bool button) const { return mix(m.loose, (uint64_t)button); }
    // What the whole range does if it moves by `by`, as far as others have told; 0 if there may be an edge in it.
    // `about`: how far it goes is only estimated.
    static int whole(Edges const& f, Job const& j, float by, bool about) {
        if (!even(j.at, by)) return 0;
        for (float e : f.before) if (e > j.at.lo - .01f && e < j.at.hi + .01f) return 0;
        for (float e : f.after) if (e > j.at.lo + by - .01f && e < j.at.hi + by + .01f) return 0;
        for (auto const& g : f.same) {
            const float apart = about && g.kind != 1 ? .5f : 0;
            if (g.at.lo + apart <= j.at.lo + by && j.at.hi + by <= g.at.hi - apart) return g.kind;
        }
        return 0;
    }
    bool ask(std::vector<Job>& jobs, int tick) {
        Ordered<Edges> found;
        for (auto& j : jobs) if (j.touch == 2 && !j.more.empty() && !j.point() && !m_now[j.from].lined) {
            aim(j, tick);
            j.shape = shape(m_now[j.from], j.button, j.at, tick);
            // What is turned meets the player's box as that is turned, too, so another angle may have other edges.
            if (Player const& p = m_now[j.from].state.p1; tilted(p, j.at, m_now[j.from].state.acts, tick))
                j.shape = mix(j.shape, (uint64_t)std::llround(std::fmod(std::fmod(p.turn, 1.5707963f) + 1.5707963f, 1.5707963f) * 1e4f));
            if (Player const& p = m_now[j.from].state.p1; slow(p)) j.shape = mix(j.shape, (uint64_t)bits(p.vy) << 1 | 1);
            if (!j.sure) j.shape = mix(j.shape, (uint64_t)j.from << 2 | (uint64_t)j.button << 1 | 1); // nothing to compare it by, so it is on its own
            found[shapeOf(j)].all.push_back(&j);
        }
        std::vector<std::pair<Job*, std::vector<Sample>>> held; Ordered<Group> groups;
        for (auto& [k, f] : found) {
            Group& group = groups[k];
            auto from = [&](Job const* j) { return j->at.lo + j->moves; };
            auto to = [&](Job const* j) { return j->at.hi + j->moves; };
            std::stable_sort(f.all.begin(), f.all.end(), [&](Job const* a, Job const* b) { return from(a) < from(b); });
            std::vector<Job*> first; float covered = -1e9f; Job* next = nullptr;
            for (size_t i = 0; i <= f.all.size(); ++i) { // each time the one that goes furthest of those that leave no gap
                if (next && (i == f.all.size() || from(f.all[i]) > covered)) { first.push_back(next); covered = to(next); next = nullptr; }
                if (i < f.all.size() && to(f.all[i]) > covered && (!next || to(f.all[i]) > to(next))) { next = f.all[i]; if (from(next) > covered) covered = from(next); }
            }
            for (Job* j : f.all) if (std::find(first.begin(), first.end(), j) == first.end()) group.waits.push_back({j, std::exchange(j->more, {})});
            for (Job* j : first) j->leads = true;
            f.all = std::move(first);
        }
        if (!ask(jobs, tick, nullptr)) return false;
        for (auto& [k, f] : found) {
            for (Job* p : f.all) {
                Job const& j = *p;
                f.seen.push_back({j.at.lo + j.by, j.at.hi + j.by});
                for (size_t i = 0; i + 1 < j.samples.size(); ++i) {
                    Sample const &a = j.samples[i], &b = j.samples[i + 1];
                    if (!alike(a, b)) { const float y = a.y; f.before.push_back(y); f.after.push_back(y + j.by); continue; }
                    const int kind = a.next == kDead ? 3 : shifts(a, b) ? stays(a, b) ? 0 : 1 : 2;
                    if (!kind) continue;
                    f.same.push_back({{a.y + j.by, b.y + j.by}, kind});
                }
            }
            std::sort(f.seen.begin(), f.seen.end(), [](Range a, Range b) { return a.lo < b.lo; });
            size_t n = 0;
            for (Range g : f.seen) if (n && g.lo <= f.seen[n - 1].hi + 1) f.seen[n - 1].hi = std::max(f.seen[n - 1].hi, g.hi); else f.seen[n++] = g;
            f.seen.resize(n);
            std::sort(f.same.begin(), f.same.end(), [](Same const& a, Same const& b) { return a.kind != b.kind ? a.kind < b.kind : a.at.lo < b.at.lo; });
            n = 0;
            for (Same const& g : f.same) if (n && g.kind == f.same[n - 1].kind && g.at.lo <= f.same[n - 1].at.hi) f.same[n - 1].at.hi = std::max(f.same[n - 1].at.hi, g.at.hi); else f.same[n++] = g;
            f.same.resize(n);
            for (auto* v : {&f.before, &f.after}) { std::sort(v->begin(), v->end()); v->erase(std::unique(v->begin(), v->end(), [](float a, float b) { return a == b; }), v->end()); }
        }
        for (auto& [k, f] : found) {
            for (Job* j : f.all) learnFree(*j, tick);
            for (Job* j : f.all) hear(groups.at(k), *j, tick);
        }
        if (!tellAll(jobs, tick, found, groups)) return false;
        for (auto& [k, g] : groups) for (auto& w : g.waits) held.push_back(std::move(w));
        bool good = true;
        if (!held.empty()) {
            for (auto& [j, more] : held) {
                j->more = std::move(more); aim(*j, tick);
                if (const int kind = slow(m_now[j->from].state.p1) ? 0 : whole(found.at(shapeOf(*j)), *j, j->moves, true)) {
                    ++r.tried; j->quick = kind; const float m = (j->at.lo + j->at.hi) / 2; j->more = {{m, 0, 0}}; if (kind == 1 && m < j->at.hi) j->more.push_back({above(m), 0, 0}); }
            }
            good = ask(jobs, tick, &found);
            for (auto const& w : held) learnFree(*w.first, tick);
        }
        for (auto& [k, f] : found) if (f.before.size() < 40 && f.all[0]->sure) {
            auto& l = m_last[f.all[0]->shape];
            l.next.clear(); l.used = m_turn;
            for (float e : f.after) {
                const auto it = std::lower_bound(l.after.begin(), l.after.end(), e); float by = 9;
                if (it != l.after.end()) by = e - *it;
                if (it != l.after.begin() && e - it[-1] < std::fabs(by)) by = e - it[-1];
                if (std::fabs(by) > kFine && std::fabs(by) < 6) l.next.push_back(e + by);
            }
            l.before = std::move(f.before); l.after = std::move(f.after);
        }
        return good;
    }
    // Asks at these heights and in between, for lines.
    static void between(Job& j, std::vector<float> ys) {
        ys.push_back(j.at.lo); ys.push_back(j.at.hi); std::sort(ys.begin(), ys.end());
        if (ys.size() > 2) for (size_t n = ys.size(), i = 0; i + 1 < n; ++i) {
            const float gap = ys[i + 1] - ys[i]; const int parts = std::min(20, (int)std::ceil(gap / 8));
            for (int c = 1; c < std::max(parts, gap > .1f ? 2 : 1); ++c) ys.push_back(ys[i] + gap * c / std::max(parts, 2));
        }
        settle(j, std::move(ys));
    }
    // Exactly in the middle between two heights it depends on the last bit which one it is rounded to. So of all that move alike there have to be
    // some with each of the last bits that count, or half of them could be one height off.
    void rounds(Job& j) const {
        for (size_t i = 0, end; i < j.samples.size(); i = end) {
            Sample const& a = j.samples[i]; bool still = true;
            for (end = i + 1; end < j.samples.size() && alike(j.samples[end - 1], j.samples[end]); ++end) still &= j.samples[end].to == a.to;
            if (a.next == kDead || end - i < 2 || still) continue;
            // Beyond a power of two, of where they are or where they get to, the last bits stand for something else: each stretch by itself.
            const float last = j.samples[end - 1].y, by = a.to - a.y;
            std::vector<float> starts{a.y};
            edgesOfGrid({a.y, last}, 0, [&](float y) { if (y > a.y && y < last) starts.push_back(y); });
            edgesOfGrid({a.y + by, last + by}, 0, [&](float to) { const float y = above(above(to - by)); if (y > a.y && y < last) starts.push_back(y); });
            std::sort(starts.begin(), starts.end());
            for (size_t n = 0; n < starts.size(); ++n) {
                const float from = starts[n], upTo = n + 1 < starts.size() ? starts[n + 1] : last, to = from + by;
                const double fine = std::fabs((double)above(from) - from), coarse = std::fabs((double)above(to) - to);
                const int all = (int)std::clamp(2 * coarse / fine, 1., 16.);
                auto bit = [&](float y) { return 1u << (bits(y) & (uint32_t)(all - 1)); };
                uint32_t seen = 0; for (size_t k = i; k < end; ++k) if (const float y = j.samples[k].y; y >= from && (y < upTo || n + 1 == starts.size())) seen |= bit(y);
                float y = from;
                for (int k = 0; k < all && y < upTo && std::popcount(seen) < all; ++k, y = above(y)) if (!(seen & bit(y))) { seen |= bit(y); j.more.push_back({y, 0, 0}); }
            }
        }
    }
    static void settle(Job& j, std::vector<float> ys) {
        std::sort(ys.begin(), ys.end());
        float before = j.at.lo;
        for (float y : ys) if (y > before && y < j.at.hi) { j.more.push_back({y, 0, 0}); before = y; }
    }
    // Asks between these heights: once, or closely where something is tilted.
    static void between(Job& j, std::vector<float> ys, bool all, std::vector<Range> const& tilted, float by) {
        ys.push_back(j.at.lo); ys.push_back(j.at.hi); std::sort(ys.begin(), ys.end());
        std::vector<float> out;
        if (ys.size() > 2) for (size_t i = 0; i + 1 < ys.size(); ++i) {
            const float gap = ys[i + 1] - ys[i];
            if (gap < .02f) continue; // the same place, known in two ways
            const bool closely = all && std::any_of(tilted.begin(), tilted.end(), [&](Range g) { return g.lo < std::max(ys[i + 1], ys[i + 1] + by) && g.hi > std::min(ys[i], ys[i] + by); });
            const int parts = closely ? std::clamp((int)std::ceil(gap / 8), 2, 20) : 2;
            for (int c = 1; c < parts; ++c) out.push_back(ys[i] + gap * c / parts);
        }
        settle(j, std::move(out));
    }
    // Where on its line something may change: at the edges of all objects that one of the players comes across.
    std::vector<float> lineEdges(Job const& j, int tick) const {
        Manner const& m = m_now[j.from];
        std::vector<float> out, cuts;
        for (int k = 0; k < (m.state.dual ? 2 : 1); ++k) {
            Player const& p = k ? m.state.p2 : m.state.p1;
            const int across = 2 * k, along = across + 1;
            const bool up = m.line.moves >> across & 1, on = m.line.moves >> along & 1;
            if (!up && !on) continue;
            Places by{};
            for (auto const& s : j.samples) if (s.held >= 0) { const Places from = m.line.to(s.y), to = placesOf(m_held[s.held]); for (int c = 0; c < 4; ++c) by[c] = to[c] - from[c]; break; }
            auto add = [&](int c, float cut) {
                for (float at : {cut, cut - by[c]}) for (float side : {-.03f, .03f})
                    if (const float u = at - m.line.at[c] + m.line.at[m.line.lead()] + side; u > j.at.lo && u < j.at.hi) out.push_back(u);
            };
            const float half = p.half(), move = std::fabs((float)p.vy) / 4 + 6;
            std::vector<int> seen;
            for (float u = j.at.lo; ; u += 15) {
                const Places at = m.line.to(std::min(u, j.at.hi));
                for (float off : {-move, 0.f, move}) m_sim.world->around(at[along], at[across] + off, tick, m.state.acts, p.sideways, [&](Object const& o) {
                    if (o.kind == Kind::Decoration || std::find(seen.begin(), seen.end(), o.uid) != seen.end()) return;
                    seen.push_back(o.uid);
                    for (float r : sizes(p)) {
                        if (up) for (float s : {-1.f, 1.f}) add(across, o.y + s * (o.h / 2 + r));
                        if (on) for (float s : {-1.f, 1.f}) add(along, o.x + s * (o.w / 2 + r));
                    }
                });
                if (u >= j.at.hi) break;
            }
            if (up) for (float r : {half, half * 2, 15.f}) { add(across, p.floor + r); add(across, p.ceil - r); }
        }
        return out;
    }
    bool ask(std::vector<Job>& jobs, int tick, Ordered<Edges>* found) {
        World const& world = *m_sim.world;
        std::vector<float> cuts; std::vector<Range> tilted;
        // The ends first. They tell how far a step goes, and with it where the edges of objects are met.
        for (int round = 0; ; ++round) {
            m_asks.clear();
            for (auto& j : jobs) for (auto const& s : j.more) m_asks.push_back({j.from, j.button, s.y, kDead, 0, &j});
            if (m_asks.empty()) break;
            if (!ask(tick)) return false;
            size_t k = 0; int seen = -1;
            for (auto& j : jobs) {
                if (j.more.empty()) continue;
                for (auto& s : j.more) { s.next = m_asks[k].to; s.to = m_asks[k].at; s.info = m_asks[k].info; s.held = m_asks[k].held; ++k; }
                j.samples.insert(j.samples.end(), j.more.begin(), j.more.end()); j.more.clear();
                std::sort(j.samples.begin(), j.samples.end(), [](Sample const& a, Sample const& b) { return a.y < b.y; });
                if (j.touch == 0 || j.point()) continue;
                if (j.quick) {
                    Sample const& s = j.samples[0]; const Edges& f = found->at(shapeOf(j));
                    const float about = j.moves, by = s.next >= 0 && std::fabs(s.to - s.y - about) < .5f ? s.to - s.y : about;
                    // One that lands or dies does not tell how far it would have gone.
                    bool right = (s.next == kDead) == (j.quick == 3) && (j.quick != 2 || by != s.to - s.y || std::fabs(by - about) > .01f) && whole(f, j, by, j.quick != 1) == j.quick && (j.quick != 1 || by == s.to - s.y) && alike(s, j.samples.back());
                    r.held += right;
                    if (right) { j.trusted = j.begun = true; continue; }
                    j.quick = 0; j.more = {{j.at.lo, 0, 0}, {j.at.hi, 0, 0}};
                    continue;
                }
                if (!j.begun) {
                    j.begun = true;
                    Manner const& m = m_now[j.from];
                    if (m.lined) { seen = -1; between(j, lineEdges(j, tick)); if (!j.more.empty()) continue; }
                    else {
                    const float move = std::fabs(m.state.p1.vy) / 4 + 2;
                    if (seen != 2 * j.from + j.button) { edges(world, m.state.p1, goes(m, j.button), tick, m.state.acts, m.at.front().lo - move, m.at.back().hi + move, cuts, tilted); std::sort(cuts.begin(), cuts.end()); seen = 2 * j.from + j.button; }
                    // How far it goes, by one that has neither landed nor died.
                    const Edges* known = found && j.touch == 2 ? &found->at(shapeOf(j)) : nullptr;
                    if (!known) aim(j, tick); // by now somebody may have told
                    const float about = j.moves; float by = about; bool seenIt = j.sure;
                    if (j.sure) { for (auto const& s : j.samples) if (s.next >= 0 && std::fabs(s.to - s.y - about) < .5f) { by = s.to - s.y; break; } }
                    else for (size_t i = 0; i + 1 < j.samples.size() && !seenIt; ++i) // two that have gone as far as each other, not to one height
                        if (Sample const &a = j.samples[i], &b = j.samples.back(); a.next >= 0 && b.next >= 0 && b.y - a.y >= .01f && shifts(a, b)) { by = a.to - a.y; seenIt = true; }
                    j.by = by;
                    auto within = [&](float y) { return known && std::any_of(known->seen.begin(), known->seen.end(), [&](Range g) { return y > g.lo && y < g.hi; }); };
                    // One step in between any two places where something may change. Only if that shows that something does, the places themselves.
                    std::vector<float> ys;
                    auto hint = [&](float at, float side) { if (at > j.at.lo && at < j.at.hi) { ys.push_back(at); j.hints.push_back({at, side}); } };
                    for (float c : cuts) for (float at : {c, c - by}) if (!within(at + by)) hint(at, 3e-3f);
                    // All have died or landed, so it is not known where the others would end up.
                    if (!seenIt) { for (float c : cuts) hint(c + by, 3e-3f); for (float y = j.at.lo + 4; y < j.at.hi; y += 4) ys.push_back(y); }
                    Edges const* guess = known; if (!known && j.touch == 2) if (const auto last = m_last.find(j.shape); last != m_last.end()) guess = &last->second;
                    if (guess) {
                        for (float e : guess->before) hint(e, 0);
                        for (float e : guess->after) hint(e - by, 0);
                        if (guess != known) for (float e : guess->next) hint(e - by, 2e-3f);
                    }
                    j.trusted = known && std::any_of(known->seen.begin(), known->seen.end(), [&](Range g) { return g.lo - 1 < j.at.lo + by && j.at.hi + by < g.hi + 1; });
                    between(j, std::move(ys), !j.trusted, tilted, by);
                    if (!j.more.empty()) continue;
                    }
                }
                if (j.quick) continue;
                // `e` is the last height before an edge. Where it is not quite there it is looked for around that.
                const bool lined = m_now[j.from].lined; const float sure = j.level++ == 0 ? 0.f : j.level == 2 ? kFine : 1e-2f;
                for (size_t i = 0; i + 1 < j.samples.size(); ++i) {
                    Sample const &a = j.samples[i], &b = j.samples[i + 1];
                    if (alike(a, b) || (lined ? b.y - a.y <= kFine : above(a.y) >= b.y)) continue;
                    if (j.samples.size() + j.more.size() >= kMostSamples) { ++r.rough; break; }
                    const size_t before = j.more.size();
                    // The surest ones first: others only where there are none of those.
                    if (j.level < 4) for (float most : {0.f, 1.f}) if (j.more.size() == before) for (auto const& [at, side] : j.hints) if (side <= most) {
                        const float off = std::max(side, sure);
                        for (float y : {off == 0 ? at : at - off, off == 0 ? above(at) : at + off})
                            if (y > a.y && y < b.y && std::none_of(j.more.begin() + before, j.more.end(), [&](Sample const& s) { return s.y == y; })) j.more.push_back({y, 0, 0});
                    }
                    if (j.more.size() != before) continue;
                    const float middle = (a.y + b.y) / 2;
                    if (middle > a.y && middle < b.y) j.more.push_back({middle, 0, 0});
                }
                if (!lined && j.more.empty()) rounds(j);
            }
        }
        return true;
    }

    // What of the piece leads into a region that gets through.
    void back(Piece const& p, bool click, Map::Layer const& next, std::vector<Region>& out, float off) const {
        auto add = [&](float lo, float hi, Finger const& f) {
            const Finger g = click ? f.clicks(m_sim.clickCost) : f.rests();
            if (hi >= lo && g.any()) out.push_back({lo, hi, g});
        };
        if (p.to == kDead) return;
        for (auto const& w : next.winsOf(p.to)) {
            // Just what `tire` does, the other way round.
            if (p.fixed) { if (w.lo - off <= p.by && p.by <= w.hi + off) add(p.lo, p.hi, w.finger); continue; }
            const float lo = std::max(p.lo, w.lo < -1e8f ? w.lo : p.from(w.lo)), hi = std::min(p.hi, w.hi > 1e8f ? w.hi : p.upTo(w.hi));
            if (hi - lo >= off) add(lo, hi, w.finger); else if (hi >= lo - off) add((lo + hi - off) / 2, (lo + hi + off) / 2, w.finger);
        }
    }

    // From the end, which heights of each manner get through.
    void backward() {
        std::vector<std::vector<Region>> outs;
        for (size_t t = m_layers.size(); t-- > 0;) {
            auto& layer = m_layers[t]; layer.wins.clear(); layer.firstWin.assign(1, 0);
            const size_t count = layer.keys.size();
            if (outs.size() < count) outs.resize(count);
            m_crew.run((int)count, 256, [&](int from, int to) { for (size_t i = from; i < (size_t)to; ++i) {
                auto& out = outs[i]; out.clear();
                const float past = r.further ? m_further : 0;
                State end; const bool lean = !layer.past.empty();
                auto const* on = layer.lines(i);
                if (on) { end.p1 = on->first; end.turns = on->turns; }
                else if (!lean) { end.p1 = layer.players[i]; end.turns = layer.turns[i]; }
                Finger free; free.most.fill(255);
                if ((int)t == m_goal) out.push_back({-1e9f, 1e9f, free});
                else if (on && on->line.moves & 2) { // further along with every bit further on the line, so only from some point on
                    State beyond = end; beyond.p1.x = m_sec.endX + 2 * (past + 1) * end.p1.ahead();
                    const float edge = m_sec.endX + past * end.p1.ahead() - on->line.at[1] + on->line.at[on->line.lead()];
                    if (m_sec.reached(beyond, past)) out.push_back(end.p1.left ? Region{-1e9f, edge, free} : Region{edge, 1e9f, free});
                } else if (lean ? layer.past[i] >> r.further & 1 : m_sec.reached(end, past)) out.push_back({-1e9f, 1e9f, free});
                if (out.empty() || out[0].lo > -1e8f || out[0].hi < 1e8f) for (int b = 0; b < 2; ++b) for (Piece const& p : layer.of(i, b)) back(p, b && layer.clicks[i], m_layers[t + 1], out, on || (p.to != kDead && m_layers[t + 1].lines(p.to)) ? kRound : 0);
                best(out);
            } });
            for (size_t i = 0; i < count; ++i) {
                auto const& out = outs[i];
                layer.wins.insert(layer.wins.end(), out.begin(), out.end()); layer.firstWin.push_back((uint32_t)layer.wins.size());
            }
        }
    }

    // Share of the ways of playing that still look fine for the next third of a second but are already lost.
    void traps() {
        static constexpr int kHorizon = 80;
        r.trap.assign(m_layers.size(), 0);
        // For how long a player can still live from here, `most` being the steps.
        std::vector<std::vector<Region>> now, next; std::vector<std::pair<double, double>> shares;
        auto lives = [](int steps) { Finger f; f.most.fill((uint8_t)std::min(steps, kHorizon)); return f; };
        for (size_t t = m_layers.size(); t-- > 0 && !stopped();) {
            auto const& layer = m_layers[t]; const int count = (int)layer.players.size();
            if (now.size() < (size_t)count) now.resize(count);
            shares.assign(count, {0, 0});
            m_crew.run(count, 256, [&](int from, int to) { for (int i = from; i < to; ++i) {
                auto& out = now[i]; out.clear();
                const auto wins = layer.winsOf(i);
                for (auto const& w : wins) if (w.lo < -1e8f || w.hi > 1e8f) out.push_back({w.lo, w.hi, lives(kHorizon)});
                for (int b = 0; b < 2; ++b) for (Piece const& p : layer.of(i, b)) if (p.to != kDead) {
                    out.push_back({p.lo, p.hi, lives(1)});
                    for (auto const& l : next[p.to]) {
                        const Finger f = lives(l.finger.most[0] + 1);
                        if (p.fixed) { if (l.lo - 1e-3f <= p.by && p.by <= l.hi + 1e-3f) out.push_back({p.lo, p.hi, f}); }
                        else if (const float lo = std::max(p.lo, (float)(l.lo - p.by)), hi = std::min(p.hi, (float)(l.hi - p.by)); hi >= lo) out.push_back({lo, hi, f});
                    }
                }
                best(out);
                // Every range counts, and more so the longer it is.
                auto part = [](std::span<Region const> all, Range g, auto const& counts) { double sum = 0; for (auto const& l : all) if (counts(l)) sum += std::max(0.f, std::min(g.hi, l.hi) - std::max(g.lo, l.lo)); return sum; };
                auto const pieces = layer.of(i, 0);
                for (size_t k = 0; k < pieces.size();) {
                    Range g{pieces[k].lo, pieces[k].hi};
                    while (++k < pieces.size() && pieces[k].lo <= g.hi + kNext) g.hi = std::max(g.hi, pieces[k].hi);
                    if (g.hi <= g.lo) continue;
                    const double all = g.hi - g.lo, weight = (1 + all / 2) / all;
                    const double good = part(wins, g, [](Region const&) { return true; }), alive = part(out, g, [](Region const& l) { return l.finger.most[0] >= kHorizon; });
                    shares[i].first += weight * good; shares[i].second += weight * std::max(0., alive - good);
                }
            } });
            double good = 0, lost = 0;
            for (auto const& [a, b] : shares) { good += a; lost += b; }
            if (good + lost > 0) r.trap[t] = (float)(lost / (good + lost));
            now.swap(next);
        }
    }

    // A way with real steps: held or let go for as long as that leads into a region, and away from its edges.
    void fly() {
        struct Stage { State s; char tried = 0; int as = -1; };      // `as`: the manner that the regions say it is
        std::vector<Stage> stages; stages.push_back({m_sec.start}); std::vector<char> buttons;
        std::unordered_set<uint64_t> lost;                            // from here there is none
        auto here = [&](State const& s) {
            const int tick = m_sec.startTick + (int)stages.size(); Player const& p = s.p1;
            uint64_t h = mix(plain(s) ? keyOf(s, tick) : kindOf(s, tick), (uint64_t)bits(p.y) << 32 | (uint64_t)p.strain << 8 | p.wait);
            if (!plain(s)) h = mix(mix(h, bits(p.x)), (uint64_t)bits(s.p2.y) << 32 | bits(s.p2.x));
            return mix(h, tick);
        };
        std::vector<std::unordered_map<uint64_t, int>> places(m_layers.size()); // of the manners in the layers it comes to
        auto placeOf = [&](int t, uint64_t key) {
            auto& known = places[t]; auto const& keys = m_layers[t].keys;
            if (known.empty()) { known.reserve(keys.size()); for (size_t i = 0; i < keys.size(); ++i) known.emplace(keys[i], (int)i); }
            const auto it = known.find(key); return it == known.end() ? -1 : it->second;
        };
        // Where it gets no further for long although it should, something was not as expected, and the search goes on from the real play.
        constexpr long long kNoFurther = 5000;
        for (long long steps = 0, since = 0; !stages.empty() && !stopped() && steps < 40LL * (long long)m_layers.size() + 1000 && (!most || since < kNoFurther); ++steps, ++since) {
            const int t = (int)stages.size() - 1, tick = m_sec.startTick + t;
            if (t > r.furthest) { r.furthest = t; since = 0; }
            if (t == m_goal) { r.nearly = buttons; return; }
            Stage& at = stages.back();
            auto const& layer = m_layers[t];
            // Which manners it can be, and where on them: one, or for lines all that come close enough.
            std::vector<std::pair<size_t, float>> all;
            if (plain(at.s)) { if (const int i = placeOf(t, keyOf(at.s, tick)); i >= 0) all.push_back({(size_t)i, at.s.p1.y}); }
            if (all.empty() && !layer.lineOf.empty()) {
                const uint64_t kind = kindOf(at.s, tick); const Places p = placesOf(at.s);
                for (size_t i = 0; i < layer.lineOf.size(); ++i) {
                    auto const* l = layer.lines(i);
                    if (!l || l->loose != kind) continue;
                    const float u = p[l->line.lead()]; const Places q = l->line.to(u); bool close = true;
                    for (int c = 0; c < 4; ++c) close &= std::fabs(p[c] - q[c]) < .02f;
                    if (close) all.push_back({i, u});
                }
            }
            if (at.as >= 0 && std::none_of(all.begin(), all.end(), [&](auto const& o) { return (int)o.first == at.as; })) {
                auto const* l = layer.lines(at.as);
                all.push_back({(size_t)at.as, l ? placesOf(at.s)[l->line.lead()] : at.s.p1.y});
            }
            float best[2] = {-1, -1}; int leads[2] = {-1, -1};
            auto look = [&](size_t i, float y) {
                for (int b = 0; b < 2; ++b) {
                    if (at.tried >> b & 1) continue;
                    State s = at.s; bool button = b;
                    if (!m_sim.press(s, button, tick)) continue;
                    for (Piece const& p : layer.of(i, b)) {
                        const float off = layer.lines(i) ? 1e-3f : 0;
                        if (y < p.lo - off || y > p.hi + off) continue;
                        if (p.to == kDead) continue;
                        const auto [good, room] = inside(m_layers[t + 1].winsOf(p.to), p.at(y), s.p1, off);
                        if (good && std::max(room, 0.f) > best[b]) { best[b] = std::max(room, 0.f); leads[b] = p.to; }
                    }
                }
            };
            for (auto const& [i, y] : all) look(i, y);
            // Those that get through may have been turned otherwise when they were taken for one with this. Then the one turned most like it will
            // do, as all that follows is flown.
            if (const int parts = plain(at.s) && best[0] < 0 && best[1] < 0 ? partsOf(at.s.p1) : 1; parts > 1) {
                const uint64_t bare = keyOf(at.s, at.s.shot->loose(), at.s.shot->behind(at.s.p1.x), at.s.shot->course(tick), 0);
                const int turn = (int)turnOf(at.s.p1) - 1;
                std::vector<std::pair<int, size_t>> found;
                for (int k = 0; k < parts; ++k) if (k != turn) if (const int i = placeOf(t, mix(bare, (uint64_t)k + 1)); i >= 0) { const int d = std::abs(k - turn); found.push_back({std::min(d, parts - d), (size_t)i}); }
                std::sort(found.begin(), found.end());
                for (size_t k = 0; k < found.size() && best[0] < 0 && best[1] < 0; ++k) look(found[k].second, at.s.p1.y);
                r.turned += best[0] >= 0 || best[1] >= 0;
            }
            const int same = at.s.p1.button;
            int b = best[same] >= 0 && (best[same] >= 3 || best[same] >= best[!same]) ? same : best[!same] >= 0 ? !same : best[same] >= 0 ? same : -1;
            if (b < 0 && most && t >= (int)r.path.size()) { r.path.clear(); for (auto const& g : stages) r.path.push_back(g.s); r.pathButtons = buttons; }
            if (b < 0) { State s = std::move(at.s); stages.pop_back(); lost.insert(here(s)); if (!buttons.empty()) buttons.pop_back(); ++r.retries; continue; }
            at.tried |= (char)(1 << b);
            State s = at.s;
            m_sim.step(s, b, tick);
            if (s.dead() || lost.contains(here(s))) { ++r.retries; continue; }
            buttons.push_back((char)b);
            if (m_sec.reached(s, r.further ? m_further : 0)) {
                r.buttons = buttons; r.path.clear(); r.pathButtons.clear();
                if (most) { for (auto& g : stages) r.path.push_back(std::move(g.s)); r.path.push_back(std::move(s)); }
                return;
            }
            stages.push_back({std::move(s), 0, leads[b]});
        }
    }

    // ---- one way through something long --------------------------------------------------------------------
    //
    // Everything at once is too much for a long level with ships: at every step there are thousands of speeds. So only some manners go on
    // at first, spread over speeds and heights, each still with all of its heights. The others are not given up. They wait at their
    // step, and when nothing gets any further, those from a while before that point join in, and more may go on together: twice as many
    // each time it fails, and from further back. In the end that is every manner, so what is found to be impossible is.
    std::vector<std::vector<Manner>> m_waiting;                    // by step
    struct Done { float lo, hi; int id; uint16_t strain, wait; };
    struct Been { uint64_t kind; float vy, y; };
    std::vector<std::vector<Been>> m_been;                         // by step
    std::vector<std::vector<Done>> m_done;                         // by step: at which heights which manner has gone on already
    struct Loose { std::vector<Piece> pieces; std::vector<uint32_t> of; }; // `of`: 2 * manner + button
    std::vector<Loose> m_loose; int m_goal = -1; bool m_bounded = false; SearchLive* m_live = nullptr; int m_before = 0; size_t m_waits = 0;

    void describe(Map::Layer& layer, std::vector<Manner> const& all, int tick) {
        const size_t n = layer.keys.size(), before = layer.clicks.size();
        layer.clicks.resize(n); layer.past.resize(n); if (!layer.lineOf.empty()) layer.lineOf.resize(n, -1);
        for (Manner const& m : all) if (m.ready && (size_t)m.id >= before) {
            layer.past[m.id] = (uint8_t)(m_sec.reached(m.state, 0) | m_sec.reached(m.state, m_further) << 1);
            layer.clicks[m.id] = m.clicks; layer.x = m.state.p1.x;
            if (m.lined) { layer.lineOf.resize(n, -1); layer.lineOf[m.id] = (int)layer.lined.size(); layer.lined.push_back({m.line, m.state.dual, m.state.p2, kindOf(m.state, tick), m.state.p1, m.state.turns}); }
        }
    }
    // Puts the pieces of all manners of each step in order.
    void seal(int from) {
        for (size_t t = from; t < m_layers.size(); ++t) {
            auto& layer = m_layers[t]; const size_t n = layer.keys.size();
            layer.first.assign(2 * n + 1, 0); layer.pieces.clear();
            if (t >= m_loose.size()) continue;
            auto const& loose = m_loose[t];
            for (uint32_t k : loose.of) ++layer.first[k + 1];
            for (size_t k = 0; k < 2 * n; ++k) layer.first[k + 1] += layer.first[k];
            auto next = layer.first; layer.pieces.resize(loose.pieces.size());
            for (size_t k = 0; k < loose.of.size(); ++k) layer.pieces[next[loose.of[k]]++] = loose.pieces[k];
        }
    }
    static void without(std::vector<Tired>& all, std::vector<Tired> const& done) {
        for (Tired const& d : done) {
            std::vector<Tired> out;
            for (Tired const& a : all) {
                if (d.hi < a.lo || d.lo > a.hi || d.strain > a.strain || d.wait > a.wait) { out.push_back(a); continue; }
                if (d.lo > a.lo) out.push_back({a.lo, below(d.lo), a.strain, a.wait});
                if (d.hi < a.hi) out.push_back({above(d.hi), a.hi, a.strain, a.wait});
            }
            all = std::move(out);
        }
    }
    // Which `most` of these go on. As different as possible, and of those much alike the one with the most room. All places are taken as long as
    // there is somebody for them: first one for each part of what there is, whatever sort it is of, then ever finer ones, and also one of each sort.
    // `been`: those that have gone on from this step before, and to no avail. The gaps between them are filled first.
    uint64_t sortOf(Manner const& m, Tired const& g) const { return mix(mix(m.stance, m.origin ? m.origin->spent(m.state.p1.x) : m.behind), rested(g)); }
    std::vector<char> choose(std::vector<Manner> const& all, size_t most, std::vector<Been> const& been = {}) const {
        std::vector<char> out(all.size(), all.size() <= most);
        if (all.size() <= most) return out;
        struct One : Been { float room; int from; };
        std::vector<One> ones;
        for (int i = 0; i < (int)all.size(); ++i) {
            Manner const& m = all[i];
            // Landing on blocks at different moments leaves plays a little further on or back than each other. That makes them different, but
            // hardly in what they can do, so of those only one goes on at first.
            for (Tired const& g : m.tired) ones.push_back({{sortOf(m, g), (float)m.state.p1.vy, (g.lo + g.hi) / 2}, g.hi - g.lo - (float)g.strain, i});
        }
        std::stable_sort(ones.begin(), ones.end(), [](One const& a, One const& b) { return std::tuple(-a.room, a.y, a.vy) < std::tuple(-b.room, b.y, b.vy); });
        float low = 1e9f, high = -1e9f, slow = 1e9f, fast = -1e9f;
        for (One const& o : ones) low = std::min(low, o.y), high = std::max(high, o.y), slow = std::min(slow, o.vy), fast = std::max(fast, o.vy);
        size_t n = 0; std::vector<Been> in(been); std::vector<One const*> fresh; std::unordered_set<uint64_t> cells;
        // One for each cell that has none yet. Where they are too many, those from all over instead of the first ones.
        auto pass = [&](float w, bool sorts) {
            auto cell = [&](Been const& o) { return mix(mix(sorts ? o.kind : 0, (uint64_t)(int64_t)std::floor(o.vy / w)), (uint64_t)(int64_t)std::floor(o.y / std::max(2.f, w * 60))); };
            cells.clear(); fresh.clear();
            for (Been const& o : in) cells.insert(cell(o));
            for (One const& o : ones) if (!out[o.from] && cells.insert(cell(o)).second) fresh.push_back(&o);
            if (const size_t left = sorts ? (most - n + 1) / 2 : most - n; fresh.size() > left) { // the sorts may be more than there are places
                std::stable_sort(fresh.begin(), fresh.end(), [](One const* a, One const* b) { return std::tuple(a->y, a->vy) < std::tuple(b->y, b->vy); });
                for (size_t k = 0; k < left; ++k) fresh[k] = fresh[k * fresh.size() / left];
                fresh.resize(left);
            }
            for (One const* o : fresh) { in.push_back(*o); if (!out[o->from]) { out[o->from] = 1; ++n; } }
        };
        for (float w = std::max({(high - low) / 60, fast - slow, .02f}); w > .005f && n < most; w /= 1.5f) { pass(w, false); if (n < most) pass(w * 8, true); }
        for (One const& o : ones) if (n >= most) break; else if (!out[o.from]) { out[o.from] = 1; ++n; }
        return out;
    }
    // Whether everything at once is more than what a search for one way and then along it would cost: by what has to be kept, and
    // by how many flights of the level go on side by side.
    bool tooMuch() const {
        constexpr size_t kMostKept = size_t(600) << 20, kMostWide = 30'000, kMostTimes = 12, kCrowd = 500;
        constexpr long long kCheap = 20'000;                      // up to here it costs less than one way does in a long section
        if (r.manners > kCheap && m_now.size() > kCrowd) return true; // they hardly ever become fewer again
        if (m_now.size() > kMostWide || (size_t)r.manners * (sizeof(Player) + 32) + (size_t)r.pieces * sizeof(Piece) > kMostKept) return true;
        std::unordered_set<uint64_t> times;
        for (auto const& m : m_now) if (m.origin) times.insert(m.origin->track());
        return times.size() > kMostTimes;
    }
    bool narrow(int most) {
        constexpr size_t kMostWaiting = 150'000, kLately = 1500, kOften = 10;             // for how many steps all of the others are kept, and how many before that
        constexpr int kMostTogether = 1 << 16, kMostHeights = 64;
        const int start = m_sec.startTick;
        const float whole = std::max(1.f, std::fabs(m_sec.endX - m_sec.start.p1.x));
        std::vector<Manner> now; bool lost = false, cut = false; float shown = 0;
        now.swap(m_now); m_now.clear();
        m_waiting.resize(1); m_done.resize(1); m_loose.resize(1);
        now[0].ready = true; now[0].tired = {{now[0].at[0].lo, now[0].at[0].hi, m_sec.start.p1.strain, m_sec.start.p1.wait}}; describe(m_layers[0], now, start);
        constexpr int kPast = 120; // so many steps further on, what has ended before is no longer the reason
        int back = 60, together = most, last = -1, deep = 0, broke = -1, hard = -1;
        for (int t = 0;;) {
            // Those that come from before, and those that wait here.
            if ((int)m_waiting.size() <= t + 1) { m_waiting.resize(t + 2); m_done.resize(t + 2); m_loose.resize(t + 2); }
            if ((int)m_layers.size() <= t + 1) m_layers.emplace_back();
            m_now = std::move(now); now.clear();
            std::erase_if(m_now, [](Manner const& m) { return !m.ready || m.tired.empty(); });
            bool ended = false;                                   // they are at the end, but came there too tired
            auto& done = m_done[t];
            const bool sweeps = t <= last;                        // again where others have been
            if (sweeps) {
                std::vector<int> where(m_layers[t].keys.size(), -1);
                for (size_t i = 0; i < m_now.size(); ++i) where[m_now[i].id] = (int)i;
                for (auto& w : m_waiting[t]) {
                    if (int& i = where[w.id]; i < 0) { i = (int)m_now.size(); m_now.push_back(std::move(w)); }
                    else m_now[i].tired.insert(m_now[i].tired.end(), w.tired.begin(), w.tired.end());
                }
                m_waiting[t].clear();
            }
            for (auto& m : m_now) least(m.tired);
            if (!done.empty()) {
                std::vector<int> where(m_layers[t].keys.size(), -1); std::vector<std::vector<Tired>> been(m_now.size());
                for (size_t i = 0; i < m_now.size(); ++i) where[m_now[i].id] = (int)i;
                for (Done const& d : done) if (where[d.id] >= 0) been[where[d.id]].push_back({d.lo, d.hi, d.strain, d.wait});
                for (size_t i = 0; i < m_now.size(); ++i) without(m_now[i].tired, been[i]);
            }
            std::vector<Manner> rest;                             // of those with too many heights, which wait as well
            for (auto& m : m_now) { if (there(m)) ; else if (auto others = split(m.tired, kMostHeights); !others.empty()) { rest.push_back(m); rest.back().tired = std::move(others); heights(rest.back()); } heights(m); }
            std::erase_if(m_now, [](Manner const& m) { return m.tired.empty(); });
            if (std::any_of(m_now.begin(), m_now.end(), [&](Manner const& m) { return there(m); })) {
                while ((int)r.width.size() <= t) r.width.push_back(0);
                r.width[t] = std::max(r.width[t], (int)m_now.size());
                m_layers.resize(t + 1); seal(0); r.further = m_further > 0; backward();
                if (inside(m_layers[0].winsOf(0), m_sec.start.p1.y, m_sec.start.p1).first) { r.through = true; return true; }
                // Too many clicks in too short a time, so another one is needed: from before the step up to which none leads back.
                broke = t; while (broke > 0 && m_layers[broke].wins.empty()) --broke;
                for (int k = broke; k > 0; --k) if (m_layers[k].wins.empty()) { broke = k; break; }
                for (auto& l : m_layers) { l.pieces = {}; l.first = {0}; l.wins = {}; l.firstWin = {0}; }
                ++r.broken; r.brokeAt = broke;
                m_layers.emplace_back();
                m_waiting[t].clear(); m_now.clear(); ended = true;
            }
            if ((int)m_been.size() <= t) m_been.resize(t + 1);
            auto chosen = choose(m_now, together, m_been[t]);
            // Plays that have gone faster or slower for a moment meet the level at other times, and each of these times has to be flown by the
            // game. So only those of a few times go on together: first the ones that need no flight, then the ones that are the most.
            if (const size_t most = std::max(3, together / 100); m_now.size() > 1) {
                struct Time { bool known; int count, first; }; std::unordered_map<uint64_t, Time> times;
                auto of = [](Manner const& m) { return mix(m.origin ? m.origin->track() : 0, (uint64_t)(int64_t)std::floor(m.state.p1.x / 8)); };
                for (size_t i = 0; i < m_now.size(); ++i) { auto const& o = m_now[i].origin; ++times.try_emplace(of(m_now[i]), Time{!o || !o->track(), 0, (int)i}).first->second.count; }
                if (times.size() > most) {
                    std::vector<std::tuple<bool, int, int, uint64_t>> order;
                    for (auto const& [k, v] : times) order.push_back({v.known, v.count, -v.first, k});
                    std::sort(order.rbegin(), order.rend()); order.resize(most);
                    std::vector<Manner> some; std::vector<size_t> which;
                    for (size_t i = 0; i < m_now.size(); ++i) if (std::any_of(order.begin(), order.end(), [&](auto const& o) { return std::get<3>(o) == of(m_now[i]); })) { which.push_back(i); some.push_back(std::move(m_now[i])); }
                    const auto kept = choose(some, together, m_been[t]); chosen.assign(m_now.size(), 0);
                    for (size_t i = 0; i < which.size(); ++i) { chosen[which[i]] = kept[i]; m_now[which[i]] = std::move(some[i]); }
                }
            }
            if (!rest.empty()) {                                  // one that waits as a whole takes them with it
                cut = true;
                std::unordered_map<int, Manner*> waits; for (auto& w : m_waiting[t]) waits[w.id] = &w;
                std::vector<Manner> alone;
                for (auto& o : rest) if (const auto it = waits.find(o.id); it != waits.end()) { it->second->tired.insert(it->second->tired.end(), o.tired.begin(), o.tired.end()); heights(*it->second); } else alone.push_back(std::move(o));
                for (auto& o : alone) m_waiting[t].push_back(std::move(o));
            }
            m_waits = 0; for (auto const& w : m_waiting) m_waits += w.size();
            r.waited = std::max(r.waited, m_waits);
            for (size_t i = 0; i < m_now.size(); ++i) if (!chosen[i]) { m_waiting[t].push_back(std::move(m_now[i])); cut = true; }
            { size_t i = 0; std::erase_if(m_now, [&](Manner const&) { return !chosen[i++]; }); }
            // They may not take more than so much together: of the fullest steps only the most different ones stay.
            for (; m_waits > kMostWaiting; lost = true) {
                size_t all = 0; for (auto& w : m_waiting) all = std::max(all, w.size());
                const size_t room = std::max<size_t>(all / 2, 1); m_waits = 0;
                for (auto& w : m_waiting) {
                    if (w.size() > room) { const auto keep = choose(w, room); size_t i = 0; std::erase_if(w, [&](Manner const&) { return !keep[i++]; }); w.shrink_to_fit(); }
                    m_waits += w.size();
                }
            }
            if (t >= (int)kLately) if (auto& old = m_waiting[t - kLately]; old.size() > kOften) {
                const auto keep = choose(old, kOften); size_t i = 0;
                std::erase_if(old, [&](Manner const&) { return !keep[i++]; }); lost = true;
            }
            // Where all have come to what has gone on before, it is not over: those that wait further on have their turn, too.
            if (m_now.empty() && !ended && t < last) {
                int next = t + 1; while (next <= last && next < (int)m_waiting.size() && m_waiting[next].empty()) ++next;
                if (next <= last && next < (int)m_waiting.size()) { t = next; continue; }
            }
            if (m_now.empty()) {
                // Nothing goes on from here. Back to where others wait, further each time.
                last = std::max(last, t); deep = std::max(deep, t); hard = std::max(hard, last);
                int from = std::max(0, (broke >= 0 ? broke : last) - back); while (from > 0 && m_waiting[from].empty()) --from;
                if (m_waiting[from].empty()) { from = 0; while (from <= last && from < (int)m_waiting.size() && m_waiting[from].empty()) ++from; }
                if (from > last || from >= (int)m_waiting.size()) { if (lost) { r.why = "not everything could be kept"; r.dropped = true; } else m_goal = deep - 1; return !lost; }
                ++r.sweeps; if (std::exchange(cut, false) && back >= 480) together = std::min(together * 2, kMostTogether); // before that, going back fills other gaps
                back = std::min(back * 2, 1 << 20);
                t = from; continue;
            }
            if (t > last && last >= 0) last = broke = -1; // past it
            // One that ends a few steps later has most likely the same reason, so it is not looked for from close by once more.
            if (hard >= 0 && t > hard + kPast) { hard = -1; back = 60; together = most; }
            while ((int)r.width.size() <= t) r.width.push_back(0);
            r.width[t] = std::max(r.width[t], (int)m_now.size()); r.manners += (long long)m_now.size();
            { size_t more = done.size(); for (auto const& m : m_now) more += m.tired.size(); done.reserve(more); } // there are many steps, so no room to spare
            for (auto const& m : m_now) for (Tired const& g : m.tired) m_been[t].push_back({sortOf(m, g), (float)m.state.p1.vy, (g.lo + g.hi) / 2});
            for (auto const& m : m_now) for (Tired const& g : m.tired) done.push_back({g.lo, g.hi, m.id, (uint16_t)g.strain, (uint16_t)g.wait});
            if (sweeps) {                                         // what has gone on piece by piece is kept as one
                auto kind = [](Done const& d) { return std::tuple(d.id, d.strain, d.wait); };
                std::sort(done.begin(), done.end(), [&](Done const& a, Done const& b) { return std::tuple(kind(a), a.lo) < std::tuple(kind(b), b.lo); });
                size_t n = 0;
                for (Done const& d : done) if (n && kind(done[n - 1]) == kind(d) && d.lo <= above(done[n - 1].hi)) done[n - 1].hi = std::max(done[n - 1].hi, d.hi); else done[n++] = d;
                done.resize(n); if (done.capacity() > n + n / 4) done.shrink_to_fit();
            }
            m_known.clear(); m_next.clear();
            auto const& keys = m_layers[t + 1].keys;
            for (size_t i = 0; i < keys.size(); ++i) m_known.emplace(keys[i], (int)i);
            m_next.resize(keys.size()); for (size_t i = 0; i < keys.size(); ++i) m_next[i].id = (int)i;
            if (!step(start + t)) return false;
            tire();
            auto& loose = m_loose[t];
            { size_t more = loose.of.size(); for (auto const& m : m_now) for (auto const& p : m.pieces) more += std::count_if(p.begin(), p.end(), [](Piece const& q) { return q.to != kDead; }); loose.pieces.reserve(more); loose.of.reserve(more); }
            for (auto const& m : m_now) { r.ranges += (long long)m.at.size(); for (int b = 0; b < 2; ++b) for (Piece const& p : m.pieces[b]) if (p.to != kDead) { loose.pieces.push_back(p); loose.of.push_back((uint32_t)(2 * m.id + b)); } }
            describe(m_layers[t + 1], m_next, start + t + 1);
            if (m_progress) { shown = std::max(shown, std::min(0.9f, 0.9f * std::fabs(m_layers[t + 1].x - m_sec.start.p1.x) / whole)); if (m_layers[t + 1].x != 0) m_progress(shown); }
            now.swap(m_next); ++t;
            if (m_live) { m_live->states = r.manners; if (m_live->farthest < m_before + t) m_live->farthest = m_before + t; }
        }
    }

public:
    Regions begin(int together, bool bounded, SearchLive* live, int before) { most = together; m_bounded = bounded; m_live = live; m_before = before; return run(); }
    int most = 0; // how many manners go on together at first; 0: all
    Search(Simulator const& sim, Section const& section, float further, std::atomic<bool> const* cancel, std::function<void(float)> const& progress)
        : m_sim(sim), m_sec(section), m_cancel(cancel), m_progress(progress), m_further(further) {}
    Regions run() {
        auto begin = Clock::now();
        auto took = [&] { const auto now = Clock::now(); const double s = std::chrono::duration<double>(now - begin).count(); begin = now; return s; };
        if (!m_sim.game) { r.why = "no game"; return r; }
        if (m_sim.clickCost / 3 > 8) { r.why = "too few clicks per second"; return r; }
        findTilts(); r.coarse = m_bounded && !(m_tilts[0].empty() && m_tilts[1].empty());
        State begins = m_sec.start; begins.p1.strain = begins.p1.wait = 0;
        m_layers.emplace_back();
        if (plain(begins)) settle(State(begins), m_sec.startTick); else settle(begins, begins.dual ? 5 : 1, m_sec.startTick);
        m_now.swap(m_next); m_now[0].at = {{begins.p1.y, begins.p1.y}};
        infoOf({}); m_map->startTick = m_sec.startTick; m_map->clickCost = m_sim.clickCost;
        if (most > 0) {
            r.complete = narrow(most); r.forward = took();
            if (r.through) m_loose.clear();
            m_waiting.clear(); m_done.clear(); m_been.clear(); m_table.clear(); m_now.clear(); m_next.clear();
            if (r.through) fly();
            else if (m_goal > 0) { m_layers.resize(m_goal + 1); seal(0); backward(); fly(); }
            r.flight = took();
            return r;
        }
        const float whole = std::max(1.f, std::fabs(m_sec.endX - m_sec.start.p1.x));
        for (int t = 0; !m_now.empty(); ++t) {
            r.width.push_back((int)m_now.size()); r.manners += (long long)m_now.size();
            m_layers.emplace_back(); m_next.clear(); m_known.clear();
            const bool good = (int)m_now.size() <= kMostManners && step(m_sec.startTick + t);
            if ((int)m_now.size() > kMostManners) r.why = "too many manners";
            if (m_bounded && tooMuch()) { r.why = "too much at once"; r.forward = took(); return r; }
            if (m_live) { m_live->states = r.manners; if (m_live->farthest < m_before + t) m_live->farthest = m_before + t; }
            auto& layer = m_layers[t];
            for (auto& m : m_now) {
                if (m.lined) { layer.lineOf.resize(layer.players.size(), -1); layer.lineOf.push_back((int)layer.lined.size()); layer.lined.push_back({m.line, m.state.dual, m.state.p2, kindOf(m.state, m_sec.startTick + t), m.state.p1, m.state.turns}); }
                r.ranges += (long long)m.at.size(); layer.clicks.push_back(m.clicks);
                layer.players.push_back(m.state.p1); layer.turns.push_back(m.state.turns); layer.acts.push_back(actsOf(m.state.acts)); layer.x = m.state.p1.x;
                for (int b = 0; b < 2; ++b) { layer.pieces.insert(layer.pieces.end(), m.pieces[b].begin(), m.pieces[b].end()); layer.first.push_back((uint32_t)layer.pieces.size()); }
            }
            if (!good) { r.forward = took(); return r; }
            if (m_progress && !m_next.empty()) m_progress(std::min(0.9f, 0.9f * std::fabs(m_next[0].state.p1.x - m_sec.start.p1.x) / whole));
            m_now.swap(m_next);
        }
        m_next.clear();
        r.forward = took(); r.complete = true;
        // Surviving for a while after the end is better, but not always there is anything to survive in.
        for (bool more : {true, false}) {
            if (!more && (r.through || m_further <= 0)) break;
            r.further = more && m_further > 0;
            backward();
            r.through = inside(m_layers[0].winsOf(0), m_sec.start.p1.y, m_sec.start.p1).first;
        }
        if (r.through) traps();
        else {
            m_goal = (int)m_layers.size() - 1; while (m_goal > 0 && m_layers[m_goal].keys.empty()) --m_goal;
            if (m_goal > 0) { backward(); fly(); }
            return r;
        }
        r.atlas = m_map; r.start = m_sec.start; r.start.shot = std::make_shared<Map::At>(m_map, 0, 0, m_sec.start.p1.y);
        r.backward = took();
        if (r.through) fly();
        r.flight = took();
        return r;
    }
};

} // namespace

Regions regions(Simulator const& sim, Section const& section, float further, std::atomic<bool> const* cancel, std::function<void(float)> const& progress, int most, SearchLive* live) {
    // Ranges are put together from plays that are alike, not the same, so over thousands of steps a way may come to where the real play is not
    // what was expected. Then the search goes on from the real one: from where that happened, or earlier if there is no way from there.
    std::vector<State> path; std::vector<char> buttons; int back = 0, last = 0, resumed = 0;
    const bool bounded = most < 0; most = std::max(most, 0);
    std::vector<std::string> learned; int anew = 0; long long twins = 0, renamed = 0, puzzling = 0;
    for (;;) {
        Section part = section;
        if (!path.empty()) { part.start = path.back(); part.startTick += (int)buttons.size(); }
        auto r = std::make_unique<Search>(sim, part, further, cancel, progress)->begin(most, bounded, live, (int)buttons.size());
        r.resumed = resumed;
        learned.insert(learned.end(), r.learned.begin(), r.learned.end()); twins += r.twins; renamed += r.renamed; puzzling += r.puzzling;
        r.learned = learned; r.anew = anew; r.twins = twins; r.renamed = renamed; r.puzzling = puzzling;
        if (r.again && !(cancel && *cancel)) { // plays have been taken for the same that are not, so all of it is void
            ++anew; path.clear(); buttons.clear(); back = last = 0; continue;
        }
        if (most && r.through && !r.buttons.empty()) { // flown step by step, so nothing that was assumed matters any more
            r.buttons.insert(r.buttons.begin(), buttons.begin(), buttons.end());
            if (!path.empty()) r.path.insert(r.path.begin(), path.begin(), path.end() - 1);
            return r;
        }
        if (cancel && *cancel) return r;
        if (most && r.through && r.path.size() > 1) {
            if (path.empty()) path.push_back(section.start);
            path.insert(path.end(), r.path.begin() + 1, r.path.end()); buttons.insert(buttons.end(), r.pathButtons.begin(), r.pathButtons.end());
            if ((int)r.path.size() > last + 1) back = 0;                 // it has come further
            const int off = last = std::min(back, (int)buttons.size()); back = std::max(2 * back, 30);
            path.resize(path.size() - off); buttons.resize(buttons.size() - off);
            if (!buttons.empty()) { ++resumed; continue; }
        } else if (!buttons.empty()) {
            const int off = last = std::min(std::max(back, 30), (int)buttons.size()); back = std::max(2 * back, 30);
            path.resize(path.size() - off); buttons.resize(buttons.size() - off);
            ++resumed; if (!buttons.empty()) continue;
            path.clear(); back = last = 0; most = most > 4000 ? 0 : most * 4;
            continue;
        }
        path.clear(); buttons.clear(); back = last = 0;
        if (!(cancel && *cancel) && sim.game->amend()) continue;
        // Surviving for a while after the end is better, but not always there is anything to survive in.
        if (!most || (cancel && *cancel)) return r;
        if (r.through) { most = most > 4000 ? 0 : most * 4; continue; } // the way does not work as it is
        // More together leaves less to keep, up to everything at once.
        if (r.dropped) { most = most > 4000 ? 0 : most * 8; continue; }
        if (!r.complete || further <= 0) return r;
        further = 0;
    }
}

std::string Regions::text() const {
    char part[420];
    std::snprintf(part, sizeof part, "regions: %s%s%s, way of %zu steps with %d taken back (furthest %d of %zu); %lld manners, %lld ranges, %lld pieces, %lld steps of the game, %lld ranges looked up, %lld edges open; forward %.2f s, backward %.2f s, way %.2f s; manners",
        complete ? through ? "gets through" : "no way through" : "stopped", why.empty() ? "" : ": ", why.c_str(), buttons.size(), retries, furthest, width.size(), manners, ranges, pieces, asked, taken, rough, forward, backward, flight);
    std::string out = part;
    const size_t every = std::max<size_t>(1, width.size() / 40);
    if (checked) { std::snprintf(part, sizeof part, "; %lld of %lld looked up are wrong", wrong, checked); out += part + odd + "; manners"; }
    static const char* const kinds[] = {"free", "one height", "first at edges", "with known edges", "partly known edges", "lines"};
    std::string where;
    for (size_t i = 0; i < spent.size(); ++i) if (spent[i].first) { std::snprintf(part, sizeof part, "%s %lld/%lld", kinds[i], spent[i].second, spent[i].first); where += (where.empty() ? " (" : ", ") + std::string(part); }
    if (!where.empty()) out.insert(out.rfind("; manners"), "; steps/ranges" + where + "), one step enough for " + std::to_string(held) + " of " + std::to_string(tried) + "; told by two others " + std::to_string(told) + " with " + std::to_string(toldAsked) + " steps, " + std::to_string(untold) + " not so" + (unseen ? "; died in the open " + std::to_string(unseen) : "") + (turned ? "; turned otherwise in " + std::to_string(turned) + " steps of the way" : ""));
    if (twins) { // what has been taken for the same, tried in the game
        std::string more = "; the open known at more heights " + std::to_string(spread) + " times, not so " + std::to_string(unlike) + " times; plays taken for the same tried again " + std::to_string(twins) + " times, " + std::to_string(puzzling) + " of them otherwise without a reason, " + std::to_string(renamed) + " only named otherwise, begun anew " + std::to_string(anew) + " times";
        for (auto const& n : learned) more += (&n == &learned[0] ? ": " : ", ") + n;
        out.insert(out.rfind("; manners"), more);
    }
    if (broken) out.insert(out.rfind("; manners"), "; the end did not lead back to the start " + std::to_string(broken) + " times, last at step " + std::to_string(brokeAt));
    if (resumed) out.insert(out.rfind("; manners"), "; went on from the real play " + std::to_string(resumed) + " times");
    out.insert(out.rfind("; manners"), "; at most " + std::to_string(table) + " known and " + std::to_string(waited) + " waiting");
    if (sweeps) out.insert(out.rfind("; manners"), "; went back " + std::to_string(sweeps) + " times");
    for (size_t i = 0; i < width.size(); i += every) out += " " + std::to_string(i) + ":" + std::to_string(width[i]);
    return out;
}

} // namespace gdp
