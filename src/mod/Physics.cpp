#include "Physics.hpp"
#include "Profile.hpp"
#include <mutex>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <deque>
#include <set>
#include <sstream>
#include <utility>
#include <xmmintrin.h>

using namespace geode::prelude;
using gdp::EventKind; using gdp::Kind;
using Extra = Flight::Extra;
using Place = Recording::Place;
using Places = Recording::Places;
using namespace play;

#pragma GCC diagnostic ignored "-Winvalid-offsetof"

// Names that differ between the versions of the game.
#if GEODE_COMP_GD_VERSION >= 22090
#define USED_RINGS m_usedRings
#define FORCES m_touchedForceIds
#define LAST_ROTATION m_lastRotation
#define LAST_POSITION m_lastPlayerPos
#define MAX_PORTAL_Y m_maxPortalY
#define SYNC_STEP m_reverseSyncStep
#define COMMANDS m_groupCommandVector
#else
#define USED_RINGS m_ringRelatedSet
#define FORCES m_jumpPadRelated
#define LAST_ROTATION m_unkUnused3
#define LAST_POSITION m_shipRotation
#define MAX_PORTAL_Y m_unkUint17
#define SYNC_STEP m_maybeReverseAcceleration
#define COMMANDS m_unkVector560
#endif

namespace {

constexpr unsigned kHeld = 1u << 20;     // references that keep the objects of the level alive meanwhile
constexpr size_t kMostLevels = 2000;      // recordings before the ones that no play is in any more are given up
constexpr float kCell = 100, kNear = 300; // the game looks at the squares of 100 units around the player

struct Nodes { float x, y, turnX, turnY, scaleX, scaleY; int held, down; }; // of a player, stored in front of its members
static_assert(sizeof(Nodes) % 8 == 0);
struct Field { const char* name; int from, size, at; bool real; }; // in the object, and in the block

// Everything about where a member goes is known when this is compiled, so that copying a player is a straight row of moves.
struct Run { int from, size, at; };                                  // neighbouring members, copied together
template <size_t N> struct Fields { std::array<Field, N> all; std::array<Run, N> runs; int count, bytes; };
template <size_t N> consteval Fields<N> arrange(std::array<Field, N> all, int at, bool apart) {
    std::sort(all.begin(), all.end(), [](Field const& a, Field const& b) { return a.from < b.from; });
    Fields<N> out{all, {}, 0, 0};
    int end = -1;
    for (auto& f : out.all) {
        // What is next to each other in the game stays so here.
        if (apart) at = (at + 7) & ~7; else if (f.from != end) at += ((f.from - at) % 8 + 8) % 8; // so that no pointer lies across two words of the block
        f.at = at; at += f.size; end = f.from + f.size;
        auto last = out.count ? &out.runs[out.count - 1] : nullptr;
        if (last && last->from + last->size == f.from && last->at + last->size == f.at) last->size += f.size;
        else out.runs[out.count++] = {f.from, f.size, f.at};
    }
    out.bytes = (at + 7) & ~7;
    return out;
}
#define OF(type, name) Field{#name, (int)__builtin_offsetof(type, name), (int)sizeof(type::name), 0, std::is_floating_point_v<decltype(type::name)>},
#define NONE(name)
#define PLAYER(name) OF(PlayerObject, name)
#define BASE(name) OF(GameObject, name)
#define LINK(name) OF(PlayerObject, name)
#define WORLD NONE
#define OWN NONE
constexpr auto kPlayer = arrange(std::to_array<Field>({
#include "Members.inc"
}), sizeof(Nodes), false);
#undef PLAYER
#undef BASE
#undef LINK
#undef WORLD
#undef OWN
#define PLAYER NONE
#define BASE NONE
#define LINK NONE
#define WORLD(name) OF(GJGameState, name)
#define OWN NONE
constexpr auto kWorld = arrange(std::to_array<Field>({
#include "Members.inc"
}), 0, false);
#undef WORLD
#undef OWN
#define WORLD NONE
#define OWN(name) OF(GJGameState, name)
constexpr auto kOwn = arrange(std::to_array<Field>({
#include "Members.inc"
}), 0, true);
#undef PLAYER
#undef BASE
#undef LINK
#undef WORLD
#undef OWN
#undef NONE
#undef OF
constexpr int kSnapped = [] { for (auto const& f : kPlayer.all) if (std::string_view(f.name) == "m_objectSnappedTo") return f.at; return -1; }();
constexpr int kApart = [] { for (auto const& f : kPlayer.all) if (std::string_view(f.name) == "m_snapDistance" && f.size == 8) return f.at; return -1; }();
static_assert(kSnapped >= 0 && kApart >= 0);
constexpr int kPlayerWords = kPlayer.bytes / 8, kWords = 2 * kPlayerWords + kOwn.bytes / 8;
static_assert((kWords + 63) / 64 <= (int)std::tuple_size_v<decltype(Flight::bits)>);

struct Layout {
    std::vector<Field> player{kPlayer.all.begin(), kPlayer.all.end()}, own{kOwn.all.begin(), kOwn.all.end()};
    int playerWords = kPlayerWords;
};
Layout const& layout() { static const Layout l; return l; }

template <auto const& fields> void gather(void const* object, void* block) {
    [&]<size_t... I>(std::index_sequence<I...>) {
        (std::memcpy((char*)block + fields.runs[I].at, (char const*)object + fields.runs[I].from, std::integral_constant<int, fields.runs[I].size>::value), ...);
    }(std::make_index_sequence<fields.count>());
}
template <auto const& fields> void scatter(void* object, void const* block) {
    [&]<size_t... I>(std::index_sequence<I...>) {
        (std::memcpy((char*)object + fields.runs[I].from, (char const*)block + fields.runs[I].at, std::integral_constant<int, fields.runs[I].size>::value), ...);
    }(std::make_index_sequence<fields.count>());
}

// Objects are scattered all over the memory, so what a loop is going to need is asked for before it gets there.
template <class T> void soon(std::vector<T> const& all, size_t i, auto const& what) { if (i + 24 < all.size()) _mm_prefetch(reinterpret_cast<char const*>(what(all[i + 24])), _MM_HINT_T0); }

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

} // namespace

void play::readBlock(GJBaseGameLayer* layer, std::vector<uint64_t>& block, bool down) {
    auto const& l = layout();
    if ((int)block.size() != kWords) block.assign(kWords, 0); // what is between the members stays 0
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(layer, k);
        auto at = block.data() + k * l.playerWords;
        // A mini portal lets the picture shrink little by little, by the computer's clock. What counts is the size it ends with.
        const Nodes n{p->getPositionX(), p->getPositionY(), p->getRotationX(), p->getRotationY(), std::copysign(p->m_vehicleSize, p->getScaleX()), std::copysign(p->m_vehicleSize, p->getScaleY()), holds(p), down};
        std::memcpy(at, &n, sizeof n);
        gather<kPlayer>(p, at);
    }
    gather<kOwn>(&layer->m_gameState, block.data() + 2 * l.playerWords);
}

void play::writeBlock(GJBaseGameLayer* layer, std::vector<uint64_t> const& block) {
    auto const& l = layout();
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(layer, k);
        auto at = block.data() + k * l.playerWords;
        Nodes n; std::memcpy(&n, at, sizeof n);
        moveNode(p, n.x, n.y); turnNode(p, n.turnX, n.turnY); scaleNode(p, n.scaleX, n.scaleY);
        scatter<kPlayer>(p, at);
        if (holds(p) != (bool)n.held) p->m_holdingButtons[1] = n.held;
        p->m_isObjectRectDirty = p->m_isOrientedBoxDirty = true;
    }
    scatter<kOwn>(&layer->m_gameState, block.data() + 2 * l.playerWords);
}

#define NAME(name) NAME_(name)
#define NAME_(name) #name

// How many steps something still lasts. They go on counting below zero, where nothing hangs on them any more.
static bool counter(std::string_view name) {
    static const std::set<std::string_view> all = {"m_reverseRelated", "m_stateBoostX", "m_stateBoostY", "m_stateFlipGravity", "m_stateForce", "m_stateScale", "m_stateOnGround", "m_stateNoStickX", "m_stateNoStickY"};
    return all.contains(name);
}

// The members that decide how a play goes on.
static bool deciding(std::string_view name) {
    // By name, so that those that a version of the game does not have are passed over.
    static const std::set<std::string_view> all = {"m_position", "m_yVelocity", "m_isOnGround", "m_isOnGround2", "m_isUpsideDown", "m_isShip", "m_isBird", "m_isBall", "m_isDart",
        "m_isRobot", "m_isSpider", "m_isSwing", "m_vehicleSize", "m_playerSpeed", "m_isDashing", "m_isGoingLeft", "m_isSideways", "m_isOnSlope", "m_wasOnSlope", "m_jumpBuffered",
        "m_stateRingJump", "m_wasJumpBuffered", "m_wasRobotJump", "m_stateJumpBuffered", "m_stateRingJump2", "m_touchedRing", "m_touchedCustomRing", "m_touchedGravityPortal", "m_touchedPad",
        "m_accelerationOrSpeed", "m_gravity", "m_speedMultiplier", "m_isAccelerating", "m_isCollidingWithSlope", "m_maybeIsBoosted", "m_isLocked", "m_controlsDisabled", "m_isDead",
        "m_maybeIsFalling", "m_padRingRelated", "m_ringJumpRelated", "m_blackOrbRelated", "m_groundYVelocity", "m_wasTeleported", "m_fixGravityBug", "m_objectSnappedTo", "m_reverseRelated",
        "m_stateOnGround", "m_stateNoStickX", "m_stateNoStickY", "m_stateBoostX", "m_stateBoostY", "m_stateScale", "m_stateFlipGravity", "m_stateForce",
        "m_lastCollisionBottom", "m_lastCollisionTop", "m_lastCollisionLeft", "m_lastCollisionRight", // what it stands on or touches: the game keeps it there
        "m_portalY", "m_lastModeHeight", "m_isFreeMode", "m_isDualMode", "m_unlinkDualGravity", "m_gravityRelated"};
    return all.contains(name);
}

// Words of the block, without where the player is and how it is turned.
static std::vector<uint64_t> const& compared() {
    static const auto all = [] {
        auto const& l = layout();
        std::vector<uint64_t> out(kWords, ~0ull);
        auto leave = [&](int from, int size) { for (int i = from; i < from + size; ++i) out[i / 8] &= ~(0xFFull << (i % 8 * 8)); };
        for (int k = 0; k < 2; ++k) {
            const int at = 8 * k * l.playerWords;
            leave(at, (int)offsetof(Nodes, scaleX));
            for (auto const& f : l.player) {
                const std::string_view n = f.name;
                if (n.find("osition") != n.npos || n.find("otation") != n.npos || n == NAME(LAST_POSITION) || n == NAME(LAST_ROTATION)
                    || n == "m_lastJumpTime") leave(at + f.at, f.size); // that one is by the computer's clock, not by the level's, so it is never the same
            }
        }
        return out;
    }();
    return all;
}
// Those that have turned out to change how a play goes on, although nobody had said so. Lists that are no longer in use stay, as someone may still read them.
// `most`: for the time at which something was, how long ago it may have been to count, in quarters of a step.
struct Learned { int word; uint64_t mask, most = 0; };
static bool moment(std::string_view name) { return name.ends_with("Time") && name.starts_with("m_") && name != "m_totalTime" && name != "m_scaleXRelatedTime"; }
static int clockAt() { static const int at = [] { for (auto const& f : layout().player) if (std::string_view(f.name) == "m_totalTime") return f.at / 8; return -1; }(); return at; }
static bool momentAt(int word) {
    static const std::vector<char> all = [] {
        std::vector<char> out(layout().playerWords);
        for (auto const& f : layout().player) if (f.size == 8 && f.real && f.at % 8 == 0 && moment(f.name)) out[f.at / 8] = 1;
        return out;
    }();
    return word < 2 * layout().playerWords && clockAt() >= 0 && all[word % layout().playerWords];
}
// How long ago that was. Never, and longer ago than there is a clock for, are the same as very long ago.
static uint64_t ago(std::vector<uint64_t> const& block, int word, uint64_t then) {
    const double at = std::bit_cast<double>(then), now = std::bit_cast<double>(block[word - word % layout().playerWords + clockAt()]);
    return !(at > 0) || !(now - at < 1e6) ? 1'000'000'000 : (uint64_t)std::llround(std::max(0., now - at) * 960);
}
static std::atomic<std::vector<Learned> const*> s_told{nullptr};
static std::vector<Learned> const& told() { static const std::vector<Learned> none; auto const l = s_told.load(); return l ? *l : none; }

std::array<uint64_t, 3> play::cores(std::vector<uint64_t> const& block) {
    // The ones of slopes and dashes keep their last values for ever and only count during one.
    static const std::set<std::string_view> slopes = {"m_slopeAngle", "m_slopeAngleRadians", "m_currentSlope", "m_currentSlope2", "m_slopeVelocity",
        "m_currentSlopeYVelocity", "m_maybeUpsideDownSlope", "m_isCurrentSlopeTop", "m_slopeFlipGravityRelated"};
    static const std::set<std::string_view> dashes = {"m_dashX", "m_dashY", "m_dashAngle", "m_dashStartTime", "m_dashRing"};
    // Left over from other modes. With each of them changed, hundreds of plays of a wave went on as before in the game, also right before
    // pads, orbs and portals. Later on, in another mode, they may count again, so they are only left out of `still`.
    static const std::set<std::string_view> idle = {"m_padRingRelated", "m_stateOnGround", "m_maybeIsBoosted"};
    struct Part { int at; uint64_t mask, loose, still; bool counts, idle; }; // `loose`: what counts of it without the place; `still`: nor the speed upwards
    static const auto chosen = [](std::vector<Field> const& fields, auto const& wanted) {
        std::vector<Part> out;
        for (auto const& f : fields) if (wanted(f.name)) for (int k = 0; k < f.size; k += 8) {
            const uint64_t mask = ~0ull >> (64 - 8 * std::min(8, f.size - k));
            if (std::string_view(f.name) == "m_objectSnappedTo") continue; // see Flight::open
            const uint64_t loose = std::string_view(f.name) == "m_position" ? 0 : mask;
            out.push_back({f.at + k, mask, loose, std::string_view(f.name) == "m_yVelocity" ? 0 : loose, counter(f.name), idle.contains(f.name)});
        }
        return out;
    };
    auto const& l = layout();
    static const auto among = [](auto const& names) { return [&names](std::string_view n) { return names.contains(n); }; };
    static const auto some = chosen(l.player, deciding), slope = chosen(l.player, among(slopes)), dash = chosen(l.player, among(dashes)), own = chosen(l.own, deciding);
    static const auto flag = [&](std::string_view name) { for (auto const& f : l.player) if (f.name == name) return f.at; return -1; };
    static const int onSlope = flag("m_isOnSlope"), wasOnSlope = flag("m_wasOnSlope"), dashing = flag("m_isDashing"), dart = flag("m_isDart"), bird = flag("m_isBird"), slopeStart = flag("m_slopeStartTime"), totalTime = flag("m_totalTime"), slopeSpeed = flag("m_yVelocityBeforeSlope");
    static const int dual = [&] { for (auto const& f : l.own) if (std::string_view(f.name) == "m_isDualMode") return f.at; return -1; }();
    // All at once: with the place, without it, and also without the speed.
    uint64_t h = 0, e = 0, q = 0;
    auto mix = [](uint64_t& h, uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); h = (h ^ h >> 32) * 0xff51afd7ed558ccdull; h ^= h >> 29; };
    auto add = [&](char const* from, std::vector<Part> const& parts, bool wave = false) {
        for (auto const& p : parts) { uint64_t v; std::memcpy(&v, from + p.at, 8); v &= p.mask; const bool over = p.counts && (int32_t)v <= 0; mix(h, v); mix(e, over ? 0 : v & p.loose); mix(q, over || (wave && p.idle) ? 0 : v & p.still); } // the players come first, so there is always something behind
    };
    auto const base = (char const*)(block.data() + 2 * l.playerWords);
    add(base, own);
    for (auto const& [w, mask, most] : told()) { const uint64_t v = most ? std::min(most, ago(block, w, block[w])) : block[w] & mask; mix(h, v); mix(e, v); if (!most) mix(q, v); } // how long ago something was makes plays different, but hardly in what they can do
    // The portal it has flown into decides where the floor and the ceiling are, and also from which moment on. Plays that walk leave the
    // camera there, which counts for nothing.
    static const int middle = [&] { for (auto const& f : l.own) if (std::string_view(f.name) == "m_unkInt14" || std::string_view(f.name) == "m_flyCameraTargetY") return f.at; return -1; }();
    static const std::array flying{flag("m_isShip"), bird, flag("m_isBall"), dart, flag("m_isSpider"), flag("m_isSwing")};
    if (middle >= 0 && ((dual >= 0 && base[dual]) || std::any_of(flying.begin(), flying.end(), [&](int at) { return at >= 0 && ((char const*)block.data())[at]; }))) {
        uint32_t to = 0; std::memcpy(&to, base + middle, sizeof to); mix(h, to); mix(e, to); mix(q, to);
    }
    for (int k = 0; k < (dual >= 0 && base[dual] ? 2 : 1); ++k) {
        auto const from = (char const*)(block.data() + k * l.playerWords);
        Nodes n; std::memcpy(&n, from, sizeof n);
        auto place = [&](uint64_t& h, float along, float up) { const float x[2] = {along, up}; uint64_t v; std::memcpy(&v, x, 8); h = (h ^ v) * 0xff51afd7ed558ccdull; h ^= h >> 31; h += n.held; };
        place(h, n.x, n.y); place(e, 0, 0); place(q, 0, 0);
        add(from, some, dart >= 0 && from[dart]);
        if ((onSlope >= 0 && from[onSlope]) || (wasOnSlope >= 0 && from[wasOnSlope])) {
            add(from, slope);
            // How fast it is thrown off depends on how long it has been on it, between 0.04 and 0.1 seconds (measured in the game). With some
            // room on both sides, as the clock it goes by may be a step or two apart from this one.
            double start = 0, now = 0; std::memcpy(&start, from + slopeStart, 8); std::memcpy(&now, from + totalTime, 8);
            mix(h, std::bit_cast<uint64_t>(start));
            const uint64_t age = (uint64_t)std::llround(std::clamp((now - start) * 960, 20., 128.));
            mix(e, age); mix(q, age);
            // The speed it came with is only remembered. In 5760 plays of a ufo on a slope no other value has changed anything.
            uint64_t before = 0; std::memcpy(&before, from + slopeSpeed, 8);
            mix(h, before);
            if (!(bird >= 0 && from[bird] && onSlope >= 0 && from[onSlope])) { mix(e, before); mix(q, before); }
        }
        if (dashing >= 0 && from[dashing]) add(from, dash);
    }
    return {h, e, q};
}

