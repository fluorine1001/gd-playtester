#include "Physics.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <set>

using namespace geode::prelude;
using gdp::EventKind; using gdp::Kind;
using Extra = Flight::Extra;
using Place = Recording::Place;

#pragma GCC diagnostic ignored "-Winvalid-offsetof"

// Names that differ between the versions of the game.
#if GEODE_COMP_GD_VERSION >= 22090
#define USED_RINGS m_usedRings
#define FORCES m_touchedForceIds
#define LAST_ROTATION m_lastRotation
#define LAST_POSITION m_lastPlayerPos
#define MAX_PORTAL_Y m_maxPortalY
#define SYNC_STEP m_reverseSyncStep
#else
#define USED_RINGS m_ringRelatedSet
#define FORCES m_jumpPadRelated
#define LAST_ROTATION m_unkUnused3
#define LAST_POSITION m_shipRotation
#define MAX_PORTAL_Y m_unkUint17
#define SYNC_STEP m_maybeReverseAcceleration
#endif

namespace {

constexpr unsigned kHeld = 1u << 20;     // references that keep the objects of the level alive meanwhile
constexpr float kCell = 100, kNear = 300; // the game looks at the squares of 100 units around the player

struct Nodes { float x, y, turnX, turnY, scaleX, scaleY; int held, down; }; // of a player, stored in front of its members
static_assert(sizeof(Nodes) % 8 == 0);
struct Field { const char* name; int from, size, at; bool real; }; // in the object, and in the block

// Neighbouring members are copied together.
struct Layout {
    std::vector<Field> player, own, world;
    struct Run { int from, size, at; };
    std::vector<Run> playerRuns, worldRuns;
    int playerWords = 0, ownWords = 0, worldBytes = 0;
    int words() const { return 2 * playerWords + ownWords; }

    static std::vector<Run> runs(std::vector<Field> const& fields) {
        std::vector<Run> out;
        for (auto const& f : fields) {
            if (!out.empty() && out.back().from + out.back().size == f.from && out.back().at + out.back().size == f.at) out.back().size += f.size;
            else out.push_back({f.from, f.size, f.at});
        }
        return out;
    }
    static int arrange(std::vector<Field>& fields, int at, bool apart) {
        std::sort(fields.begin(), fields.end(), [](Field const& a, Field const& b) { return a.from < b.from; });
        int end = -1;
        for (auto& f : fields) {
            // What is next to each other in the game stays so here.
            if (apart) at = (at + 7) & ~7; else if (f.from != end) at = (at + 3) & ~3;
            f.at = at; at += f.size; end = f.from + f.size;
        }
        return (at + 7) & ~7;
    }
    Layout() {
#define OF(type, name) {#name, (int)offsetof(type, name), (int)sizeof(type::name), 0, std::is_floating_point_v<decltype(type::name)>}
#define PLAYER(name) player.push_back(OF(PlayerObject, name));
#define BASE(name) player.push_back(OF(GameObject, name));
#define LINK(name) player.push_back(OF(PlayerObject, name));
#define WORLD(name) world.push_back(OF(GJGameState, name));
#define OWN(name) own.push_back(OF(GJGameState, name));
#include "Members.inc"
#undef PLAYER
#undef BASE
#undef LINK
#undef WORLD
#undef OWN
#undef OF
        playerWords = arrange(player, sizeof(Nodes), false) / 8;
        ownWords = arrange(own, 0, true) / 8;
        worldBytes = arrange(world, 0, false);
        playerRuns = runs(player); worldRuns = runs(world);
    }
};
Layout const& layout() { static const Layout l; return l; }

template <class Runs> void gather(void const* object, Runs const& runs, void* block) {
    for (auto const& r : runs) std::memcpy((char*)block + r.at, (char const*)object + r.from, r.size);
}
template <class Runs> void scatter(void* object, Runs const& runs, void const* block) {
    for (auto const& r : runs) std::memcpy((char*)object + r.from, (char const*)block + r.at, r.size);
}

PlayerObject* playerOf(GJBaseGameLayer* layer, int k) { return k ? layer->m_player2 : layer->m_player1; }

bool holds(PlayerObject* p) { auto it = p->m_holdingButtons.find(1); return it != p->m_holdingButtons.end() && it->second; }

// Moves the node alone; what the classes of the game do on top of it is part of the members.
void moveNode(CCSprite* node, float x, float y) { if (node->getPositionX() != x || node->getPositionY() != y) node->CCSprite::setPosition(CCPoint{x, y}); }
void turnNode(CCSprite* node, float x, float y) {
    if (node->getRotationX() != x) node->CCSprite::setRotationX(x);
    if (node->getRotationY() != y) node->CCSprite::setRotationY(y);
}
void scaleNode(CCSprite* node, float x, float y) {
    if (node->getScaleX() != x) node->CCSprite::setScaleX(x);
    if (node->getScaleY() != y) node->CCSprite::setScaleY(y);
}

void readBlock(GJBaseGameLayer* layer, std::vector<uint64_t>& block, bool down) {
    auto const& l = layout();
    block.assign(l.words(), 0);
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(layer, k);
        auto at = block.data() + k * l.playerWords;
        const Nodes n{p->getPositionX(), p->getPositionY(), p->getRotationX(), p->getRotationY(), p->getScaleX(), p->getScaleY(), holds(p), down};
        std::memcpy(at, &n, sizeof n);
        gather(p, l.playerRuns, at);
    }
    for (auto const& f : l.own) std::memcpy((char*)(block.data() + 2 * l.playerWords) + f.at, (char const*)&layer->m_gameState + f.from, f.size);
}

