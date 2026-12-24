#include "Gameplay.hpp"
#include <algorithm>
#include <cmath>
#include <tuple>

namespace gdp {

const char* elementName(Element e) {
    static const char* names[] = {"Sync", "Flow", "Readability", "Fairness", "Balance", "Variety", "Fun"};
    return names[(int)e];
}

namespace {

struct Sample { int tick; double value, weight; };

struct Press {
    int tick; double time;
    double hold;                 // s until the release
    double rest;                 // s since the last release
    Mode mode;
    InputTiming const* input;
};

// Mark = weighted mean of the samples; the curve is the same mean over the neighbourhood.
GameplayMark markOf(std::vector<Sample> const& samples, int steps, GameplayOptions const& o) {
    GameplayMark m;
    double sum = 0, weights = 0;
    for (auto const& s : samples) { sum += s.value * s.weight; weights += s.weight; }
    if (weights <= 0) return m;
    m.known = true;
    m.value = 10 * std::clamp(sum / weights, 0.0, 1.0);
    double worst = 1e9;
    float last = (float)m.value;
    for (int t = 0; t <= steps; t += Gameplay::kStride) {
        double total = 0, value = 0, reach = 0;
        for (auto const& s : samples) {
            const double z = (double)(s.tick - t) / kTps / o.width;
            if (std::fabs(z) > 3) continue;
            const double k = std::exp(-0.5 * z * z);
            total += k * s.weight; value += k * s.weight * s.value; reach = std::max(reach, k);
        }
        if (total > 0) last = (float)(10 * std::clamp(value / total, 0.0, 1.0));
        m.curve.push_back(last);
        if (reach > 0.9 && last < worst) { worst = last; m.worstTick = t; }
    }
    return m;
}

bool flying(Mode m) { return m == Mode::Ship || m == Mode::Wave || m == Mode::Swing || m == Mode::Ufo; }

// How well a click at `time` can meet the music when it may move by `free` seconds.
double onBeat(std::vector<double> const& onsets, double time, double early, double late, double spread) {
    auto next = std::lower_bound(onsets.begin(), onsets.end(), time - early);
    double off = 1e9;
    if (next != onsets.end()) off = std::max(0.0, *next - (time + late));
    if (next != onsets.begin()) off = std::min(off, time - early - *std::prev(next));
    return std::exp(-0.5 * off * off / (spread * spread));
}

// Compared with chance: in a dense song every click is near some note, which proves nothing.
std::vector<Sample> syncOf(std::vector<Press> const& presses, std::vector<double> const& onsets, GameplayOptions const& o) {
    std::vector<Sample> out;
    double evidence = 0;
    for (auto const& p : presses) {
        const double early = std::min(o.syncFreedom, (double)p.input->early / kTps), late = std::min(o.syncFreedom, (double)p.input->late / kTps);
        double chance = 0; int count = 0;
        const double from = std::max(onsets.front(), p.time - o.songAround), to = std::min(onsets.back(), p.time + o.songAround);
        for (double t = from; t <= to; t += 0.005, ++count) chance += onBeat(onsets, t, early, late, o.syncSpread);
        if (!count) continue;
        chance /= count;
        const double room = 1 - chance; // what is left to show that a click is on the beat
        if (room < 0.05) continue;
        out.push_back({p.tick, (onBeat(onsets, p.time, early, late, o.syncSpread) - chance) / room, room});
        evidence += room;
    }
    if (evidence < 1.5) out.clear(); // too few clicks to tell sync from luck
    return out;
}

std::vector<Sample> flowOf(std::vector<Press> const& presses, GameplayOptions const& o) {
    std::vector<Sample> out;
    for (size_t i = 0; i < presses.size(); ++i) {
        double bad = 0;
        if (i >= 2) {
            const double a = presses[i].time - presses[i - 1].time, b = presses[i - 1].time - presses[i - 2].time;
            if (a < o.phrase && b < o.phrase) {
                const double change = std::fabs(std::log2(a / b));
                // Twice or half the pace is common in music; four times comes out of nowhere (assumed).
                bad = std::clamp(change - 1, 0.0, 1.0);
                if (!flying(presses[i].mode)) {
                    // Gaps that are not simple fractions of each other do not form a rhythm.
                    double off = 1;
                    for (double r : {1.0, 1.5, 2.0, 3.0}) off = std::min(off, std::fabs(change - std::log2(r)));
                    const double slack = std::min(0.5, (double)(presses[i].input->window() - 1) / 2 / kTps / a);
                    bad = std::max(bad, 0.5 * std::clamp((off - slack) / 0.29, 0.0, 1.0)); // 0.29: as far off as possible
                }
            }
        }
        // Holds in a row without letting go for a moment tire and trip.
        if (i && !flying(presses[i].mode) && presses[i - 1].hold > 0.3 && presses[i].rest < o.rest) bad = std::max(bad, 0.5 * (1 - presses[i].rest / o.rest));
        out.push_back({presses[i].tick, 1 - bad, 1});
    }
    return out;
}

std::vector<Sample> readabilityOf(std::vector<Press> const& presses, Group const& g, Physics const& physics, GameplayOptions const& o) {
    std::vector<Sample> out;
    // Full marks for the view at normal speed.
    auto sight = [&](int speed) { return 330.0 / (physics.xSpeed[speed] * 60); };
    auto enough = [&](double seen) { return std::clamp((seen - o.reaction) / (sight(1) - o.reaction), 0.0, 1.0); };
    int changed = -kTps * 10, scanned = 0;
    for (auto const& p : presses) {
        for (; scanned <= p.tick; ++scanned) if (g.path[scanned].transitions) changed = scanned;
        const double ahead = enough(sight(g.path[p.tick].speed)), settled = enough((double)(p.tick - changed) / kTps);
        out.push_back({p.tick, (ahead + settled) / 2, 1});
    }
    return out;
}

std::vector<Sample> fairnessOf(std::vector<Press> const& presses, Group const& g, SearchResult const& result, Simulator sim,
                               Section const& section, int steps, GameplayOptions const& o) {
    std::vector<Sample> out;
    sim.minPressGap = 0; // a shifted click is a slip, not a way to play
    const int slip = (int)std::lround(o.slip * kTps);
    State now = section.start;
    int at = 0;
    for (size_t i = 0; i < presses.size(); ++i) {
        const int tick = presses[i].tick, start = std::max(at, tick - slip);
        for (; at < start; ++at) sim.step(now, g.path[at + 1].button, section.startTick + at);
        // Move the press and its release together, and see who lives until the next press.
        const int length = (int)std::lround(presses[i].hold * kTps);
        const int next = i + 1 < presses.size() ? presses[i + 1].tick : steps;
        const int end = std::min({next, steps, tick + kTps / 2});
        std::vector<char> lives;
        for (int d = start - tick; d <= slip && tick + d < end; ++d) {
            State s = now;
            for (int t = start; t < end && !s.dead(); ++t) sim.step(s, t < tick ? (t >= tick + d || g.path[t + 1].button) : t >= tick + d && t < tick + d + length, section.startTick + t);
            lives.push_back(!s.dead());
        }
        int first = -1, last = -1, holes = 0;
        for (int k = 0; k < (int)lives.size(); ++k) if (lives[k]) { if (first < 0) first = k; last = k; }
        for (int k = first; k >= 0 && k <= last; ++k) holes += !lives[k];
        const double random = lives.empty() ? 0 : (double)holes / (double)lives.size();
        // Being lost without knowing it: ways of playing that look fine here but cannot reach the end.
        double trap = 0; int count = 0;
        for (int t = std::max(0, tick - 24); t <= tick + 24 && t < (int)result.trap.size(); ++t) { trap += result.trap[t]; ++count; }
        out.push_back({tick, (1 - random) * (1 - (count ? trap / count : 0)), 1});
    }
    return out;
}

// How far the momentary difficulty is from the usual one. Hard spots weigh more: one choke point
// among many easy clicks is what players mean by bad balance.
std::vector<Sample> balanceOf(std::vector<Press> const& presses, Difficulty const& d) {
    std::vector<Sample> out;
    std::vector<double> values;
    for (auto const& p : presses) values.push_back(p.tick < (int)d.curve.size() ? d.curve[p.tick] : 0);
    if (values.size() < 3) return out;
    auto sorted = values;
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
    const double usual = std::max(1e-3, sorted[sorted.size() / 2]);
    for (size_t i = 0; i < values.size(); ++i) {
        const double v = std::max(1e-3, values[i]);
        out.push_back({presses[i].tick, std::min(v, usual) / std::max(v, usual), v});
    }
    return out;
}

std::vector<Sample> varietyOf(std::vector<Press> const& presses, GameplayOptions const& o) {
    std::vector<Sample> out;
    // A pattern: the last two gaps in steps of half an octave, how long the click is held, and the mode.
    using Pattern = std::tuple<int, int, bool, Mode>;
    std::vector<Pattern> seen;
    auto gap = [&](size_t i) { return i ? (int)std::lround(2 * std::log2(std::min(o.phrase, presses[i].time - presses[i - 1].time))) : 99; };
    for (size_t i = 0; i < presses.size(); ++i) {
        const Pattern now{gap(i), i ? gap(i - 1) : 99, presses[i].hold > 0.3, presses[i].mode};
        int before = 0;
        for (size_t j = i; j-- > 0 && presses[i].time - presses[j].time <= o.memory;) before += seen[j] == now;
        seen.push_back(now);
        out.push_back({presses[i].tick, 1.0 / (1 + before), 1});
    }
    return out.size() < 3 ? std::vector<Sample>{} : out;
}

} // namespace

Gameplay judge(Group const& g, SearchResult const& result, Difficulty const& d, Simulator const& sim, Section const& section,
               std::vector<double> const& onsets, GameplayOptions const& o) {
    Gameplay out;
    const int steps = std::min(g.steps, (int)g.path.size() - 1);
    std::vector<Press> presses;
    int released = -kTps * 10;
    for (size_t k = 0; k < g.inputs.size() && g.inputs[k].tick < steps; ++k) {
        auto const& in = g.inputs[k];
        if (!in.press) { released = in.tick; continue; }
        const int until = k + 1 < g.inputs.size() ? g.inputs[k + 1].tick : (int)g.path.size() - 1;
        presses.push_back({in.tick, (double)in.tick / kTps, (double)(until - in.tick) / kTps, (double)(in.tick - released) / kTps, g.path[in.tick].mode, &in});
    }
    if (presses.empty()) return out;

    if (!onsets.empty()) out[Element::Sync] = markOf(syncOf(presses, onsets, o), steps, o);
    out[Element::Flow] = markOf(flowOf(presses, o), steps, o);
    out[Element::Readability] = markOf(readabilityOf(presses, g, sim.physics, o), steps, o);
    out[Element::Fairness] = markOf(fairnessOf(presses, g, result, sim, section, steps, o), steps, o);
    out[Element::Balance] = markOf(balanceOf(presses, d), steps, o);
    out[Element::Variety] = markOf(varietyOf(presses, o), steps, o);

    // Fun: the plain mean of the others and of how much there is to do. Equal weights, because no
    // data exists yet that would tell them apart; tools/fit_fun.py finds them (see README).
    std::vector<float> busy;
    for (int t = 0; t <= steps; t += Gameplay::kStride) {
        const double now = (double)t / kTps;
        const double from = std::max(0.0, now - o.phrase / 2), to = std::min((double)steps / kTps, now + o.phrase / 2);
        const auto clicks = std::count_if(presses.begin(), presses.end(), [&](Press const& p) { return p.time >= from && p.time <= to; });
        busy.push_back((float)std::min(1.0, (double)clicks / (o.pace * std::max(0.5, to - from))));
        out.engaged += busy.back();
    }
    out.engaged /= (double)busy.size();
    auto& fun = out[Element::Fun];
    fun.known = true;
    fun.value = 10 * out.engaged;
    int parts = 1;
    for (int e = 0; e < (int)Element::Fun; ++e) if (out.marks[e].known) { fun.value += out.marks[e].value; ++parts; }
    fun.value /= parts;
    double worst = 1e9;
    for (size_t t = 0; t < busy.size(); ++t) {
        double v = 10 * busy[t];
        for (int e = 0; e < (int)Element::Fun; ++e) if (out.marks[e].known) v += out.marks[e].curve[t];
        fun.curve.push_back((float)(v / parts));
        if (v < worst) { worst = v; fun.worstTick = (int)t * Gameplay::kStride; }
    }
    return out;
}

} // namespace gdp