void play::readExtra(GJBaseGameLayer* layer, Extra& e) {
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

void play::writeExtra(GJBaseGameLayer* layer, Extra const& e) {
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
        if (auto& past = p->m_playerFollowFloats; !e.past[k].empty() && past.size() == e.past[k].size()) std::copy(e.past[k].begin(), e.past[k].end(), past.begin());
    }
    auto& activated = layer->m_gameState.m_activatedObjectIDs;
    if (!activated.empty()) activated.clear();
    for (auto const& a : e.activated) activated.insert(std::pair<const std::pair<int, int>, int>({a[0], a[1]}, a[2]));
}

void play::keep(GJBaseGameLayer* layer) {
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(layer, k);
#define PLAYER(name)
#define BASE(name)
#define LINK(name) if (p->name) p->name->retain();
#define WORLD(name)
#define OWN(name)
#include "Members.inc"
#undef PLAYER
#undef BASE
#undef LINK
#undef WORLD
#undef OWN
    }
}

// The lists of the squares are left to the game, which looks at the position.
void play::bucket(GJBaseGameLayer* layer, GameObject* o, int column, int row) {
    if (column < 0 || o->m_outerSectionIndex < 0 || (o->m_outerSectionIndex == column && o->m_middleSectionIndex == row)) return;
    const double x = o->m_positionX, y = o->m_positionY;
    o->m_positionX = (column + .5) / layer->m_sectionXFactor; o->m_positionY = (row + .5) / layer->m_sectionYFactor;
    layer->updateObjectSection(o);
    o->m_positionX = x; o->m_positionY = y;
}

namespace {

void readLed(GJBaseGameLayer* layer, Extra& e, Recording const& level) {
    e.led.clear();
    for (int i : level.shared->led) { auto o = level.things[i].object; e.led.push_back(o->m_positionX); e.led.push_back(o->m_positionY); }
    if (level.shared->delayed) for (int k = 0; k < 2; ++k) { auto const& past = playerOf(layer, k)->m_playerFollowFloats; e.past[k].assign(past.begin(), past.end()); }
}

// How far the player has come in the last step, as GJBaseGameLayer::update hands it on to what goes along.
CCPoint movement(PlayerObject* p) {
    const CCPoint at = p->getPosition();
    return {at.x - p->m_lastPosition.x, p->m_wasTeleported ? 0 : at.y - p->m_lastPosition.y};
}

gdp::ShotPtr pack(std::vector<uint64_t> const& block, std::vector<uint64_t> const& common, std::shared_ptr<Extra const> extra) {
    auto f = std::make_shared<Flight>();
    // Most of it is the same: eight words are looked at together.
    std::array<uint64_t, kWords> words; size_t n = 0;
    uint64_t const *mine = block.data(), *theirs = common.data();
    auto one = [&](int i) { if (mine[i] != theirs[i]) { f->bits[i / 64] |= 1ull << (i % 64); words[n++] = mine[i]; } };
    int i = 0;
    for (; i + 8 <= kWords; i += 8) {
        uint64_t any = 0;
        for (int k = 0; k < 8; ++k) any |= mine[i + k] ^ theirs[i + k];
        if (any) for (int k = 0; k < 8; ++k) one(i + k);
    }
    for (; i < kWords; ++i) one(i);
    auto mixed = [](uint64_t h, uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); h = (h ^ h >> 32) * 0xff51afd7ed558ccdull; return h ^ h >> 29; };
    for (uint64_t b : f->bits) f->whole = mixed(f->whole, b);
    for (size_t k = 0; k < n; ++k) f->whole = mixed(f->whole, words[k]);
    // The further on, the more is different from the start. Then it is kept as the difference to a play from not long ago, which many share.
    if (n > 48) {
        static std::mutex busy; static std::weak_ptr<std::vector<uint64_t> const> last[2]; static std::shared_ptr<std::vector<uint64_t> const> held; static int turn = 0; static std::atomic<int> since{0};
        std::shared_ptr<std::vector<uint64_t> const> bases[2];
        { std::lock_guard lock(busy); for (int k = 0; k < 2; ++k) bases[k] = last[k].lock(); }
        size_t least = n;
        for (auto const& base : bases) {
            if (!base || base->size() != block.size()) continue;
            size_t others = 0; for (int k = 0; k < kWords; ++k) others += mine[k] != (*base)[k];
            if (others < least) { least = others; f->base = base; }
        }
        if (++since > 64 && least > 48) { // a few of them are enough
            since = 0; f->base = std::make_shared<std::vector<uint64_t> const>(block); least = 0;
            std::lock_guard lock(busy); last[turn ^= 1] = held = f->base;
        }
        if (f->base) {
            theirs = f->base->data(); f->bits = {}; n = 0;
            for (int k = 0; k < kWords; ++k) one(k);
        }
    }
    f->words.assign(words.begin(), words.begin() + n);
    if (extra) for (size_t i = 1; i < extra->led.size(); i += 2) f->led = (f->led ^ (uint64_t)(int64_t)std::floor(extra->led[i] / 2)) * 0x9E3779B97F4A7C15ull + 1;
    const auto cores = play::cores(block);
    f->core = cores[0]; f->free = cores[1]; f->still = cores[2];
    for (int k = 0; k < 2; ++k) {
        auto const from = (char const*)(block.data() + k * kPlayerWords);
        std::memcpy(&f->snapped[k], from + kSnapped, 8); std::memcpy(&f->apart[k], from + kApart, 8);
    }
    // What has been left behind for good no longer tells players apart.
    Nodes at; std::memcpy(&at, block.data(), sizeof at);
    static thread_local std::vector<Flight::Used> open; open.clear();
    auto used = [&](GameObject* o, uint64_t how) {
        auto const it = Physics::reaches.find(o); Flight::Reach reach = it == Physics::reaches.end() ? Flight::Reach{} : it->second;
        // Where a cube snaps to on the next block depends on where that is from the last one, up to a long jump, and on how far it was from the middle there.
        if (how >= 5) { if (auto const j = Physics::joins.find(o); j != Physics::joins.end()) reach.last = std::min(reach.last + 300, j->second); else reach.last += 300; }
        if (reach.last <= at.x) return;
        auto hash = [](uint64_t h) { h = (h ^ h >> 32) * 0xff51afd7ed558ccdull; h = (h ^ h >> 29) * 0x9E3779B97F4A7C15ull; return h ^ h >> 32; };
        uint64_t h = (uint64_t)(uintptr_t)o ^ how << 56; const uint64_t block = hash(h);
        if (how >= 5) h ^= std::bit_cast<uint64_t>(f->apart[how - 5]) * 0x9E3779B97F4A7C15ull;
        open.push_back({reach, hash(h), block});
    };
    if (extra) { for (auto const& [o, who] : extra->spent) used(o, (uint64_t)who); for (auto o : extra->broken) used(o, 4); }
    for (int k = 0; k < 2; ++k) if (f->snapped[k]) used((GameObject*)f->snapped[k], 5 + k);
    if (!open.empty()) { // most have the same as others before
        static thread_local std::array<std::shared_ptr<std::vector<Flight::Used> const>, 8> last; static thread_local size_t next = 0;
        auto same = [&](std::shared_ptr<std::vector<Flight::Used> const> const& l) { return l && std::equal(l->begin(), l->end(), open.begin(), open.end(), [](Flight::Used const& a, Flight::Used const& b) { return a.what == b.what && a.at.last == b.at.last; }); };
        const auto it = std::find_if(last.begin(), last.end(), same);
        f->open = it != last.end() ? *it : last[next++ % last.size()] = std::make_shared<std::vector<Flight::Used> const>(open);
    }
    f->extra = std::move(extra);
    return f;
}

void unpack(Flight const& f, std::vector<uint64_t> const& common, std::vector<uint64_t>& block) {
    block = f.base ? *f.base : common;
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
    p.column = o->m_outerSectionIndex; p.row = o->m_middleSectionIndex;
    p.off = o->m_isGroupDisabled; p.offFor = o->m_isGroupDisabledTemp; p.gone = o->m_isDisabled; p.goneToo = o->m_isDisabled2;
    p.flipX = o->m_isFlipX; p.flipY = o->m_isFlipY;
    return p;
}

// Orbs and the like pulse with the music, which goes on by itself. Asks the game whether that changes what is touched.
bool onlyPulses(GameObject* o) {
    if (!o->m_usesAudioScale && !typeinfo_cast<RingObject*>(o)) return false;
    struct Boxes { CCRect rect; std::vector<CCPoint> corners; };
    auto boxes = [&] {
        o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true;
        Boxes b{o->getObjectRect(), {}};
        if (o->m_orientedBox) { o->updateOrientedBox(); b.corners.assign(o->m_orientedBox->m_corners.begin(), o->m_orientedBox->m_corners.end()); }
        return b;
    };
    const float x = o->getScaleX(), y = o->getScaleY();
    if (x == 0 || y == 0) return false;
    const auto before = boxes();
    scaleNode(o, x * 1.5f, y * 1.5f);
    const auto after = boxes();
    scaleNode(o, x, y);
    o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true;
    auto same = [](CCPoint const& a, CCPoint const& b) { return a.x == b.x && a.y == b.y; };
    return same(before.rect.origin, after.rect.origin) && before.rect.size.width == after.rect.size.width && before.rect.size.height == after.rect.size.height
        && std::equal(before.corners.begin(), before.corners.end(), after.corners.begin(), after.corners.end(), same);
}

gdp::Mode modeNow(PlayerObject* p) {
    return p->m_isShip ? gdp::Mode::Ship : p->m_isBird ? gdp::Mode::Ufo : p->m_isBall ? gdp::Mode::Ball : p->m_isDart ? gdp::Mode::Wave
         : p->m_isRobot ? gdp::Mode::Robot : p->m_isSpider ? gdp::Mode::Spider : p->m_isSwing ? gdp::Mode::Swing : gdp::Mode::Cube;
}

} // namespace

// The offset of the box is worked out by the game when it is needed for the first time, so whether that has happened
// yet says more about earlier flights than about this one.
bool Place::operator==(Place const& o) const {
    return x == o.x && y == o.y && xOffset == o.xOffset && yOffset == o.yOffset && xPlain == o.xPlain && yPlain == o.yPlain && turnX == o.turnX && turnY == o.turnY
        && xScale == o.xScale && yScale == o.yScale && nodeX == o.nodeX && nodeY == o.nodeY && rotationX == o.rotationX && rotationY == o.rotationY
        && scaleX == o.scaleX && scaleY == o.scaleY && last.x == o.last.x && last.y == o.last.y && (!hasBox || !o.hasBox || (box.x == o.box.x && box.y == o.box.y)) && column == o.column && row == o.row
        && late == o.late && plainLate == o.plainLate && off == o.off && offFor == o.offFor && gone == o.gone && goneToo == o.goneToo && flipX == o.flipX && flipY == o.flipY;
}

// ---- recording ---------------------------------------------------------------------------------------

Recording* Recording::active = nullptr;

uint64_t Flight::course(int tick) const {
    if (!level) return 0;
    // A level that has come to rest is the same however it got there. When that becomes known, it only holds from the next step on.
    if (!level->known) {
        for (int seen = level->asked;;) {
            if (seen >= Recording::kSaid) { while (!level->known) std::this_thread::yield(); break; }
            if (seen > tick || level->asked.compare_exchange_weak(seen, tick + 1)) return level->kind.load() ^ led;
        }
    }
    return (level->known && tick >= level->still ? level->end : level->kind.load()) ^ led;
}

uint64_t Flight::exact() const {
    uint64_t h = (uint64_t)(uintptr_t)level.get();
    auto add = [&](uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); h = (h ^ h >> 32) * 0xff51afd7ed558ccdull; h ^= h >> 29; };
    add(whole);
    if (extra) {
        auto list = [&](auto const& all) { add(all.size()); for (auto const& v : all) add(std::bit_cast<uint64_t>((double)v)); };
        auto pointers = [&](auto const& all) { add(all.size()); for (auto v : all) add((uint64_t)(uintptr_t)v); };
        for (int k = 0; k < 2; ++k) {
            list(extra->touched[k]); list(extra->used[k]); list(extra->past[k]); pointers(extra->touching[k]);
            add(extra->forces[k].size()); for (auto const& [id, on] : extra->forces[k]) add((uint64_t)(uint32_t)id << 1 | on);
        }
        add(extra->spent.size()); for (auto const& [o, who] : extra->spent) { add((uint64_t)(uintptr_t)o); add(who); }
        pointers(extra->broken); list(extra->led);
        add(extra->activated.size()); for (auto const& a : extra->activated) for (int v : a) add((uint32_t)v);
    }
    return h;
}

uint64_t Flight::track() const { return level && level->origin ? (uint64_t)(uintptr_t)level.get() : 0; }
uint64_t Flight::loose() const { return hash(free, false); }
uint64_t Flight::stance() const { return hash(still, false); }
uint64_t Flight::behind(float x) const {
    uint64_t h = led;
    for (auto const& u : used()) if (u.at.last > x) h ^= u.what;
    return h;
}
uint64_t Flight::spent(float x) const {
    uint64_t h = led;
    for (auto const& u : used()) if (u.at.last > x) h ^= u.block;
    return h;
}
uint64_t Flight::around(float x, float lo, float hi) const {
    uint64_t h = 0;
    if (!open) return h;
    for (auto const& [a, b] : Physics::leaps) if (a <= x && x < b) return behind(x);
    for (auto const& u : used()) if (u.at.since <= x && x < u.at.until && u.at.lo <= hi && lo <= u.at.hi) h ^= u.what;
    return h;
}

bool Physics::usual(gdp::State const& before, gdp::State const& after, int) const {
    auto const& f = static_cast<Flight const&>(*before.shot); auto const& g = static_cast<Flight const&>(*after.shot);
    if (f.snapped != g.snapped || f.apart != g.apart || f.level != g.level || !(f.extra == g.extra || (f.extra && g.extra && *f.extra == *g.extra))) return false;
    if (f.extra && (!f.extra->led.empty() || !f.extra->past[0].empty())) return false;
    if (f.presses != g.presses && waits(before.p1.x)) return false;
    // What the level itself does to the player at this moment is left to the game.
    static thread_local std::vector<uint64_t> a, b;
    unpack(f, common(), a); unpack(g, common(), b);
    static const std::vector<Field> own = [] { std::vector<Field> out; for (auto const& f : layout().own) if (deciding(f.name)) out.push_back(f); return out; }(); // the others are taken from whoever is as far along
    auto const p = (char const*)(a.data() + 2 * layout().playerWords), q = (char const*)(b.data() + 2 * layout().playerWords);
    if (std::any_of(told().begin(), told().end(), [&](Learned const& t) { return t.word >= layout().playerWords && (a[t.word] ^ b[t.word]) & t.mask; })) return false;
    return std::all_of(own.begin(), own.end(), [&](Field const& f) { return !std::memcmp(p + f.at, q + f.at, f.size); });
}