void writeBlock(GJBaseGameLayer* layer, std::vector<uint64_t> const& block) {
    auto const& l = layout();
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(layer, k);
        auto at = block.data() + k * l.playerWords;
        Nodes n; std::memcpy(&n, at, sizeof n);
        moveNode(p, n.x, n.y); turnNode(p, n.turnX, n.turnY); scaleNode(p, n.scaleX, n.scaleY);
        scatter(p, l.playerRuns, at);
        if (holds(p) != (bool)n.held) p->m_holdingButtons[1] = n.held;
        p->m_isObjectRectDirty = p->m_isOrientedBoxDirty = true;
    }
    for (auto const& f : l.own) std::memcpy((char*)&layer->m_gameState + f.from, (char const*)(block.data() + 2 * l.playerWords) + f.at, f.size);
}

void readExtra(GJBaseGameLayer* layer, Extra& e) {
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(layer, k);
        auto ids = [](auto const& set, std::vector<int>& out) { out.clear(); for (int id : set) out.push_back(id); std::sort(out.begin(), out.end()); };
        ids(p->m_touchedRings, e.touched[k]); ids(p->USED_RINGS, e.used[k]);
        e.forces[k].clear(); for (auto const& [id, on] : p->FORCES) e.forces[k].push_back({id, on});
        e.touching[k].clear();
        if (p->m_touchingRings) for (unsigned i = 0; i < p->m_touchingRings->count(); ++i) e.touching[k].push_back(static_cast<GameObject*>(p->m_touchingRings->objectAtIndex(i)));
    }
    e.activated.clear();
    for (auto const& [key, when] : layer->m_gameState.m_activatedObjectIDs) e.activated.push_back({key.first, key.second, when});
}

void writeExtra(GJBaseGameLayer* layer, Extra const& e) {
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(layer, k);
        auto ids = [](auto& set, std::vector<int> const& in) { if (!set.empty()) set.clear(); for (int id : in) set.insert(id); };
        ids(p->m_touchedRings, e.touched[k]); ids(p->USED_RINGS, e.used[k]);
        if (!p->FORCES.empty()) p->FORCES.clear();
        for (auto const& [id, on] : e.forces[k]) p->FORCES[id] = on;
        if (p->m_touchingRings) {
            if (p->m_touchingRings->count()) p->m_touchingRings->removeAllObjects();
            for (auto o : e.touching[k]) p->m_touchingRings->addObject(o);
        }
    }
    auto& activated = layer->m_gameState.m_activatedObjectIDs;
    if (!activated.empty()) activated.clear();
    for (auto const& a : e.activated) activated.insert(std::pair<const std::pair<int, int>, int>({a[0], a[1]}, a[2]));
}

gdp::ShotPtr pack(std::vector<uint64_t> const& block, std::vector<uint64_t> const& common, std::shared_ptr<Extra const> extra) {
    auto f = std::make_shared<Flight>();
    f->bits.assign((block.size() + 63) / 64, 0);
    size_t n = 0;
    for (size_t i = 0; i < block.size(); ++i) if (block[i] != common[i]) { f->bits[i / 64] |= 1ull << (i % 64); ++n; }
    f->words.reserve(n);
    for (size_t i = 0; i < block.size(); ++i) if (block[i] != common[i]) f->words.push_back(block[i]);
    f->extra = std::move(extra);
    return f;
}

void unpack(Flight const& f, std::vector<uint64_t> const& common, std::vector<uint64_t>& block) {
    block = common;
    size_t n = 0;
    for (size_t w = 0; w < f.bits.size(); ++w)
        for (uint64_t b = f.bits[w]; b; b &= b - 1) block[w * 64 + std::countr_zero(b)] = f.words[n++];
}

Place readPlace(GameObject* o) {
    Place p;
    p.x = o->m_positionX; p.y = o->m_positionY; p.xOffset = o->m_positionXOffset; p.yOffset = o->m_positionYOffset;
    p.xPlain = o->m_unmodifiedPositionX; p.yPlain = o->m_unmodifiedPositionY; p.turnX = o->m_rotationXOffset; p.turnY = o->m_rotationYOffset;
    p.xScale = o->m_scaleXOffset; p.yScale = o->m_scaleYOffset;
    p.nodeX = o->getPositionX(); p.nodeY = o->getPositionY(); p.rotationX = o->getRotationX(); p.rotationY = o->getRotationY();
    p.scaleX = o->getScaleX(); p.scaleY = o->getScaleY();
    p.last = o->m_lastPosition; p.box = o->m_boxOffset; p.hasBox = o->m_boxOffsetCalculated;
    p.late = o->m_isObjectPosDirty; p.plainLate = o->m_isUnmodifiedPosDirty;
    p.off = o->m_isGroupDisabled; p.offFor = o->m_isGroupDisabledTemp; p.gone = o->m_isDisabled; p.goneToo = o->m_isDisabled2;
    p.flipX = o->m_isFlipX; p.flipY = o->m_isFlipY;
    return p;
}

gdp::Mode modeNow(PlayerObject* p) {
    return p->m_isShip ? gdp::Mode::Ship : p->m_isBird ? gdp::Mode::Ufo : p->m_isBall ? gdp::Mode::Ball : p->m_isDart ? gdp::Mode::Wave
         : p->m_isRobot ? gdp::Mode::Robot : p->m_isSpider ? gdp::Mode::Spider : p->m_isSwing ? gdp::Mode::Swing : gdp::Mode::Cube;
}

} // namespace

