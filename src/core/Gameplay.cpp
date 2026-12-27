#include "Gameplay.hpp"
#include "Game.hpp"
#include <algorithm>
#include <bit>
#include <cmath>

namespace gdp {

const char* reasonText(Reason r) {
    static const char* texts[] = {"", "it is harder", "it is easy to miss", "its clicks are off the beat", "it leaves out an orb, pad or portal", "it runs close to spikes", "it leaves the structures", "it takes more clicks"};
    return texts[(int)r];
}

const char* elementName(Element e) {
    static const char* names[] = {"Sync", "Flow", "Control", "Readability", "Fairness", "Balance", "Variety", "Fun"};
    return names[(int)e];
}

namespace {

// README.md explains the formulas under the same names. Nothing here depends
// on the name of a game mode: what the button does in a mode comes out of the simulation.

struct Sample { int tick; double value, weight; };

struct Press {
    int tick; double time;
    double hold;                 // s until the release
    double rest;                 // s since the last release
    Mode mode;
    InputTiming const* input;
    InputTiming const* release;  // null if the button stays down
    InputTiming const* before;   // the last release, null at the start
    double climb, climb2;        // blocks each icon moves until the next press
    double effect, releaseEffect; // 0-1, how much the timing of the press and of the release moves the icon
    double seen, releaseSeen;    // s for which what the timing depends on has been visible
};

double square(double x) { return x * x; }
double below(double z) { return 0.5 * std::erfc(-z / std::sqrt(2.0)); }            // normal distribution
double grown(double x) { return x > 0 ? -std::expm1(-x * x) : 0; }                 // 0 at 0, 0.63 at 1, then 1
double seconds(int ticks) { return (double)ticks / kTps; }
double window(InputTiming const& in) { return in.free ? std::max(1.0, seconds(in.window())) : seconds(in.window()); }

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


// The play itself, flown once: the state before every step, and the last one.
std::vector<State> flown(Group const& g, Simulator const& sim, Section const& section, int steps) {
    std::vector<State> out; out.reserve(steps + 1);
    State now = section.start;
    for (int t = 0; ; ++t) {
        out.push_back(now);
        if (t == steps) return out;
        sim.step(now, g.path[t + 1].button, section.startTick + t);
    }
}
std::vector<State> statesBefore(std::vector<int> const& ticks, std::vector<State> const& all) {
    std::vector<State> out;
    for (int tick : ticks) out.push_back(all[tick]);
    return out;
}

// What a value depends on: how things stand at step `at`, and the play from `from` to `to`.
struct Key {
    uint64_t h = 0;
    Key& add(uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); h = (h ^ h >> 32) * 0xff51afd7ed558ccdull; h ^= h >> 29; return *this; }
};
Key keyOf(char what, State const& s, Group const& g, Section const& section, int at, int from, int to) {
    Key k; k.add((uint64_t)what << 32 | (uint32_t)at);
    if (s.shot) k.add(s.shot->alike()).add(s.shot->course(section.startTick + at));
    to = std::min(to, (int)g.path.size()); k.add((uint64_t)(uint32_t)to);
    for (int t = std::max(from, 0); t < to; ++t) {
        auto const& p = g.path[t]; auto two = [](float a, float b) { return (uint64_t)std::bit_cast<uint32_t>(a) << 32 | std::bit_cast<uint32_t>(b); };
        k.add(two(p.x, p.y)).add(p.button);
        if (p.dual) k.add(two(p.x2, p.y2));
    }
    return k;
}
// Most plays of a long level are the same for most of the way: what has been worked out for one holds for the others there.
template <class F> std::vector<double> remembered(JudgeMemory* memory, Key const& key, F&& work) {
    if (!memory) return work();
    {
        std::lock_guard lock(memory->mutex);
        if (auto it = memory->values.find(key.h); it != memory->values.end()) { ++memory->used; return it->second; }
    }
    auto v = work();
    std::lock_guard lock(memory->mutex);
    return memory->values.try_emplace(key.h, std::move(v)).first->second;
}

double apart(State const& a, State const& b) {
    const double first = std::fabs(a.p1.y - b.p1.y);
    return a.dual && b.dual ? std::max(first, (double)std::fabs(a.p2.y - b.p2.y)) : first;
}

// How off the icon ends up from its path when the input at `tick` comes `delay` steps late. A tap that
// would vanish that way is kept one step long.
double shifted(State s, Group const& g, Simulator const& sim, Section const& section, int tick, int delay, int end) {
    State late = s;
    double off = 0;
    const bool was = !g.path[tick + 1].button;
    for (int t = tick; t < end && !s.dead() && !late.dead(); ++t) {
        sim.step(s, g.path[t + 1].button, section.startTick + t);
        sim.step(late, t < tick + delay ? was : t == tick + delay ? !was : g.path[t + 1].button, section.startTick + t);
        off = std::max(off, apart(s, late));
    }
    return late.dead() && !s.dead() ? 1e9 : off; // off the path for good
}

// How well a click at `time` can meet the music when it may move by `free` seconds.
double onBeat(std::vector<double> const& onsets, double time, double early, double late, double spread) {
    auto next = std::lower_bound(onsets.begin(), onsets.end(), time - early);
    double off = 1e9;
    if (next != onsets.end()) off = std::max(0.0, *next - (time + late));
    if (next != onsets.begin()) off = std::min(off, time - early - *std::prev(next));
    return std::exp(-0.5 * off * off / (spread * spread));
}

// Cohen's kappa: agreement with the notes beyond what random clicks would get.
std::vector<Sample> syncOf(std::vector<Press> const& presses, std::vector<double> const& onsets, GameplayOptions const& o, std::vector<Gameplay::Pull>& pulls) {
    std::vector<Sample> out;
    double evidence = 0, last = -10;
    auto add = [&](InputTiming const& in, double effect) {
        const double at = seconds(in.tick);
        const double early = std::min(o.syncFreedom, seconds(in.early)), late = std::min(o.syncFreedom, seconds(in.late));
        double chance = 0; int count = 0;
        const double from = std::max(onsets.front(), at - o.songAround), to = std::min(onsets.back(), at + o.songAround);
        for (double t = from; t <= to; t += 0.005, ++count) chance += onBeat(onsets, t, early, late, o.syncSpread);
        if (!count) return;
        const double room = std::max(1e-6, 1 - chance / count), fit = onBeat(onsets, at, early, late, o.syncSpread);
        // Clicks led by the music fall on a note 1 / chance times as often as others.
        const double own = -std::expm1((last - at) / o.single);
        last = at;
        pulls.push_back({in.tick, Reason::OffBeat, effect * own * std::log(1 - o.led + o.led * fit / std::max(chance / count, 0.01))});
        out.push_back({in.tick, 1 - (1 - fit) / room, effect * room});
        evidence += effect * room;
    };
    for (auto const& p : presses) {
        add(*p.input, p.effect);
        // Letting go is a move where it changes the path, but only a clean turn sounds like a beat.
        if (p.release && !p.release->free) add(*p.release, p.releaseEffect * std::exp(-window(*p.release) / o.syncFreedom));
    }
    if (evidence < 1.5) out.clear(); // too few clicks to tell sync from luck
    return out;
}

// Rhythm * chance to let go in time * chance to be ready for the next press.
std::vector<Sample> flowOf(std::vector<Press> const& presses, GameplayOptions const& o) {
    static constexpr int kRatios[][2] = {{1, 1}, {2, 1}, {1, 2}, {3, 1}, {1, 3}, {3, 2}, {2, 3}, {4, 1}, {1, 4}, {4, 3}, {3, 4}};
    std::vector<Sample> out;
    for (size_t i = 0; i < presses.size(); ++i) {
        auto const& p = presses[i];
        double rhythm = 1;
        if (i >= 2) {
            const double a = p.time - presses[i - 1].time, b = presses[i - 1].time - presses[i - 2].time;
            // The gap as a player may play it: a wide window lets them bend it into the rhythm.
            const double bend = window(*p.input) / std::sqrt(12.0) / a / std::log(2.0);
            const double spread = std::hypot(o.rhythmSpread, bend);
            double fits = 0;
            for (auto const& r : kRatios) {
                const double off = std::log2(a / b) - std::log2((double)r[0] / r[1]);
                fits = std::max(fits, std::pow(r[0] * r[1], -o.ratioCost) * std::exp(-0.5 * square(off / spread)));
            }
            const double together = std::exp(-0.5 * (square(a / o.phrase) + square(b / o.phrase)));
            // Where the length of the hold draws the path, the gaps between presses are not the rhythm.
            const double beats = 1 - 0.5 * (p.releaseEffect + presses[i - 1].releaseEffect);
            rhythm = 1 - beats * together * (1 - fits);
        }
        double letGo = 1, ready = 1;
        if (p.release && !p.release->free) letGo = 1 - p.releaseEffect * below((o.tap - p.hold - seconds(p.release->late)) / o.tapSpread);
        if (p.before && !p.before->free) {
            const double longest = p.rest + seconds(p.before->early) + seconds(p.input->late);
            ready = below((longest - o.rest) / o.restSpread);
        }
        out.push_back({p.tick, rhythm * letGo * ready, 1});
    }
    return out;
}

// (1 - blind) * (1 - broken promise) * (1 - debt)
std::vector<Sample> controlOf(std::vector<Press> const& presses, std::vector<State> const& way, Group const& g, Simulator sim, Section const& section, int steps, GameplayOptions const& o, JudgeMemory* memory) {
    std::vector<Sample> out;
    sim.clickCost = 0;
    std::vector<int> ticks;
    for (auto const& p : presses) ticks.push_back(p.tick);
    const auto before = statesBefore(ticks, way);
    const int slip = std::max(1, (int)std::lround(o.slip * kTps));
    struct Answer { double late, up, error, room, across; };
    std::vector<Answer> answers;
    for (size_t i = 0; i < presses.size(); ++i) {
        const int tick = presses[i].tick, next = i + 1 < presses.size() ? presses[i + 1].tick : steps;
        const auto known = remembered(memory, keyOf('a', before[i], g, section, tick, tick, tick + kTps + 1).add(std::min(next, tick + 2 * kTps)).add(steps - tick < 2 * kTps ? steps : 0), [&] {
        // Compare with not clicking: which way the click pushes, and when the icon really goes there.
        State with = before[i], without = before[i];
        Answer a{0, 0, 0, 1e9, 1};
        int push[2] = {0, 0};
        for (int t = tick; t < std::min(steps, tick + kTps); ++t) {
            sim.step(with, g.path[t + 1].button, section.startTick + t);
            sim.step(without, t >= next && g.path[t + 1].button, section.startTick + t);
            a.late = seconds(t + 1 - tick);
            if (with.dead() || without.dead()) break;
            auto turned = [&](Player const& x, Player const& y, int& way) {
                if (!way && std::fabs(x.y - y.y) > 0.01) way = x.y > y.y ? 1 : -1;
                return (way && x.vy * way >= 0) || x.grounded || x.dashing;
            };
            // One of two icons that answers is enough to feel the click.
            const bool first = turned(with.p1, without.p1, push[0]);
            if (first || (with.dual && without.dual && turned(with.p2, without.p2, push[1]))) break;
        }
        a.up = push[0] ? push[0] > 0 : with.p1.flipped ? 0 : 1;
        a.error = shifted(before[i], g, sim, section, tick, std::clamp(next - tick - 2, 1, slip), std::min(next, tick + kTps));
        // The free space around the path in the next half second.
        State s = before[i];
        for (int t = tick; t < std::min(steps, tick + kTps / 2) && !s.dead(); ++t) {
            sim.step(s, g.path[t + 1].button, section.startTick + t);
            Player const& p = s.p1;
            double up = 1e9, down = 1e9;
            sim.world->nearby(p.x, p.half(), section.startTick + t, s.acts, p.sideways, [&](Object const& b) {
                if (b.kind != Kind::Solid && b.kind != Kind::Hazard && b.kind != Kind::AnimatedHazard) return;
                if (std::fabs(b.x - p.x) > p.half() + b.w / 2) return;
                if (b.y > p.y) up = std::min(up, (double)(b.y - b.h / 2 - p.y - p.half())); else down = std::min(down, (double)(p.y - p.half() - b.y - b.h / 2));
            });
            if (up + down < a.room) { a.room = std::max(1.0, up + down); a.across = sim.physics.xSpeed[p.speed] * 60; }
        }
        return std::vector<double>{a.late, a.up, a.error, a.room, a.across};
        });
        answers.push_back({known[0], known[1], known[2], known[3], known[4]});
    }
    for (size_t i = 0; i < presses.size(); ++i) {
        const int tick = presses[i].tick, next = i + 1 < presses.size() ? presses[i + 1].tick : steps;
        auto const& a = answers[i];

        // Blind: the next click is due before the result of this one has been seen, although it is
        // needed. It is needed when an error grows towards the walls, or when the same button pushes
        // up at one time and down at another, so that the hand has to know which is next.
        double ups = 0, all = 0;
        for (size_t j = 0; j < presses.size(); ++j) {
            const double w = std::exp(-0.5 * square((presses[j].time - presses[i].time) / o.phrase));
            ups += w * answers[j].up; all += w;
        }
        const double share = std::clamp(ups / all, 1e-9, 1 - 1e-9);
        const double meanings = -(share * std::log2(share) + (1 - share) * std::log2(1 - share)); // bits
        const double drift = grown(a.error / (a.room / 2));
        const double unseen = i + 1 < presses.size() ? below((o.reaction - (seconds(next - tick) - a.late)) / o.reactionSpread) : 0;
        const double blind = unseen * (1 - (1 - meanings) * (1 - drift));

        // Promise: the timing that the gap suggests for a 45 degree path, against the real one.
        const double promised = a.room / a.across;
        const double broken = std::exp(-square(a.room / o.promise)) * (1 - grown(window(*presses[i].input) / (o.kept * promised)));

        // Debt: chance that a slip which goes unpunished now kills later, whatever the next click does.
        const int after = i + 2 < presses.size() ? presses[i + 2].tick : steps;
        const auto lost = remembered(memory, keyOf('d', before[i], g, section, tick, i ? std::max(presses[i - 1].tick, tick - 2 * slip - 2) : 0, next + kTps / 2 + 1).add(next).add(std::min(after, next + kTps)).add(i ? presses[i - 1].tick : -1)
            .add((uint64_t)std::lround(presses[i].hold * kTps) << 32 | (uint64_t)(i + 1 < presses.size() ? std::lround(presses[i + 1].hold * kTps) : -1)), [&] {
        double owed = 0, alive = 0;
        if (i + 1 < presses.size()) {
            const int end = std::min({steps, next + kTps / 2, i + 2 < presses.size() ? presses[i + 2].tick : steps});
            const int hold = (int)std::lround(presses[i].hold * kTps), nextHold = (int)std::lround(presses[i + 1].hold * kTps);
            for (double z : {-1.5, -0.5, 0.5, 1.5}) {
                const int d = (int)std::lround(z * slip), start = tick + std::min(d, 0);
                const double weight = std::exp(-0.5 * z * z);
                if (start < 0 || tick + d >= next) continue;
                if (d < 0 && i && presses[i - 1].tick > start) continue;
                State s = way[start];
                const int decide = std::max(tick + d + 1, next - slip * 3);
                for (int t = start; t < decide && !s.dead(); ++t) sim.step(s, t >= tick + d && t < tick + d + hold, section.startTick + t);
                if (s.dead()) continue;
                alive += weight;
                bool saved = false;
                for (int e = -slip * 3; e <= slip * 3 && !saved; e += 3) for (double h : {1.0, 0.6, 1.5}) {
                    State r = s;
                    const int again = std::max(decide, next + e);
                    for (int t = decide; t < end && !r.dead(); ++t)
                        sim.step(r, t < again ? t < tick + d + hold && t < again - 1 : t < again + (int)(nextHold * h), section.startTick + t);
                    if (!r.dead()) { saved = true; break; }
                }
                owed += weight * !saved;
            }
        }
        return std::vector<double>{alive > 0 ? owed / alive : 0};
        });
        const double debt = lost[0];
        out.push_back({tick, (1 - blind) * (1 - broken) * (1 - debt), 1});
    }
    return out;
}

// Chance to have taken in the view ahead * to have found the icon again after a change, shared
// between two icons as far as they move on their own.
// The object that ended a play and the point of it that was met.
Target metBy(State const& dead, int tick, Section const& section, Simulator const& sim, Sight const& sight) {
    Player const& p = dead.p1.dead ? dead.p1 : dead.p2;
    Target met; float least = 1e9f;
    sim.world->nearby(p.x, 40, section.startTick + tick, dead.acts, p.sideways, [&](Object const& b) {
        const bool area = b.kind == Kind::Forbidden; // drawn by the user, nothing that could be seen in the level
        const bool hazard = area || b.kind == Kind::Hazard || b.kind == Kind::AnimatedHazard || (b.kind == Kind::Slope && b.slopeHazard);
        if (!hazard && b.kind != Kind::Solid && b.kind != Kind::Breakable && b.kind != Kind::Slope) return;
        // Hazards kill at a touch, solids once the middle of the icon is inside.
        const float half = hazard ? p.half() : 4.5f, w = b.radius > 0 ? b.radius : area && b.oriented ? (b.w * std::fabs(std::cos(b.angle)) + b.h * std::fabs(std::sin(b.angle))) / 2 : b.w / 2, h = b.radius > 0 ? b.radius : area && b.oriented ? (b.w * std::fabs(std::sin(b.angle)) + b.h * std::fabs(std::cos(b.angle))) / 2 : b.h / 2;
        const float gap = std::hypot(std::max(0.f, std::fabs(b.x - p.x) - w - half), std::max(0.f, std::fabs(b.y - p.y) - h - half))
                        + 0.001f * std::hypot(b.x - p.x, b.y - p.y);
        if (gap >= least) return;
        least = gap;
        const float x = std::clamp(p.x, b.x - w, b.x + w), y = std::clamp(p.y, b.y - h, b.y + h);
        met = {area ? -1 : sight.indexOf(b.uid), p.sideways ? y : x, p.sideways ? x : y, tick};
    });
    return met;
}

// For how long the player has seen what input `k` depends on, at the last moment at which it can still
// be made: where the icon is then, the orb it uses, and the obstacles that punish it when it comes too
// early or too late. The one seen shortest decides. What a later input could still avoid does not count,
// as far as that input does anything (`effects`).
double sightOf(size_t k, std::vector<InputTiming const*> const& inputs, std::vector<double> const& effects, State const& before, State const& earlier,
               int earlyTick, Group const& g, Simulator const& sim, Section const& section, Sight const& sight, int steps, GameplayOptions const& o) {
    auto const& in = *inputs[k];
    const int next = k + 1 < inputs.size() ? inputs[k + 1]->tick : steps, last = std::min(in.tick + in.late, steps);
    double least = sight.seen({-1, g.path[last].x, g.path[last].y, last}, last, before.acts);
    auto needs = [&](Target const& t, Activations const& acts, double weight) {
        if (t.object >= 0) least = std::min(least, sight.seen(t, std::min(last, t.tick), acts) / std::max(weight, 1e-3));
    };
    // Plays on with the input moved to `at`.
    auto fate = [&](State s, int from, int at) {
        double weight = 1; size_t later = k + 1; int moves = 0;
        for (int t = from; t < std::min(steps, at + (int)(o.fate * kTps)); ++t) {
            for (; later < inputs.size() && inputs[later]->tick <= t; ++later) weight *= 1 - effects[later];
            const bool button = t < at ? !in.press : t < in.tick ? in.press : g.path[t + 1].button;
            StepInfo info; sim.step(s, button, section.startTick + t, &info);
            if (s.dead()) { needs(metBy(s, t + 1, section, sim, sight), s.acts, weight); return; }
            for (int e = 0; e < info.count; ++e) if (info.events[e].kind == EventKind::Jump || info.events[e].kind == EventKind::Flip || info.events[e].kind == EventKind::SpiderJump) ++moves;
            if (moves > (in.press ? 1 : 0)) return; // the button did something else: another decision
        }
    };
    if (!in.free) {
        if (last + 1 < next) fate(before, in.tick, last + 1);
        if (earlyTick >= 0) fate(earlier, earlyTick, earlyTick);
    }
    State s = before;
    for (int t = in.tick; in.press && t < std::min(next, in.tick + kTps / 10); ++t) {
        StepInfo info; sim.step(s, g.path[t + 1].button, section.startTick + t, &info);
        for (int e = 0; e < info.count; ++e) if (info.events[e].kind == EventKind::Orb) {
            const int orb = sight.indexOf(info.events[e].id);
            if (orb < 0) return least;
            Object at = sim.world->objects[orb];
            sim.world->place(orb, section.startTick + t, s.acts, at);
            needs({orb, at.x, at.y, t}, s.acts, 1);
            return least;
        }
    }
    return least;
}

std::vector<Sample> readabilityOf(std::vector<Press> const& presses, Group const& g, GameplayOptions const& o) {
    std::vector<Sample> out;
    auto taken = [&](double s) { return grown(s / o.look); };
    for (auto const& p : presses) {
        // A release counts as far as its timing does anything.
        const double ahead = taken(p.seen) * (1 - p.releaseEffect * (1 - taken(p.releaseSeen)));
        double settled = 1;
        for (int t = std::max(1, p.tick - (int)(4 * o.look * kTps)); t <= p.tick; ++t) {
            auto const& now = g.path[t]; auto const& was = g.path[t - 1];
            double leap = std::hypot(now.x - was.x, now.y - was.y);
            if (now.dual && was.dual) leap = std::max(leap, (double)std::hypot(now.x2 - was.x2, now.y2 - was.y2));
            const double lost = now.transitions ? 1 : grown(square(leap / o.leap));
            settled = std::min(settled, 1 - lost * (1 - taken(seconds(p.tick - t))));
        }
        double split = 1;
        if (g.path[p.tick].dual) {
            // What is left of the second icon's movement when it is taken for a mirror image or a copy.
            double n = 0, sum[2] = {0, 0}, squares[2] = {0, 0};
            for (int t = std::max(0, p.tick - kTps / 2); t <= p.tick + kTps / 2 && t < (int)g.path.size(); ++t) if (g.path[t].dual) {
                const double v[2] = {(double)g.path[t].y + g.path[t].y2, (double)g.path[t].y - g.path[t].y2};
                for (int k = 0; k < 2; ++k) { sum[k] += v[k]; squares[k] += v[k] * v[k]; }
                ++n;
            }
            double left = 1e9;
            for (int k = 0; k < 2; ++k) left = std::min(left, std::sqrt(std::max(0.0, squares[k] / n - square(sum[k] / n))));
            split = 1 / (1 + (o.twoIcons - 1) * grown(left / o.ownWay));
        }
        out.push_back({p.tick, ahead * settled * split, 1});
    }
    return out;
}

// (1 - chance that a slip dies although a bigger one lives) * (1 - share of ways already lost)
std::vector<Sample> fairnessOf(std::vector<Press> const& presses, std::vector<State> const& all, Group const& g, SearchResult const& result, Simulator sim,
                               Section const& section, int steps, GameplayOptions const& o, JudgeMemory* memory) {
    std::vector<Sample> out;
    sim.clickCost = 0; // a shifted click is a slip, not a way to play
    const int slip = (int)std::lround(2.5 * o.slip * kTps);
    int at = 0;
    for (size_t i = 0; i < presses.size(); ++i) {
        const int tick = presses[i].tick, start = std::max(at, tick - slip);
        State const& now = all[at = start];
        // Move the press and its release together, and see who lives until the next press.
        const int length = (int)std::lround(presses[i].hold * kTps);
        const int next = i + 1 < presses.size() ? presses[i + 1].tick : steps;
        const int end = std::min({next, steps, tick + kTps / 2});
        const auto unfair = remembered(memory, keyOf('f', now, g, section, start, start, tick + 1).add(tick).add(end).add(length), [&] {
        std::vector<char> lives; std::vector<double> chance;
        for (int d = start - tick; d <= slip && tick + d < end; ++d) {
            State s = now;
            for (int t = start; t < end && !s.dead(); ++t) sim.step(s, t < tick ? (t >= tick + d || g.path[t + 1].button) : t >= tick + d && t < tick + d + length, section.startTick + t);
            lives.push_back(!s.dead());
            chance.push_back(std::exp(-0.5 * square(seconds(d) / o.slip)));
        }
        int first = -1, last = -1;
        for (int k = 0; k < (int)lives.size(); ++k) if (lives[k]) { if (first < 0) first = k; last = k; }
        double odd = 0, all = 0;
        for (int k = 0; k < (int)lives.size(); ++k) { all += chance[k]; if (!lives[k] && k > first && k < last) odd += chance[k]; }
        return std::vector<double>{all > 0 ? odd / all : 0};
        });
        // Being lost without knowing it: ways of playing that look fine here but cannot reach the end.
        double trap = 0; int count = 0;
        for (int t = std::max(0, tick - 24); t <= tick + 24 && t < (int)result.trap.size(); ++t) { trap += result.trap[t]; ++count; }
        out.push_back({tick, (1 - unfair[0]) * (1 - (count ? trap / count : 0)), 1});
    }
    return out;
}

// exp(-|ln(difficulty / usual difficulty)|). Hard spots weigh more: one choke point among many easy
// clicks is what players mean by bad balance.
std::vector<Sample> balanceOf(std::vector<Press> const& presses, Difficulty const& d) {
    std::vector<Sample> out;
    std::vector<double> values;
    for (auto const& p : presses) values.push_back(std::max(1e-3, p.tick < (int)d.curve.size() ? (double)d.curve[p.tick] : 0));
    if (values.size() < 3) return out;
    auto sorted = values;
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
    const double usual = sorted[sorted.size() / 2];
    for (size_t i = 0; i < values.size(); ++i) out.push_back({presses[i].tick, std::exp(-std::fabs(std::log(values[i] / usual))), values[i]});
    return out;
}

// 1 / (1 + number of similar clicks still in memory), as in similarity-based diversity.
std::vector<Sample> varietyOf(std::vector<Press> const& presses, GameplayOptions const& o) {
    std::vector<Sample> out;
    if (presses.size() < 3) return out;
    struct Look { double gap, held, climb, climb2; };
    std::vector<Look> looks;
    for (size_t i = 0; i < presses.size(); ++i) {
        auto const& p = presses[i];
        const double gap = i ? std::min(o.phrase, p.time - presses[i - 1].time) : o.phrase;
        // Gaps and holds in half octaves. A hold only counts as far as letting go does something.
        looks.push_back({2 * std::log2(gap), 2 * p.releaseEffect * std::log2(std::max(1.0 / kTps, p.hold)), p.climb, p.climb2});
    }
    auto unlike = [&](size_t i, size_t j) {
        auto const& a = looks[i]; auto const& b = looks[j];
        return square(a.gap - b.gap) + square(a.held - b.held) + square(a.climb - b.climb) + square(a.climb2 - b.climb2) + 4 * (presses[i].mode != presses[j].mode);
    };
    for (size_t i = 0; i < presses.size(); ++i) {
        double alike = 0;
        for (size_t j = 0; j < i; ++j) {
            const double lead = i && j ? unlike(i - 1, j - 1) : 4; // what came before belongs to the pattern
            alike += std::exp(-0.5 * (unlike(i, j) + lead) - (presses[i].time - presses[j].time) / o.memory);
        }
        out.push_back({presses[i].tick, 1 / (1 + alike), 1});
    }
    return out;
}

// What keeps players off a way although it may be easy: objects in full view that it leaves out while others use
// them, things that kill right next to it, and leaving the structures of the level.
void surroundings(Group const& g, SearchResult const& result, std::vector<State> const& all, Simulator const& sim, Section const& section, Sight const& sight, int steps, GameplayOptions const& o, std::vector<Gameplay::Pull>& pulls) {
    std::vector<Event> others;
    for (auto const& other : result.groups) for (Event const& e : other.type)
        if ((e.kind == EventKind::Orb || e.kind == EventKind::Pad || e.kind == EventKind::Teleport || e.kind == EventKind::Portal)
            && std::find(g.type.begin(), g.type.end(), e) == g.type.end() && std::find(others.begin(), others.end(), e) == others.end()) others.push_back(e);
    struct Offer { int object = 0, tick = 0; double off = 1e9; float x = 0, y = 0; Activations acts; };
    std::vector<Offer> offers;
    for (Event const& e : others) if (const int at = sight.indexOf(e.id); at >= 0) { offers.emplace_back(); offers.back().object = at; }

    for (int t = 0; t <= steps; ++t) {
        State const& s = all[t];
        if (t % Gameplay::kStride == 0) {
            const int now = section.startTick + t;
            for (auto& offer : offers) {
                Object at = sim.world->objects[offer.object];
                if (!sim.world->place(offer.object, now, s.acts, at)) continue;
                for (Player const* p : {&s.p1, &s.p2}) if (p == &s.p1 || s.dual) {
                    const float x = p->worldX(), y = p->worldY();
                    const double off = std::hypot(std::max(0.f, std::fabs(at.x - x) - at.w / 2 - p->half()), std::max(0.f, std::fabs(at.y - y) - at.h / 2 - p->half()));
                    if (off < offer.off) { offer.tick = t; offer.off = off; offer.x = at.x; offer.y = at.y; offer.acts = s.acts; }
                }
            }
            double deadly = 1e9; double open = 0;
            for (Player const* p : {&s.p1, &s.p2}) if (p == &s.p1 || s.dual) {
                double up = 1e9, down = 1e9;
                sim.world->nearby(p->x, 60, now, s.acts, p->sideways, [&](Object const& b) {
                    const bool kills = b.kind == Kind::Hazard || b.kind == Kind::AnimatedHazard || (b.kind == Kind::Slope && b.slopeHazard);
                    if (!kills && b.kind != Kind::Solid && b.kind != Kind::Slope) return;
                    const double w = b.radius > 0 ? b.radius : b.w / 2, h = b.radius > 0 ? b.radius : b.h / 2;
                    const double dx = std::max(0.0, std::fabs(b.x - p->x) - w - p->half()), dy = std::max(0.0, std::fabs(b.y - p->y) - h - p->half());
                    if (kills) deadly = std::min(deadly, std::hypot(dx, dy));
                    if (dx < 30) (b.y > p->y ? up : down) = std::min(b.y > p->y ? up : down, dy);
                });
                if (p->mode != Mode::Cube && p->mode != Mode::Robot) open = std::max(open, grown(square(std::min(std::max(up, down) / o.outside, 10.0)))); // these run on top of things anyway
            }
            const double passed = seconds(Gameplay::kStride);
            if (deadly < 6 * o.close) pulls.push_back({t, Reason::Danger, std::log(1 - o.fear) * std::exp(-deadly / o.close) * passed / 0.5});
            if (open > 0.01) pulls.push_back({t, Reason::Outside, std::log(1 - o.stray) * open * passed});
        }
    }
    for (auto const& offer : offers) if (offer.off < 3 * o.reach) {
        const double inView = grown(sight.seen({offer.object, offer.x, offer.y, offer.tick}, offer.tick, offer.acts) / o.look);
        pulls.push_back({offer.tick, Reason::Objects, std::log(1 - o.offer * inView * std::exp(-square(offer.off / o.reach)))});
    }
}

} // namespace

