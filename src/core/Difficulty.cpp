#include "Difficulty.hpp"
#include <algorithm>
#include <cmath>

namespace gdp {

const char* factorName(Factor f) {
    static const char* names[] = {"Precision", "Consistency", "Speed", "Rhythm", "Reading", "Traps", "Endurance", "Nerves"};
    return names[(int)f];
}

namespace {

// Which parts of the model to apply, for splitting the rating into factors.
struct Parts { bool on[(int)Factor::Count] = {true, true, true, true, true, true, true, true}; };

// `skill` is averagePerson / c.
double logPass(InputLoad const& in, double skill, Parts const& parts, DifficultyOptions const& o) {
    auto on = [&](Factor f) { return parts.on[(int)f]; };
    const bool rhythm = on(Factor::Rhythm), reading = on(Factor::Reading);
    double spread = rhythm && reading ? in.cueBoth : rhythm ? in.cueRhythm : reading ? in.cueReading : in.cue;
    if (on(Factor::Speed)) spread = std::hypot(spread, in.motor);
    if (on(Factor::Endurance)) spread *= in.endurance;
    if (on(Factor::Nerves)) spread *= in.nerves;
    if (reading) spread *= in.second;
    const double sigma = spread * o.averagePerson / skill;
    double p = std::erf(in.window / (2 * std::sqrt(2.0) * sigma));
    // Lapses shrink with skill (assumed: in the same proportion as the timing error).
    if (on(Factor::Consistency)) p *= 1 - std::min(0.5, o.lapse / skill
        * (on(Factor::Traps) ? 1 + o.trapWeight * in.trap : 1) * (reading ? 1 + o.orbLapse * in.confusing : 1));
    return std::log(std::max(p, 1e-12));
}

template <class F> double solve(F&& enough) { // smallest value for which enough(value)
    double lo = 1e-3, hi = 0.1;
    while (hi < 1e6 && !enough(hi)) { lo = hi; hi *= 2; }
    for (int i = 0; i < 40; ++i) { double mid = (lo + hi) / 2; (enough(mid) ? hi : lo) = mid; }
    return hi;
}

double ratingOf(std::vector<InputLoad> const& inputs, Parts const& parts, DifficultyOptions const& o) {
    if (std::none_of(inputs.begin(), inputs.end(), [](InputLoad const& in) { return in.counts; })) return 0;
    return 10 * solve([&](double skill) {
        double sum = 0;
        for (auto const& in : inputs) if (in.counts) sum += logPass(in, skill, parts, o);
        return sum >= std::log(o.passRate);
    });
}

double cueSpread(double rhythm, double seen, DifficultyOptions const& o) {
    const double view = 1 / std::expm1(o.nu * std::max(seen, 1e-3)) + o.delta;
    return rhythm * view / std::hypot(rhythm, view);
}

} // namespace

double passChance(Difficulty const& d, double c, DifficultyOptions const& o) {
    double sum = 0;
    for (auto const& in : d.inputs) if (in.counts) sum += logPass(in, o.averagePerson / c, {}, o);
    return std::exp(sum);
}

Difficulty rate(Group const& g, SearchResult const& result, Physics const& physics, DifficultyOptions const& o) {
    Difficulty d;
    const int steps = std::min(g.steps, (int)g.path.size() - 1);

    std::vector<double> presses;
    for (auto const& in : g.inputs) if (in.press && in.tick < steps) presses.push_back((double)in.tick / kTps);
    int changed = -kTps * 10; // last step at which a portal changed how the player moves

    for (size_t k = 0, scanned = 0; k < g.inputs.size(); ++k) {
        auto const& in = g.inputs[k];
        if (in.tick >= steps) break;
        for (; scanned <= (size_t)in.tick; ++scanned) if (g.path[scanned].transitions) changed = (int)scanned;
        InputLoad l;
        l.time = (double)in.tick / kTps;
        l.window = in.free ? std::max(1.0, (double)in.window() / kTps) : (double)in.window() / kTps;
        l.press = in.press;
        l.counts = in.press || (!in.free && in.window() < kTps / 5); // most releases have no timing

        // Rhythm: the gap to the previous input, and whether it repeats or simply divides the one before.
        const double gap = k ? (double)(in.tick - g.inputs[k - 1].tick) / kTps : o.longestRhythm;
        const double rhythm = std::clamp(gap, 1.0 / kTps, o.longestRhythm);
        double uneven = 0;
        const size_t at = std::lower_bound(presses.begin(), presses.end(), l.time - 1e-9) - presses.begin();
        if (at >= 2 && at < presses.size()) {
            const double a = presses[at] - presses[at - 1], b = presses[at - 1] - presses[at - 2];
            if (a < o.longestRhythm && b < o.longestRhythm) {
                const double octave = std::log2(a / b);
                uneven = 2 * std::fabs(octave - std::round(octave)); // 0 = equal, double, half ... 1 = as odd as it gets
            }
        }

        // Reading: how long the situation has been in view, from the screen edge or the last portal.
        const double sight = 330.0 / (physics.xSpeed[g.path[in.tick].speed] * 60);
        const double seen = std::min(sight, (double)(in.tick - changed) / kTps);
        const double worse = rhythm * (1 + o.unevenRhythm * uneven);
        l.cue = cueSpread(rhythm, 10, o);
        l.cueRhythm = cueSpread(worse, 10, o);
        l.cueReading = cueSpread(rhythm, seen, o);
        l.cueBoth = cueSpread(worse, seen, o);
        if (g.path[in.tick].dual) l.second = o.twoPlayers;

        // Speed: the finger's own spread grows with pace, and more so past the usual fastest rate.
        double pace = 0; // presses per second
        for (double t : presses) pace += std::fabs(t - l.time) <= 0.5;
        double cycle = 10; // since the same finger movement was last made
        for (size_t j = k; j-- > 0;) if (g.inputs[j].press == in.press) { cycle = (double)(in.tick - g.inputs[j].tick) / kTps; break; }
        l.motor = o.motor / std::max(cycle, o.motorFrom) * std::max(1.0, pace / o.tapRate);

        // Endurance: loss of speed after clicking a lot in the last 30 s.
        double recent = 0;
        for (double t : presses) recent += t < l.time && l.time - t <= 30;
        l.endurance = 1 / (1 - o.tapFatigue * std::min(1.0, recent / (30 * o.tapRate)));

        l.nerves = std::exp(o.nerve * (o.startTime + l.time));

        // Orbs have to be hit in the air, and gravity turns the picture around.
        size_t event = 0; // routes have no time of their own
        for (auto const& e : g.events) {
            if (e.kind == EventKind::Route) continue;
            if (event >= g.eventTicks.size()) break;
            if (std::abs(g.eventTicks[event++] - in.tick) <= 2 && e.kind == EventKind::Orb) l.confusing = 1;
        }
        if (g.path[in.tick].flipped) l.confusing += 0.5;

        // Traps: share of the ways of playing that look fine here although they are already lost.
        double trap = 0; int count = 0;
        for (int t = std::max(0, in.tick - 24); t <= in.tick + 24 && t < (int)result.trap.size(); ++t) { trap += result.trap[t]; ++count; }
        l.trap = count ? trap / count : 0;
        d.inputs.push_back(l);
    }

    d.rating = ratingOf(d.inputs, {}, o);

    // Split: pure precision first, then what the rating loses without each other part.
    Parts base;
    for (int f = (int)Factor::Consistency; f < (int)Factor::Count; ++f) base.on[f] = false;
    const double precision = std::min(d.rating, ratingOf(d.inputs, base, o));
    d.share[(int)Factor::Precision] = precision;
    double gains = 0;
    for (int f = (int)Factor::Consistency; f < (int)Factor::Count; ++f) {
        Parts p; p.on[f] = false;
        gains += d.share[f] = std::max(0.0, d.rating - ratingOf(d.inputs, p, o));
    }
    if (gains > 0) for (int f = (int)Factor::Consistency; f < (int)Factor::Count; ++f) d.share[f] *= (d.rating - precision) / gains;
    else d.share[(int)Factor::Precision] = d.rating;

    // Community metric: windows only, expected total time of 24 hours.
    bool any = false;
    for (auto const& in : d.inputs) any |= in.counts;
    const double length = (double)steps / kTps;
    if (any) d.precision24h = solve([&](double skill) {
        double reach = 1, time = 0;
        for (auto const& in : d.inputs) if (in.counts) {
            const double p = std::erf(in.window * skill / (2 * std::sqrt(2.0)));
            time += reach * (1 - p) * (in.time + o.respawn);
            reach *= p;
        }
        time += reach * length;
        return reach > 0 && time / reach <= 86400;
    });

    // Momentary difficulty: the same rating, with inputs weighted by their distance in time.
    d.curve.assign(steps + 1, 0.f);
    const int stride = 4;
    for (int t = 0; t <= steps; t += stride) {
        const double now = (double)t / kTps;
        double value = 0, weights = 0;
        std::vector<std::pair<double, InputLoad const*>> local;
        for (auto const& in : d.inputs) {
            const double z = (in.time - now) / o.curveWidth;
            if (in.counts && std::fabs(z) < 3) { local.push_back({std::exp(-0.5 * z * z), &in}); weights += local.back().first; }
        }
        if (weights > 0.02) value = 10 * solve([&](double s) {
            double sum = 0;
            for (auto const& [w, in] : local) sum += w * logPass(*in, s, {}, o);
            return sum >= std::log(o.passRate);
        });
        value *= std::min(1.0, weights / 0.3); // fade out far from every input
        for (int k = t; k < t + stride && k <= steps; ++k) d.curve[k] = (float)value;
        if (value > d.peak) { d.peak = (float)value; d.peakTick = t; }
    }
    return d;
}

} // namespace gdp
