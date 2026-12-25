#include "Sight.hpp"
#include <algorithm>
#include <cmath>

namespace gdp {

void Screen::draw(int object, int tick, float clear) {
    if ((int)drawn.size() <= object) drawn.resize(object + 1);
    clear = std::round(std::clamp(clear, 0.f, 1.f) * 32) / 32; // few keys while something fades
    auto& keys = drawn[object];
    if (keys.empty() || keys.back().second != clear) keys.push_back({tick, clear});
}

Sight::Sight(World const& world, Physics const& physics, Section const& section, std::vector<PathPoint> const& path, Screen const* screen, SightOptions const& options)
    : m_world(world), m_physics(physics), m_section(section), m_path(path), m_screen(screen), m_options(options) {
    for (size_t i = 0; i < world.objects.size(); ++i) m_index.push_back({world.objects[i].uid, (int)i});
    std::sort(m_index.begin(), m_index.end());
}

int Sight::indexOf(int uid) const {
    auto it = std::lower_bound(m_index.begin(), m_index.end(), std::pair{uid, -1});
    return it != m_index.end() && it->first == uid ? it->second : -1;
}

View Sight::viewAt(int tick) const {
    auto const& icon = m_path[std::clamp(tick, 0, (int)m_path.size() - 1)];
    auto const& p = m_section.start.p1;
    // Before the part starts the player is taken to have come at the same speed.
    const float back = std::min(tick, 0) * m_physics.xSpeed[icon.speed] * 60 / kTps * p.ahead();
    const float x = icon.x + (p.sideways ? 0 : back), y = icon.y + (p.sideways ? back : 0);
    if (!m_screen || m_screen->views.empty()) {
        // Only the direction of the movement is known to matter here.
        auto const& next = m_path[std::clamp(tick + 1, 1, (int)m_path.size() - 1)];
        auto const& now = m_path[std::clamp(tick, 0, (int)m_path.size() - 2)];
        const bool up = std::fabs(next.x - now.x) < 1e-4f && std::fabs(next.y - now.y) > 1e-4f;
        const float way = up ? (next.y > now.y ? 1.f : -1.f) : next.x < now.x - 1e-4f ? -1.f : 1.f;
        View v{x, y, 1e6f, 1e6f};
        (up ? v.y : v.x) += way * (m_options.ahead - 1e6f);
        return v;
    }
    View v = m_screen->views[std::clamp(tick, 0, (int)m_screen->views.size() - 1)];
    v.x += p.sideways ? 0 : back; v.y += p.sideways ? back : 0;
    const float c = std::cos(v.angle), s = std::sin(v.angle);
    float right = (x - v.x) * c + (y - v.y) * s, up = -(x - v.x) * s + (y - v.y) * c; // the icon in the picture
    auto over = [&](float at, float half) { const float room = std::max(half - m_options.margin, half / 2); return at - std::clamp(at, -room, room); };
    right = over(right, v.halfWidth); up = over(up, v.halfHeight);
    v.x += right * c - up * s; v.y += right * s + up * c;
    return v;
}

double Sight::clear(Target const& target, int tick, Activations const& acts) const {
    const View v = viewAt(tick);
    double clear = v.icon;
    float x = target.x, y = target.y;
    if (target.object >= 0) {
        const int first = m_section.startTick;
        Object const& o = m_world.objects[target.object];
        const bool moves = !m_world.tracks[target.object].keys.empty() || !m_world.effects[target.object].empty();
        if (moves) {
            Object now = o, was = o, then = o;
            const int at = first + std::max(tick, 0);
            if (!m_world.place(target.object, at, acts, now)) return 0;
            m_world.place(target.object, std::max(first, at - Screen::kStride), acts, was);
            m_world.place(target.object, first + target.tick, acts, then);
            // The player expects it to go on the way it moves. Where that leads to the wrong place, what is
            // seen now says little about the obstacle to come.
            const float left = (float)std::max(0, target.tick - std::max(tick, 0)) / Screen::kStride;
            const double off = std::hypot(now.x + (now.x - was.x) * left - then.x, now.y + (now.y - was.y) * left - then.y) / m_options.place;
            clear *= std::exp(-off * off);
            x += now.x - then.x; y += now.y - then.y;
        }
        if (m_screen && target.object < (int)m_screen->drawn.size() && !m_screen->drawn[target.object].empty()) {
            // Something that only a trigger of the player brings in was not there during the scan.
            const bool there = !moves || m_world.tracks[target.object].keys.empty() || m_world.tracks[target.object].at(first + std::max(tick, 0)).on;
            if (there) {
                auto const& keys = m_screen->drawn[target.object];
                auto it = std::upper_bound(keys.begin(), keys.end(), tick, [](int t, auto const& k) { return t < k.first; });
                clear *= std::pow(it == keys.begin() ? it->second : std::prev(it)->second, m_options.dim);
            }
        }
    }
    const float c = std::cos(v.angle), s = std::sin(v.angle), half = m_options.detail / 2;
    auto inside = [&](float at, float edge) { return std::clamp((edge + half - std::fabs(at)) / (2 * half), 0.f, 1.f); };
    return clear * inside((x - v.x) * c + (y - v.y) * s, v.halfWidth) * inside(-(x - v.x) * s + (y - v.y) * c, v.halfHeight);
}

double Sight::seen(Target const& target, int tick, Activations const& acts) const {
    constexpr int kStep = 4;
    double sum = 0;
    for (int t = tick; t > tick - m_options.before * kTps; t -= kStep) sum += clear(target, t, acts);
    return sum * kStep / kTps;
}

} // namespace gdp