Gameplay judge(Group const& g, SearchResult const& result, Difficulty const& d, Simulator const& given, Section const& section,
               std::vector<double> const& onsets, Screen const* screen, GameplayOptions const& o, JudgeMemory* memory) {
    Gameplay out;
    Simulator sim = given;
    sim.clickCost = 0;
    const int steps = std::min(g.steps, (int)g.path.size() - 1);
    std::vector<InputTiming const*> inputs;
    std::vector<int> ticks;
    for (auto const& in : g.inputs) if (in.tick < steps) { inputs.push_back(&in); ticks.push_back(in.tick); }
    if (!sim.game) memory = nullptr;
    const auto all = flown(g, sim, section, steps);
    const auto states = statesBefore(ticks, all);
    // How much an input does: what becomes of the path if it comes a little late.
    const int slip = std::max(1, (int)std::lround(o.slip * kTps));
    auto effect = [&](size_t k) {
        const size_t after = k + (inputs[k]->press ? 2 : 1); // the next press
        const int room = (after < inputs.size() ? ticks[after] : steps) - ticks[k];
        const int delay = std::clamp(room - 2, 1, slip), end = std::min(steps, ticks[k] + kTps / 2);
        return grown(remembered(memory, keyOf('e', states[k], g, section, ticks[k], ticks[k], end + 1).add(delay), [&] { return std::vector<double>{shifted(states[k], g, sim, section, ticks[k], delay, end)}; })[0] / o.visible);
    };
    const Sight sight(*sim.world, sim.physics, section, g.path, screen);
    std::vector<int> earlier; // the step before the earliest possible one, but not before the input that precedes
    for (size_t k = 0; k < inputs.size(); ++k) earlier.push_back(std::max(ticks[k] - inputs[k]->early - 1, k ? ticks[k - 1] : 0));
    const auto earlyStates = statesBefore(earlier, all);
    std::vector<double> effects;
    for (size_t k = 0; k < inputs.size(); ++k) effects.push_back(effect(k));
    auto seen = [&](size_t k) {
        const bool room = earlier[k] == ticks[k] - inputs[k]->early - 1 && (!k || earlier[k] > ticks[k - 1]);
        // The view follows the play of the last seconds, and what later inputs could avoid depends on how much they do.
        auto const& in = *inputs[k];
        const int next = k + 1 < inputs.size() ? ticks[k + 1] : steps, until = in.tick + in.late + (int)(o.fate * kTps) + kTps;
        return remembered(memory, keyOf('s', states[k], g, section, in.tick, in.tick - 4 * kTps, until).add((uint64_t)(uint32_t)in.late << 32 | (uint32_t)in.early).add((uint64_t)in.free << 1 | (uint64_t)in.press).add(room ? earlier[k] : -1).add(std::min(next, until)).add(std::min(steps, until)),
            [&] { return std::vector<double>{sightOf(k, inputs, effects, states[k], earlyStates[k], room ? earlier[k] : -1, g, sim, section, sight, steps, o)}; })[0];
    };
    std::vector<Press> presses;
    InputTiming const* released = nullptr;
    for (size_t k = 0; k < inputs.size(); ++k) {
        auto const& in = *inputs[k];
        if (!in.press) { released = &in; continue; }
        const bool ends = k + 1 < inputs.size();
        const int until = ends ? ticks[k + 1] : (int)g.path.size() - 1;
        presses.push_back({in.tick, seconds(in.tick), seconds(until - in.tick), released ? seconds(in.tick - released->tick) : 10, g.path[in.tick].mode,
                           &in, ends ? inputs[k + 1] : nullptr, released, 0, 0, effects[k], ends ? effects[k + 1] : 0,
                           seen(k), ends ? seen(k + 1) : 0});
    }
    for (size_t i = 0; i < presses.size(); ++i) {
        auto const& a = g.path[presses[i].tick]; auto const& b = g.path[i + 1 < presses.size() ? presses[i + 1].tick : steps];
        presses[i].climb = (b.y - a.y) / 30;
        if (a.dual && b.dual) presses[i].climb2 = (b.y2 - a.y2) / 30;
    }
    surroundings(g, result, all, sim, section, sight, steps, o, out.pulls);
    if (presses.empty()) return out;
    for (auto const& p : presses) {
        out.signs.push_back({p.tick, grown(p.seen / o.look)});
        out.pulls.push_back({p.tick, Reason::Effort, -o.effort * (2 - p.effect)}); // one that does nothing puts off twice
    }

    if (!onsets.empty()) out[Element::Sync] = markOf(syncOf(presses, onsets, o, out.pulls), steps, o);
    out[Element::Flow] = markOf(flowOf(presses, o), steps, o);
    out[Element::Control] = markOf(controlOf(presses, all, g, sim, section, steps, o, memory), steps, o);
    out[Element::Readability] = markOf(readabilityOf(presses, g, o), steps, o);
    out[Element::Fairness] = markOf(fairnessOf(presses, all, g, result, sim, section, steps, o, memory), steps, o);
    out[Element::Balance] = markOf(balanceOf(presses, d), steps, o);
    out[Element::Variety] = markOf(varietyOf(presses, o), steps, o);

    // How busy the player is, from the moves per second around each moment.
    std::vector<float> busy;
    for (int t = 0; t <= steps; t += Gameplay::kStride) {
        const double now = seconds(t), end = seconds(steps), s = o.phrase / 2;
        double moves = 0;
        auto add = [&](double at, double weight) { moves += weight * std::exp(-0.5 * square((at - now) / s)); };
        for (auto const& p : presses) { add(p.time, p.effect); if (p.release && !p.release->free) add(p.time + p.hold, p.releaseEffect); }
        const double span = s * std::sqrt(2 * 3.14159265) * (below((end - now) / s) - below(-now / s)); // the part of the kernel inside
        busy.push_back((float)grown(moves / span / o.pace));
        out.engaged += busy.back();
    }
    out.engaged /= (double)busy.size();

    // Fun: ideal point model. The distance from "everything at 10", so one big flaw counts more than
    // several small ones. Equal weights, because no data exists yet that would tell them apart.
    auto& fun = out[Element::Fun];
    fun.known = true;
    auto from = [&](double engaged, auto&& mark) {
        double sum = square(1 - engaged); int parts = 1;
        for (int e = 0; e < (int)Element::Fun; ++e) if (out.marks[e].known) { sum += square(1 - mark(out.marks[e]) / 10); ++parts; }
        return 10 * (1 - std::sqrt(sum / parts));
    };
    fun.value = from(out.engaged, [](GameplayMark const& m) { return m.value; });
    double worst = 1e9;
    for (size_t t = 0; t < busy.size(); ++t) {
        const double v = from(busy[t], [&](GameplayMark const& m) { return (double)m.curve[t]; });
        fun.curve.push_back((float)v);
        if (v < worst) { worst = v; fun.worstTick = (int)t * Gameplay::kStride; }
    }
    return out;
}

} // namespace gdp