void Physics::differs(gdp::Shot const& a, gdp::Shot const& b, Words& out) const {
    static thread_local std::vector<uint64_t> one, two;
    unpack(static_cast<Flight const&>(a), common(), one); unpack(static_cast<Flight const&>(b), common(), two);
    auto const& mask = compared(); out.clear();
    for (int w = 0; w < kWords; ++w) if ((one[w] ^ two[w]) & mask[w]) out.push_back({w, two[w] & mask[w]});
}

void Physics::kept(gdp::Shot const& before, gdp::Shot const& after, Words& io) const {
    static thread_local std::vector<uint64_t> one, two;
    unpack(static_cast<Flight const&>(before), common(), one); unpack(static_cast<Flight const&>(after), common(), two);
    auto const& mask = compared();
    std::erase_if(io, [&](auto const& o) { const int w = o.first; return ((one[w] ^ two[w]) & mask[w]) || (two[w] & mask[w]) == o.second; });
}

gdp::ShotPtr Physics::overlaid(gdp::Shot const& s, std::pair<int, uint64_t> const* words, size_t count, uint64_t only) const {
    auto const& f = static_cast<Flight const&>(s);
    std::vector<uint64_t> block; unpack(f, common(), block);
    auto const& mask = compared();
    for (size_t i = 0; i < count; ++i) { auto const [w, v] = words[i]; const uint64_t m = mask[w] & only; block[w] = (block[w] & ~m) | (v & m); }
    auto shot = std::const_pointer_cast<gdp::Shot>(pack(block, common(), f.extra));
    static_cast<Flight&>(*shot).level = f.level; static_cast<Flight&>(*shot).presses = f.presses;
    return shot;
}

// Bits outside of what is compared never count. What no member is known for goes together.
std::vector<uint64_t> Physics::members(int word) const {
    auto const& l = layout(); const bool ours = word >= 2 * l.playerWords; const int from = 8 * (ours ? word - 2 * l.playerWords : word % l.playerWords);
    const uint64_t all = compared()[word]; uint64_t rest = all; std::vector<uint64_t> out;
    for (auto const& f : ours ? l.own : l.player) if (f.at < from + 8 && f.at + f.size > from) {
        uint64_t m = 0; for (int i = std::max(f.at, from); i < std::min(f.at + f.size, from + 8); ++i) m |= 0xFFull << ((i - from) * 8);
        if (m &= rest) { out.push_back(m); rest &= ~m; }
    }
    if (rest) out.push_back(rest);
    return out;
}

// The members of each word, as above, and what they are.
struct Member { uint64_t mask; int at, size; bool real, moment; };
static std::vector<std::vector<Member>> const& membersOf() {
    static const auto all = [] {
        auto const& l = layout(); std::vector<std::vector<Member>> out(kWords);
        for (int w = 0; w < kWords; ++w) {
            const bool ours = w >= 2 * l.playerWords; const int from = 8 * (ours ? w - 2 * l.playerWords : w % l.playerWords); uint64_t rest = compared()[w];
            for (auto const& f : ours ? l.own : l.player) if (f.at < from + 8 && f.at + f.size > from) {
                uint64_t m = 0; for (int i = std::max(f.at, from); i < std::min(f.at + f.size, from + 8); ++i) m |= 0xFFull << ((i - from) * 8);
                if (m &= rest) { out[w].push_back({m, std::max(f.at, from) - from, f.size, f.real, momentAt(w)}); rest &= ~m; }
            }
            if (rest) out[w].push_back({rest, 0, 0, false, false});
        }
        return out;
    }();
    return all;
}
// A flag has only two values, so each pair of them says it all. For times and other numbers it matters on which side of some limit they are, and nobody
// has said where that is: so it is tried anew whenever one of the two is of another magnitude.
void Physics::sorts(gdp::Shot const& own, Words const& over, std::vector<uint64_t>& out) const {
    static thread_local std::vector<uint64_t> block; unpack(static_cast<Flight const&>(own), common(), block); out.clear();
    for (auto const& [w, v] : over) for (auto const& m : membersOf()[w]) if ((block[w] ^ v) & m.mask) {
        auto sort = [&, w = w](uint64_t word) -> uint64_t {
            if (m.moment) return std::min<uint64_t>(std::bit_width(ago(block, w, word) / 16), 10);
            const uint64_t is = word >> (8 * m.at);
            if (m.real && (m.size == 4 || m.size == 8)) {
                const double d = m.size == 4 ? (double)std::bit_cast<float>((uint32_t)is) : std::bit_cast<double>(is);
                return !std::isfinite(d) ? 63 : d == 0 ? 0 : (uint64_t)(std::clamp(std::ilogb(d), -4, 20) + 5) << 1 | (uint64_t)(d < 0);
            }
            if (m.size == 1) return is & 0xFF;
            if (m.size == 4) return (uint64_t)std::clamp((int32_t)(uint32_t)is, -1, 30) & 63;
            return (word & m.mask) != 0;
        };
        out.push_back((uint64_t)w << 24 | (uint64_t)m.at << 20 | (sort(block[w]) & 0x3FF) << 10 | (sort(v) & 0x3FF));
    }
    std::sort(out.begin(), out.end());
}
void Physics::fill(gdp::Shot const& own, Words& io, Words const& more) const {
    static thread_local std::vector<uint64_t> block; bool ready = false;
    for (auto const& [w, v] : more) {
        auto const& members = membersOf()[w];
        if (members.size() < 2) continue;
        const auto it = std::lower_bound(io.begin(), io.end(), w, [](auto const& o, int k) { return o.first < k; }); // they are in order
        if (it != io.end() && it->first == w && it->second != v) {
            uint64_t& u = it->second;
            if (!std::exchange(ready, true)) unpack(static_cast<Flight const&>(own), common(), block);
            for (auto const& m : members) if (!((u ^ block[w]) & m.mask)) u = (u & ~m.mask) | (v & m.mask);
        }
    }
}

static std::mutex s_telling;
std::string Physics::learned() {
    auto const& l = layout(); std::string out;
    for (auto const& [word, mask, most] : told()) {
        const bool ours = word >= 2 * l.playerWords; const int whose = ours ? 2 : word / l.playerWords, from = 8 * (ours ? word - 2 * l.playerWords : word % l.playerWords);
        for (auto const& f : ours ? l.own : l.player) if (f.at < from + 8 && f.at + f.size > from && (mask >> (8 * std::max(0, f.at - from)) & 0xFF))
            out += std::to_string(whose) + " " + f.name + " " + std::to_string(from / 8 - f.at / 8) + " " + std::to_string(most) + "\n"; // which word of it
    }
    return out;
}
void Physics::recall(std::string const& from) {
    std::lock_guard lock(s_telling);
    auto const& l = layout(); auto all = std::make_unique<std::vector<Learned>>(told());
    std::istringstream in(from); int whose = 0, part = 0; std::string name; uint64_t most = 0;
    while (in >> whose >> name >> part >> most) {
        if (whose < 0 || whose > 2 || part < 0) continue;
        for (auto const& f : whose == 2 ? l.own : l.player) if (name == f.name) {
            const int at = part ? (f.at / 8 + part) * 8 : f.at, end = std::min(f.at + f.size, at / 8 * 8 + 8);
            if (at >= f.at + f.size) break;
            uint64_t mask = 0; for (int i = at; i < end; ++i) mask |= 0xFFull << (i % 8 * 8);
            const int word = at / 8 + whose * l.playerWords; mask &= compared()[word];
            if (!mask || (most && !momentAt(word))) break;
            const auto it = std::find_if(all->begin(), all->end(), [&](Learned const& t) { return t.word == word; });
            if (it == all->end()) all->push_back({word, mask, most}); else { it->mask |= mask; if (it->most) it->most = most ? std::max(it->most, most) : 0; }
            break;
        }
    }
    s_told = all.release();
}

bool Physics::tell(int word, uint64_t bits, gdp::Shot const& s, uint64_t other) {
    std::lock_guard lock(s_telling);
    bits &= compared()[word];
    // When something was counts for a while, and nobody has said for how long. So at first for twice as long as the more recent of the two was
    // ago; if it still counts after that, this is found like anything else, and it becomes longer. For ever only where even that does not tell.
    uint64_t most = 0;
    if (momentAt(word)) {
        std::vector<uint64_t> block; unpack(static_cast<Flight const&>(s), common(), block);
        const uint64_t a = ago(block, word, block[word]), b = ago(block, word, other);
        if (a != b) most = std::max<uint64_t>(2 * std::min(a, b), 194); // 0.2 seconds, after which what is known of flips and modes has ended
    }
    auto more = std::make_unique<std::vector<Learned>>(told());
    const auto it = std::find_if(more->begin(), more->end(), [&](Learned const& t) { return t.word == word; });
    if (it == more->end()) { if (!bits) return false; more->push_back({word, bits, most}); }
    else if (it->most) { if (most && most <= it->most) return false; it->most = most; }
    else if (bits & ~it->mask) it->mask |= bits;
    else return false;
    s_told = more.release();
    return true;
}

std::string Physics::called(int word, uint64_t bits) const {
    auto const& l = layout(); std::string out;
    const bool ours = word >= 2 * l.playerWords; const int from = 8 * (ours ? word - 2 * l.playerWords : word % l.playerWords);
    for (auto const& f : ours ? l.own : l.player) if (f.at < from + 8 && f.at + f.size > from && (bits >> (8 * std::max(0, f.at - from)) & 0xFF)) out += (out.empty() ? "" : "/") + std::string(f.name);
    return (ours ? "" : word >= l.playerWords ? "second " : "") + (out.empty() ? "node" : out);
}

gdp::ShotPtr Physics::made(gdp::Shot const& origin, gdp::State const& example, gdp::State const& now, float y, Trail const* since) const {
    auto const& from = static_cast<Flight const&>(origin);
    auto const& l = layout();
    struct Part { int at, size; };
    struct Lists { std::vector<Part> points, heights, now, own, times; int clock = -1; };
    static const Lists lists = [&] {
        Lists out;
#define TEXT(name) TEXT_(name)
#define TEXT_(name) #name
        for (auto const& field : l.player) {
            const std::string_view n = field.name;
            if (n == "m_totalTime") out.clock = field.at;
            if (n == "m_position" || n == "m_lastPosition" || n == TEXT(LAST_POSITION)) out.points.push_back({field.at, field.size});
            else if (n == "m_positionX" || n == "m_unmodifiedPositionX" || n == "m_totalTime" || n == "m_gravityMod" || n == "m_controlsDisabled") out.now.push_back({field.at, field.size});
            else if (field.size == 8 && field.real && moment(n)) out.times.push_back({field.at, field.size});
            else if (n == "m_positionY" || n == "m_unmodifiedPositionY") out.heights.push_back({field.at, field.size});
        }
        // Which portal it has gone through and where that has put the floor and the ceiling belongs to the play, not to how far it is.
        static const std::set<std::string_view> portals = {"m_unkInt10", "m_unkInt14", "m_flyCameraY", "m_flyCameraTargetY", TEXT(MAX_PORTAL_Y), "m_lastActivatedPortal1", "m_lastActivatedPortal2"};
#undef TEXT
#undef TEXT_
        for (auto const& field : l.own) if (!deciding(field.name) && !portals.contains(field.name)) out.own.push_back({field.at, field.size});
        return out;
    }();
    static thread_local std::vector<uint64_t> block, there;
    unpack(static_cast<Flight const&>(*example.shot), common(), block); unpack(static_cast<Flight const&>(*now.shot), common(), there);
    auto const at = (char*)block.data(); auto const other = (char const*)there.data();
    Nodes n, m; std::memcpy(&n, at, sizeof n); std::memcpy(&m, other, sizeof m);
    double was = 0, is = 0; if (lists.clock >= 0) { std::memcpy(&was, at + lists.clock, 8); std::memcpy(&is, other + lists.clock, 8); }
    const double later = is - was;
    std::vector<uint64_t> own; for (auto const& t : told()) own.push_back(block[t.word]);
    const double up = (double)y - n.y;
    n.x = m.x; n.y = y; std::memcpy(at, &n, sizeof n);
    for (auto const& p : lists.points) {
        float v; std::memcpy(&v, at + p.at + 4, 4); v = (float)(v + up);
        std::memcpy(at + p.at, other + p.at, 4); std::memcpy(at + p.at + 4, &v, 4);
    }
    for (auto const& p : lists.heights) { double v; std::memcpy(&v, at + p.at, 8); v += up; std::memcpy(at + p.at, &v, 8); }
    for (auto const& p : lists.now) std::memcpy(at + p.at, other + p.at, p.size);
    const size_t second = 8 * l.playerWords; // it only waits
    std::memcpy(at + second, other + second, second);
    for (int k = 0; k < 2; ++k) { std::memcpy(at + k * second + kSnapped, &from.snapped[k], 8); std::memcpy(at + k * second + kApart, &from.apart[k], 8); }
    for (auto const& p : lists.own) std::memcpy(at + 2 * second + p.at, other + 2 * second + p.at, p.size);
    // What tells plays apart is this one's, except for the block it has snapped to, which is what `origin` has.
    for (size_t i = 0; i < own.size(); ++i) {
        auto const [w, mask, most] = told()[i]; const int inside = w % l.playerWords;
        if (w < 2 * l.playerWords && (inside == kSnapped / 8 || inside == kApart / 8)) continue;
        block[w] = (block[w] & ~mask) | (own[i] & mask);
    }
    // When something has begun is remembered as the time of then. The example may be from an earlier step.
    for (auto const& p : lists.times) { double v; std::memcpy(&v, at + p.at, 8); if (v > 0) v += later; std::memcpy(at + p.at, &v, 8); }
    auto shot = std::const_pointer_cast<gdp::Shot>(pack(block, common(), from.extra));
    auto& out = static_cast<Flight&>(*shot);
    out.level = from.level; out.presses = from.presses;
    // Those who share a trail share the presses, too.
    std::vector<Trail const*> all;
    for (; since; since = since->before.get()) {
        std::lock_guard lock(since->busy);
        if (since->own) { out.presses = std::static_pointer_cast<Press const>(since->own); break; }
        all.push_back(since);
    }
    for (; !all.empty(); all.pop_back()) {
        std::lock_guard lock(all.back()->busy);
        if (!all.back()->own) all.back()->own = std::make_shared<Press const>(Press{all.back()->tick - m_first, all.back()->down, out.presses});
        out.presses = std::static_pointer_cast<Press const>(all.back()->own);
    }
    return shot;
}

// The same player at another height: where it is and was, and nothing it remembers of the level.
gdp::ShotPtr Physics::moved(gdp::State const& s, std::array<float, 4> const& to) const {
    auto const& f = static_cast<Flight const&>(*s.shot);
    if (f.extra && (!f.extra->led.empty() || !f.extra->past[0].empty() || !f.extra->past[1].empty())) return nullptr;
    std::vector<uint64_t> block;
    unpack(f, common(), block);
    static const auto of = [](std::vector<std::string_view> const& names) {
        std::vector<int> out;
        for (auto const& field : layout().player) if (std::find(names.begin(), names.end(), field.name) != names.end()) out.push_back(field.at);
        return out;
    };
#define TEXT(name) TEXT_(name)
#define TEXT_(name) #name
    static const auto points = of({"m_position", "m_lastPosition", TEXT(LAST_POSITION)}), across = of({"m_positionX", "m_unmodifiedPositionX"}), heights = of({"m_positionY", "m_unmodifiedPositionY"});
#undef TEXT
#undef TEXT_
    for (int k = 0; k < (s.dual ? 2 : 1); ++k) {
        gdp::Player const& p = k ? s.p2 : s.p1;
        const float x = p.sideways ? to[2 * k] : to[2 * k + 1], y = p.sideways ? to[2 * k + 1] : to[2 * k]; // in the level
        auto const at = (char*)(block.data() + k * layout().playerWords);
        Nodes n; std::memcpy(&n, at, sizeof n);
        auto move = [&](float& now, float there, int part, std::vector<int> const& exact) {
            const double by = (double)there - now;
            if (by == 0) return;
            now = there;
            for (int i : points) { float v; std::memcpy(&v, at + i + part, 4); v = (float)(v + by); std::memcpy(at + i + part, &v, 4); }
            for (int i : exact) { double v; std::memcpy(&v, at + i, 8); v += by; std::memcpy(at + i, &v, 8); }
        };
        move(n.x, x, 0, across); move(n.y, y, 4, heights);
        std::memcpy(at, &n, sizeof n);
    }
    auto shot = std::const_pointer_cast<gdp::Shot>(pack(block, common(), f.extra));
    static_cast<Flight&>(*shot).level = f.level; static_cast<Flight&>(*shot).presses = f.presses;
    return shot;
}
uint64_t Flight::alike() const { return hash(core, true); }
uint64_t Flight::hash(uint64_t h, bool used) const {
    h ^= led;
    if (used) for (auto const& u : this->used()) h ^= u.what;
    if (!extra) return h;
    auto add = [&](uint64_t v) { h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); h = (h ^ h >> 32) * 0xff51afd7ed558ccdull; h ^= h >> 29; };
    for (int k = 0; k < 2; ++k) {
        for (int v : extra->touched[k]) add((uint32_t)v);
        add(extra->touching[k].size()); for (auto o : extra->touching[k]) add((uint64_t)(uintptr_t)o);
        for (auto const& [id, on] : extra->forces[k]) add((uint64_t)(uint32_t)id << 1 | on);
    }
    for (double v : extra->led) add(std::bit_cast<uint64_t>(v));
    return h;
}

