#include "Mark.hpp"
#include "Physics.hpp"
#include <cstring>

using namespace geode::prelude;

#pragma GCC diagnostic ignored "-Winvalid-offsetof"

namespace {

struct Member { size_t at, size; };
std::vector<Member> const& members() {
#define OF(name) Member{offsetof(PlayLayer, name), sizeof(PlayLayer::name)}
    static const std::vector<Member> all = {OF(m_extraDelta), OF(m_resumeTimer), OF(m_currentStep), OF(m_timePlayed), OF(m_tickIndex), OF(m_clickIndex),
        OF(m_timestamp), OF(m_songTriggerInterval), OF(m_attemptTime), OF(m_currentTime), OF(m_cameraFlip), OF(m_cameraWidthOffset), OF(m_cameraHeightOffset),
        OF(m_freezeStartCamera), OF(m_cameraUnzoomedHeightOffset), OF(m_targetCameraHeightOffset), OF(m_calculateTargetHeightOffset), OF(m_staticCameraShake),
        OF(m_skipCameraShake), OF(m_cameraWidth), OF(m_cameraHeight), OF(m_cameraUnzoomedX), OF(m_halfCameraWidth)};
#undef OF
    return all;
}

// The three random numbers of the game: for triggers, and for how objects vary in area effects.
#if GEODE_COMP_GD_VERSION == 22081 && defined(GEODE_IS_WINDOWS)
uint64_t* seeds(int i) { static constexpr uintptr_t at[] = {0x6c2e90, 0x6c2ee0, 0x6c2ef8}; return reinterpret_cast<uint64_t*>(base::get() + at[i]); }
#else
uint64_t* seeds(int) { return nullptr; }
#endif

std::array<CCNode*, 5> nodesOf(PlayLayer* l) { return {l->m_objectLayer, l->m_groundLayer, l->m_groundLayer2, l->m_middleground, l->m_background}; }

template <class T> void share(std::shared_ptr<T const>& to, T&& now, std::shared_ptr<T const> const* last) {
    if (last && *last && **last == now) to = *last; else to = std::make_shared<T const>(std::move(now));
}

} // namespace

void Mark::seed() { for (int i = 0; i < 3; ++i) if (auto s = seeds(i)) *s = 0x2545F491u + i; }

void Mark::clear() {
    m_checkpoint = nullptr; m_state.reset(); m_players = {}; m_touched.reset(); m_flags.reset(); m_chances.reset();
    m_moved = {}; m_late = {}; m_turned = {}; m_scaled = {}; m_cells = {}; m_area = {}; m_areaDone = {};
}

std::shared_ptr<Mark> Mark::take(PlayLayer* l, int tick, bool down, Mark const* last) {
    busy = true;
    Ref<CheckpointObject> checkpoint = l->createCheckpoint();
    busy = false;
    if (!checkpoint) return nullptr;
    auto m = std::make_shared<Mark>();
    m->tick = tick; m->down = down; m->m_checkpoint = checkpoint;
    m->m_state = std::make_unique<GJGameState>(l->m_gameState);
    play::readBlock(l, m->m_players, down);
    auto touched = std::make_shared<Flight>();
    Flight::Extra extra; play::readExtra(l, extra);
    touched->extra = std::make_shared<Flight::Extra const>(std::move(extra));
    m->m_touched = touched;
    for (auto const& f : members()) { auto at = (uint8_t const*)l + f.at; m->m_layer.insert(m->m_layer.end(), at, at + f.size); }
    const auto nodes = nodesOf(l);
    for (int i = 0; i < 5; ++i) if (auto n = nodes[i]) m->m_nodes[i] = {n->getPosition(), n->getScaleX(), n->getScaleY(), n->getRotation()};

    std::vector<uint8_t> flags, chances;
    const unsigned count = l->m_objects->count();
    flags.reserve(count); chances.reserve(count * 2);
    const int stamp = (int)l->m_gameState.m_commandIndex;
    for (auto o : CCArrayExt<GameObject*>(l->m_objects)) {
        const uint16_t chance = (uint16_t)o->m_varianceIndex;
        chances.push_back((uint8_t)chance); chances.push_back((uint8_t)(chance >> 8));
        uint8_t f = (o->m_shouldUseOuterOb ? 1 : 0) | (o->m_isDisabled ? 2 : 0) | (o->m_isDisabled2 ? 4 : 0);
        if (play::usable(o)) { auto e = static_cast<EnhancedGameObject*>(o); f |= (e->m_activated ? 8 : 0) | (e->m_activatedByPlayer1 ? 16 : 0) | (e->m_activatedByPlayer2 ? 32 : 0); }
        flags.push_back(f);
        const CCPoint node{o->getPositionX(), o->getPositionY()};
        if (node.x != (float)o->m_positionX || node.y != (float)o->m_positionY) m->m_late.push_back({o, node});
        if (o->m_rotationXOffset != 0 || o->m_rotationYOffset != 0) m->m_turned.push_back({o, {o->getRotationX(), o->getRotationY()}});
        if (const CCPoint scale{o->getScaleX(), o->getScaleY()}; scale.x != o->m_scaleX || scale.y != o->m_scaleY) m->m_scaled.push_back({o, scale});
        float const* offsets = &o->m_positionXOffset;
        if (o->m_unk4C8 != stamp && std::all_of(offsets, offsets + 10, [](float v) { return v == 0; })) continue;
        Moved moved{o, {}, o->m_positionX, o->m_positionY, o->m_scaleX, o->m_scaleY, o->m_unk4C8, o->m_unk508};
        std::memcpy(moved.offsets, offsets, sizeof moved.offsets);
        m->m_moved.push_back(moved);
        m->m_cells.push_back({o, o->m_outerSectionIndex, o->m_middleSectionIndex});
    }
    share(m->m_flags, std::move(flags), last ? &last->m_flags : nullptr);
    share(m->m_chances, std::move(chances), last ? &last->m_chances : nullptr);
    for (int k = 0; k < 2; ++k) for (float h : (k ? l->m_player2 : l->m_player1)->m_playerFollowFloats) m->m_heights[k].push_back(h);
    for (int i = 0; i < l->m_areaObjectsCount && i < (int)l->m_areaObjects.size(); ++i) m->m_area.push_back(l->m_areaObjects[i]);
    for (int i = 0; i < l->m_processedAreaObjectsCount && i < (int)l->m_processedAreaObjects.size(); ++i) m->m_areaDone.push_back(l->m_processedAreaObjects[i]);
    m->m_areaIndex = l->m_areaObjectsIndex; m->m_areaDoneIndex = l->m_processedAreaObjectsIndex;
    for (int i = 0; i < 3; ++i) if (auto s = seeds(i)) m->m_seeds[i] = *s;
    m->m_seed = l->m_randomSeed;
    m->m_damageVerified = l->m_damageVerified;
    return m;
}

