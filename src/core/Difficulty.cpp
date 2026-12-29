#include "Difficulty.hpp"
#include <algorithm>
#include <array>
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
    if (on(Factor::Consistency)) { // the odds of a mistake shrink with skill like the timing error (assumed)
        const double information = (on(Factor::Traps) ? in.trap : 0) + (reading ? in.unusual : 0);
        const double odds = o.lapse / (1 - o.lapse) / skill * std::exp(information);
        p *= 1 - in.needed * odds / (1 + odds);
    }
    return std::log(std::max(p, 1e-300));
}

template <class F> double bisect(double lo, double hi, int rounds, F&& enough) {
    for (int i = 0; i < rounds; ++i) { double mid = (lo + hi) / 2; (enough(mid) ? hi : lo) = mid; }
    return hi;
}
template <class F> double solve(F&& enough) { // smallest value for which enough(value)
    double lo = 0, hi = 0.1;
    while (hi < 1e6 && !enough(hi)) { lo = hi; hi *= 2; }
    return bisect(lo, hi, 40, enough);
}

// The same for a sum that grows with the value and is wanted to reach `level`, from a guess that is probably close.
template <class F> double solveNear(double guess, double level, F&& sum) {
    if (!(guess > 0)) return solve([&](double x) { return sum(x) >= level; });
    double lo = guess / 1.02, hi = guess * 1.02, below = sum(lo) - level, above = sum(hi) - level;
    for (double step = 1.1; below >= 0; step *= step) { hi = lo; above = below; lo /= step; if (lo < 1e-9) return hi; below = sum(lo) - level; }
    for (double step = 1.1; above < 0; step *= step) { lo = hi; below = above; hi *= step; if (hi > 1e6) return hi; above = sum(hi) - level; }
    for (int round = 0, side = 0; round < 60 && hi - lo > 1e-9 * hi; ++round) { // false position that never lets one end stay
        double mid = (lo * above - hi * below) / (above - below);
        if (!(mid > lo && mid < hi)) mid = (lo + hi) / 2;
        const double at = sum(mid) - level;
        if (at >= 0) { hi = mid; above = at; if (side == 1) below /= 2; side = 1; }
        else { lo = mid; below = at; if (side == -1) above /= 2; side = -1; }
        if (at == 0) break;
    }
    return hi;
}

bool passes(std::vector<InputLoad> const& inputs, double skill, Parts const& parts, DifficultyOptions const& o) {
    double sum = 0;
    for (auto const& in : inputs) sum += logPass(in, skill, parts, o);
    return sum >= std::log(o.passRate);
}

// Skill needed with every combination of the parts, then each part's average contribution over all orders
// in which they could be added (Shapley values).
void split(Difficulty& d, DifficultyOptions const& o) {
    constexpr int first = (int)Factor::Consistency, n = (int)Factor::Count - first, all = (1 << n) - 1;
    auto rated = [&](int set, double lo, double hi) {
        Parts p;
        for (int f = 0; f < n; ++f) p.on[first + f] = set >> f & 1;
        return bisect(lo, hi, 18, [&](double skill) { return passes(d.inputs, skill, p, o); });
    };
    double value[all + 1];
    value[all] = d.rating / 10;
    for (int set = 0; set < all; ++set) value[set] = rated(set, set ? value[0] * 0.999 : 0, value[all]); // no part makes it easier
    double weight[n]; // by the number of parts already there: k! (n - 1 - k)! / n!
    weight[0] = 1.0 / n;
    for (int k = 1; k < n; ++k) weight[k] = weight[k - 1] * k / (n - k);
    d.share[(int)Factor::Precision] = 10 * value[0];
    for (int f = 0; f < n; ++f) for (int set = 0; set <= all; ++set) if (!(set >> f & 1)) {
        int there = 0;
        for (int i = 0; i < n; ++i) there += set >> i & 1;
        d.share[first + f] += 10 * weight[there] * (value[set | 1 << f] - value[set]);
    }
    for (double& share : d.share) share = std::max(share, 0.0); // every part only adds; below 0 is rounding
}

double viewSpread(double seen, DifficultyOptions const& o) {
    return 1 / std::expm1(o.nu * std::max(seen, 1.0 / kTps)) + o.delta;
}
double cueSpread(double rhythm, double view) { return rhythm / std::hypot(rhythm / view, 1.0); }