bool Place::operator==(Place const& o) const {
    return x == o.x && y == o.y && xOffset == o.xOffset && yOffset == o.yOffset && xPlain == o.xPlain && yPlain == o.yPlain && turnX == o.turnX && turnY == o.turnY
        && xScale == o.xScale && yScale == o.yScale && nodeX == o.nodeX && nodeY == o.nodeY && rotationX == o.rotationX && rotationY == o.rotationY
        && scaleX == o.scaleX && scaleY == o.scaleY && last.x == o.last.x && last.y == o.last.y && box.x == o.box.x && box.y == o.box.y && hasBox == o.hasBox
        && late == o.late && plainLate == o.plainLate && off == o.off && offFor == o.offFor && gone == o.gone && goneToo == o.goneToo && flipX == o.flipX && flipY == o.flipY;
}

// ---- recording ---------------------------------------------------------------------------------------

Recording* Recording::active = nullptr;

void Recording::begin(PlayLayer* layer, std::vector<std::pair<GameObject*, int>> const& list) {
    *this = {};
    for (auto o : CCArrayExt<GameObject*>(layer->m_objects)) if (o && (o->m_isDisabled || o->m_isDisabled2)) gone.push_back(o);
    std::sort(gone.begin(), gone.end());
    for (auto [object, index] : list) {
        CCRect const& r = object->getObjectRect();
        things.push_back({object, index, std::max(r.size.width, r.size.height) / 2, {}});
    }
}

void Recording::startTrial(bool world) {
    m_on = true; m_world = world; m_tick = 0; m_after.clear();
    trials.push_back({});
}

void Recording::finish() {
    m_on = false;
    while (!steps.empty() && (!steps.back().seen || steps.back().update == 0 || steps.back().collide == 0)) steps.pop_back();
    if (steps.empty()) problem = "nothing was recorded";
    for (auto const& s : steps) if (!s.seen) problem = "steps are missing";
}

void Recording::step(PlayLayer* layer, int tick, bool button) {
    if (!m_on || !problem.empty()) return;
    m_tick = tick;
    std::vector<uint64_t> block; readBlock(layer, block, button);
    Extra extra; readExtra(layer, extra);
    if (common.empty()) common = block;
    auto shared = extra.empty() ? nullptr : std::make_shared<Extra const>(std::move(extra));
    auto shot = pack(block, common, std::move(shared));
    if (!start) start = shot;
    auto& trial = trials.back();
    trial.buttons.resize(tick + 1); trial.deaths.resize(tick + 1); trial.seen.resize(tick + 1);
    trial.seen[tick] = std::move(shot);
    auto p = layer->m_player1;
    trial.settled.push_back(tick == 0 || (p->m_position.x == p->getPositionX() && p->m_position.y == p->getPositionY()));
    if (!m_world) return;
    steps.resize(tick + 1);
    auto& s = steps[tick];
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(layer, k);
        s.time[k] = p->m_totalTime; s.gravity[k] = p->m_gravityMod; s.locked[k] = p->m_controlsDisabled;
    }
}

// All that moves has moved, and the player comes next.
void Recording::phase(PlayLayer* layer, float inner) {
    auto s = now();
    if (!s || s->seen || !problem.empty()) return;
    s->seen = true; s->inner = inner;
    auto const& l = layout();
    s->world.resize(l.worldBytes);
    gather(&layer->m_gameState, l.worldRuns, s->world.data());
    s->ground[0] = layer->m_groundLayer ? layer->m_groundLayer->getPositionY() : 0;
    s->ground[1] = layer->m_groundLayer2 ? layer->m_groundLayer2->getPositionY() : 0;
    if (!m_after.empty()) for (size_t i = 0; i < l.own.size(); ++i) {
        auto const& f = l.own[i];
        uint64_t v = 0; std::memcpy(&v, (char const*)&layer->m_gameState + f.from, f.size);
        if (v != m_after[i] && f.from != (int)offsetof(GJGameState, MAX_PORTAL_Y) && f.from != (int)offsetof(GJGameState, m_timeModRelated)
            && f.from != (int)offsetof(GJGameState, m_timeModRelated2)) s->own.push_back({(int)i, v});
    }
    const float x = layer->m_player1->getPositionX();
    for (auto& t : things) {
        const bool nearby = std::fabs((float)t.object->m_positionX - x) < 900 + t.reach;
        if (!nearby && !t.nearby && !t.places.empty()) continue;
        const Place p = readPlace(t.object);
        if (t.places.empty() || !(t.places.back().second == p)) {
            t.places.push_back({m_tick, p});
            if ((m_stored += sizeof p) > (size_t)1 << 30) { problem = "too much moves"; things.clear(); return; }
        }
        t.nearby = nearby;
    }
}

void Recording::collided(PlayLayer* layer, float dt, bool ignore) {
    auto s = now();
    if (!s) return;
    s->collide = dt; s->ignore = ignore;
    auto const& l = layout();
    m_after.assign(l.own.size(), 0);
    for (size_t i = 0; i < l.own.size(); ++i) std::memcpy(&m_after[i], (char const*)&layer->m_gameState + l.own[i].from, l.own[i].size);
}

// ---- flying ------------------------------------------------------------------------------------------

Physics* Physics::active = nullptr;