int Recording::Shared::passed(PlayerObject* p) const {
    auto const& all = p->m_isSideways ? up : across;
    const float at = p->m_isSideways ? p->getPositionY() : p->getPositionX();
    return (int)(std::upper_bound(all.begin(), all.end(), at) - all.begin());
}

void Recording::begin(PlayLayer* layer, std::vector<std::pair<GameObject*, int>> const& list) {
    shared = std::make_shared<Shared>(); shared->memory = Mark::memory();
    for (auto o : CCArrayExt<GameObject*>(layer->m_objects)) {
        if (!o) continue;
        if (o->m_isDisabled || o->m_isDisabled2) shared->gone.push_back(o);
        if (o->m_objectType == GameObjectType::Breakable) shared->breakable.push_back(o);
        auto e = typeinfo_cast<EffectGameObject*>(o);
        if (o->m_objectType != GameObjectType::Modifier || (e && Physics::mayTrigger(e))) if (auto u = typeinfo_cast<EnhancedGameObject*>(o)) shared->usable.push_back(u);
        if (!e || o->m_objectType != GameObjectType::Modifier || Physics::onlyLooks(o->m_objectID)) continue;
        shared->events |= o->m_objectID == 3604;
        if (o->m_objectID == 1595) shared->clicks.push_back({e, e->m_isTouchTriggered || e->m_isSpawnTriggered ? -1e9f : (float)o->m_positionX});
        if (e->m_isTouchTriggered || e->m_isSpawnTriggered || Physics::mayTrigger(e)) continue;
        shared->across.push_back((float)o->m_positionX); shared->up.push_back((float)o->m_positionY);
    }
    std::sort(shared->gone.begin(), shared->gone.end());
    std::sort(shared->across.begin(), shared->across.end()); std::sort(shared->up.begin(), shared->up.end());
    for (auto [object, index] : list) {
        CCRect const& r = object->getObjectRect();
        things.push_back({object, index, std::max(r.size.width, r.size.height) / 2, Places::none()});
        if (onlyPulses(object)) { auto& t = things.back(); t.pulses = true; t.scaleX = object->getScaleX(); t.scaleY = object->getScaleY(); ++shared->pulsing; }
    }
    std::set<int> followed, locked;
    for (auto o : CCArrayExt<GameObject*>(layer->m_objects)) if (auto e = o ? typeinfo_cast<EffectGameObject*>(o) : nullptr) {
        if (o->m_objectID == 1814) { followed.insert(e->m_targetGroupID); shared->delayed |= e->m_followYDelay > 0; }
        if (e->m_lockToPlayerX || e->m_lockToPlayerY) locked.insert(e->m_targetGroupID);
    }
    auto in = [&](std::set<int> const& groups, GameObject* o) { return std::any_of(groups.begin(), groups.end(), [&](int g) { auto group = layer->getGroup(g); return group && group->containsObject(o); }); };
    if (!followed.empty() || !locked.empty()) for (int i = 0; i < (int)things.size(); ++i) {
        const bool follows = in(followed, things[i].object);
        if (follows || in(locked, things[i].object)) { shared->led.push_back(i); shared->natural.push_back(!follows); }
    }
}

void Recording::like(Recording const& other) {
    shared = other.shared;
    for (auto const& t : other.things) things.push_back({t.object, t.index, t.reach, Places::none(), false, -1, t.pulses, t.scaleX, t.scaleY});
}

void Recording::clear(Recording const& like) {
    steps.clear(); things.clear(); marks.clear(); problem.clear(); came.reset(); buttons.clear(); deaths.clear();
    m_after.clear(); m_led.clear(); m_stored = 0; m_tick = 0;
    this->like(like);
}

void Recording::step(PlayLayer* layer, int tick, bool button) {
    m_tick = tick;
    if (!problem.empty()) return;
    if (tick == 0) { // a restart leaves this clock running, and how long it has been before the first one is never the same: so every flight, and every launch, would have another time, rounded otherwise
        constexpr double kClock = 4; // long enough ago for what has been before
        for (int k = 0; k < 2; ++k) {
            auto p = playerOf(layer, k); const double by = kClock - p->m_totalTime; if (by == 0) continue;
            for (auto const& f : layout().player) if (f.real && f.size == 8 && moment(f.name) && std::string_view(f.name) != "m_lastJumpTime") { // what was just now stays just now
                double at; std::memcpy(&at, (char*)p + f.from, 8); if (at > 0) { at = std::max(0., at + by); std::memcpy((char*)p + f.from, &at, 8); }
            }
            p->m_totalTime = shared->clock[k] = kClock;
        }
        layer->m_gameState.m_totalTime = shared->levelClock = kClock; shared->clocked = true; // the players take theirs over from the level at the next step
    }
    const bool store = keep || (expected && tick == expectedAt);
    if (store) {
        std::vector<uint64_t> block; readBlock(layer, block, button);
        Extra extra; readExtra(layer, extra); readLed(layer, extra, *this);
        if (shared->common.empty()) shared->common = block;
        auto shot = pack(block, shared->common, extra.empty() ? nullptr : std::make_shared<Extra const>(std::move(extra)));
        if (expected && tick == expectedAt) came = shot;
        if (keep && !layer->m_levelEndAnimationStarted) seen.push_back(std::move(shot)); // the player does not fly any more
    }
    if (tick < from) return;
    if (!steps.empty() && !m_led.empty()) shifted(steps.back().late, 0);
    buttons.push_back(button); deaths.push_back(0);
    auto& s = steps.emplace_back();
    for (int k = 0; k < 2; ++k) {
        auto p = playerOf(layer, k);
        s.time[k] = p->m_totalTime; s.gravity[k] = p->m_gravityMod; s.locked[k] = p->m_controlsDisabled;
    }
    auto p = layer->m_player1;
    s.settled = tick == 0 || (p->m_position.x == p->getPositionX() && p->m_position.y == p->getPositionY());
    s.passed = shared->passed(p); s.x = p->getPositionX(); s.y = p->getPositionY();
    if (m_led.empty()) for (int i : shared->led) { m_led.push_back(things[i].object->m_positionX); m_led.push_back(things[i].object->m_positionY); }
}

// All that moves has moved, and the player comes next.
void Recording::phase(PlayLayer* layer, float inner) {
    auto s = now();
    if (!s || s->seen || !problem.empty()) return;
    s->seen = true; s->inner = inner;
    if (!m_led.empty()) shifted(s->shifts, (int)s->leads.size());
    auto const& l = layout();
    s->world = std::make_shared<std::vector<uint8_t>>(kWorld.bytes);
    gather<kWorld>(&layer->m_gameState, s->world->data());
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
        if (!nearby && !t.nearby && !t.places->empty()) continue;
        Place p = readPlace(t.object);
        if (t.pulses) { p.scaleX = t.scaleX; p.scaleY = t.scaleY; }
        if (t.places->empty() || !(t.places->back().second == p)) {
            if (t.places->empty()) t.places = std::make_shared<Places>();
            t.places->push_back({m_tick, p});
            if ((m_stored += 48) > (size_t)1 << 30) { problem = "too much moves"; things.clear(); return; }
        }
        t.nearby = nearby; if (nearby) t.met = m_tick;
    }
}

// What has moved things that go along with the player since the last look.
void Recording::shifted(std::vector<Shift>& to, int before) {
    for (size_t k = 0; k < shared->led.size(); ++k) {
        auto o = things[shared->led[k]].object;
        double &x = m_led[2 * k], &y = m_led[2 * k + 1];
        if (o->m_positionX == x && o->m_positionY == y) continue;
        to.push_back({before, (int)k, o->m_positionX - x, o->m_positionY - y});
        x = o->m_positionX; y = o->m_positionY;
    }
}

std::shared_ptr<std::vector<int> const> const& Recording::members(CCArray* objects) {
    auto& found = m_members[objects];
    if (!found || objects->count() < 8) { // the game uses the same short list for different objects
        auto list = std::make_shared<std::vector<int>>();
        for (size_t k = 0; k < shared->led.size(); ++k) if (objects->containsObject(things[shared->led[k]].object)) list->push_back((int)k);
        if (!found || *found != *list) found = std::move(list);
    }
    return found;
}

// The game moves them all one step towards the player.
void Recording::following(PlayLayer* layer, float dt, bool done) {
    auto s = now();
    if (!s || m_led.empty()) return;
    if (done) { std::vector<Shift> none; if (!s->leads.empty() && !s->leads.back().follows.empty()) shifted(none, 0); return; }
    Lead lead; lead.dt = dt;
    for (auto const& c : layer->m_effectManager->COMMANDS) if (c.m_followYSpeed != 0) lead.follows.push_back(c);
    if (lead.follows.empty()) return;
    shifted(s->shifts, (int)s->leads.size());
    s->leads.push_back(std::move(lead));
}

void Recording::moving(PlayLayer* layer, bool done) {
    auto s = now();
    if (!s || m_led.empty()) return;
    m_moves = !done;
    if (!done) {
        m_locked.clear();
        for (auto const& c : layer->m_effectManager->COMMANDS) if (c.m_commandType == 0 && (c.m_lockToPlayerX || c.m_lockToPlayerY) && !c.m_finished && !c.m_disabled) m_locked.push_back(&c);
        if (m_locked.empty()) return;
        auto p = layer->m_player1; auto m = layer->m_effectManager;
        const CCPoint own = movement(p);
        if (own.x != m->m_unk780 || own.y != m->m_unk784) shared->unsure = true;
        return;
    }
    // The game leaves out what does not move, but another player may.
    while (!m_locked.empty()) {
        auto group = layer->getGroup(m_locked.back()->m_targetGroupID);
        moves(layer, group, 0, 0, true, false);
        std::erase_if(m_locked, [&](auto c) { return layer->getGroup(c->m_targetGroupID) == group; });
    }
}

void Recording::moves(PlayLayer* layer, CCArray* objects, double x, double y, bool lock, bool done) {
    auto s = now();
    if (!s || !objects || m_led.empty()) return;
    auto const& list = members(objects);
    if (list->empty()) return;
    if (done) { std::vector<Shift> none; shifted(none, 0); return; }
    shifted(s->shifts, (int)s->leads.size());
    Lead lead; lead.things = list; lead.x = x; lead.y = y; lead.lock = lock;
    if (m_moves && std::any_of(m_locked.begin(), m_locked.end(), [&](auto c) { return layer->getGroup(c->m_targetGroupID) == objects; })) {
        auto m = layer->m_effectManager;
        double sumX = 0, sumY = 0;
        for (auto const& c : m->COMMANDS) {
            if (c.m_commandType != 0 || layer->getGroup(c.m_targetGroupID) != objects) continue;
            const bool active = !c.m_finished && !c.m_disabled;
            Lead::Part part{c.m_deltaX, c.m_deltaY, 0, 0};
            if (active && c.m_lockToPlayerX) { part.x = 0; part.byX = c.m_moveModX; if (c.m_deltaX != m->m_unk780 * part.byX) shared->unsure = true; }
            if (active && c.m_lockToPlayerY) { part.y = 0; part.byY = c.m_moveModY; if (c.m_deltaY != m->m_unk784 * part.byY) shared->unsure = true; }
            sumX += part.x + m->m_unk780 * part.byX; sumY += part.y + m->m_unk784 * part.byY;
            lead.parts.push_back(part);
        }
        // The sum has to be what the game has made of it.
        lead.narrow = sumX != x || sumY != y;
        if (lead.narrow && ((float)sumX != x || (float)sumY != y)) shared->unsure = true;
        std::erase_if(m_locked, [&](auto c) { return layer->getGroup(c->m_targetGroupID) == objects; });
    }
    s->leads.push_back(std::move(lead));
}

void Recording::collided(PlayLayer* layer, float dt, bool ignore) {
    auto s = now();
    if (!s) return;
    s->collide = dt; s->ignore = ignore;
    auto const& l = layout();
    m_after.assign(l.own.size(), 0);
    for (size_t i = 0; i < l.own.size(); ++i) std::memcpy(&m_after[i], (char const*)&layer->m_gameState + l.own[i].from, l.own[i].size);
}

void Recording::finish() {
    while (!steps.empty() && (!steps.back().seen || steps.back().update == 0 || steps.back().collide == 0)) steps.pop_back();
    if (steps.empty()) problem = "nothing was recorded";
    for (auto const& s : steps) if (!s.seen) problem = "steps are missing";
    if (problem.empty() && !origin) index();
}

static int placeAt(Places const& places, int tick) {
    int a = 0, b = (int)places.size(); // the first one after `tick`
    while (a < b) { const int m = (a + b) / 2; if (places.tick(m) <= tick) a = m + 1; else b = m; }
    return std::max(0, a - 1);
}

// What it has in common with another recording is only kept once.
void Recording::settle(std::shared_ptr<Recording const> const& plain) {
    flown = true;
    if (plain.get() == this) { known = true; return; }
    auto base = origin;
    while (!base->known) base = base->origin;
    parent = base; depth = base->depth + 1; changed.clear();
    const int stop = last();
    for (size_t i = 0; i < steps.size(); ++i) {
        auto const& same = base->at(from + (int)i).world;
        if (*same == *steps[i].world) steps[i].world = same;
    }
    for (size_t i = 0; i < things.size(); ++i) {
        auto& t = things[i]; auto const& b = base->things[i];
        if (t.places == b.places) continue;
        auto const& was = *b.places; auto const& now = *t.places;
        size_t a = was.empty() ? 0 : placeAt(was, from), z = a;
        while (z < was.size() && was.tick(z) < stop) ++z;
        // What has been far away all the time cannot have been touched, and nobody has kept track of it.
        bool same = t.met < 0;
        if (!same) {
            same = z - a == now.size();
            for (size_t k = 0; same && k < now.size(); ++k) same = (k == 0 || was.tick(a + k) == now.tick(k)) && was.place(a + k) == now.place(k);
        }
        if (same) t.places = b.places; else { changed.push_back((int)i); t.places->trim(); }
    }
    m_cells.clear(); index();
    if (until < plain->last()) return;
    // From where on nothing changes any more, and how that is different from the plain flight.
    auto mix = [](uint64_t a, uint64_t b) { a ^= b + 0x9E3779B97F4A7C15ull + (a << 6) + (a >> 2); return a * 0xBF58476D1CE4E5B9ull; };
    uint64_t rest = 0;
    still = from;
    for (int i = 0; i < (int)steps.size(); ++i) {
        auto const& s = steps[i]; auto const& p = plain->at(from + i);
        if (s.inner != p.inner || s.update != p.update || s.collide != p.collide || s.turn != p.turn || s.locked[0] != p.locked[0] || s.locked[1] != p.locked[1]) still = from + i + 1;
    }
    auto const& led = shared->led;
    for (size_t i = 0; i < things.size(); ++i) {
        auto const& a = plain->things[i].places; auto const& b = things[i].places;
        if (a == b || a->empty() || b->empty() || std::binary_search(led.begin(), led.end(), (int)i)) continue;
        still = std::max({still, a->tick(a->size() - 1), b->tick(b->size() - 1)});
        const Place p = b->back().second;
        if (p == a->back().second) continue;
        rest = mix(mix(rest, i), mix((uint64_t)(int64_t)std::lround(p.x * 4) << 32 ^ (uint32_t)std::lround(p.y * 4), (uint64_t)(p.off || p.gone)));
    }
    end = rest;
    still = std::max(still, asked.fetch_or(kSaid) & (kSaid - 1));
    known = true;
}