void Mark::load(PlayLayer* l) const {
    // The last one in the list is where the game goes back to. The user's own ones stay.
    busy = true;
    auto all = l->m_checkpointArray;
    all->addObject(m_checkpoint);
#if GEODE_COMP_GD_VERSION < 22090
    auto current = l->m_currentCheckpoint;
#endif
    l->resetLevel();
#if GEODE_COMP_GD_VERSION < 22090
    if (current && l->m_currentCheckpoint != current) current->retain(); // whether or not the game counts this one
    l->m_currentCheckpoint = current;
#endif
    all->removeObject(m_checkpoint);
    busy = false;

    l->m_queuedButtons.clear();
    l->m_gameState = *m_state;
    play::writeBlock(l, m_players);
    play::keep(l);
    play::writeExtra(l, *m_touched->extra);
    l->m_damageVerified = m_damageVerified;
    size_t from = 0;
    for (auto const& f : members()) { std::memcpy((uint8_t*)l + f.at, m_layer.data() + from, f.size); from += f.size; }
    const auto nodes = nodesOf(l);
    for (int i = 0; i < 5; ++i) if (auto n = nodes[i]) { n->setPosition(m_nodes[i].position); n->setScaleX(m_nodes[i].scaleX); n->setScaleY(m_nodes[i].scaleY); n->setRotation(m_nodes[i].rotation); }

    for (auto const& m : m_moved) {
        auto o = m.object;
        std::memcpy(&o->m_positionXOffset, m.offsets, sizeof m.offsets);
        o->m_positionX = m.x; o->m_positionY = m.y; o->m_scaleX = m.scaleX; o->m_scaleY = m.scaleY; o->m_unk4C8 = m.stamp; o->m_unk508 = m.skip;
        o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true;
    }
    for (auto const& c : m_cells) play::bucket(l, c.object, c.column, c.row);
    size_t i = 0;
    auto scaled = m_scaled.begin();
    auto const& flags = *m_flags; auto const& chances = *m_chances;
    for (auto o : CCArrayExt<GameObject*>(l->m_objects)) {
        if (i >= flags.size()) break;
        o->m_varianceIndex = (short)(uint16_t)(chances[i * 2] | chances[i * 2 + 1] << 8);
        const uint8_t f = flags[i++];
        if (const bool outer = f & 1; o->m_shouldUseOuterOb != outer) { o->m_shouldUseOuterOb = outer; o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true; }
        o->m_isDisabled = f & 2; o->m_isDisabled2 = f & 4;
        if (play::usable(o)) { auto e = static_cast<EnhancedGameObject*>(o); e->m_activated = f & 8; e->m_activatedByPlayer1 = f & 16; e->m_activatedByPlayer2 = f & 32; }
        // An orb that has just been used is drawn larger for a while, and a restart leaves it like that.
        CCPoint scale{o->m_scaleX, o->m_scaleY};
        if (scaled != m_scaled.end() && scaled->first == o) scale = (scaled++)->second;
        if (o->getScaleX() != scale.x) { o->CCSprite::setScaleX(scale.x); o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true; }
        if (o->getScaleY() != scale.y) { o->CCSprite::setScaleY(scale.y); o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true; }
        const CCPoint at{(float)o->m_positionX, (float)o->m_positionY};
        if (o->getPositionX() != at.x || o->getPositionY() != at.y) o->CCSprite::setPosition(at);
    }
    for (auto const& [o, at] : m_late) o->CCSprite::setPosition(at);
    for (auto const& [o, turn] : m_turned) { if (o->getRotationX() != turn.x) o->CCSprite::setRotationX(turn.x); if (o->getRotationY() != turn.y) o->CCSprite::setRotationY(turn.y); }
    for (int k = 0; k < 2; ++k) {
        auto& heights = (k ? l->m_player2 : l->m_player1)->m_playerFollowFloats;
        heights.clear();
        for (float h : m_heights[k]) heights.push_back(h);
    }
    auto list = [](auto& to, std::vector<GameObject*> const& in, int& count) {
        count = (int)std::min(in.size(), (size_t)to.size());
        for (int i = 0; i < count; ++i) to[i] = in[i];
    };
    list(l->m_areaObjects, m_area, l->m_areaObjectsCount); l->m_areaObjectsIndex = m_areaIndex;
    list(l->m_processedAreaObjects, m_areaDone, l->m_processedAreaObjectsCount); l->m_processedAreaObjectsIndex = m_areaDoneIndex;
    for (int k = 0; k < 3; ++k) if (auto s = seeds(k)) *s = m_seeds[k];
    l->m_randomSeed = m_seed;
}