Physics::Physics(PlayLayer* layer, gdp::Simulator const& like, gdp::World const& world, std::shared_ptr<Recording const> recording)
    : Game(like), m_layer(layer), m_world(world), m_rec(std::move(recording)) {
    std::set<int> uids;
    std::set<GameObject*> own;
    for (auto const& t : m_rec->things) own.insert(t.object);
    for (auto const& o : world.objects) { uids.insert(o.uid); m_kinds.emplace(o.uid, o.kind); }
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        if (!obj) continue;
        m_all.push_back(obj);
        if (!own.contains(obj)) m_still.push_back({obj, std::binary_search(m_rec->gone.begin(), m_rec->gone.end(), obj)});
        if (!uids.contains(obj->m_uniqueID)) continue;
        if (auto e = typeinfo_cast<EnhancedGameObject*>(obj)) m_usable.push_back(e);
        if (obj->m_objectID != 1917 && obj->m_objectID != 2900) continue;
        if (auto e = typeinfo_cast<EffectGameObject*>(obj); e && !e->m_isTouchTriggered && !e->m_isSpawnTriggered) m_gates.push_back({e, (float)e->m_positionX});
    }
    auto const& things = m_rec->things;
    m_spots.resize(things.size()); m_cursor.assign(things.size(), 0); m_special.assign(things.size(), 0);
    float left = 1e9f, right = -1e9f; size_t move = 0;
    std::vector<std::pair<float, float>> spans;
    for (auto const& t : things) {
        float a = 1e9f, b = -1e9f;
        for (auto const& [tick, p] : t.places) { a = std::min({a, (float)p.x, p.nodeX}); b = std::max({b, (float)p.x, p.nodeX}); }
        if (a <= b) { a -= kNear + t.reach; b += kNear + t.reach; left = std::min(left, a); right = std::max(right, b); }
        spans.push_back({a, b});
        move += t.places.size() > 1;
    }
    m_moving = move > 24;
    if (left < right) {
        m_left = left; m_cells.resize(std::min(100'000, (int)((right - left) / kCell) + 1));
        for (size_t i = 0; i < things.size(); ++i) {
            auto const& o = world.objects[things[i].index];
            m_special[i] = o.held || (things[i].index < (int)world.effects.size() && !world.effects[things[i].index].empty());
            // What triggers move may come from farther away.
            const float more = m_special[i] ? 600 : 0;
            if (spans[i].first <= spans[i].second)
                for (int c = std::max(0, (int)((spans[i].first - more - left) / kCell)); c <= (int)((spans[i].second + more - left) / kCell) && c < (int)m_cells.size(); ++c) m_cells[c].push_back((int)i);
        }
    }
}

Physics::~Physics() { close(); if (active == this) active = nullptr; }

std::vector<int> const& Physics::cell(float x) const {
    static const std::vector<int> none;
    const int c = (int)((x - m_left) / kCell);
    return x < m_left || c >= (int)m_cells.size() ? none : m_cells[c];
}

void Physics::open() {
    active = this;
    auto l = m_layer; auto& b = m_before;
    b.performance = GameManager::get()->m_performanceMode;
    GameManager::get()->m_performanceMode = true;
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(l, k);
        // Empty again at the beginning of the next step anyway.
        for (auto log : {p->m_collisionLogTop, p->m_collisionLogBottom, p->m_collisionLogLeft, p->m_collisionLogRight}) if (log) log->removeAllObjects();
        b.visible[k] = p->isVisible(); b.mode[k] = modeNow(p); b.mini[k] = p->m_vehicleSize != 1.f;
    }
    if (l->m_groundLayer) b.ground[0] = l->m_groundLayer->getPosition();
    if (l->m_groundLayer2) b.ground[1] = l->m_groundLayer2->getPosition();
    b.held.clear(); b.held.reserve(m_all.size());
    for (auto o : m_all) { b.held.push_back(o->m_uReference); o->m_uReference += kHeld; }
    readBlock(l, b.block, false); readExtra(l, b.extra);
    if (!b.state) b.state = std::make_unique<GJGameState>(l->m_gameState); else *b.state = l->m_gameState;
    b.spent.clear();
    for (auto e : m_usable) {
        b.spent.push_back((e->m_activatedByPlayer1 ? 1 : 0) | (e->m_activatedByPlayer2 ? 2 : 0));
        e->m_activatedByPlayer1 = e->m_activatedByPlayer2 = false;
    }
    // The last flight may have broken something.
    b.gone.clear();
    for (auto [o, gone] : m_still) if ((o->m_isDisabled || o->m_isDisabled2) != gone) {
        b.gone.push_back({o, (o->m_isDisabled ? 1 : 0) | (o->m_isDisabled2 ? 2 : 0)});
        o->m_isDisabled = o->m_isDisabled2 = gone;
    }
    m_now = {}; m_loaded.reset(); m_noted.clear();
    m_touched.clear(); m_strays.clear();
    for (size_t i = 0; i < m_spots.size(); ++i) {
        m_spots[i] = {};
        // Not where it ever is while the part is played, but maybe in the way now.
        auto const& t = m_rec->things[i];
        if (!t.places.empty() && std::fabs(t.object->m_positionX - t.places[0].second.x) > kNear) m_strays.push_back((int)i);
    }
    for (int i : m_strays) put(i, m_rec->things[i].places[0].second);
}

