#include "Difficulty.hpp"
#include <algorithm>
#include <cmath>

namespace gdp {

const char* factorName(Factor f) {
    static const char* names[] = {"Precision", "Consistency", "Speed", "Rhythm", "Reading", "Traps", "Endurance"};
    return names[(int)f];
}

double InputLoad::total() const {
    double sum = 1;
    for (double l : load) sum += l;
    return sum;
}

namespace {

// Which parts of the model to apply, for splitting the rating into factors.
struct Parts { bool mistakes = true; bool on[(int)Factor::Count] = {true, true, true, true, true, true, true}; };

double loadOf(InputLoad const& in, Parts const& parts) {
    double sum = 1;
    for (int f = 0; f < (int)Factor::Count; ++f) if (parts.on[f]) sum += in.load[f];
    return sum;
}

double logPass(InputLoad const& in, double skill, Parts const& parts, DifficultyOptions const& o) {
    const double load = loadOf(in, parts);
    double p = std::erf(in.window * skill / (load * 2 * std::sqrt(2.0)));
    if (parts.mistakes) p *= 1 - std::min(0.9, o.mistakes * load / skill);
    return std::log(std::max(p, 1e-12));
}

template <class F> double solve(F&& enough) { // smallest skill for which enough(skill)
    double lo = 0.1, hi = 0.2;
    while (hi < 1e6 && !enough(hi)) { lo = hi; hi *= 2; }
    for (int i = 0; i < 40; ++i) { double mid = (lo + hi) / 2; (enough(mid) ? hi : lo) = mid; }
    return hi;
}

double ratingOf(std::vector<InputLoad> const& inputs, Parts const& parts, DifficultyOptions const& o) {
    bool any = false;
    for (auto const& in : inputs) any |= in.counts;
    if (!any) return 0;
    return solve([&](double s) {
        double sum = 0;
        for (auto const& in : inputs) if (in.counts) sum += logPass(in, s, parts, o);
        return sum >= std::log(o.passRate);
    });
}

} // namespace

double passChance(Difficulty const& d, double skill, DifficultyOptions const& o) {
    double sum = 0;
    for (auto const& in : d.inputs) if (in.counts) sum += logPass(in, skill, {}, o);
    return std::exp(sum);
}

Difficulty rate(Group const& g, SearchResult const& result, Physics const& physics, float endX, DifficultyOptions const& o) {
    Difficulty d;
    int steps = 0;
    while (steps + 1 < (int)g.path.size() && g.path[steps].x < endX) ++steps;

    // Presses that matter, for speed and rhythm.
    std::vector<double> presses;
    for (auto const& in : g.inputs) if (in.press && in.tick < steps) presses.push_back((double)in.tick / kTps);

    for (auto const& in : g.inputs) {
        if (in.tick >= steps) break;
        InputLoad l;
        l.time = (double)in.tick / kTps;
        l.window = (double)in.window() / kTps;
        l.x = g.path[in.tick].x;
        l.press = in.press;
        l.counts = !in.free && (in.press || in.window() < kTps / 5); // most releases have no timing
        auto& load = l.load;

        // Speed: clicks per second around the input, noticeable above 4.
        int near = 0;
        for (double t : presses) near += std::fabs(t - l.time) <= 0.5;
        load[(int)Factor::Speed] = o.speedWeight * std::max(0.0, near / 4.0 - 1);

        // Rhythm: gaps that are neither equal nor simple multiples of the previous gap.
        auto at = std::lower_bound(presses.begin(), presses.end(), l.time - 1e-9);
        if (at - presses.begin() >= 2 && at != presses.end()) {
            double a = at[0] - at[-1], b = at[-1] - at[-2];
            if (a < 1.0 && b < 1.0) {
                double octave = std::fabs(std::log2(a / b));
                load[(int)Factor::Rhythm] = o.rhythmWeight * 2 * std::fabs(octave - std::round(octave));
            }
        }

        // Reading: recent mode/gravity/size/speed changes, little time to see what is coming, two players.
        double changes = 0;
        for (int t = std::max(0, in.tick - kTps * 6 / 10); t <= in.tick; ++t) changes += g.path[t].transitions * (1 - (in.tick - t) / (kTps * 0.6));
        const double sight = 330.0 / (physics.xSpeed[g.path[in.tick].speed] * 60); // seconds from screen edge to player
        double reading = std::min(1.5, changes) + std::max(0.0, 1.06 - sight) + (g.path[in.tick].dual ? 0.8 : 0) + (g.path[in.tick].flipped ? 0.15 : 0);
        load[(int)Factor::Reading] = o.readingWeight * reading;

        // Traps: how many ways of playing look fine here although they are already lost.
        double trap = 0; int count = 0;
        for (int t = std::max(0, in.tick - 24); t <= in.tick + 24 && t < (int)result.trap.size(); ++t) { trap += result.trap[t]; ++count; }
        load[(int)Factor::Traps] = count ? o.trapWeight * trap / count : 0;

        // Endurance: tension and fatigue grow with the time already survived.
        load[(int)Factor::Endurance] = o.enduranceWeight * std::log2(1 + (o.startTime + l.time) / 20);
        d.inputs.push_back(l);
    }

    d.rating = ratingOf(d.inputs, {}, o);

    // Split: pure precision first, then the gain from each addition, scaled to fit the total.
    Parts base; base.mistakes = false;
    for (int f = (int)Factor::Speed; f < (int)Factor::Count; ++f) base.on[f] = false;
    const double precision = ratingOf(d.inputs, base, o);
    d.share[(int)Factor::Precision] = precision;
    double gains = 0;
    { Parts p = base; p.mistakes = true; gains += d.share[(int)Factor::Consistency] = ratingOf(d.inputs, p, o) - precision; }
    for (int f = (int)Factor::Speed; f < (int)Factor::Count; ++f) {
        Parts p; p.on[f] = false;
        gains += d.share[f] = std::max(0.0, d.rating - ratingOf(d.inputs, p, o));
    }
    if (gains > 0) for (int f = (int)Factor::Consistency; f < (int)Factor::Count; ++f) d.share[f] *= (d.rating - precision) / gains;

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
        if (weights > 0.02) value = solve([&](double s) {
            double sum = 0;
            for (auto const& [w, in] : local) sum += w * logPass(*in, s, {}, o);
            return sum >= std::log(o.passRate);
        });
        // Far from every input the solution bottoms out; fade it to zero.
        value *= std::min(1.0, weights / 0.3);
        for (int k = t; k < t + stride && k <= steps; ++k) d.curve[k] = (float)value;
        if (value > d.peak) { d.peak = (float)value; d.peakTick = t; }
    }
    return d;
}

} // namespace gdp