// A flight that has gone on from a mark in this one.
void Recording::append(Recording const& more) {
    const int stop = last();
    for (int t = stop; t < more.last(); ++t) steps.push_back(more.at(t));
    for (size_t i = 0; i < things.size(); ++i) {
        auto& t = things[i]; auto const& m = more.things[i];
        if (m.met < 0 && t.met < more.from) continue;
        // May belong to another one, too.
        auto places = std::make_shared<Places>();
        for (auto const& p : *t.places) if (p.first < stop) places->push_back(p);
        auto put = [&](int tick, Place const& p) { if (places->empty() || !(places->back().second == p)) places->push_back({tick, p}); };
        if (!m.places->empty()) {
            size_t k = 0;
            while (k + 1 < m.places->size() && m.places->tick(k + 1) <= stop) ++k;
            put(stop, (*m.places)[k].second);
            for (++k; k < m.places->size(); ++k) put((*m.places)[k].first, (*m.places)[k].second);
        }
        t.places = std::move(places); t.met = std::max(t.met, m.met);
    }
    marks.insert(marks.end(), more.marks.begin(), more.marks.end());
    until = more.until;
}

bool Recording::button(int tick) const {
    if (!placed()) return tick < (int)inputs.size() && inputs[tick];
    for (auto r = this; r; r = r->origin.get()) {
        if (tick > r->allowed) return false;
        if (tick == r->allowed) return r->down;
    }
    return false;
}

// From a mark, only the steps in which one of these ways has set something off do so again.
bool Recording::holds() const {
    if (!placed()) return m_tick > allowed;
    for (auto r = this; r; r = r->origin.get()) if (r->allowed == m_tick) return false;
    return true;
}

bool Recording::placed() const {
    if (start) return true;
    for (Recording const* r = this; r->origin; r = r->origin.get()) if (!r->before) return false;
    return origin != nullptr;
}

bool Recording::enter(PlayLayer* layer, int tick) {
    if (!placed()) return false;
    for (Recording const* r = this; r; r = r->origin.get()) if (r->allowed == tick && r->before) {
        auto const& flight = static_cast<Flight const&>(*r->before);
        std::vector<uint64_t> block;
        unpack(flight, shared->common, block);
        writeBlock(layer, block); play::keep(layer);
        static const Extra none;
        Extra const& e = flight.extra ? *flight.extra : none;
        writeExtra(layer, e);
        for (auto o : shared->usable) o->m_activatedByPlayer1 = o->m_activatedByPlayer2 = false;
        for (auto const& [o, who] : e.spent) { o->m_activatedByPlayer1 = who & 1; o->m_activatedByPlayer2 = who & 2; }
        // The level has not done this, so it is not taken for a change that everyone goes through.
        if (!m_after.empty()) for (size_t i = 0; i < layout().own.size(); ++i) { m_after[i] = 0; std::memcpy(&m_after[i], (char const*)&layer->m_gameState + layout().own[i].from, layout().own[i].size); }
        // What has gone off by touch in this play, and nothing else, does not go off again. Portals are in that list as well.
        for (auto o : shared->usable) for (int k = 0; k < 2; ++k) {
            const int player = playerOf(layer, k)->m_uniqueID;
            layer->m_effectManager->removeTriggeredID(o->m_uniqueID, player);
#if GEODE_COMP_GD_VERSION < 22090
            if (o->m_objectType == GameObjectType::Modifier && (k ? o->m_activatedByPlayer2 : o->m_activatedByPlayer1)) layer->m_effectManager->storeTriggeredID(o->m_uniqueID, player);
#endif
        }
        for (auto o : shared->breakable) o->m_isDisabled = o->m_isDisabled2 = std::binary_search(shared->gone.begin(), shared->gone.end(), o) || std::binary_search(e.broken.begin(), e.broken.end(), o);
        for (size_t k = 0; 2 * k < e.led.size() && k < shared->led.size(); ++k) {
            auto o = things[shared->led[k]].object;
            const double x = e.led[2 * k] - o->m_positionX, y = e.led[2 * k + 1] - o->m_positionY;
            if (x == 0 && y == 0) continue;
            const bool late = o->getPositionX() != (float)o->m_positionX || o->getPositionY() != (float)o->m_positionY;
            o->m_positionX = e.led[2 * k]; o->m_positionY = e.led[2 * k + 1];
            o->m_unmodifiedPositionX += x; o->m_unmodifiedPositionY += y; o->m_lastPosition.x += (float)x; o->m_lastPosition.y += (float)y;
            if (late) moveNode(o, o->getPositionX() + (float)x, o->getPositionY() + (float)y); else moveNode(o, (float)o->m_positionX, (float)o->m_positionY);
            o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true;
            if (shared->natural[k]) layer->updateObjectSection(o);
        }
        return true;
    }
    return false;
}

void Recording::mark(PlayLayer* layer, int tick, bool down, double perStep) {
    if (Mark::off || again || !problem.empty() || tick <= std::max(allowed, from) || tick >= until) return;
    static double cost = 0;                                          // of one, in seconds
    static std::deque<std::weak_ptr<Mark>> all;                      // of the flights that branch off
    static size_t began = 0; static int taken = 0;                   // to see how much memory one takes
    constexpr size_t kPlain = 192u << 20, kOthers = 96u << 20;       // for all of the plain flight, and for the last ones of the others
    if (!origin && marks.empty()) { began = Mark::memory(); taken = 0; }
    const int before = marks.empty() ? from : marks.back()->tick;
    // Everyone starts from the plain flight.
    const int apart = !origin ? m_apart : std::clamp(perStep > 0 ? (int)(cost * 3 / perStep) : 0, 96, 960);
    const bool ends = tick >= until - 28 && tick <= until - 24;      // it may have to go on from there
    if (tick - before < (ends ? 6 : apart)) return;
    const auto begin = std::chrono::steady_clock::now();
    auto m = Mark::take(layer, tick, down, marks.empty() ? nullptr : marks.back().get());
    if (!m) return;
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    cost = cost > 0 ? cost * .8 + took * .2 : took;
    marks.push_back(m);
    if (!origin) {
        if (++taken >= 8) if (const size_t now = Mark::memory(); now > began) Mark::each = (now - began) / taken;
        // Too much in all: every other one goes, and the next ones are as far apart.
        if (marks.size() >= 16 && marks.size() * Mark::each > kPlain) {
            for (size_t i = 1; i < marks.size(); ++i) if (i % 2 == 0) marks[i / 2] = marks[i];
            marks.resize((marks.size() + 1) / 2); m_apart *= 2;
        }
        return;
    }
    all.push_back(m);
    const size_t most = Mark::each ? std::clamp<size_t>(kOthers / Mark::each, 16, 120) : 120;
    for (size_t n = all.size(); n-- > most;) {
        auto oldest = all.front(); all.pop_front();
        if (oldest.use_count() > 1) all.push_back(oldest);           // a flight is about to start there
        else if (auto old = oldest.lock()) old->clear();
    }
}

// Without where the camera is heading.
static std::vector<std::pair<int, uint64_t>> counting(std::vector<std::pair<int, uint64_t>> own) {
    static const std::set<std::string_view> camera = {"m_flyCameraY", "m_cameraCenterY", "m_cameraMoveYTarget", "m_flyCameraTargetY", "m_unkInt10", "m_unkInt12", "m_unkInt13", "m_unkInt14"};
    static const auto looks = [] { std::vector<char> out; for (auto const& f : layout().own) out.push_back(camera.contains(f.name)); return out; }();
    std::erase_if(own, [](auto const& o) { return looks[o.first]; });
    return own;
}

// What only the picture shows does not count, `world` tells that it differs: the camera follows the player with a delay, and the
// sprites of what it does not show are not kept up to date.
std::string Recording::unlike(Recording const& real, int a, int b, bool& world) const {
    // Before a play is put in, a flight from a mark has no one in its place, but one from the start has the play already.
    a = std::max({a, from, real.whole ? real.allowed : real.from}); b = std::min({b, last(), real.last()});
    if (a >= b) return "nothing in common";
    for (int t = a; t < b; ++t) {
        auto const& s = at(t); auto const& r = real.at(t);
        auto say = [&](const char* what, double x, double y) { return fmt::format("step {}: {} {} instead of {}", t, what, x, y); };
        if (s.x != r.x) return say("player at", s.x, r.x);
        if (s.inner != r.inner) return say("inner", s.inner, r.inner);
        if (s.update != r.update) return say("update", s.update, r.update);
        if (s.collide != r.collide) return say("collide", s.collide, r.collide);
        if (s.turn != r.turn) return say("turn", s.turn, r.turn);
        if (s.settled != r.settled) return say("frame", s.settled, r.settled);
        for (int k = 0; k < 2; ++k) {
            if (s.time[k] != r.time[k]) return say("time", s.time[k], r.time[k]);
            if (s.gravity[k] != r.gravity[k]) return say("gravity", s.gravity[k], r.gravity[k]);
            if (s.locked[k] != r.locked[k]) return say("locked", s.locked[k], r.locked[k]);
            world |= s.ground[k] != r.ground[k]; // the picture of it, which goes along with the camera
        }
        if (t > a && s.own != r.own) {
            if (counting(s.own) != counting(r.own)) return say("own changes", (double)s.own.size(), (double)r.own.size());
            world = true;
        }
        world |= *s.world != *r.world;
    }
    for (size_t i = 0; i < things.size(); ++i) {
        Places const &mine = *things[i].places, &others = *real.things[i].places;
        if (&mine == &others || mine.empty() || others.empty()) continue;
        auto look = [&](int t) -> std::string {
            const Place p = mine[placeAt(mine, t)].second, q = others[placeAt(others, t)].second;
            const float x = at(t).x, reach = 900 + things[i].reach;
            if (p == q || (std::fabs((float)p.x - x) >= reach && std::fabs((float)q.x - x) >= reach)) return {};
            Place seen = q; seen.nodeX = p.nodeX; seen.nodeY = p.nodeY; seen.late = p.late;
            if (p == seen) { world = true; return {}; }
            std::string what;
            auto differ = [&](const char* name, auto const& a, auto const& b) { if (!(a == b)) what += fmt::format(" {} {}/{}", name, a, b); };
#define DIFFER(field) differ(#field, p.field, q.field)
            DIFFER(xOffset); DIFFER(yOffset); DIFFER(xPlain); DIFFER(yPlain); DIFFER(turnX); DIFFER(turnY); DIFFER(xScale); DIFFER(yScale); DIFFER(nodeX); DIFFER(nodeY);
            DIFFER(rotationY); DIFFER(scaleX); DIFFER(scaleY); DIFFER(last.x); DIFFER(last.y); DIFFER(late); DIFFER(plainLate); DIFFER(offFor); DIFFER(gone); DIFFER(goneToo); DIFFER(flipX); DIFFER(flipY);
#undef DIFFER
            return fmt::format("step {}: object {} at {} {} turned {} off {} square {} {} instead of {} {} turned {} off {} square {} {}", t, (int)things[i].object->m_objectID,
                p.x, p.y, p.rotationX, p.off, p.column, p.row, q.x, q.y, q.rotationX, q.off, q.column, q.row) + what;
        };
        if (auto bad = look(a); !bad.empty()) return bad;
        for (auto places : {&mine, &others}) for (size_t k = 0; k < places->size(); ++k) if (const int t = places->tick(k); t > a && t < b) if (auto bad = look(t); !bad.empty()) return bad;
    }
    return {};
}

std::string Recording::strays(bool& world) const {
    // The one it branches off from may itself have done so in the same step. Then the one before that shows more.
    auto real = origin.get();
    int leaves = allowed;
    while (real->origin && std::max(from, real->whole ? real->allowed : real->from) >= leaves) { leaves = std::min(leaves, real->allowed); real = real->origin.get(); }
    return unlike(*real, from, leaves, world);
}