void Physics::shut() {
    auto l = m_layer; auto& b = m_before;
    for (auto o : m_now.broken) o->m_isDisabled = o->m_isDisabled2 = false;
    for (int i : m_touched) put(i, m_spots[i].before);
    for (auto [o, was] : b.gone) { o->m_isDisabled = was & 1; o->m_isDisabled2 = was & 2; }
    for (int k = 0; k < 2; ++k) showMode(playerOf(l, k), b.mode[k], b.mini[k]);
    writeBlock(l, b.block);
    for (int k = 0; k < 2; ++k) { // the parts of the icon go along
        auto p = playerOf(l, k);
        Nodes n; std::memcpy(&n, b.block.data() + k * layout().playerWords, sizeof n);
        p->setPosition({n.x, n.y});
        p->setVisible(b.visible[k]);
    }
    l->m_gameState = *b.state;
    writeBlock(l, b.block);
    writeExtra(l, b.extra);
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(l, k);
        for (auto log : {p->m_collisionLogTop, p->m_collisionLogBottom, p->m_collisionLogLeft, p->m_collisionLogRight}) if (log) log->removeAllObjects();
    }
    for (size_t i = 0; i < m_usable.size(); ++i) { m_usable[i]->m_activatedByPlayer1 = b.spent[i] & 1; m_usable[i]->m_activatedByPlayer2 = b.spent[i] & 2; }
    if (l->m_groundLayer) l->m_groundLayer->setPosition(b.ground[0]);
    if (l->m_groundLayer2) l->m_groundLayer2->setPosition(b.ground[1]);
    // Pointers have been copied without counting them. Whatever else holds an object by now still counts.
    for (size_t i = 0; i < m_all.size(); ++i) {
        const unsigned now = m_all[i]->m_uReference, more = now > kHeld ? now - kHeld : 0;
        m_all[i]->m_uReference = std::max(b.held[i], more);
    }
    GameManager::get()->m_performanceMode = b.performance;
    active = nullptr;
}

// The parts of the player that are drawn belong to what the tries have changed it into.
void Physics::showMode(PlayerObject* p, gdp::Mode mode, bool mini) {
    auto toggle = [&](gdp::Mode m, bool on) {
        switch (m) {
            case gdp::Mode::Ship: p->toggleFlyMode(on, true); break;
            case gdp::Mode::Ufo: p->toggleBirdMode(on, true); break;
            case gdp::Mode::Ball: p->toggleRollMode(on, true); break;
            case gdp::Mode::Wave: p->toggleDartMode(on, true); break;
            case gdp::Mode::Robot: p->toggleRobotMode(on, true); break;
            case gdp::Mode::Spider: p->toggleSpiderMode(on, true); break;
            case gdp::Mode::Swing: p->toggleSwingMode(on, true); break;
            default: break;
        }
    };
    if (const auto now = modeNow(p); now != mode) { toggle(now, false); toggle(mode, true); }
    if ((p->m_vehicleSize != 1.f) != mini) p->togglePlayerScale(mini, true);
}

void Physics::load(Flight const& flight) {
    unpack(flight, m_rec->common, m_block);
    writeBlock(m_layer, m_block);
    static const Extra none;
    Extra const& e = flight.extra ? *flight.extra : none;
    for (auto const& [o, who] : m_now.spent) o->m_activatedByPlayer1 = o->m_activatedByPlayer2 = false;
    for (auto o : m_now.broken) o->m_isDisabled = o->m_isDisabled2 = false;
    writeExtra(m_layer, e);
    for (auto const& [o, who] : e.spent) { o->m_activatedByPlayer1 = who & 1; o->m_activatedByPlayer2 = who & 2; }
    for (auto o : e.broken) o->m_isDisabled = o->m_isDisabled2 = true;
    m_now = e; m_loaded = flight.extra; m_noted.clear();
}

gdp::ShotPtr Physics::store() {
    readBlock(m_layer, m_block, holds(m_layer->m_player1));
    readExtra(m_layer, m_now);
    std::shared_ptr<Extra const> extra;
    if (!m_now.empty()) {
        if (!m_loaded || !(*m_loaded == m_now)) m_loaded = std::make_shared<Extra const>(m_now);
        extra = m_loaded;
    }
    return pack(m_block, m_rec->common, std::move(extra));
}

void Physics::put(int i, Place const& p) {
    auto o = m_rec->things[i].object;
    auto& spot = m_spots[i];
    if (!spot.moved) { spot.moved = true; spot.before = readPlace(o); m_touched.push_back(i); }
    const bool goes = o->m_positionX != p.x || o->m_positionY != p.y || o->getPositionX() != p.nodeX || o->getPositionY() != p.nodeY;
    o->m_positionX = p.x; o->m_positionY = p.y; o->m_positionXOffset = p.xOffset; o->m_positionYOffset = p.yOffset;
    o->m_unmodifiedPositionX = p.xPlain; o->m_unmodifiedPositionY = p.yPlain; o->m_rotationXOffset = p.turnX; o->m_rotationYOffset = p.turnY;
    o->m_scaleXOffset = p.xScale; o->m_scaleYOffset = p.yScale;
    moveNode(o, p.nodeX, p.nodeY); turnNode(o, p.rotationX, p.rotationY); scaleNode(o, p.scaleX, p.scaleY);
    o->m_lastPosition = p.last; o->m_boxOffset = p.box; o->m_boxOffsetCalculated = p.hasBox;
    o->m_isObjectPosDirty = p.late; o->m_isUnmodifiedPosDirty = p.plainLate;
    o->m_isGroupDisabled = p.off; o->m_isGroupDisabledTemp = p.offFor; o->m_isDisabled = p.gone; o->m_isDisabled2 = p.goneToo;
    o->m_isFlipX = p.flipX; o->m_isFlipY = p.flipY;
    o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true;
    if (goes) m_layer->updateObjectSection(o);
}