// x for small x, level for x > 1.
double levelsOff(double x, double bend) { return x / std::pow(1 + std::pow(x, bend), 1 / bend); }
// 1 for small x, x for x > 1.
double risesFrom(double x, double bend) { return std::pow(1 + std::pow(x, bend), 1 / bend); }

// What the icon does around a moment, as seen on screen: its way relative to where it is then.
struct Shape {
    static constexpr int kSide = 6;
    std::array<std::array<float, 2>, 2 * kSide> at{}; // earliest first; the moment itself lies between the halves
    int from = 0, to = 2 * kSide;                     // samples inside the play
    static double offset(int i, double around) { return around * (i < kSide ? i - kSide : i - kSide + 1) / kSide; }
};

Shape shapeAt(std::vector<PathPoint> const& path, int tick, bool second, double around) {
    Shape s;
    auto x = [&](int t) { return second ? path[t].x2 : path[t].x; };
    auto y = [&](int t) { return second ? path[t].y2 : path[t].y; };
    for (int i = 0; i < 2 * Shape::kSide; ++i) {
        const int t = tick + (int)std::lround(Shape::offset(i, around) * kTps);
        if (t < 0) { s.from = i + 1; continue; }
        if (t >= (int)path.size()) { s.to = std::min(s.to, i); break; }
        s.at[i] = {x(t) - x(tick), y(t) - y(tick)};
    }
    return s;
}

// The input everybody knows: a jump from flat ground at normal speed, as it was recorded in the game.
Shape plainJump(DifficultyOptions const& o) {
    Shape s;
    for (int i = 0; i < 2 * Shape::kSide; ++i) {
        const int t = o.jumpAt + (int)std::lround(Shape::offset(i, o.around) * kTps);
        if (t < 0) { s.from = i + 1; continue; }
        if (t >= (int)o.jump.size()) { s.to = std::min(s.to, i); break; }
        s.at[i] = {o.jump[t][0] - o.jump[o.jumpAt][0], o.jump[t][1] - o.jump[o.jumpAt][1]};
    }
    return s;
}

// Mean distance between two shapes, in blocks.
double distance(Shape const& a, Shape const& b, double block) {
    double sum = 0; int n = 0;
    for (int i = std::max(a.from, b.from); i < std::min(a.to, b.to); ++i, ++n) sum += std::hypot(a.at[i][0] - b.at[i][0], a.at[i][1] - b.at[i][1]);
    return n ? sum / n / block : 0;
}

// How much a portal changes the way the icon moves: the way behind it against the way ahead.
double bendOfPath(std::vector<PathPoint> const& path, int tick, DifficultyOptions const& o) {
    double sum = 0; int n = 0;
    for (int i = 1; i <= Shape::kSide; ++i) {
        const int off = (int)std::lround(o.around * kTps * i / Shape::kSide);
        if (tick - off < 0 || tick + off >= (int)path.size()) break;
        sum += std::hypot(path[tick + off].x - 2 * path[tick].x + path[tick - off].x, path[tick + off].y - 2 * path[tick].y + path[tick - off].y); ++n;
    }
    return n ? sum / n / o.block : 0;
}

} // namespace

std::vector<std::array<float, 2>> recordedJump() {
    constexpr float ground = 105, along = 1.298248f; // along: as recorded, the same in every step
    static constexpr float up[] = { // steps 61 to 162; on the ground before and after
        107.466904f, 109.885201f, 112.254898f, 114.575996f, 116.848495f, 119.072395f, 121.247696f, 123.374397f, 125.452499f, 127.482002f,
        129.462906f, 131.395203f, 133.278900f, 135.113998f, 136.900497f, 138.638397f, 140.327698f, 141.968399f, 143.560501f, 145.104004f,
        146.598907f, 148.045212f, 149.442917f, 150.792023f, 152.092529f, 153.344437f, 154.547729f, 155.702423f, 156.808517f, 157.866013f,
        158.874908f, 159.835205f, 160.746902f, 161.610001f, 162.424500f, 163.190399f, 163.907700f, 164.576401f, 165.196503f, 165.768005f,
        166.290909f, 166.765213f, 167.190918f, 167.568024f, 167.896530f, 168.176437f, 168.407730f, 168.590424f, 168.724518f, 168.810013f,
        168.846909f, 168.835205f, 168.774902f, 168.666000f, 168.508499f, 168.302399f, 168.047699f, 167.744400f, 167.392502f, 166.992004f,
        166.542908f, 166.045212f, 165.498917f, 164.904022f, 164.260529f, 163.568436f, 162.827728f, 162.038422f, 161.200516f, 160.314011f,
        159.378906f, 158.395203f, 157.362900f, 156.281998f, 155.152496f, 153.974396f, 152.747696f, 151.472397f, 150.148499f, 148.776001f,
        147.354904f, 145.885208f, 144.366913f, 142.800018f, 141.184525f, 139.520432f, 137.807724f, 136.046417f, 134.236511f, 132.378006f,
        130.470901f, 128.515198f, 126.510895f, 124.457993f, 122.356491f, 120.206390f, 118.007690f, 115.760391f, 113.464493f, 111.119995f,
        108.726898f, 106.285202f,
    };
    static_assert(std::size(up) == 102);
    std::vector<std::array<float, 2>> out;
    for (int t = 0; t <= 180; ++t) out.push_back({t * along, t > 60 && t < 163 ? up[t - 61] : ground});
    return out;
}