void Recording::index() {
    float left = 1e9f, right = -1e9f;
    std::vector<std::pair<float, float>> spans;
    for (auto const& t : things) {
        float a = 1e9f, b = -1e9f;
        for (auto const& [tick, p] : *t.places) { a = std::min({a, (float)p.x, p.nodeX}); b = std::max({b, (float)p.x, p.nodeX}); }
        if (a <= b) { a -= kNear + t.reach; b += kNear + t.reach; left = std::min(left, a); right = std::max(right, b); }
        spans.push_back({a, b});
    }
    if (left >= right) return;
    m_left = left; m_cells.resize(std::min(100'000, (int)((right - left) / kCell) + 1));
    for (size_t i = 0; i < things.size(); ++i) if (spans[i].first <= spans[i].second)
        for (int c = std::max(0, (int)((spans[i].first - left) / kCell)); c <= (int)((spans[i].second - left) / kCell) && c < (int)m_cells.size(); ++c) m_cells[c].push_back((int)i);
}

std::vector<int> const& Recording::cell(float x) const {
    static const std::vector<int> none;
    const int c = (int)((x - m_left) / kCell);
    return x < m_left || c >= (int)m_cells.size() ? none : m_cells[c];
}

// ---- flying ------------------------------------------------------------------------------------------

Physics* Physics::active = nullptr;

Physics::Physics(PlayLayer* layer, gdp::Simulator const& like, gdp::World const& world, std::shared_ptr<Recording const> plain)
    : Game(like), m_layer(layer), m_world(world), m_plain(std::move(plain)), m_level(m_plain) {
    std::set<int> uids;
    std::set<GameObject*> own;
    for (auto const& t : m_plain->things) own.insert(t.object);
    for (auto const& o : world.objects) { uids.insert(o.uid); m_kinds.emplace(o.uid, o.kind); }
    auto const& gone = m_plain->shared->gone;
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        if (!obj) continue;
        m_all.push_back(obj);
        if (!own.contains(obj)) m_still.push_back({obj, std::binary_search(gone.begin(), gone.end(), obj)});
        if (auto e = typeinfo_cast<EnhancedGameObject*>(obj)) m_usable.push_back(e);
        if (!uids.contains(obj->m_uniqueID) || (obj->m_objectID != 1917 && obj->m_objectID != 2900)) continue;
        if (auto e = typeinfo_cast<EffectGameObject*>(obj); e && !e->m_isTouchTriggered && !e->m_isSpawnTriggered) m_gates.push_back({e, (float)e->m_positionX});
    }
    // As long as no play makes the level go on otherwise, everything that moves is where the recording has it.
    auto const& shared = *m_plain->shared;
    m_follows = shared.led.empty() && shared.clicks.empty() && !shared.events && sources(layer);
    m_memory = Mark::memory();
    measure(); snaps();
    m_spots.resize(m_plain->things.size()); m_cursor.assign(m_plain->things.size(), 0);
    m_moving = std::count_if(m_plain->things.begin(), m_plain->things.end(), [](auto const& t) { return t.places->size() > 1; }) > 24;
}

// What the player sets off may toggle things and start other triggers, and those move something. Only that can be somewhere else than in
// the recording of the level by itself.
bool Physics::sources(GJBaseGameLayer* layer) {
    static const std::set<int> toggles = {1049, 1594, 1268, 1616, 1595}, moves = {901, 1346, 1347, 1585, 2067}; // those that start or stop others; those that move
    std::set<int> seen; std::vector<int> groups;
    for (auto obj : m_all) {
        auto const kind = m_kinds.find(obj->m_uniqueID);
        if (kind == m_kinds.end() || (kind->second != Kind::TriggerOrb && kind->second != Kind::TouchTrigger)) continue;
        m_sources.insert(obj->m_uniqueID);
        auto e = typeinfo_cast<EffectGameObject*>(obj);
        if (!e || onlyLooks(obj->m_objectID)) continue;
        if (!toggles.contains(obj->m_objectID)) return false;
        groups.push_back(e->m_targetGroupID);
    }
    while (!groups.empty()) {
        const int group = groups.back(); groups.pop_back();
        if (group <= 0 || !seen.insert(group).second) continue;
        auto all = layer->getGroup(group);
        if (!all) continue;
        for (auto obj : CCArrayExt<GameObject*>(all)) {
            auto e = obj && obj->m_objectType == GameObjectType::Modifier ? typeinfo_cast<EffectGameObject*>(obj) : nullptr;
            if (!e || onlyLooks(obj->m_objectID)) continue;
            if (toggles.contains(obj->m_objectID)) { groups.push_back(e->m_targetGroupID); continue; }
            if (!moves.contains(obj->m_objectID)) return false;
            if (auto moved = layer->getGroup(e->m_targetGroupID)) for (auto o : CCArrayExt<GameObject*>(moved)) m_astray.insert(o);
        }
    }
    return true;
}

void Physics::measure() {
    reaches.clear(); leaps.clear();
    auto const& world = m_world;
    for (auto e : m_usable) {
        auto const kind = m_kinds.find(e->m_uniqueID); const auto type = e->m_objectType;
        if (kind != m_kinds.end() ? kind->second == Kind::Decoration : type == GameObjectType::SecretCoin || type == GameObjectType::UserCoin
            || type == GameObjectType::InverseMirrorPortal || type == GameObjectType::NormalMirrorPortal) reaches[e] = {.last = -1e30f};
    }
    std::set<int> moving; std::unordered_map<int, Flight::Reach> ways;
    for (auto const& t : m_plain->things) {
        const int uid = t.object->m_uniqueID;
        moving.insert(uid);
        if (!m_follows || !t.places || t.places->empty() || m_astray.contains(t.object)) continue;
        Flight::Reach w{1e30f, -1e30f, 1e30f, -1e30f, -1e30f}; const Place first = t.places->front().second;
        for (auto const& [from, p] : *t.places) {
            const float x = (float)p.x, y = (float)p.y;
            const float larger = std::max({1.f, std::fabs(p.scaleX) / std::max(std::fabs(first.scaleX), .01f), std::fabs(p.scaleY) / std::max(std::fabs(first.scaleY), .01f)});
            const float r = t.reach * 1.5f * larger + 40; // turned, it takes more room
            w = {std::min(w.since, x - r), std::max(w.until, x + r), std::min(w.lo, y - r), std::max(w.hi, y + r), std::max(w.last, x + r)};
        }
        ways[uid] = w;
    }
    const bool back = std::any_of(world.objects.begin(), world.objects.end(), [&](auto const& o) { return o.kind == Kind::Reverse || o.kind == Kind::Rotate || (o.hasExit && !o.keepX && moving.contains(o.uid)); });
    if (!back) {
        std::unordered_map<int, Flight::Reach> ends;
        for (auto const& o : world.objects) {
            if (moving.contains(o.uid)) { if (auto const it = ways.find(o.uid); it != ways.end()) ends.emplace(*it); else ends.emplace(o.uid, Flight::Reach{}); continue; }
            const float w = gdp::World::extent(o) + 40, h = gdp::World::tall(o) + 40;
            auto& r = ends.try_emplace(o.uid, Flight::Reach{1e30f, -1e30f, 1e30f, -1e30f, -1e30f}).first->second;
            r = {std::min(r.since, o.x - w), std::max(r.until, o.x + w), std::min(r.lo, o.y - h), std::max(r.hi, o.y + h), std::max(r.last, o.x + w)};
        }
        // A teleport that leads back brings within reach again what lies between its exit and itself, maybe another such teleport.
        for (bool more = true; more;) {
            more = false;
            for (auto const& o : world.objects) if (o.hasExit && !o.keepX) {
                const float exit = std::min(o.exitX, o.x) - 40, last = ends.at(o.uid).last;
                for (auto& [uid, r] : ends) if (r.until > exit && r.last < last) { r.last = last; more = true; }
            }
        }
        // Whatever else can be used: once it is behind for good, it does not matter either.
        std::vector<std::pair<float, float>> returns; for (auto const& o : world.objects) if (o.hasExit && !o.keepX) returns.push_back({std::min(o.exitX, o.x) - 40, ends.at(o.uid).last});
        for (auto e : m_usable) if (!ends.contains(e->m_uniqueID) && !moving.contains(e->m_uniqueID)) {
            float last = (float)e->m_positionX + std::max(std::fabs(e->m_width * e->getScaleX()), std::fabs(e->m_height * e->getScaleY())) * 1.5f + 60;
            const float at = last;
            for (auto const& [exit, until] : returns) if (at > exit) last = std::max(last, until);
            reaches.try_emplace(e, Flight::Reach{-1e30f, 1e30f, -1e30f, 1e30f, last});
        }
        for (auto const& [obj, gone] : m_still) if (auto const it = ends.find(obj->m_uniqueID); it != ends.end()) reaches.try_emplace(obj, it->second);
        for (auto const& t : m_plain->things) if (auto const it = ends.find(t.object->m_uniqueID); it != ends.end()) reaches.try_emplace(t.object, it->second);
    }
    for (auto const& o : world.objects) if (o.kind == Kind::Teleport || o.kind == Kind::TeleportOrb || o.kind == Kind::Spider || o.kind == Kind::SpiderOrb || o.kind == Kind::SpiderPad) {
        if (auto const it = ways.find(o.uid); it != ways.end()) { leaps.push_back({it->second.since, it->second.until}); continue; }
        const float w = moving.contains(o.uid) ? 1e30f : gdp::World::extent(o) + 40;
        leaps.push_back({o.x - w, o.x + w});
    }
}

// Which block a player has snapped to last only counts if the game moves it to the same place on one of those that it can land on next.
// The game is asked for every two blocks that are close enough; what it says depends on how one lies from the other.
void Physics::snaps() {
    joins.clear();
    struct Block { float x, y; GameObject* object; };
    std::vector<Block> blocks; std::unordered_set<int> moving;
    for (auto const& t : m_plain->things) moving.insert(t.object->m_uniqueID);
    float shifts = 1e30f, until = -1e30f; // between these there is one that moves
    for (auto o : CCArrayExt<GameObject*>(m_layer->m_objects)) {
        if (!o || (o->m_objectType != GameObjectType::Solid && o->m_objectType != GameObjectType::Breakable && o->m_objectType != GameObjectType::Slope)) continue;
        if (!moving.contains(o->m_uniqueID)) { blocks.push_back({(float)o->m_positionX, (float)o->m_positionY, o}); continue; }
        auto const it = reaches.find(o); if (it == reaches.end()) return;
        shifts = std::min(shifts, it->second.since); until = std::max(until, it->second.until);
    }
    std::sort(blocks.begin(), blocks.end(), [](Block const& a, Block const& b) { return a.x < b.x; });
    auto p = m_layer->m_player1;
    struct { CCPoint at, node; double x, y, apart; float speed, size; bool turned, sideways, left; GameObject* last; } const was{p->m_position, p->getPosition(), p->m_positionX, p->m_positionY, p->m_snapDistance, p->m_playerSpeed, p->m_vehicleSize, p->m_isUpsideDown, p->m_isSideways, p->m_isGoingLeft, p->m_objectSnappedTo};
    auto place = [&](float x, float y) { p->m_position = CCPoint{x, y}; p->m_positionX = x; p->m_positionY = y; moveNode(p, x, y); };
    p->m_isSideways = p->m_isGoingLeft = false;
    std::map<std::array<uint32_t, 3>, bool> known;
    auto joined = [&](Block const& a, Block const& b) {
        const std::array<uint32_t, 3> key{std::bit_cast<uint32_t>(b.x - a.x), std::bit_cast<uint32_t>(b.y - a.y), (uint32_t)a.object->m_objectType << 16 | (uint32_t)b.object->m_objectType};
        auto const [it, fresh] = known.try_emplace(key, false);
        if (!fresh) return it->second;
        for (float speed : {.7f, .9f, 1.1f, 1.3f, 1.6f}) for (float size : {1.f, .6f}) for (bool turned : {false, true}) {
            p->m_playerSpeed = speed; p->m_vehicleSize = size; p->m_isUpsideDown = turned; p->m_objectSnappedTo = a.object; p->m_snapDistance = 1;
            place(b.x, b.y + (turned ? -30 : 30) * size);
            p->checkSnapJumpToObject(b.object);
            if (p->m_position.x != b.x || p->getPositionX() != b.x || p->m_positionX != b.x) return it->second = true;
        }
        return false;
    };
    size_t some = 0;
    for (size_t i = 0; i < blocks.size(); ++i) {
        auto const& a = blocks[i]; float last = -1e30f;
        auto const reach = reaches.find(a.object);
        if (reach == reaches.end() || reach->second.last > reach->second.until + 1) continue; // the level leads back there
        if (a.x - 60 < until && a.x + 400 > shifts) continue; // that may be anywhere
        for (size_t k = i; k-- > 0 && blocks[k].x > a.x - 60;) if (joined(a, blocks[k])) last = std::max(last, blocks[k].x);
        for (size_t k = i + 1; k < blocks.size() && blocks[k].x < a.x + 330; ++k) if (joined(a, blocks[k])) last = std::max(last, blocks[k].x);
        joins[a.object] = last > -1e30f ? last + 60 : last; some += last > -1e30f;
    }
    p->m_playerSpeed = was.speed; p->m_vehicleSize = was.size; p->m_isUpsideDown = was.turned; p->m_isSideways = was.sideways; p->m_isGoingLeft = was.left; p->m_objectSnappedTo = was.last; p->m_snapDistance = was.apart;
    p->m_position = was.at; p->m_positionX = was.x; p->m_positionY = was.y; moveNode(p, was.node.x, was.node.y);
    m_snapsText = fmt::format("{} of {} blocks count for the next one ({} pairs asked)", some, joins.size(), known.size());
}

bool Physics::amend() {
    if (!m_follows || !m_varies) return false;
    m_follows = false; measure();
    return true;
}

bool Physics::onlyLooks(int id) {
    static const std::set<int> ids = {22, 23, 24, 25, 26, 27, 28, 29, 30, 32, 33, 55, 56, 57, 58, 59, 104, 105, 221, 717, 718, 743, 744, 899, 900, 915, // colours, ways of appearing
        1006, 1007, 1520, 1612, 1613, 1818, 1819, 1915, 1934, 3602, 3603, 3605, 3608, 3029, 3030, 3031, 3606, 3612, 3009, 3010, 3014, 3015, // pulse, alpha, shake, background, sound
        2903, 2904, 2905, 2907, 2909, 2910, 2911, 2912, 2913, 2914, 2915, 2916, 2917, 2919, 2920, 2921, 2922, 2923, 2924}; // gradient, shaders
    return ids.contains(id);
}

Physics::~Physics() { close(); if (active == this) active = nullptr; }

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
    auto count = [](GameObject* o) { return &o->m_uReference; };
    for (size_t i = 0; i < m_all.size(); ++i) { soon(m_all, i, count); auto o = m_all[i]; b.held.push_back(o->m_uReference); o->m_uReference += kHeld; }
    readBlock(l, b.block, false); readExtra(l, b.extra);
    if (!b.state) b.state = std::make_unique<GJGameState>(l->m_gameState); else *b.state = l->m_gameState;
    b.spent.clear();
    for (size_t i = 0; i < m_usable.size(); ++i) {
        soon(m_usable, i, [](EnhancedGameObject* e) { return &e->m_activatedByPlayer1; });
        auto e = m_usable[i];
        b.spent.push_back((e->m_activatedByPlayer1 ? 1 : 0) | (e->m_activatedByPlayer2 ? 2 : 0));
        e->m_activatedByPlayer1 = e->m_activatedByPlayer2 = false;
    }
    // The last flight may have broken something.
    b.gone.clear();
    for (size_t i = 0; i < m_still.size(); ++i) {
        soon(m_still, i, [](auto const& s) { return &s.first->m_isDisabled; });
        auto [o, gone] = m_still[i];
        if ((o->m_isDisabled || o->m_isDisabled2) == gone) continue;
        b.gone.push_back({o, (o->m_isDisabled ? 1 : 0) | (o->m_isDisabled2 ? 2 : 0)});
        o->m_isDisabled = o->m_isDisabled2 = gone;
    }
    // Effects push objects around while they come into view or leave it. Nothing is drawn here, so what the last picture has left
    // like that would stay so. Next to the player they are always where they belong.
    b.pushed.clear();
    for (size_t i = 0; i < m_still.size(); ++i) {
        soon(m_still, i, [](auto const& s) { return &s.first->m_positionX; });
        auto o = m_still[i].first; const float x = (float)o->m_positionX, y = (float)o->m_positionY;
        if (o->getPositionX() == x && o->getPositionY() == y) continue;
        b.pushed.push_back({o, o->getPosition()});
        moveNode(o, x, y); o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true;
    }
    m_now = {}; m_loaded.reset(); m_noted.clear();
    m_influences.clear(); m_second = false; m_presses.reset(); m_level = m_plain;
    m_touched.clear();
    for (size_t i = 0; i < m_spots.size(); ++i) {
        m_spots[i] = {}; m_cursor[i] = 0;
        // The last flight has left it somewhere else, where it could be in the way.
        Places const& places = *m_plain->things[i].places;
        if (!places.empty() && !(readPlace(m_plain->things[i].object) == places[0].second)) put((int)i, places[0].second);
    }
}

void Physics::shut() {
    auto l = m_layer; auto& b = m_before;
    for (auto o : m_now.broken) o->m_isDisabled = o->m_isDisabled2 = false;
    for (int i : m_touched) put(i, m_spots[i].before);
    for (auto const& [o, at] : b.pushed) { moveNode(o, at.x, at.y); o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true; }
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
    for (size_t i = 0; i < m_usable.size(); ++i) { soon(m_usable, i, [](EnhancedGameObject* e) { return &e->m_activatedByPlayer1; }); m_usable[i]->m_activatedByPlayer1 = b.spent[i] & 1; m_usable[i]->m_activatedByPlayer2 = b.spent[i] & 2; }
    if (l->m_groundLayer) l->m_groundLayer->setPosition(b.ground[0]);
    if (l->m_groundLayer2) l->m_groundLayer2->setPosition(b.ground[1]);
    // Pointers have been copied without counting them. Whatever else holds an object by now still counts, and what is held from here for sure.
    for (auto o : m_ours) --o->m_uReference;
    for (size_t i = 0; i < m_all.size(); ++i) {
        soon(m_all, i, [](GameObject* o) { return &o->m_uReference; });
        const unsigned now = m_all[i]->m_uReference, more = now > kHeld ? now - kHeld : 0;
        m_all[i]->m_uReference = std::max(b.held[i], more);
    }
    for (auto o : m_ours) ++o->m_uReference;
    m_ours.clear();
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
    unpack(flight, common(), m_block);
    writeBlock(m_layer, m_block);
    static const Extra none;
    Extra const& e = flight.extra ? *flight.extra : none;
    for (auto const& [o, who] : m_now.spent) o->m_activatedByPlayer1 = o->m_activatedByPlayer2 = false;
    for (auto o : m_noted) o->m_activatedByPlayer1 = o->m_activatedByPlayer2 = false; // of a step that has not come to its end
    for (auto o : m_now.broken) o->m_isDisabled = o->m_isDisabled2 = false;
    writeExtra(m_layer, e);
    for (auto const& [o, who] : e.spent) { o->m_activatedByPlayer1 = who & 1; o->m_activatedByPlayer2 = who & 2; }
    for (auto o : e.broken) o->m_isDisabled = o->m_isDisabled2 = true;
    m_now = e; m_loaded = flight.extra; m_noted.clear(); m_influences.clear();
    m_presses = flight.presses;
}

gdp::ShotPtr Physics::store() {
    readBlock(m_layer, m_block, holds(m_layer->m_player1));
    readExtra(m_layer, m_now); readLed(m_layer, m_now, *m_plain);
    std::shared_ptr<Extra const> extra;
    if (!m_now.empty()) {
        if (!m_loaded || !(*m_loaded == m_now)) m_loaded = std::make_shared<Extra const>(m_now);
        extra = m_loaded;
    }
    auto f = std::const_pointer_cast<gdp::Shot>(pack(m_block, common(), std::move(extra)));
    static_cast<Flight&>(*f).level = m_level; static_cast<Flight&>(*f).presses = m_presses;
    return f;
}

void Physics::put(int i, Place const& p) {
    auto o = m_plain->things[i].object;
    auto& spot = m_spots[i];
    if (!spot.moved) { spot.moved = true; spot.before = readPlace(o); m_touched.push_back(i); }
    bucket(m_layer, o, p.column, p.row); // not everything that moves changes it in the game
    o->m_positionX = p.x; o->m_positionY = p.y; o->m_positionXOffset = p.xOffset; o->m_positionYOffset = p.yOffset;
    o->m_unmodifiedPositionX = p.xPlain; o->m_unmodifiedPositionY = p.yPlain; o->m_rotationXOffset = p.turnX; o->m_rotationYOffset = p.turnY;
    o->m_scaleXOffset = p.xScale; o->m_scaleYOffset = p.yScale;
    moveNode(o, p.nodeX, p.nodeY); turnNode(o, p.rotationX, p.rotationY); scaleNode(o, p.scaleX, p.scaleY);
    o->m_lastPosition = p.last; o->m_boxOffset = p.box; o->m_boxOffsetCalculated = p.hasBox;
    o->m_isObjectPosDirty = p.late; o->m_isUnmodifiedPosDirty = p.plainLate;
    o->m_isGroupDisabled = p.off; o->m_isGroupDisabledTemp = p.offFor; o->m_isDisabled = p.gone; o->m_isDisabled2 = p.goneToo;
    o->m_isFlipX = p.flipX; o->m_isFlipY = p.flipY;
    o->m_isObjectRectDirty = o->m_isOrientedBoxDirty = true;
}