// Puts everything that could be touched now to where it is in this step.
void Physics::setThings(int tick, bool button, gdp::Activations const& acts) {
    auto nearby = [&](PlayerObject* p) {
        const float x = p->getPositionX(), y = p->getPositionY();
        const bool any = p->m_isSpider || p->m_isSideways;           // looks far ahead
        for (int i : cell(x)) {
            auto const& t = m_rec->things[i];
            int& c = m_cursor[i];
            if (std::abs(t.places[c].first - tick) > 16) {
                c = (int)(std::upper_bound(t.places.begin(), t.places.end(), tick, [](int a, auto const& b) { return a < b.first; }) - t.places.begin()) - 1;
                c = std::max(c, 0);
            } else {
                while (c + 1 < (int)t.places.size() && t.places[c + 1].first <= tick) ++c;
                while (c > 0 && t.places[c].first > tick) --c;
            }
            auto& spot = m_spots[i];
            gdp::Pose by{0, 0, 0, 0};
            if (m_special[i]) {
                gdp::Object const& o = m_world.objects[t.index];
                if (o.held && x >= o.heldFrom) by.on = (o.held > 0) == button ? 1 : -1;
                if (acts.count) {
                    gdp::Object a = o, b = o;
                    const bool there = m_world.place(t.index, tick, acts, a), plain = m_world.place(t.index, tick, {}, b);
                    if (there) { if (!plain) by.on = 1; else { by.x = a.x - b.x; by.y = a.y - b.y; by.angle = a.angle - b.angle; } }
                    else if (plain) by.on = -1;
                }
            }
            if (spot.place == c && spot.by == by) continue;
            Place p = t.places[c].second;
            const float reach = kNear + t.reach;
            if (!any && std::fabs((float)p.y + by.y - y) > reach && std::fabs(t.object->getPositionY() - y) > reach) continue;
            if (m_special[i]) {
                p.x += by.x; p.y += by.y; p.nodeX += by.x; p.nodeY += by.y;
                if (by.angle != 0) { const float turn = -by.angle * 57.29578f; p.rotationX += turn; p.rotationY += turn; }
                if (by.on > 0) p.off = p.offFor = p.gone = p.goneToo = false;
                if (by.on < 0) p.off = true;
            }
            put(i, p);
            spot.place = c; spot.by = by;
        }
    };
    nearby(m_layer->m_player1);
    if (m_layer->m_gameState.m_isDualMode) nearby(m_layer->m_player2);
    for (auto o : m_now.broken) o->m_isDisabled = o->m_isDisabled2 = true;
}

void Physics::setWorld(int tick) {
    auto const& r = at(tick);
    scatter(&m_layer->m_gameState, layout().worldRuns, r.world.data());
    if (m_layer->m_groundLayer && m_layer->m_groundLayer->getPositionY() != r.ground[0]) m_layer->m_groundLayer->setPositionY(r.ground[0]);
    if (m_layer->m_groundLayer2 && m_layer->m_groundLayer2->getPositionY() != r.ground[1]) m_layer->m_groundLayer2->setPositionY(r.ground[1]);
}

bool Physics::settled(int tick) const {
    auto const& s = m_rec->trials[m_trial].settled;
    return s[std::clamp(tick, 0, (int)s.size() - 1)];
}

void Physics::press(bool down) {
    m_layer->handleButton(down, (int)PlayerButton::Jump, true);
    auto p = m_layer->m_player1;
    if (holds(p) != down && !p->m_inputsLocked) { if (down) p->pushButton(PlayerButton::Jump); else p->releaseButton(PlayerButton::Jump); }
}

// GJBaseGameLayer::update, as far as it concerns the player, in the same order.
void Physics::step(int tick, bool button, gdp::Activations const& acts) {
    auto l = m_layer; auto& game = l->m_gameState;
    auto const& r = at(tick); auto const& next = at(tick + 1);
    auto each = [&](bool two, auto&& f) { f(l->m_player1); if (two) f(l->m_player2); };
    if (const bool down = holds(l->m_player1); down != button) {
        setThings(tick - 1, down, acts); setWorld(tick);
        press(button);
    }
    setThings(tick, button, acts); setWorld(tick);
    for (auto const& [i, v] : r.own) std::memcpy((char*)&game + layout().own[i].from, &v, layout().own[i].size);

    const bool two = game.m_isDualMode;
    each(two, [](PlayerObject* p) { p->resetTouchedRings(false); });
    each(two, [](PlayerObject* p) { p->resetCollisionLog(false); });
    l->m_player2->m_maybeReverseSpeed = l->m_player1->m_maybeReverseSpeed;
    l->m_player2->SYNC_STEP = l->m_player1->SYNC_STEP;
    each(two, [&](PlayerObject* p) { p->updateInternalActions(r.inner); });
    const float before = l->m_player1->getPositionX();
    each(two, [&](PlayerObject* p) {
        if (p == l->m_player2 && !game.m_isDualMode) return; // left the dual mode in this very step
        p->update(r.update);
        if (!l->m_enable22Changes || !p->m_isLocked) l->checkCollisions(p, r.collide, r.ignore);
    });
    for (auto const& g : m_gates) {
        const float x = l->m_player1->getPositionX();
        if ((before < g.x) == (x < g.x) || g.object->m_activatedByPlayer1 || g.object->m_isGroupDisabled) continue;
        g.object->triggerObject(l, l->m_player1->m_uniqueID, nullptr);
        g.object->m_activatedByPlayer1 = true; m_noted.push_back(g.object);
    }
    each(true, [](PlayerObject* p) { p->LAST_ROTATION = p->getRotation(); });
    each(game.m_isDualMode, [&](PlayerObject* p) { p->updateRotation(r.turn); });
    each(game.m_isDualMode, [](PlayerObject* p) { p->LAST_POSITION = p->getPosition(); });
    game.MAX_PORTAL_Y = l->getMaxPortalY();
    l->checkRepellPlayer();
    if (settled(tick + 1)) each(true, [&](PlayerObject* p) {
        p->m_maybeIsColliding = false;
        if (!p->m_isLocked && (p == l->m_player1 || game.m_isDualMode)) p->m_position = p->getPosition();
    });
    // The beginning of the next step, up to where the buttons are handled.
    for (int k = 0; k < 2; ++k) { auto p = playerOf(l, k); p->m_totalTime = next.time[k]; p->m_gravityMod = next.gravity[k]; p->m_controlsDisabled = next.locked[k]; }
    if (game.m_timeModRelated != 0) {
        const float speed = game.m_timeModRelated; const bool quiet = game.m_timeModRelated2;
        game.m_timeModRelated = 0; game.m_timeModRelated2 = false;
        each(game.m_isDualMode, [&](PlayerObject* p) { p->updateTimeMod(speed, quiet); });
    }
    // What is not touched any more can be used again.
    auto& touched = game.m_activatedObjectIDs;
    const int now = (int)game.m_commandIndex;
    for (auto it = touched.begin(); it != touched.end();) { if (it->second != now) it = touched.erase(it); else ++it; }

    for (auto o : m_noted) {
        const int who = (o->m_activatedByPlayer1 ? 1 : 0) | (o->m_activatedByPlayer2 ? 2 : 0);
        auto it = std::lower_bound(m_now.spent.begin(), m_now.spent.end(), o, [](auto const& a, EnhancedGameObject* b) { return a.first < b; });
        if (it != m_now.spent.end() && it->first == o) it->second = who; else m_now.spent.insert(it, {o, who});
    }
    m_noted.clear();
}

