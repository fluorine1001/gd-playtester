#include "Watch.hpp"
#include <algorithm>
#include <cmath>
#include <unordered_map>

using namespace geode::prelude;

namespace {
constexpr float kCell = 120.f, kReach = 300.f, kPlace = 30.f;
constexpr size_t kCovers = 8;

// How strongly the sprites of an object are drawn, 0-1.
float drawn(GameObject* obj) {
    if (obj->m_isGroupDisabled || obj->m_isHide || !obj->isVisible()) return 0;
    int opacity = obj->getOpacity();
    if (obj->m_colorSprite) opacity = std::max(opacity, (int)obj->m_colorSprite->getOpacity());
    return opacity / 255.f;
}

long long cellOf(float x, float y) { return ((long long)std::floor(x / kCell) << 32) + (long long)std::floor(y / kCell); }
}

void Watch::add(GameObject* object, int index, gdp::Object const& o) {
    using enum gdp::Kind;
    switch (o.kind) {
        case Solid: case Hazard: case AnimatedHazard: case Slope: case Breakable:
        case YellowOrb: case PinkOrb: case RedOrb: case GravityOrb: case GreenOrb: case BlackOrb: case DashOrb: case GravityDashOrb:
        case SpiderOrb: case TeleportOrb: case TriggerOrb:
            m_obstacles.push_back({object, index, {}});
        default: break;
    }
}

void Watch::begin(PlayLayer* layer) {
    std::unordered_map<long long, std::vector<GameObject*>> cells;
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        if (!obj || obj == layer->m_anticheatSpike || obj->m_isInvisible || obj->m_isHide || typeinfo_cast<EffectGameObject*>(obj)) continue;
        cells[cellOf((float)obj->m_positionX, (float)obj->m_positionY)].push_back(obj);
    }
    for (auto& o : m_obstacles) {
        CCRect const own = o.object->getObjectTextureRect();
        const float x = (float)o.object->m_positionX, y = (float)o.object->m_positionY, area = own.size.width * own.size.height;
        if (area <= 0) continue;
        for (float cx = x - kReach; cx <= x + kReach; cx += kCell) for (float cy = y - kReach; cy <= y + kReach; cy += kCell) {
            auto cell = cells.find(cellOf(cx, cy));
            if (cell == cells.end()) continue;
            for (auto obj : cell->second) if (obj != o.object) {
                CCRect const r = obj->getObjectTextureRect();
                const float w = std::min(own.getMaxX(), r.getMaxX()) - std::max(own.getMinX(), r.getMinX());
                const float h = std::min(own.getMaxY(), r.getMaxY()) - std::max(own.getMinY(), r.getMinY());
                if (w <= 0 || h <= 0) continue;
                const float fit = w * h / std::sqrt(area * r.size.width * r.size.height); // 1 for the same shape
                if (fit > 0.05f) o.covers.push_back({obj, std::min(fit, 1.f), (float)obj->m_positionX - x, (float)obj->m_positionY - y});
            }
        }
        std::sort(o.covers.begin(), o.covers.end(), [](Cover const& a, Cover const& b) { return a.fit > b.fit; });
        if (o.covers.size() > kCovers) o.covers.resize(kCovers);
    }
}

void Watch::step(PlayLayer* layer) {
    const auto size = CCDirector::get()->getWinSize();
    auto objects = layer->m_objectLayer;
    const CCPoint a = objects->convertToNodeSpace({0, 0}), b = objects->convertToNodeSpace({size.width, 0}), c = objects->convertToNodeSpace({0, size.height});
    auto icon = layer->m_player1;
    gdp::View v;
    v.x = (b.x + c.x) / 2; v.y = (b.y + c.y) / 2;
    v.halfWidth = ccpDistance(a, b) / 2; v.halfHeight = ccpDistance(a, c) / 2;
    v.angle = std::atan((b.y - a.y) / (std::fabs(b.x - a.x) > 0.01f ? b.x - a.x : 0.01f)); // the same for a mirrored picture
    v.icon = icon->isVisible() && !icon->m_isHidden ? 1.f : 0.f;
    const int tick = (int)m_screen.views.size();
    m_screen.views.push_back(v);
    const float reach = std::hypot(v.halfWidth, v.halfHeight);
    m_inside += std::hypot(icon->m_position.x - v.x, icon->m_position.y - v.y) < reach && reach > 100 && reach < 5000;
    if (tick % gdp::Screen::kStride) return;
    for (auto const& o : m_obstacles) {
        const float x = (float)o.object->m_positionX, y = (float)o.object->m_positionY;
        if (std::fabs(x - v.x) > reach || std::fabs(y - v.y) > reach) continue;
        float hidden = 1 - drawn(o.object);
        for (auto const& cover : o.covers) {
            if (hidden < 0.02f) break;
            const float off = std::hypot((float)cover.object->m_positionX - x - cover.dx, (float)cover.object->m_positionY - y - cover.dy) / kPlace;
            hidden *= 1 - cover.fit * std::exp(-off * off) * drawn(cover.object);
        }
        m_anything |= hidden < 0.5f;
        m_screen.draw(o.index, tick, 1 - hidden);
    }
}

// A recording that contradicts itself is worse than none: without one the usual view is assumed.
gdp::Screen Watch::finish() {
    log::info("screen: icon inside for {} of {} steps, {} obstacles, {}", m_inside, m_screen.views.size(), m_obstacles.size(), m_anything ? "drawn" : "nothing drawn");
    if (m_inside * 2 < (int)m_screen.views.size()) m_screen.views.clear();
    if (!m_anything) m_screen.drawn.clear();
    return std::move(m_screen);
}
