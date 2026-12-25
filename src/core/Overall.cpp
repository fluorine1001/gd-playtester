#include "Overall.hpp"
#include <algorithm>
#include <cmath>

namespace gdp {

namespace {

std::vector<double> uniqueness(std::vector<char> const& counts, Likeness const& alike) {
    std::vector<double> out(counts.size(), 0);
    for (size_t i = 0; i < counts.size(); ++i) if (counts[i]) {
        double sum = 0;
        for (size_t j = 0; j < counts.size(); ++j) if (counts[j]) sum += alike[i][j];
        out[i] = 1 / sum;
    }
    return out;
}

std::vector<double> sharesFor(std::vector<RatedPlay> const& plays, std::vector<char> const& counts, std::vector<double> const& unique,
                              double c, DifficultyOptions const& o, double* pass) {
    std::vector<double> shares(plays.size(), 0);
    double all = 0, passed = 0;
    for (size_t i = 0; i < plays.size(); ++i) if (counts[i]) {
        const double p = passChance(*plays[i].difficulty, c, o);
        shares[i] = unique[i] * p;
        all += shares[i]; passed += shares[i] * p;
    }
    if (all > 0) for (double& s : shares) s /= all;
    if (pass) *pass = all > 0 ? passed / all : 0;
    return shares;
}

// Skills (averagePerson / c) to try on the way from `lo` up to `hi`.
constexpr int kLadder = 48;
double rung(double lo, double hi, int k) { return lo * std::pow(hi / lo, (double)k / kLadder); }

} // namespace

Likeness likeness(std::vector<RatedPlay> const& plays) {
    Likeness out(plays.size(), std::vector<float>(plays.size(), 1));
    for (size_t i = 0; i < plays.size(); ++i) for (size_t j = 0; j < i; ++j) {
        auto const& a = *plays[i].play; auto const& b = *plays[j].play;
        const int end = std::min({a.steps, b.steps, (int)a.path.size() - 1, (int)b.path.size() - 1});
        const int stride = std::max(12, end / 150);
        double sum = 0; int n = 0;
        for (int t = 0; t <= end; t += stride, ++n) {
            auto const& p = a.path[t]; auto const& q = b.path[t];
            double off = std::hypot(p.x - q.x, p.y - q.y);
            if (p.dual && q.dual) off = (off + std::hypot(p.x2 - q.x2, p.y2 - q.y2)) / 2;
            sum += off / 30;
        }
        out[i][j] = out[j][i] = (float)std::exp(-(n ? sum / n : 0));
    }
    return out;
}

double passChance(std::vector<RatedPlay> const& plays, std::vector<char> const& counts, Likeness const& alike, double c, DifficultyOptions const& o) {
    // Better players also spread over harder ways, so their chance can dip. They could still play
    // like the less skilled, so the best chance up to their skill counts.
    const auto unique = uniqueness(counts, alike);
    const double skill = o.averagePerson / c;
    double lo = skill, best = 0;
    for (size_t i = 0; i < plays.size(); ++i) if (counts[i]) lo = std::min(lo, std::max(1e-3, plays[i].difficulty->rating / 10));
    for (int k = lo < skill ? 0 : kLadder; k <= kLadder; ++k) {
        double pass = 0;
        sharesFor(plays, counts, unique, o.averagePerson / rung(lo, skill, k), o, &pass);
        best = std::max(best, pass);
    }
    return best;
}

Overall combine(std::vector<RatedPlay> const& plays, std::vector<char> const& counts, Likeness const& alike, DifficultyOptions const& o) {
    Overall out;
    out.known = std::any_of(counts.begin(), counts.end(), [](char c) { return c; });
    if (!out.known) return out;
    const auto unique = uniqueness(counts, alike);

    // The least skill at which the part is passed with the chance `passRate`. It cannot lie outside
    // the ratings of the single types.
    double lo = 1e18, hi = 0;
    for (size_t i = 0; i < plays.size(); ++i) if (counts[i]) {
        lo = std::min(lo, plays[i].difficulty->rating / 10); hi = std::max(hi, plays[i].difficulty->rating / 10);
    }
    auto enough = [&](double skill) {
        double pass = 0;
        sharesFor(plays, counts, unique, o.averagePerson / std::max(skill, 1e-3), o, &pass);
        return pass >= o.passRate;
    };
    if (enough(lo)) hi = lo;
    if (hi > lo) {
        const double from = std::max(lo, 1e-3), to = hi;
        for (int k = 1; k <= kLadder; ++k) if (const double next = rung(from, to, k); k == kLadder || enough(next)) { hi = next; break; } else lo = next;
        for (int k = 0; k < 30; ++k) { const double mid = (lo + hi) / 2; (enough(mid) ? hi : lo) = mid; }
    }
    out.rating = 10 * hi;
    out.shares = sharesFor(plays, counts, unique, o.averagePerson / std::max(hi, 1e-3), o, nullptr);

    // Diversity of order 1 with similarities (Leinster & Cobbold 2012).
    double information = 0;
    size_t steps = 0, marks = 0;
    for (size_t i = 0; i < plays.size(); ++i) if (out.shares[i] > 0) {
        double common = 0;
        for (size_t j = 0; j < plays.size(); ++j) common += alike[i][j] * out.shares[j];
        information -= out.shares[i] * std::log(common);
        steps = std::max(steps, plays[i].difficulty->curve.size());
        for (auto const& m : plays[i].gameplay->marks) marks = std::max(marks, m.curve.size());
    }
    out.ways = std::exp(information);

    // Everything else is what a player meets on average.
    auto mean = [&](size_t size, auto&& curveOf) {
        std::vector<float> curve(size, 0.f), weight(size, 0.f);
        for (size_t i = 0; i < plays.size(); ++i) if (out.shares[i] > 0) {
            std::vector<float> const& c = curveOf(plays[i]);
            for (size_t t = 0; t < c.size(); ++t) { curve[t] += (float)out.shares[i] * c[t]; weight[t] += (float)out.shares[i]; }
        }
        while (!curve.empty() && weight.back() <= 0) { curve.pop_back(); weight.pop_back(); }
        for (size_t t = 0; t < curve.size(); ++t) if (weight[t] > 0) curve[t] /= weight[t];
        return curve;
    };
    out.curve = mean(steps, [](RatedPlay const& p) -> auto const& { return p.difficulty->curve; });
    if (!out.curve.empty()) {
        const auto top = std::max_element(out.curve.begin(), out.curve.end());
        out.peak = *top; out.peakTick = (int)(top - out.curve.begin());
    }
    for (int f = 0; f < (int)Factor::Count; ++f)
        for (size_t i = 0; i < plays.size(); ++i) if (plays[i].difficulty->rating > 0)
            out.factors[f] += out.shares[i] * plays[i].difficulty->share[f] / plays[i].difficulty->rating;
    double sum = 0;
    for (double f : out.factors) sum += f;
    if (sum > 0) for (double& f : out.factors) f *= out.rating / sum;
    for (int e = 0; e < (int)Element::Count; ++e) {
        auto& m = out.gameplay.marks[e];
        double weight = 0;
        for (size_t i = 0; i < plays.size(); ++i) if (auto const& one = plays[i].gameplay->marks[e]; one.known && out.shares[i] > 0) {
            m.value += out.shares[i] * one.value; weight += out.shares[i];
        }
        if (weight <= 0) continue;
        m.known = true; m.value /= weight;
        m.curve = mean(marks, [&](RatedPlay const& p) -> auto const& { return p.gameplay->marks[e].curve; });
        if (!m.curve.empty()) m.worstTick = (int)(std::min_element(m.curve.begin(), m.curve.end()) - m.curve.begin()) * Gameplay::kStride;
    }
    for (size_t i = 0; i < plays.size(); ++i) out.gameplay.engaged += out.shares[i] * plays[i].gameplay->engaged;
    return out;
}

} // namespace gdp