gdp::ShotPtr Physics::advance(gdp::State const& s, bool button, int tick, bool keep, Seen& seen) {
    if (s.shot != live()) load(static_cast<Flight const&>(*s.shot));
    m_seen = &seen; m_dead = false; m_killer = 0;
    auto l = m_layer;
    struct Look { gdp::Mode mode; bool flipped, mini; float speed; bool dual; bool operator==(Look const&) const = default; };
    auto look = [&](int k) { auto p = playerOf(l, k); return Look{modeNow(p), p->m_isUpsideDown, p->m_vehicleSize != 1.f, p->m_playerSpeed, l->m_gameState.m_isDualMode}; };
    const Look before[2] = {look(0), look(1)};
    const bool stood = l->m_player1->m_isOnGround;
    step(tick - m_first, button, s.acts);
    m_seen = nullptr;

    seen.dual = l->m_gameState.m_isDualMode; seen.dead = m_dead; seen.killer = m_killer;
    if (seen.dual && !s.dual) seen.p2 = seen.p1;
    for (int k = 0; k < (seen.dual ? 2 : 1); ++k) {
        auto p = playerOf(l, k); auto& out = k ? seen.p2 : seen.p1;
        const auto g = readPlayer(l, p, seen.dual);
        const auto at = p->getPosition();
        out.x = g.sideways ? at.y : at.x; out.y = g.sideways ? at.x : at.y;
        out.vy = g.vy; out.mode = g.mode; out.speed = g.speed; out.mini = g.mini; out.flipped = g.flipped; out.grounded = g.grounded; out.rising = g.rising;
        out.left = g.left; out.sideways = g.sideways; out.floor = g.floor; out.ceil = g.ceil;
        out.dashing = p->m_isDashing; out.onSlope = p->m_isOnSlope; out.button = button; out.buffered = p->m_jumpBuffered; out.fresh = p->m_stateRingJump;
    }
    // Portals count if something is different now, and jumps are what is left when nothing else explains a change.
    bool pushed = false; int kept = 0;
    for (int i = 0; i < seen.count; ++i) {
        const auto e = seen.events[i];
        const int k = e.id < 0;
        const Look now = look(k);
        const bool turns = before[k].mode == gdp::Mode::Ball || before[k].mode == gdp::Mode::Spider || before[k].mode == gdp::Mode::Swing;
        Look other = before[k]; other.flipped = now.flipped;
        if (e.kind == EventKind::Portal && (now == before[k] || (turns && now == other))) { pushed |= !k && now != before[k]; continue; }
        pushed |= !k && e.kind != EventKind::Trigger;
        seen.events[kept++] = e;
    }
    seen.count = kept;
    if (!pushed && !m_dead) {
        const Look now = look(0); auto p = l->m_player1;
        if (now.mode == before[0].mode && now.flipped != before[0].flipped) {
            if (now.mode == gdp::Mode::Ball) seen.add(EventKind::Flip, 0);
            if (now.mode == gdp::Mode::Spider) seen.add(EventKind::SpiderJump, 0);
        } else if (stood && !p->m_isOnGround && button && (now.mode == gdp::Mode::Cube || now.mode == gdp::Mode::Robot) && p->m_yVelocity * (now.flipped ? -1 : 1) > 2) seen.add(EventKind::Jump, 0);
    }
    return keep ? store() : live();
}

void Physics::used(EnhancedGameObject* object, PlayerObject* player) {
    m_noted.push_back(object);
    if (!m_seen) return;
    const auto known = m_kinds.find(object->m_uniqueID);
    if (known == m_kinds.end()) return;
    const Kind kind = known->second;
    const int id = player == m_layer->m_player2 ? -known->first - 1 : known->first;
    if (kind == Kind::TriggerOrb || kind == Kind::TouchTrigger) m_seen->add(EventKind::Trigger, id);
    else if (gdp::isOrb(kind)) m_seen->add(EventKind::Orb, id);
    else if (gdp::isPad(kind)) m_seen->add(EventKind::Pad, id);
    else if (kind == Kind::Teleport) m_seen->add(EventKind::Teleport, id);
    else if (kind != Kind::Reverse && kind != Kind::Rotate && kind != Kind::Decoration) m_seen->add(EventKind::Portal, id);
}

