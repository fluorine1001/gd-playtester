#include "Gameplay.hpp"
#include <algorithm>
#include <cmath>
#include <tuple>

namespace gdp {

const char* elementName(Element e) {
    static const char* names[] = {"Sync", "Flow", "Control", "Readability", "Fairness", "Balance", "Variety", "Fun"};
    return names[(int)e];
}

namespace {

struct Sample { int tick; double value, weight; };

// The button means something else in each mode. The marks follow that, not a liking for a mode.
// Steering: the icon is held on course, so clicks need not form a rhythm.
bool steers(Mode m) { return m == Mode::Ship || m == Mode::Wave || m == Mode::Swing; }
// Letting go is a move of its own: it ends the climb or the hop.
bool releaseMoves(Mode m) { return m == Mode::Ship || m == Mode::Wave || m == Mode::Robot; }
// Holding does something at all. Otherwise only the moment of the click counts.
bool holdMatters(Mode m) { return releaseMoves(m) || m == Mode::Cube; }

struct Press {
    int tick; double time;
    double hold;                 // s until the release
    double rest;                 // s since the last release
    Mode mode;
    InputTiming const* input;
    InputTiming const* release;  // null if the button stays down
    int climb;                   // blocks up or down until the next press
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


// The state right before every press, from one replay of the play.
std::vector<State> statesBefore(std::vector<Press> const& presses, Group const& g, Simulator const& sim, Section const& section, int lead) {
    std::vector<State> out;
    State now = section.start;
    int at = 0;
    for (auto const& p : presses) {
        for (; at < p.tick - lead; ++at) sim.step(now, g.path[at + 1].button, section.startTick + at);
        out.push_back(now);
    }
    return out;
}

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
    auto add = [&](InputTiming const& in) {
        const double at = (double)in.tick / kTps;
        const double early = std::min(o.syncFreedom, (double)in.early / kTps), late = std::min(o.syncFreedom, (double)in.late / kTps);
        double chance = 0; int count = 0;
        const double from = std::max(onsets.front(), at - o.songAround), to = std::min(onsets.back(), at + o.songAround);
        for (double t = from; t <= to; t += 0.005, ++count) chance += onBeat(onsets, t, early, late, o.syncSpread);
        if (!count) return;
        chance /= count;
        const double room = 1 - chance; // what is left to show that a click is on the beat
        if (room < 0.05) return;
        out.push_back({in.tick, (onBeat(onsets, at, early, late, o.syncSpread) - chance) / room, room});
        evidence += room;
    };
    for (auto const& p : presses) {
        add(*p.input);
        // The wave turns as sharply when the button is let go, so that belongs on a note as well.
        if (p.mode == Mode::Wave && p.release && !p.release->free) add(*p.release);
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
                if (!steers(presses[i].mode)) {
                    // Gaps that are not simple fractions of each other do not form a rhythm.
                    double off = 1;
                    for (double r : {1.0, 1.5, 2.0, 3.0}) off = std::min(off, std::fabs(change - std::log2(r)));
                    const double slack = std::min(0.5, (double)(presses[i].input->window() - 1) / 2 / kTps / a);
                    bad = std::max(bad, 0.5 * std::clamp((off - slack) / 0.29, 0.0, 1.0)); // 0.29: as far off as possible
                }
            }
        }
        // Clicks that only work when let go at once. Tapping is how a ship is kept level, so not there.
        if (auto const* up = presses[i].release; up && !up->free && holdMatters(presses[i].mode) && presses[i].mode != Mode::Ship) {
            const double longest = presses[i].hold + (double)up->late / kTps;
            bad = std::max(bad, std::clamp(1 - longest / o.tap, 0.0, 1.0));
        }
        // Holds in a row without letting go for a moment tire and trip.
        if (i && holdMatters(presses[i].mode) && !steers(presses[i].mode) && presses[i - 1].hold > 0.3 && presses[i].rest < o.rest) bad = std::max(bad, 0.5 * (1 - presses[i].rest / o.rest));
        out.push_back({presses[i].tick, 1 - bad, 1});
    }
    return out;
}