// From here on, the level goes on as in another recording.
void Physics::enter(std::shared_ptr<Recording const> const& level, int tick) {
    if (level == m_level) return;
    // What the two have in common stays where it is.
    std::vector<int> other;
    Recording const *a = m_level.get(), *b = level.get();
    while (a != b) {
        auto& deeper = a && (!b || a->depth >= b->depth) ? a : b;
        other.insert(other.end(), deeper->changed.begin(), deeper->changed.end());
        deeper = deeper->parent.get();
    }
    m_level = level;
    for (int i : other) {
        Places const& places = *level->things[i].places;
        if (m_spots[i].of == places.id || places.empty()) continue;
        const int c = m_cursor[i] = placeAt(places, tick);
        put(i, places[c].second);
        m_spots[i].of = places.id; m_spots[i].place = c;
    }
}

// Puts everything that could be touched now to where it is in this step.
void Physics::setThings(int tick) {
    auto const& led = m_plain->shared->led;
    auto nearby = [&](PlayerObject* p) {
        const float y = p->getPositionY();
        const bool any = p->m_isSpider || p->m_isSideways;           // looks far ahead
        for (int i : m_level->cell(p->getPositionX())) {
            if (!led.empty() && std::binary_search(led.begin(), led.end(), i)) continue; // see `lead`
            auto const& t = m_level->things[i];
            Places const& places = *t.places;
            int& c = m_cursor[i];
            if (c >= (int)places.size() || std::abs(places.tick(c) - tick) > 16) c = placeAt(places, tick);
            else {
                while (c + 1 < (int)places.size() && places.tick(c + 1) <= tick) ++c;
                while (c > 0 && places.tick(c) > tick) --c;
            }
            auto& spot = m_spots[i];
            if (spot.of == places.id && spot.place == c) continue;
            const Place p = places.place(c);
            const float reach = kNear + t.reach;
            if (!any && std::fabs((float)p.y - y) > reach && std::fabs(t.object->getPositionY() - y) > reach) continue;
            put(i, p);
            spot.of = places.id; spot.place = c;
        }
    };
    nearby(m_layer->m_player1);
    if (m_layer->m_gameState.m_isDualMode) nearby(m_layer->m_player2);
    for (auto o : m_now.broken) o->m_isDisabled = o->m_isDisabled2 = true;
}

// Things that go along with the player are somewhere else in every play. The game's own functions move them, from where
// this play had them, with the player as it is now.
void Physics::lead(int tick) {
    auto const& all = m_plain->shared->led;
    if (all.empty() || m_now.led.size() != 2 * all.size()) return;
    auto const& r = at(tick);
    auto object = [&](size_t k) { return m_plain->things[all[k]].object; };
    auto shift = [&](std::vector<Recording::Shift> const& shifts, int before) { for (auto const& s : shifts) if (s.before == before) { object(s.thing)->m_positionX += s.x; object(s.thing)->m_positionY += s.y; } };
    for (size_t k = 0; k < all.size(); ++k) {
        const int i = all[k]; auto o = object(k);
        if (!m_spots[i].moved) { m_spots[i].moved = true; m_spots[i].before = readPlace(o); m_touched.push_back(i); }
        o->m_positionX = m_now.led[2 * k]; o->m_positionY = m_now.led[2 * k + 1];
    }
    if (tick > m_level->from) shift(at(tick - 1).late, 0);
    const CCPoint own = movement(m_layer->m_player1);
    for (int n = 0; n < (int)r.leads.size(); ++n) {
        shift(r.shifts, n);
        auto const& lead = r.leads[n];
        if (!lead.follows.empty()) {
            auto& commands = m_layer->m_effectManager->COMMANDS;
            std::remove_reference_t<decltype(commands)> mine;
            for (auto const& c : lead.follows) mine.push_back(c);
            commands.swap(mine);
            m_layer->processPlayerFollowActions(lead.dt);
            commands.swap(mine);
            continue;
        }
        double x = lead.x, y = lead.y;
        if (!lead.parts.empty()) {
            x = y = 0;
            for (auto const& p : lead.parts) { x += p.x + own.x * p.byX; y += p.y + own.y * p.byY; }
            if (lead.narrow) { x = (float)x; y = (float)y; }
        }
        if (x == 0 && y == 0) continue;
        auto& group = m_groups[lead.things];
        if (!group) { group = CCArray::create(); for (int k : *lead.things) { group->addObject(object(k)); m_ours.push_back(object(k)); } }
        m_layer->moveObjects(group, x, y, lead.lock);
    }
    shift(r.shifts, (int)r.leads.size());
    for (size_t k = 0; k < all.size(); ++k) { m_now.led[2 * k] = object(k)->m_positionX; m_now.led[2 * k + 1] = object(k)->m_positionY; }
    for (size_t k = 0; k < all.size(); ++k) {
        const int i = all[k]; auto o = object(k);
        Places const& places = *m_level->things[i].places;
        if (places.empty()) continue;
        Place p = places[placeAt(places, tick)].second;
        const double x = m_now.led[2 * k] - p.x, y = m_now.led[2 * k + 1] - p.y;
        const bool late = p.nodeX != (float)p.x || p.nodeY != (float)p.y;
        p.x = m_now.led[2 * k]; p.y = m_now.led[2 * k + 1]; p.xPlain += x; p.yPlain += y; p.last.x += (float)x; p.last.y += (float)y;
        p.nodeX = late ? p.nodeX + (float)x : (float)p.x; p.nodeY = late ? p.nodeY + (float)y : (float)p.y;
        if (m_plain->shared->natural[k]) { m_layer->updateObjectSection(o); p.column = o->m_outerSectionIndex; p.row = o->m_middleSectionIndex; }
        put(i, p);
        m_spots[i].of = 0;
    }
}

void Physics::setWorld(int tick) {
    auto const& r = at(tick);
    scatter<kWorld>(&m_layer->m_gameState, r.world->data());
    if (m_layer->m_groundLayer && m_layer->m_groundLayer->getPositionY() != r.ground[0]) m_layer->m_groundLayer->setPositionY(r.ground[0]);
    if (m_layer->m_groundLayer2 && m_layer->m_groundLayer2->getPositionY() != r.ground[1]) m_layer->m_groundLayer2->setPositionY(r.ground[1]);
}

void Physics::press(bool down) {
    m_layer->handleButton(down, (int)PlayerButton::Jump, true);
    auto p = m_layer->m_player1;
    if (holds(p) != down && !p->m_inputsLocked) { if (down) p->pushButton(PlayerButton::Jump); else p->releaseButton(PlayerButton::Jump); }
}

// GJBaseGameLayer::update, as far as it concerns the player, in the same order.
void Physics::step(int tick, bool button) {
    auto l = m_layer; auto& game = l->m_gameState;
    auto const& r = at(tick); auto const& next = at(tick + 1);
    auto each = [&](bool two, auto&& f) { f(l->m_player1); if (two) f(l->m_player2); };
    auto ruled = [&](Recording::Step const& s) {
        for (int k = 0; k < 2; ++k) {
            auto p = playerOf(l, k); p->m_gravityMod = s.gravity[k];
            // Lets go of the button, or takes it up again if it is still held.
            if (p->m_controlsDisabled != s.locked[k]) { if (s.locked[k]) p->disablePlayerControls(); else p->enablePlayerControls(); }
            p->m_controlsDisabled = s.locked[k];
        }
    };
    ruled(r); // a play that has just made the level go on otherwise comes from another recording
    if (const bool down = holds(l->m_player1); down != button) {
        setThings(tick - 1); setWorld(tick);
        m_presses = std::make_shared<Press const>(Press{tick, button, m_presses});
        press(button);
        // A recording that has been made for this press has what it did. Otherwise it still has to get one: the press
        // also uses the orbs that the player is in already.
        if (m_level->allowed == tick) m_influences.clear();
    }
    const auto begin = m_timing ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    lead(tick);
    setThings(tick); setWorld(tick);
    if (m_timing) m_placed = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    for (auto const& [i, v] : r.own) std::memcpy((char*)&game + layout().own[i].from, &v, layout().own[i].size);

    auto since = m_timing ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    auto part = [&](int k) { if (!m_timing) return; const auto now = std::chrono::steady_clock::now(); m_parts[k] += std::chrono::duration<double>(now - since).count(); since = now; };
    const bool two = game.m_isDualMode;
    each(two, [](PlayerObject* p) { p->resetTouchedRings(false); });
    each(two, [](PlayerObject* p) { p->resetCollisionLog(false); });
    l->m_player2->m_maybeReverseSpeed = l->m_player1->m_maybeReverseSpeed;
    l->m_player2->SYNC_STEP = l->m_player1->SYNC_STEP;
    each(two, [&](PlayerObject* p) { p->updateInternalActions(r.inner); });
    const float before = l->m_player1->getPositionX();
    each(two, [&](PlayerObject* p) {
        if (p == l->m_player2 && !game.m_isDualMode) return; // left the dual mode in this very step
        m_second = p == l->m_player2;
        part(0);
        p->update(r.update);
        part(1);
        if (!l->m_enable22Changes || !p->m_isLocked) l->checkCollisions(p, r.collide, r.ignore);
        part(2);
    });
    m_second = false;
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
    if (next.settled) each(true, [&](PlayerObject* p) {
        p->m_maybeIsColliding = false;
        if (!p->m_isLocked && (p == l->m_player1 || game.m_isDualMode)) p->m_position = p->getPosition();
    });
    // The beginning of the next step, up to where the buttons are handled.
    for (int k = 0; k < 2; ++k) { auto p = playerOf(l, k); p->m_totalTime = next.time[k]; }
    ruled(next);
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
        if (it != m_now.spent.end() && it->first == o) it->second = who; else if (who) m_now.spent.insert(it, {o, who});
    }
    m_noted.clear();
    part(3);
}

static bool pressed(Flight const& f) { return f.presses && f.presses->down; }