void Physics::broke(GameObject* object) {
    object->m_isDisabled = object->m_isDisabled2 = true;
    auto it = std::lower_bound(m_now.broken.begin(), m_now.broken.end(), object);
    if (it == m_now.broken.end() || *it != object) m_now.broken.insert(it, object);
}

bool Physics::mayTrigger(EffectGameObject* object) const { return object->m_objectID == 1917 || object->m_objectID == 2900; }

void Physics::serveFor(std::chrono::microseconds time) {
    if (closed()) return;
    open();
    serve(std::chrono::steady_clock::now() + time);
    shut();
}

// ---- checking ----------------------------------------------------------------------------------------

bool Physics::check() {
    if (!m_rec->problem.empty()) { m_report = m_rec->problem; m_wrong = 1; return false; }
    // What the player's way depends on. The other members are only reported.
    static const std::set<std::string> matters = {"m_yVelocity", "m_isOnGround", "m_isUpsideDown", "m_isShip", "m_isBird", "m_isBall", "m_isDart", "m_isRobot",
        "m_isSpider", "m_isSwing", "m_vehicleSize", "m_playerSpeed", "m_isDashing", "m_isGoingLeft", "m_isSideways", "m_isOnSlope", "m_jumpBuffered", "m_stateRingJump",
        "m_portalY", "m_lastModeHeight", "m_isFreeMode", "m_isDualMode"};
    auto const& l = layout();
    std::map<std::string, int> others; std::string first;
    int steps = 0, wrong = 0; double seconds = 0;
    std::vector<uint64_t> want;
    open();
    for (size_t k = 0; k < m_rec->trials.size(); ++k) {
        auto const& t = m_rec->trials[k];
        const int length = std::min((int)t.seen.size(), (int)m_rec->steps.size()) - 1;
        if (length < 1) continue;
        m_trial = (int)k;
        load(static_cast<Flight const&>(*t.seen[0]));
        for (int i = 0; i < length; ++i) {
            const auto begin = std::chrono::steady_clock::now();
            m_dead = false; m_killer = 0; m_seen = nullptr;
            step(i, t.buttons[i], {});
            seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
            ++steps;
            readBlock(m_layer, m_block, false);
            auto const& real = static_cast<Flight const&>(*t.seen[i + 1]);
            unpack(real, m_rec->common, want);
            std::vector<std::string> bad;
            auto value = [](char const* at, Field const& f) {
                if (f.real && f.size == 8) { double v; std::memcpy(&v, at, 8); return fmt::format("{}", v); }
                if (f.real && f.size == 4) { float v; std::memcpy(&v, at, 4); return fmt::format("{}", v); }
                uint64_t v = 0; std::memcpy(&v, at, std::min(f.size, 8)); return fmt::format("{:x}", v);
            };
            auto compare = [&](std::vector<Field> const& fields, int from, const char* who) {
                for (auto const& f : fields) {
                    auto a = (char const*)(m_block.data() + from) + f.at, b = (char const*)(want.data() + from) + f.at;
                    if (!std::memcmp(a, b, f.size) || (f.real && value(a, f) == value(b, f))) continue;
                    if (matters.contains(f.name)) bad.push_back(fmt::format("{}{} {} instead of {}", who, f.name, value(a, f), value(b, f)));
                    else ++others[f.name];
                }
            };
            const bool two = m_layer->m_gameState.m_isDualMode;
            for (int p = 0; p < (two ? 2 : 1); ++p) {
                Nodes a, b; std::memcpy(&a, m_block.data() + p * l.playerWords, sizeof a); std::memcpy(&b, want.data() + p * l.playerWords, sizeof b);
                if (a.x != b.x || a.y != b.y) bad.push_back(fmt::format("{}at {} {} instead of {} {}", p ? "second " : "", a.x, a.y, b.x, b.y));
                if (a.turnX != b.turnX) ++others["rotation"];
                compare(l.player, p * l.playerWords, p ? "second " : "");
            }
            compare(l.own, 2 * l.playerWords, "");
            if (m_dead != (bool)t.deaths[i]) bad.push_back(m_dead ? fmt::format("dies at {}", m_killer) : fmt::format("does not die at {}", t.deaths[i]));
            if (bad.empty()) continue;
            if (++wrong <= 5) {
                std::string line = fmt::format("; flight {} step {} (mode {}, button {}{}): ", k, i, (int)modeNow(m_layer->m_player1), (int)t.buttons[i], i && t.buttons[i] != t.buttons[i - 1] ? " new" : "");
                for (size_t n = 0; n < std::min<size_t>(bad.size(), 8); ++n) line += (n ? ", " : "") + bad[n];
                first += line;
            }
            const auto spent = m_now.spent; const auto broken = m_now.broken;
            load(real); // go on from what is right
            m_now.spent = spent; m_now.broken = broken;
            for (auto const& [o, who] : spent) { o->m_activatedByPlayer1 = who & 1; o->m_activatedByPlayer2 = who & 2; }
        }
    }
    shut();
    m_trial = 0;
    m_wrong = steps ? wrong / (float)steps : 1;
    m_report = fmt::format("{} of {} steps differ, {:.2f} us per step, {} bytes per state, {} things move", wrong, steps, seconds * 1e6 / std::max(1, steps),
        m_rec->start ? static_cast<Flight const&>(*m_rec->start).words.size() * 8 + l.words() / 8 : 0, m_rec->things.size());
    m_report += first;
    if (!others.empty()) {
        m_report += "; also different:";
        for (auto const& [name, n] : others) m_report += fmt::format(" {} {}x", name, n);
    }
    return steps > 0 && wrong == 0;
}
