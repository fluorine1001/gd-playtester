#include "Song.hpp"
#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

namespace gdp {
namespace {

void fft(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const float angle = -2 * std::numbers::pi_v<float> / (float)len;
        std::vector<std::complex<float>> turn(len / 2);
        for (size_t k = 0; k < len / 2; ++k) turn[k] = std::polar(1.f, angle * (float)k);
        for (size_t i = 0; i < n; i += len)
            for (size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k], v = a[i + k + len / 2] * turn[k];
                a[i + k] = u + v; a[i + k + len / 2] = u - v;
            }
    }
}

} // namespace

std::vector<double> findOnsets(std::vector<float> const& mono, double rate) {
    std::vector<double> onsets;
    if (rate <= 0) return onsets;
    size_t size = 256;
    while (size < rate * 0.023) size *= 2; // about 23 ms: 1024 samples at 44.1 kHz
    const double hop = rate / 200;         // 5 ms
    if (mono.size() < size * 2) return onsets;

    std::vector<float> window(size);
    for (size_t i = 0; i < size; ++i) window[i] = 0.5f - 0.5f * std::cos(2 * std::numbers::pi_v<float> * (float)i / (float)(size - 1));
    const size_t frames = (size_t)((double)(mono.size() - size) / hop) + 1;
    // Compare with two frames earlier: neighbouring frames overlap too much.
    std::vector<std::vector<float>> levels(frames);
    std::vector<float> flux(frames, 0.f);
    std::vector<std::complex<float>> buffer(size);
    for (size_t f = 0; f < frames; ++f) {
        const size_t from = (size_t)((double)f * hop);
        for (size_t i = 0; i < size; ++i) buffer[i] = mono[from + i] * window[i];
        fft(buffer);
        levels[f].resize(size / 2);
        for (size_t k = 0; k < size / 2; ++k) levels[f][k] = std::log10(1 + std::abs(buffer[k]));
        if (f < 2) continue;
        for (size_t k = 0; k < size / 2; ++k) flux[f] += std::max(0.f, levels[f][k] - levels[f - 2][k]);
        levels[f - 2] = {};
    }
    const float top = *std::max_element(flux.begin(), flux.end());
    if (top <= 1e-4f) return onsets;

    double last = -1;
    for (int f = 2; f < (int)frames; ++f) {
        float most = 0, sum = 0; int count = 0;
        for (int k = std::max(0, f - 6); k <= std::min((int)frames - 1, f + 6); ++k) most = std::max(most, flux[k]); // 30 ms
        for (int k = std::max(0, f - 20); k <= std::min((int)frames - 1, f + 14); ++k) { sum += flux[k]; ++count; }  // 100, 70 ms
        if (flux[f] < most || flux[f] < sum / (float)count + 0.04f * top) continue;
        // The rise lies between the two compared frames.
        const double time = ((double)(f - 1) * hop + (double)size / 2) / rate;
        if (time - last > 0.03) onsets.push_back(last = time);
    }
    return onsets;
}

} // namespace gdp