gdp::ShotPtr Physics::advance(gdp::State const& s, bool button, int tick, bool keep, Seen& seen) {
    using Clock = std::chrono::steady_clock;
    m_timing = steps() % 16 == 0;
    auto mark = m_timing ? Clock::now() : Clock::time_point{};
    auto spent = [&](double& to) { if (!m_timing) return; const auto t = Clock::now(); to += std::chrono::duration<double>(t - mark).count(); mark = t; };
    const int now = tick - m_first;
    if (s.shot != live()) {
        auto const& flight = static_cast<Flight const&>(*s.shot);
        auto level = flight.level;
        if (waits(s.p1.worldX()) && pressed(flight) != button) level = branch(level, now, clicked(flight));
        if (level->refused) { ++m_cut; seen.dead = true; return live(); }
        enter(level, now);
        load(flight);
        m_anchor = s.shot; m_anchorAt = now; m_since.clear();
    }
    m_since.push_back(button);
    spent(m_loadTime);
    m_seen = &seen; m_dead = false; m_killer = 0;
    gdp::ShotPtr branched; std::shared_ptr<Recording> level;
    auto l = m_layer;
    struct Look { gdp::Mode mode; bool flipped, mini; float speed; bool dual; bool operator==(Look const&) const = default; };
    auto look = [&](int k) { auto p = playerOf(l, k); return Look{modeNow(p), p->m_isUpsideDown, p->m_vehicleSize != 1.f, p->m_playerSpeed, l->m_gameState.m_isDualMode}; };
    const Look before[2] = {look(0), look(1)};
    const bool stood = l->m_player1->m_isOnGround;
    const CCPoint from = l->m_player1->getPosition();
    step(now, button);
    m_seen = nullptr;
    if (m_timing) { ++m_timed; spent(m_playerTime); m_playerTime -= m_placed; m_placeTime += m_placed; }
    // Whether the level goes on as it did in the recording.
    if (const int passed = m_plain->shared->passed(l->m_player1); now + 1 - m_level->from < (int)m_level->steps.size() && passed != at(now + 1).passed) m_influences.push_back(-2 - passed);
    // A trigger that looks where the player is does something else for everyone.
    uint64_t aim = 0;
    if (auto const& r = at(now); r.aims && !m_dead) {
        const CCPoint to = l->m_player1->getPosition(); auto const& next = at(now + 1);
        if (from.x != r.x || from.y != r.y || to.x != next.x || to.y != next.y) {
            uint64_t h = 1469598103934665603ull;
            for (float v : {from.x, from.y, to.x, to.y}) h = (h ^ std::bit_cast<uint32_t>(v)) * 0x100000001B3ull;
            m_influences.push_back((1 << 30) | (int)((h ^ h >> 32) & 0x3FFFFFFF));
            aim = (uint64_t)(int64_t)std::floor(to.y / 2) * 0x9E3779B97F4A7C15ull | 1;
        }
    }
    if (!m_influences.empty() && !m_dead) {
        std::sort(m_influences.begin(), m_influences.end());
        m_influences.erase(std::unique(m_influences.begin(), m_influences.end()), m_influences.end());
        level = branch(m_level, now, m_influences, aim);
        keep = true; // the level has to be put into that state first
        m_influences.clear();
        auto shot = std::const_pointer_cast<gdp::Shot>(store());
        static_cast<Flight&>(*shot).level = level;
        if (!level->expected && !level->flown) { level->expected = shot; level->expectedAt = now + 1; }
        branched = std::move(shot);
    }

    seen.dual = l->m_gameState.m_isDualMode; seen.dead = m_dead; seen.killer = m_killer;
    if (seen.dual && !s.dual) seen.p2 = seen.p1;
    for (int k = 0; k < (seen.dual ? 2 : 1); ++k) {
        auto p = playerOf(l, k); auto& out = k ? seen.p2 : seen.p1;
        const auto g = readPlayer(l, p, seen.dual);
        const auto at = p->getPosition();
        out.x = g.sideways ? at.y : at.x; out.y = g.sideways ? at.x : at.y;
        out.turn = -(float)CC_DEGREES_TO_RADIANS(p->getRotationX());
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
    if (branched) { if (!level->before) rewind(*level, button); return branched; }
    // Whoever goes on beyond what has been flown has to wait for it.
    if (!keep && (m_level->known || now + 4 < m_level->last())) return live();
    if (m_timing) mark = Clock::now();
    auto shot = store();
    spent(m_storeTime);
    return shot;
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

bool Physics::waits(float x) const {
    auto const& all = m_plain->shared->clicks;
    return std::any_of(all.begin(), all.end(), [&](auto const& c) { return x >= c.second - 30; });
}

// What a press does to the level: the click triggers, which are the same for everyone, and the orbs that this play is in.
Physics::What Physics::clicked(Flight const& flight) const {
    What what{-1};
    if (!flight.extra) return what;
    for (int k = 0; k < 2; ++k) for (auto o : flight.extra->touching[k]) {
        const auto known = m_kinds.find(o->m_uniqueID);
        if (!hears() && (known == m_kinds.end() || known->second != Kind::TriggerOrb)) continue;
        const auto used = std::find_if(flight.extra->spent.begin(), flight.extra->spent.end(), [&](auto const& s) { return s.first == o; });
        const bool spent = used != flight.extra->spent.end() && (used->second & (k + 1));
        what.push_back(o->m_uniqueID * 4 + k * 2 + spent);
    }
    std::sort(what.begin(), what.end());
    return what;
}

// The recording for plays that do `what` to the level in step `tick` of another one.
std::shared_ptr<Recording> Physics::branch(std::shared_ptr<Recording const> const& level, int tick, What const& what, uint64_t aim) {
    auto& found = m_branches[{level.get(), {tick, what}}];
    if (found) return found;
    found = std::make_shared<Recording>();
    found->like(*m_plain);
    found->origin = level;
    found->from = std::max(0, tick - 1); found->allowed = tick;
    // Until it is known what comes of it: steps next to each other are taken for the same.
    uint64_t h = level->kind + 1;
    bool set = false;
    if (aim) { set = true; h ^= aim; }
    // Passing a trigger a little earlier or later moves things at another time, but to the same places.
    for (int w : what) if (w >= -1 && w < (1 << 30)) { set = true; h = (h ^ (uint64_t)(uint32_t)w) * 0x100000001B3ull; }
    // What is known to be set off by the player has been thought of.
    const bool click = !what.empty() && what[0] == -1;
    if (aim) m_varies = true;
    for (int w : what) if (w >= 0 && !m_sources.contains(click ? w / 4 : w / 2)) m_varies = true;
    found->kind = set ? (h ^ (uint64_t)(tick / 2)) * 0x9E3779B97F4A7C15ull : level->kind.load();
    auto made = found;
    if (m_branches.size() > m_room) {
        // They are flown again if they should be needed after all. None is refused: that could cost a way.
        for (bool more = true; more;) more = std::erase_if(m_branches, [&](auto const& b) { return b.second.use_count() == 1 && !b.second->wanted; }) > 0;
        m_room = std::max(kMostLevels, m_branches.size() * 3 / 2);
    }
    return made;
}

// The game has to repeat the step in which something is set off, so the play is needed as it was before.
void Physics::rewind(Recording& level, bool button) {
    const auto since = std::move(m_since); m_since.clear();
    const auto presses = m_presses;
    load(static_cast<Flight const&>(*m_anchor));
    for (size_t i = 0; i + 1 < since.size(); ++i) { m_dead = false; step(m_anchorAt + (int)i, since[i]); }
    level.before = store(); level.down = button;
    m_influences.clear(); m_presses = presses;
}

// Where the flight starts: at the last mark that the play has in common with others, a little before it leaves them.
void Physics::prepare(Recording& flight, std::shared_ptr<Recording const> const& source, int limit, bool whole) {
    constexpr int kBefore = 24, kAhead = 240;
    flight.start.reset();
    if (!whole && !Mark::off) {
        int most = limit - kBefore;
        for (auto r = source.get(); r && !flight.start; most = std::min(most, r->allowed), r = r->origin.get())
            for (size_t i = r->marks.size(); i-- > 0 && !flight.start;) if (r->marks[i]->tick <= most && !r->marks[i]->empty()) flight.start = r->marks[i];
    }
    if (flight.start) flight.from = flight.start->tick;
    // Most ways end soon, so it is not flown any further at first.
    const int length = m_plain->last();
    // Going on, twice as far each time.
    const int ahead = flight.longer ? std::max(kAhead, 2 * (flight.longer->last() - flight.allowed)) : kAhead, since = flight.longer ? flight.longer->last() : flight.allowed;
    if (!flight.again) flight.until = Mark::off || since + ahead + kAhead >= length ? length : since + ahead;
}

bool Physics::have(std::shared_ptr<Recording const> const& r, int tick, std::shared_ptr<Press const> const& presses) {
    if (r->known || r->refused) return true;
    if (r->flown && tick + 3 < r->last()) return true;
    auto level = std::const_pointer_cast<Recording>(r);
    if (level->wanted) return false;
    level->wanted = true;
    if (level->flown) {
        auto more = std::make_shared<Recording>();
        more->like(*m_plain);
        more->longer = level; more->origin = level->origin; more->before = level->before; more->down = level->down;
        more->allowed = level->allowed; more->inputs = level->inputs; more->from = level->from;
        prepare(*more, level, level->last(), false);
        m_wanted.push_back(std::move(more));
        return false;
    }
    const int upTo = level->allowed;
    level->inputs.assign(upTo + 1, 0);
    // The flight has to be the one that is expected, not just one that does the same.
    auto const& first = level->expected && level->expectedAt > upTo ? static_cast<Flight const&>(*level->expected).presses : presses;
    for (auto p = first.get(); p; p = p->before.get()) for (int t = p->tick; t <= upTo && !level->inputs[t]; ++t) level->inputs[t] = p->down ? 1 : 2;
    for (char& c : level->inputs) c = c == 1;
    prepare(*level, level->origin, upTo, !level->before);
    m_wanted.push_back(std::move(level));
    return false;
}

bool Physics::ready(gdp::State const& s, bool button, int tick) {
    if (s.shot == live()) return true;
    auto const& flight = static_cast<Flight const&>(*s.shot);
    const int now = tick - m_first;
    if (!have(flight.level, now, flight.presses)) return false;
    if (flight.level->refused || !waits(s.p1.worldX()) || pressed(flight) == button) return true;
    // The button sets something off in this step, so the level has to be known before.
    auto level = branch(flight.level, now, clicked(flight));
    if (!level->flown && !level->expected) { level->expected = level->before = s.shot; level->expectedAt = now; level->down = button; }
    return have(level, now, std::make_shared<Press const>(Press{now, button, flight.presses}));
}

void Physics::flown(double seconds, std::string const& problem) {
    constexpr int kEarlier = 240;                                    // steps to the mark that a flight is repeated from
    auto flight = m_wanted.front();
    m_wanted.erase(m_wanted.begin());
    if (flight->problem.empty()) flight->problem = problem;
    flight->finish(); ++m_flights; m_flightTime += seconds; m_flownSteps += (long long)flight->steps.size();
    auto say = [&](std::string const& what) { if (m_report.size() < 4000) m_report += fmt::format("; flight for step {} from {} to {}: {}", flight->allowed, flight->from, flight->until, what); };
    auto level = flight->longer ? flight->longer : flight;

    if (!flight->problem.empty()) { say(flight->problem); if (!flight->again) level->refused = true; }
    else if (flight->again) { // the same from an earlier mark, or without one
        bool world = false;
        if (flight->start) if (auto bad = flight->strays(world); !bad.empty()) {
            say("does not go on from an earlier mark: " + bad); // so this one proves nothing
            flight->clear(*m_plain);
            flight->from = std::max(0, flight->allowed - 1);
            prepare(*flight, flight->origin, flight->allowed, true);
            m_wanted.insert(m_wanted.begin(), flight);
            return;
        }
        ++m_repeated;
        if (auto bad = flight->again->unlike(*flight, flight->allowed + 1, flight->until, world); !bad.empty()) { say("not the same from a mark: " + bad); m_faulty = true; }
        m_worlds += world;
    } else {
        // Up to where it leaves the other one, both have to be the same.
        if (flight->start) {
            ++m_marked;
            bool world = false;
            auto bad = flight->longer ? flight->unlike(*flight->longer, flight->from, flight->longer->last(), world) : flight->strays(world);
            m_worlds += world;
            if (!bad.empty()) {
                say("does not go on from the mark: " + bad);
                if (++m_unlike >= 3 && m_unlike * 5 > m_marked) Mark::off = true;
                auto whole = flight->longer ? std::make_shared<Recording>() : flight;
                if (flight->longer) { whole->longer = flight->longer; whole->origin = flight->origin; whole->before = flight->before; whole->down = flight->down; whole->allowed = flight->allowed; whole->inputs = flight->inputs; }
                whole->clear(*m_plain);
                whole->from = flight->longer ? flight->longer->from : std::max(0, flight->allowed - 1);
                prepare(*whole, whole->origin, whole->allowed, true);
                m_wanted.insert(m_wanted.begin(), whole);
                return;
            }
        }
        if (flight->came && flight->expected) {
            ++m_compared;
            unpack(static_cast<Flight const&>(*flight->expected), common(), m_block);
            if (auto bad = compare(static_cast<Flight const&>(*flight->came), m_others); !bad.empty()) {
                ++m_wrong;
                std::string all; for (auto const& b : bad) all += b + ", ";
                say(all);
            }
        }
        if (flight->longer) { level->append(*flight); ++m_longer; }
        if (!flight->longer) level->whole = !flight->placed();
        level->settle(m_plain);
        // The first ones and some of the others are flown twice: nothing may be missing in the marks. Only the very first one
        // again from the start, which takes longer the further away it is. An earlier mark shows as much: from there, the
        // flight has to do the same as the recording on a longer way, and to end in the same.
        if (flight->start && (m_marked <= 3 || m_marked % 16 == 0 || (flight->longer && (m_longer <= 3 || m_longer % 16 == 0)))) {
            auto again = std::make_shared<Recording>();
            again->like(*m_plain);
            again->again = level; again->origin = level->origin; again->allowed = level->allowed; again->inputs = level->inputs;
            again->from = std::max(0, level->allowed - 1); again->until = level->last();
            again->before = level->before; again->down = level->down;
            prepare(*again, level->origin, std::min(level->allowed, flight->start->tick) - kEarlier, !level->before || !m_repeated);
            m_wanted.insert(m_wanted.begin(), std::move(again));
        }
    }
    level->wanted = false;
    flight->expected.reset(); flight->came.reset(); flight->buttons = {}; flight->deaths = {}; flight->start.reset(); flight->longer.reset(); flight->again.reset();
    if (m_wanted.empty()) resume();
}

void Physics::serveFor(std::chrono::microseconds time) {
    if (closed()) return;
    using Clock = std::chrono::steady_clock;
    const auto begin = Clock::now();
    if (!m_turns++) m_began = begin;
    profile::busy = true;
    open();
    const auto opened = Clock::now();
    serve(opened + time);
    const auto served = Clock::now();
    shut();
    profile::busy = false;
    m_openTime += std::chrono::duration<double>(opened - begin).count(); m_shutTime += std::chrono::duration<double>(Clock::now() - served).count();
}

// ---- checking ----------------------------------------------------------------------------------------

// The player of `m_block` next to one from the game: what is different and matters. The rest is counted.
std::vector<std::string> Physics::compare(Flight const& real, std::map<std::string, int>& others) {
    static const std::set<std::string> matters = {"m_yVelocity", "m_isOnGround", "m_isUpsideDown", "m_isShip", "m_isBird", "m_isBall", "m_isDart", "m_isRobot",
        "m_isSpider", "m_isSwing", "m_vehicleSize", "m_playerSpeed", "m_isDashing", "m_isGoingLeft", "m_isSideways", "m_isOnSlope", "m_jumpBuffered", "m_stateRingJump",
        "m_portalY", "m_lastModeHeight", "m_isFreeMode", "m_isDualMode"};
    auto const& l = layout();
    std::vector<uint64_t> want;
    unpack(real, common(), want);
    std::vector<std::string> bad;
    auto value = [](char const* at, Field const& f) {
        if (f.real && f.size == 8) { double v; std::memcpy(&v, at, 8); return fmt::format("{}", v); }
        if (f.real && f.size == 4) { float v; std::memcpy(&v, at, 4); return fmt::format("{}", v); }
        uint64_t v = 0; std::memcpy(&v, at, std::min(f.size, 8)); return fmt::format("{:x}", v);
    };
    bool two = false;
    auto compare = [&](std::vector<Field> const& fields, int from, const char* who) {
        for (auto const& f : fields) {
            auto a = (char const*)(m_block.data() + from) + f.at, b = (char const*)(want.data() + from) + f.at;
            if (std::string_view(f.name) == "m_isDualMode") two = *b;
            if (!std::memcmp(a, b, f.size) || (f.real && value(a, f) == value(b, f))) continue;
            if (matters.contains(f.name)) bad.push_back(fmt::format("{}{} {} instead of {}", who, f.name, value(a, f), value(b, f)));
            else ++others[f.name];
        }
    };
    compare(l.own, 2 * l.playerWords, "");
    for (int p = 0; p < (two ? 2 : 1); ++p) {
        Nodes a, b; std::memcpy(&a, m_block.data() + p * l.playerWords, sizeof a); std::memcpy(&b, want.data() + p * l.playerWords, sizeof b);
        if (a.x != b.x || a.y != b.y) bad.push_back(fmt::format("{}at {} {} instead of {} {}", p ? "second " : "", a.x, a.y, b.x, b.y));
        if (a.turnX != b.turnX) ++others["rotation"];
        compare(l.player, p * l.playerWords, p ? "second " : "");
    }
    return bad;
}

bool Physics::check(std::shared_ptr<Recording const> const& flight) {
    if (!flight->problem.empty()) { m_report += flight->problem; ++m_wrong; return false; }
    auto const& t = *flight;
    const int length = std::min((int)t.seen.size() - 1, (int)t.steps.size());
    int wrong = 0;
    open();
    m_level = flight;
    if (length > 0) load(static_cast<Flight const&>(*t.seen[0]));
    for (int i = 0; i < length; ++i) {
        const auto begin = std::chrono::steady_clock::now();
        m_dead = false; m_killer = 0; m_seen = nullptr;
        step(i, t.buttons[i]);
        m_influences.clear(); // held back in the recording, too
        m_checkTime += std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        ++m_compared;
        readBlock(m_layer, m_block, false);
        auto const& real = static_cast<Flight const&>(*t.seen[i + 1]);
        auto bad = compare(real, m_others);
        if (real.extra) for (size_t k = 0; k < std::min(m_now.led.size(), real.extra->led.size()); ++k)
            if (m_now.led[k] != real.extra->led[k]) { bad.push_back(fmt::format("what goes along with the player at {} instead of {}", m_now.led[k], real.extra->led[k])); break; }
        if (m_dead != (bool)t.deaths[i]) bad.push_back(m_dead ? fmt::format("dies at {}", m_killer) : fmt::format("does not die at {}", t.deaths[i]));
        if (bad.empty()) continue;
        if (++wrong <= 5) {
            m_report += fmt::format("; {} flight, step {} (mode {}, button {}{}): ", flight == m_plain ? "plain" : "other", i, (int)modeNow(m_layer->m_player1), (int)t.buttons[i], i && t.buttons[i] != t.buttons[i - 1] ? " new" : "");
            for (size_t n = 0; n < std::min<size_t>(bad.size(), 8); ++n) m_report += (n ? ", " : "") + bad[n];
        }
        const auto spent = m_now.spent; const auto broken = m_now.broken;
        load(real); // go on from what is right
        m_now.spent = spent; m_now.broken = broken;
        for (auto const& [o, who] : spent) { o->m_activatedByPlayer1 = who & 1; o->m_activatedByPlayer2 = who & 2; }
    }
    shut();
    m_wrong += wrong;
    return length > 0 && !wrong;
}

std::string Physics::summary() const {
    std::string out = fmt::format("{} of {} compared steps differ, {:.2f} us per step there, {} steps for the search, {:.2f} us each, {} own flights with {} steps in {:.1f} s ({} from marks, {} went on, {} repeated from the start, {} did not fit, {} with another picture), {} ways cut, {} things move, {} of them with the player{}, {} only pulse; of {:.2f} us: {:.2f} to go back, {:.2f} for the level, {:.2f} for the player, {:.2f} to store", m_wrong, m_compared,
        m_checkTime * 1e6 / std::max(1, m_compared), steps(), busy() * 1e6 / std::max(1ll, steps()), m_flights, m_flownSteps, m_flightTime, m_marked, m_longer, m_repeated, m_unlike, m_worlds, m_cut, m_plain->things.size(), m_plain->shared->led.size(), m_plain->shared->unsure ? " (not understood)" : "", m_plain->shared->pulsing,
        (m_loadTime + m_placeTime + m_playerTime + m_storeTime) * 1e6 / std::max(1, m_timed), m_loadTime * 1e6 / std::max(1, m_timed), m_placeTime * 1e6 / std::max(1, m_timed), m_playerTime * 1e6 / std::max(1, m_timed), m_storeTime * 1e6 / std::max(1, m_timed));
    const double each = 1e6 / std::max(1, m_timed);
    out += fmt::format("; the player: {:.2f} before moving, {:.2f} moving, {:.2f} collisions, {:.2f} after", m_parts[0] * each, m_parts[1] * each, m_parts[2] * each, m_parts[3] * each);
    if (m_turns) out += fmt::format("; of {:.2f} s in {} turns: {:.2f} for steps, {:.2f} waiting for the search, {:.2f} to take the level over, {:.2f} to give it back, {:.2f} for flights", std::chrono::duration<double>(std::chrono::steady_clock::now() - m_began).count(),
        m_turns, busy(), idle(), m_openTime, m_shutTime, m_flightTime);
    long long held = 0; size_t places = 0;
    for (auto const& [from, level] : m_branches) {
        held += (long long)level->steps.size();
        for (int i : level->changed) if (i < (int)level->things.size()) places += level->things[i].places->bytes();
    }
    out += fmt::format("; memory: {} MB before the scan, {} before the search, {} now; {} marks of {:.1f} MB, {} levels with {} steps and {:.1f} MB of places", m_plain->shared->memory >> 20, m_memory >> 20, Mark::memory() >> 20,
        m_plain->marks.size(), Mark::each / 1048576., m_branches.size(), held, places / 1048576.);
    if (!m_snapsText.empty()) out += "; " + m_snapsText;
    out += m_report;
    if (!m_others.empty()) { out += "; also different:"; for (auto const& [name, n] : m_others) out += fmt::format(" {} {}x", name, n); }
    return out;
}