double passChance(Difficulty const& d, double c, DifficultyOptions const& o) {
    double sum = 0;
    for (auto const& in : d.inputs) sum += logPass(in, o.averagePerson / c, {}, o);
    return std::exp(sum);
}

Difficulty rate(Group const& g, SearchResult const& result, Speeds const& speeds, DifficultyOptions const& o) {
    Difficulty d;
    const int steps = std::min(g.steps, (int)g.path.size() - 1);

    std::vector<double> presses;
    for (auto const& in : g.inputs) if (in.press && in.tick < steps) presses.push_back((double)in.tick / kTps);

    struct Change { double time, amount; }; // portals, and how likely they are to upset what was foreseen
    std::vector<Change> changes;
    for (int t = 0; t < steps; ++t) if (g.path[t].transitions) changes.push_back({(double)t / kTps, 1 - std::exp(-bendOfPath(g.path, t, o))});

    const Shape known = plainJump(o); const double before = o.jump.empty() ? 0 : o.before;
    std::array<std::vector<Shape>, 2> earlier; // of releases and presses
    const double pi = std::acos(-1.0), kernel = 0.29; // s; as wide as counting half a second to both sides

    for (size_t k = 0; k < g.inputs.size() && g.inputs[k].tick < steps; ++k) {
        auto const& in = g.inputs[k];
        auto const& here = g.path[in.tick];
        InputLoad l;
        l.time = (double)in.tick / kTps;
        l.window = in.free ? std::max(1.0, (double)in.window() / kTps) : (double)in.window() / kTps;
        l.press = in.press;
        // A finger comes up by itself after a while but never goes down by itself.
        l.needed = in.press ? 1 : std::exp(-l.window / o.tap);

        // Rhythm: the gap to the previous input. The gap can be foreseen if it repeats, doubles or halves the one before.
        const double gap = k ? (double)(in.tick - g.inputs[k - 1].tick) / kTps : 1e3; // nothing to lean on yet
        double uneven = 0.5; // of an unknown gap: the mean of the formula below
        const size_t at = std::lower_bound(presses.begin(), presses.end(), l.time - 1e-9) - presses.begin();
        if (at >= 2 && at < presses.size()) {
            const double wave = std::sin(pi * std::log2((presses[at] - presses[at - 1]) / (presses[at - 1] - presses[at - 2])));
            uneven = wave * wave;
        }
        const double worse = gap * (1 + o.unevenRhythm * uneven);

        // Reading: how long the situation has been in view, from the screen edge or, as far as it changed the movement, a portal.
        const double sight = 330.0 / (speeds.x[here.speed] * 60), clear = viewSpread(sight, o);
        double view = clear * clear;
        for (auto const& c : changes) if (c.time <= l.time) view += c.amount * (std::pow(viewSpread(std::min(sight, l.time - c.time), o), 2) - clear * clear);
        view = std::sqrt(view);
        l.cue = cueSpread(gap, o.delta);
        l.cueRhythm = cueSpread(worse, o.delta);
        l.cueReading = cueSpread(gap, view);
        l.cueBoth = cueSpread(worse, view);

        // Unusual: how unlike a plain jump and the earlier inputs this one is. Someone who knows nothing still
        // presses or not with an even chance of being right.
        const Shape shape = shapeAt(g.path, in.tick, false, o.around);
        double familiar = before > 0 ? before * std::exp(-distance(shape, known, o.block)) : 0, weights = before;
        auto& shapes = earlier[in.press];
        double fast = o.learnFast, slow = o.learnSlow;
        for (size_t j = shapes.size(); j-- > 0; fast *= o.keepFast, slow *= o.keepSlow) {
            familiar += (fast + slow) * std::exp(-distance(shape, shapes[j], o.block));
            weights += fast + slow;
        }
        l.unusual = -std::log((1 + (weights > 0 ? familiar / weights : 0)) / 2);
        shapes.push_back(shape);

        // A second icon is a second task as far as it moves differently.
        if (here.dual) l.second = 1 + (o.twoPlayers - 1) * (1 - std::exp(-distance(shape, shapeAt(g.path, in.tick, true, o.around), o.block)));

        // Speed: the finger's own spread grows with pace, and more so past the usual fastest rate.
        double pace = 0; // presses per second
        for (double t : presses) { const double z = (t - l.time) / kernel; pace += std::exp(-z * z / 2) / (kernel * std::sqrt(2 * pi)); }
        double cycle = 1e3; // since the same finger movement was last made
        for (size_t j = k; j-- > 0;) if (g.inputs[j].press == in.press) { cycle = (double)(in.tick - g.inputs[j].tick) / kTps; break; }
        l.motor = o.motor / o.motorFrom * levelsOff(o.motorFrom / cycle, o.bend) * risesFrom(pace / o.tapRate, o.bend);

        // Endurance: clicks tire the hand and wear off over 30 s; 30 s at full speed cost tapFatigue.
        double tired = 0;
        for (double t : presses) if (t < l.time) tired += std::exp((t - l.time) / 30);
        l.endurance = std::pow(1 - o.tapFatigue, -tired / (30 * o.tapRate * (1 - std::exp(-1.0))));

        l.nerves = std::exp(o.nerve * (o.startTime + l.time));

        // Traps: share of the ways of playing that look fine around here although they are already lost.
        double lost = 0, weight = 0;
        for (int t = std::max(0, in.tick - 72); t <= in.tick + 72 && t < (int)result.trap.size(); ++t) {
            const double z = (t - in.tick) / (0.1 * kTps), w = std::exp(-z * z / 2);
            lost += w * result.trap[t]; weight += w;
        }
        l.trap = weight > 0 ? -std::log(std::max(1 - lost / weight, 1e-6)) : 0;
        d.inputs.push_back(l);
    }

    if (!d.inputs.empty()) {
        d.rating = 10 * solve([&](double skill) { return passes(d.inputs, skill, {}, o); });
        split(d, o);
        // Community metric: windows only, expected total time of 24 hours.
        const double length = (double)steps / kTps;
        d.precision24h = solve([&](double skill) {
            double reach = 1, time = 0;
            for (auto const& in : d.inputs) {
                const double p = std::erf(in.window * skill / (2 * std::sqrt(2.0)));
                time += reach * (1 - p) * (in.time + o.respawn);
                reach *= p;
            }
            time += reach * length;
            return reach > 0 && time / reach <= 86400;
        });
    }

    // Momentary difficulty: the same rating, with inputs weighted by their distance in time.
    d.curve.assign(steps + 1, 0.f);
    const int stride = 4;
    double last = 0;
    for (int t = 0; t <= steps; t += stride) {
        const double now = (double)t / kTps;
        std::vector<std::pair<double, InputLoad const*>> local;
        for (auto const& in : d.inputs) {
            const double z = (in.time - now) / o.curveWidth;
            if (std::fabs(z) < 4) local.push_back({std::exp(-0.5 * z * z), &in}); // the rest is below 0.04 %
        }
        // Far from every input the weights vanish, and with them the value.
        last = local.empty() ? 0 : solveNear(last, std::log(o.passRate), [&](double s) {
            double sum = 0;
            for (auto const& [w, in] : local) sum += w * logPass(*in, s, {}, o);
            return sum;
        });
        const double value = 10 * last;
        for (int k = t; k < t + stride && k <= steps; ++k) d.curve[k] = (float)value;
        if (value > d.peak) { d.peak = (float)value; d.peakTick = t; }
    }
    return d;
}

} // namespace gdp
