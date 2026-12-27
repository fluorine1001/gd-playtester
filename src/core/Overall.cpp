#include "Overall.hpp"
#include <algorithm>
#include <cmath>

namespace gdp {

namespace {

constexpr Reason kLiking[] = {Reason::OffBeat, Reason::Danger, Reason::Effort}; // for choosing between known ways
constexpr Reason kFinding[] = {Reason::Unseen, Reason::Objects, Reason::Outside}; // for knowing one

template <size_t N> double sumOf(std::array<double, (int)Reason::Count> const& pulls, Reason const (&reasons)[N]) {
    double sum = 0;
    for (Reason r : reasons) sum += pulls[(int)r];
    return sum;
}
// Share of the players who know a way after so many tries that show it with the chance `seen` each.
double knownAfter(double tries, double seen) { return 1 - 1 / (1 - tries * std::log1p(-std::min(seen, 1 - 1e-9))); }

// The mean share over all sets of known ways. With w the weight of a way inside a set,
//
//     share_i = integral over t from 0 of  u_i k_i w_i e^(-w_i t) / f_i(t) * product_j f_j(t)^u_j
//     f_j(t) = 1 - k_j + k_j e^(-w_j t)            k_j = knownAfter(tries, seen_j)
//
// which is u_i w_i / sum(u_j w_j) if everything is known, and treats ten copies like one way. Who is stuck
// on a hard way sees the part more often and finds the others sooner: tries grow with 1 / p_i.
std::vector<double> sharesFor(std::vector<RatedPlay> const& plays, Ways const& ways, double c, DifficultyOptions const& o, double* pass, std::vector<double>* knew = nullptr) {
    constexpr int kLevels = 8; // of tries, doubling from one to the next
    std::vector<double> shares(plays.size(), 0), chance(plays.size(), 0);
    struct One { size_t at; double u, w, level; std::array<double, kLevels> k; };
    std::vector<One> all;
    double top = -1e300, clearest = 0;
    bool known = true;
    // What is hard to see on every way does not keep anyone from finding one, so the clearest one that can be done sets the measure.
    for (size_t i = 0; i < plays.size(); ++i) if (ways.counts[i]) {
        chance[i] = std::max(passChance(*plays[i].difficulty, c, o), 1e-300);
        clearest = std::max(clearest, ways.seen[i] * -std::expm1(ways.options.patience * std::log1p(-std::min(chance[i], 1 - 1e-9))));
    }
    for (size_t i = 0; i < plays.size(); ++i) if (ways.counts[i]) {
        const double seen = std::min(ways.seen[i] / clearest, 1.0);
        const double w = ways.options.favour() * std::log(chance[i]) + sumOf(ways.pulls[i], kLiking);
        One a{i, 0, w, std::clamp(-std::log2(std::max(chance[i], 1e-9)), 0.0, kLevels - 1.0), {}};
        for (int l = 0; l < kLevels; ++l) a.k[l] = std::min(knownAfter(ways.options.tries / 2 * (1 << l), seen), 1 - 1e-12); // below 1, so that f stays above 0
        all.push_back(a);
        top = std::max(top, w);
        known &= seen > 1 - 1e-6;
    }
    if (knew) knew->assign(plays.size(), 1);
    if (knew) for (auto const& a : all) { const int l = (int)a.level; (*knew)[a.at] = a.k[l] + (a.level - l) * (a.k[std::min(l + 1, kLevels - 1)] - a.k[l]); }
    double least = 1;
    std::array<bool, kLevels> used{};
    for (auto& a : all) {
        a.w = std::exp(std::max(a.w - top, -30.0)); least = std::min(least, a.w);
        used[(int)a.level] = used[std::min((int)a.level + 1, kLevels - 1)] = true;
    }
    for (auto& a : all) {
        double copies = 0;
        for (auto const& b : all) copies += ways.alike[a.at][b.at] * std::min(1.0, b.w / a.w);
        a.u = 1 / copies;
    }
    if (known) for (auto const& a : all) shares[a.at] = a.u * a.w;
    else {
        std::vector<double> gone(all.size());
        for (double s = -6; s < 3 - std::log(least); s += 0.4) { // over ln t, where the integrand is a smooth bump
            const double t = std::exp(s);
            std::array<double, kLevels> product{};
            for (size_t i = 0; i < all.size(); ++i) gone[i] = std::expm1(-all[i].w * t);
            for (int l = 0; l < kLevels; ++l) if (used[l]) for (size_t i = 0; i < all.size(); ++i) product[l] += all[i].u * std::log1p(all[i].k[l] * gone[i]);
            for (size_t i = 0; i < all.size(); ++i) {
                auto const& a = all[i];
                const int l = (int)a.level, m = std::min(l + 1, kLevels - 1);
                const double f = a.level - l, k = a.k[l] + f * (a.k[m] - a.k[l]);
                shares[a.at] += t * std::exp(product[l] + f * (product[m] - product[l])) * a.u * k * a.w * (1 + gone[i]) / (1 + k * gone[i]);
            }
        }
    }
    double sum = 0, passed = 0;
    for (double s : shares) sum += s;
    for (size_t i = 0; i < shares.size(); ++i) { if (sum > 0) shares[i] /= sum; passed += shares[i] * chance[i]; }
    if (pass) *pass = passed;
    return shares;
}

// How far two plays are apart at a step, in blocks.
double apart(Group const& a, Group const& b, int t) {
    auto const& p = a.path[t]; auto const& q = b.path[t];
    double off = std::hypot(p.x - q.x, p.y - q.y);
    if (p.dual && q.dual) off = (off + std::hypot(p.x2 - q.x2, p.y2 - q.y2)) / 2;
    return off / 30;
}
int lastStep(Group const& g) { return std::min(g.steps, (int)g.path.size() - 1); }

// Skills (averagePerson / c) to try on the way from `lo` up to `hi`.
constexpr int kLadder = 20;
double rung(double lo, double hi, int k) { return lo * std::pow(hi / lo, (double)k / kLadder); }

} // namespace

Ways compare(std::vector<RatedPlay> const& plays, std::vector<char> const& counts, ChoiceOptions const& choice) {
    const size_t n = plays.size();
    Ways out{counts, std::vector<std::vector<float>>(n, std::vector<float>(n, 1)), std::vector<double>(n, 0), std::vector<double>(n, 1), {}, choice};
    out.pulls.resize(n);
    std::vector<std::vector<double>> closest(n, std::vector<double>(n, 1)); // exp(-d) where two ways are furthest apart
    for (size_t i = 0; i < n; ++i) for (size_t j = 0; j < i; ++j) {
        auto const& a = *plays[i].play; auto const& b = *plays[j].play;
        const int end = std::min(lastStep(a), lastStep(b)), stride = std::max(12, end / 150);
        double sum = 0, widest = 0; int count = 0;
        for (int t = 0; t <= end; t += stride, ++count) { const double d = apart(a, b, t); sum += d; widest = std::max(widest, d); }
        closest[i][j] = closest[j][i] = std::exp(-widest);
        out.alike[i][j] = out.alike[j][i] = (float)std::exp(-(count ? sum / count : 0));
    }
    for (size_t i = 0; i < n; ++i) if (counts[i]) {
        double sum = 0;
        for (size_t j = 0; j < n; ++j) if (counts[j]) sum += out.alike[i][j];
        out.unique[i] = 1 / sum;

        // How much a click at this step decides between ways: 0 where all of them go the same way.
        auto const& me = *plays[i].play;
        constexpr int kStep = kTps / 20;
        std::vector<double> parted(lastStep(me) / kStep + 1, 0);
        for (size_t j = 0; j < n; ++j) if (counts[j] && j != i) {
            auto const& other = *plays[j].play;
            for (int k = 0; k < (int)parted.size() && k * kStep <= lastStep(other); ++k) parted[k] = std::max(parted[k], apart(me, other, k * kStep));
        }
        auto decides = [&](int tick) {
            const int from = std::min<int>(tick / kStep, (int)parted.size() - 1), to = std::min<int>(from + (int)std::lround(choice.ahead * kTps / kStep), (int)parted.size() - 1);
            return -std::expm1(-*std::max_element(parted.begin() + from, parted.begin() + to + 1));
        };
        for (auto const& p : plays[i].gameplay->pulls) out.pulls[i][(int)p.why] += decides(p.tick) * p.log;
        double clear = 1;
        for (auto const& s : plays[i].gameplay->signs) clear = std::min(clear, 1 - decides(s.tick) * (1 - s.clear));
        out.pulls[i][(int)Reason::Unseen] = std::log(std::max(clear, choice.luck));
        out.seen[i] = std::exp(sumOf(out.pulls[i], kFinding));
    }
    // A slip on one way shows what is right next to it.
    const auto seen = out.seen;
    for (size_t i = 0; i < n; ++i) if (counts[i]) for (size_t j = 0; j < n; ++j) if (counts[j])
        out.seen[i] = std::max(out.seen[i], std::pow(choice.luck, 1 - closest[i][j] * seen[j]));

    // What people like only matters where it sets the ways apart, and all of it together is bounded.
    double all = 0;
    std::array<double, (int)Reason::Count> mean{};
    for (size_t i = 0; i < n; ++i) if (counts[i]) {
        all += out.unique[i];
        for (Reason r : kLiking) mean[(int)r] += out.unique[i] * out.pulls[i][(int)r];
    }
    const double most = std::log(choice.most) / 2;
    for (size_t i = 0; i < n; ++i) if (counts[i]) {
        for (Reason r : kLiking) out.pulls[i][(int)r] -= mean[(int)r] / all;
        const double sum = sumOf(out.pulls[i], kLiking), kept = std::fabs(sum) > 1e-9 ? most * std::tanh(sum / most) / sum : 1;
        for (Reason r : kLiking) out.pulls[i][(int)r] *= kept;
    }
    return out;
}

double passChance(std::vector<RatedPlay> const& plays, Ways const& ways, double c, DifficultyOptions const& o) {
    auto const& counts = ways.counts;
    // Better players also spread over harder ways, so their chance can dip. They could still play
    // like the less skilled, so the best chance up to their skill counts.
    const double skill = o.averagePerson / c;
    double lo = skill, best = 0;
    for (size_t i = 0; i < plays.size(); ++i) if (counts[i]) lo = std::min(lo, std::max(1e-3, plays[i].difficulty->rating / 10));
    for (int k = lo < skill ? 0 : kLadder; k <= kLadder; ++k) {
        double pass = 0;
        sharesFor(plays, ways, o.averagePerson / rung(lo, skill, k), o, &pass);
        best = std::max(best, pass);
    }
    return best;
}

Overall combine(std::vector<RatedPlay> const& plays, Ways const& ways, DifficultyOptions const& o) {
    Overall out;
    auto const& counts = ways.counts;
    out.known = std::any_of(counts.begin(), counts.end(), [](char c) { return c; });
    if (!out.known) return out;

    // The least skill at which the part is passed with the chance `passRate`. It cannot lie outside
    // the ratings of the single types.
    double lo = 1e18, hi = 0;
    for (size_t i = 0; i < plays.size(); ++i) if (counts[i]) {
        lo = std::min(lo, plays[i].difficulty->rating / 10); hi = std::max(hi, plays[i].difficulty->rating / 10);
    }
    auto enough = [&](double skill) {
        double pass = 0;
        sharesFor(plays, ways, o.averagePerson / std::max(skill, 1e-3), o, &pass);
        return pass >= o.passRate;
    };
    if (enough(lo)) hi = lo;
    if (hi > lo) {
        const double from = std::max(lo, 1e-3), to = hi;
        for (int k = 1; k <= kLadder; ++k) if (const double next = rung(from, to, k); k == kLadder || enough(next)) { hi = next; break; } else lo = next;
        for (int k = 0; k < 18; ++k) { const double mid = (lo + hi) / 2; (enough(mid) ? hi : lo) = mid; }
    }
    out.rating = 10 * hi;
    std::vector<double> knew;
    out.shares = sharesFor(plays, ways, o.averagePerson / std::max(hi, 1e-3), o, nullptr, &knew);

    // What sets a type back most against the average player's.
    std::vector<std::array<double, (int)Reason::Count>> parts(plays.size());
    std::array<double, (int)Reason::Count> usual{};
    for (size_t i = 0; i < plays.size(); ++i) if (counts[i]) {
        parts[i] = ways.pulls[i];
        parts[i][(int)Reason::Harder] = ways.options.favour() * std::log(std::max(passChance(*plays[i].difficulty, o.averagePerson / std::max(hi, 1e-3), o), 1e-300));
        const double hidden = sumOf(ways.pulls[i], kFinding);
        for (Reason r : kFinding) parts[i][(int)r] *= hidden < -1e-9 ? std::log(std::max(knew[i], 1e-300)) / hidden : 0;
        for (size_t r = 0; r < usual.size(); ++r) usual[r] += out.shares[i] * parts[i][r];
    }
    out.why.assign(plays.size(), Reason::None);
    double unique = 0;
    for (double u : ways.unique) unique += u;
    for (size_t i = 0; i < plays.size(); ++i) if (counts[i] && out.shares[i] < ways.unique[i] / unique) { // less than an equal chance
        double least = -0.2;
        for (size_t r = 0; r < usual.size(); ++r) if (parts[i][r] - usual[r] < least) { least = parts[i][r] - usual[r]; out.why[i] = (Reason)r; }
    }

    // Diversity of order 1 with similarities (Leinster & Cobbold 2012).
    double information = 0;
    size_t steps = 0, marks = 0;
    for (size_t i = 0; i < plays.size(); ++i) if (out.shares[i] > 0) {
        double common = 0;
        for (size_t j = 0; j < plays.size(); ++j) common += ways.alike[i][j] * out.shares[j];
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