// Whether the player steers, or only watches what earlier clicks have led to. Measured on the play
// itself and never by game mode: the same mode can be good or bad here.
std::vector<Sample> controlOf(std::vector<Press> const& presses, Group const& g, Simulator sim, Section const& section, int steps, GameplayOptions const& o) {
    std::vector<Sample> out;
    sim.minPressGap = 0;
    const int slip = (int)std::lround(o.slip * kTps);
    const auto before = statesBefore(presses, g, sim, section, 0);
    for (size_t i = 0; i < presses.size(); ++i) {
        const int tick = presses[i].tick, next = i + 1 < presses.size() ? presses[i + 1].tick : steps;
        const double room = std::min(1.0, (double)(next - tick) / kTps);

        // Response: how long the player keeps going the old way after the click. That is fine in a
        // wide arc, but not when the next click is due before this one shows.
        State with = before[i], without = before[i];
        double late = 0; int push[2] = {0, 0};
        for (int t = tick; t < std::min(next, tick + kTps); ++t) {
            sim.step(with, g.path[t + 1].button, section.startTick + t);
            sim.step(without, false, section.startTick + t);
            late = (double)(t + 1 - tick) / kTps;
            if (with.dead() || without.dead()) break;
            auto turned = [&](Player const& a, Player const& b, int& way) {
                if (!way && std::fabs(a.y - b.y) > 0.01) way = a.y > b.y ? 1 : -1;
                return (way && a.vy * way >= 0) || a.grounded || a.dashing;
            };
            // One of two icons that answers is enough to feel the click.
            if (turned(with.p1, without.p1, push[0]) || (with.dual && without.dual && turned(with.p2, without.p2, push[1]))) break;
        }
        double value = 1 - std::clamp((late - o.prompt) / std::max(0.05, room), 0.0, 1.0);

        // Reach: the space around the path is a promise. If the icon cannot be placed finely enough to
        // use it, the timing is much stricter than the gap looks. Compared with a 45 degree path.
        if (!presses[i].input->free) {
            State s = before[i];
            double least = 1e9, across = 1;
            for (int t = tick; t < std::min(steps, tick + kTps / 2) && !s.dead(); ++t) {
                sim.step(s, g.path[t + 1].button, section.startTick + t);
                Player const& p = s.p1;
                double up = 1e9, down = 1e9;
                sim.world->nearby(p.x, p.half(), section.startTick + t, s.acts, p.sideways, [&](Object const& b) {
                    if (b.kind != Kind::Solid && b.kind != Kind::Hazard && b.kind != Kind::AnimatedHazard) return;
                    if (std::fabs(b.x - p.x) > p.half() + b.w / 2) return;
                    if (b.y > p.y) up = std::min(up, (double)(b.y - b.h / 2 - p.y - p.half())); else down = std::min(down, (double)(p.y - p.half() - b.y - b.h / 2));
                });
                if (up + down < least) { least = up + down; across = sim.physics.xSpeed[p.speed] * 60; }
            }
            if (least < 150) value *= std::clamp((double)presses[i].input->window() / kTps / (0.5 * std::max(least, 1.0) / across), 0.0, 1.0);
        }

        // Debts: a slip that goes unpunished now, but kills later whatever the player does with
        // the next click. (A slip that kills at once is difficulty, not a loss of control.)
        if (i + 1 < presses.size()) {
            int owed = 0, tried = 0;
            const int end = std::min({steps, next + kTps / 2, i + 2 < presses.size() ? presses[i + 2].tick : steps});
            for (int d : {-slip, slip}) {
                const int hold = (int)std::lround(presses[i].hold * kTps), start = tick + std::min(d, 0);
                if (start < 0 || tick + d >= next) continue;
                State s = section.start;
                if (d < 0) { // go back a little: replay from the previous press
                    int at = i ? presses[i - 1].tick : 0;
                    if (at > start) continue;
                    if (i) s = before[i - 1];
                    for (; at < start; ++at) sim.step(s, g.path[at + 1].button, section.startTick + at);
                } else s = before[i];
                const int decide = std::max(tick + d + 1, next - slip * 2);
                for (int t = start; t < decide && !s.dead(); ++t) sim.step(s, t >= tick + d && t < tick + d + hold, section.startTick + t);
                if (s.dead()) continue;
                ++tried;
                bool saved = false;
                const int nextHold = (int)std::lround(presses[i + 1].hold * kTps);
                for (int e = -slip * 2; e <= slip * 2 && !saved; e += 3) for (double h : {1.0, 0.6, 1.5}) {
                    State r = s;
                    const int again = std::max(decide, next + e);
                    for (int t = decide; t < end && !r.dead(); ++t)
                        sim.step(r, t < again ? t < tick + d + hold && t < again - 1 : t < again + (int)(nextHold * h), section.startTick + t);
                    if (!r.dead()) { saved = true; break; }
                }
                owed += !saved;
            }
            if (tried) value *= 1 - (double)owed / tried;
        }
        out.push_back({tick, value, 1});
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
        for (; scanned <= p.tick; ++scanned) {
            // After a teleport (portal, orb or spider) the player has to be found again first.
            auto const& now = g.path[scanned]; auto const& was = g.path[scanned ? scanned - 1 : 0];
            const bool leapt = std::hypot(now.x - was.x, now.y - was.y) > o.leap || (now.dual && was.dual && std::hypot(now.x2 - was.x2, now.y2 - was.y2) > o.leap);
            if (g.path[scanned].transitions || leapt) changed = scanned;
        }
        const double ahead = enough(sight(g.path[p.tick].speed)), settled = enough((double)(p.tick - changed) / kTps);
        // Two icons are one thing to watch as long as they mirror each other or move side by side.
        double split = 1;
        if (g.path[p.tick].dual) {
            float sum[2] = {1e9f, -1e9f}, gap[2] = {1e9f, -1e9f};
            for (int t = std::max(0, p.tick - kTps / 2); t <= p.tick + kTps / 2 && t < (int)g.path.size(); ++t) if (g.path[t].dual) {
                const float a = g.path[t].y + g.path[t].y2, b = g.path[t].y - g.path[t].y2;
                sum[0] = std::min(sum[0], a); sum[1] = std::max(sum[1], a); gap[0] = std::min(gap[0], b); gap[1] = std::max(gap[1], b);
            }
            if (std::min(sum[1] - sum[0], gap[1] - gap[0]) > 30) split = 1 / o.twoIcons;
        }
        out.push_back({p.tick, (ahead + settled) / 2 * split, 1});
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
    // A pattern: the last two gaps in steps of half an octave, how long the click is held
    // (in octaves where the length steers, not at all where it does nothing), the mode, and where the last two clicks led. Without that, flat and climbing parts would look the same.
    using Pattern = std::tuple<int, int, int, Mode, int, int>;
    std::vector<Pattern> seen;
    auto gap = [&](size_t i) { return i ? (int)std::lround(2 * std::log2(std::min(o.phrase, presses[i].time - presses[i - 1].time))) : 99; };
    auto held = [&](Press const& p) {
        if (releaseMoves(p.mode)) return (int)std::lround(std::log2(std::max(1.0 / kTps, p.hold)));
        return holdMatters(p.mode) && p.hold > 0.3 ? 1 : 0;
    };
    for (size_t i = 0; i < presses.size(); ++i) {
        const Pattern now{gap(i), i ? gap(i - 1) : 99, held(presses[i]), presses[i].mode, presses[i].climb, i ? presses[i - 1].climb : 99};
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
        presses.push_back({in.tick, (double)in.tick / kTps, (double)(until - in.tick) / kTps, (double)(in.tick - released) / kTps, g.path[in.tick].mode, &in, k + 1 < g.inputs.size() ? &g.inputs[k + 1] : nullptr, 0});
    }
    for (size_t i = 0; i < presses.size(); ++i) {
        const int next = i + 1 < presses.size() ? presses[i + 1].tick : steps;
        auto const& a = g.path[presses[i].tick]; auto const& b = g.path[next];
        presses[i].climb = (int)std::lround((b.y - a.y) / 30) + (a.dual && b.dual ? 100 * (int)std::lround((b.y2 - a.y2) / 30) : 0);
    }
    if (presses.empty()) return out;

    if (!onsets.empty()) out[Element::Sync] = markOf(syncOf(presses, onsets, o), steps, o);
    out[Element::Flow] = markOf(flowOf(presses, o), steps, o);
    out[Element::Control] = markOf(controlOf(presses, g, sim, section, steps, o), steps, o);
    out[Element::Readability] = markOf(readabilityOf(presses, g, sim.physics, o), steps, o);
    out[Element::Fairness] = markOf(fairnessOf(presses, g, result, sim, section, steps, o), steps, o);
    out[Element::Balance] = markOf(balanceOf(presses, d), steps, o);
    out[Element::Variety] = markOf(varietyOf(presses, o), steps, o);

    // Fun: the plain mean of the others and of how much there is to do. Equal weights, because no
    // data exists yet that would tell them apart (see README).
    std::vector<float> busy;
    for (int t = 0; t <= steps; t += Gameplay::kStride) {
        const double now = (double)t / kTps;
        const double from = std::max(0.0, now - o.phrase / 2), to = std::min((double)steps / kTps, now + o.phrase / 2);
        int moves = 0;
        for (auto const& p : presses) {
            moves += p.time >= from && p.time <= to;
            const double up = p.time + p.hold;
            if (p.release && !p.release->free && releaseMoves(p.mode)) moves += up >= from && up <= to;
        }
        busy.push_back((float)std::min(1.0, (double)moves / (o.pace * std::max(0.5, to - from))));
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
