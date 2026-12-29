#include "Panel.hpp"
#include "Physics.hpp"
#include "Session.hpp"
#include <Geode/modify/CCNode.hpp>
#include <Geode/modify/EffectGameObject.hpp>
#include <Geode/modify/EnhancedGameObject.hpp>
#include <Geode/modify/FMODAudioEngine.hpp>
#include <Geode/modify/GameObject.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/HardStreak.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/RingObject.hpp>
#include <chrono>

using namespace geode::prelude;

#if GEODE_COMP_GD_VERSION >= 22090
using Keys = std::vector<int>;
using Text = std::string;
#else
using Keys = gd::vector<int>;
using Text = gd::string;
#endif

class $modify(PlaytesterPause, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto sprite = ButtonSprite::create("Playtest", "goldFont.fnt", "GJ_button_01.png", .8f);
        sprite->setScale(.6f);
        auto item = CCMenuItemExt::createSpriteExtra(sprite, [](auto) { Panel::open(); });
        auto menu = CCMenu::create();
        menu->setID("menu"_spr);
        menu->addChild(item);
        menu->setPosition({CCDirector::get()->getWinSize().width / 2, 22});
        this->addChild(menu, 10);
    }
};

class $modify(PlaytesterPlay, PlayLayer) {
#if GEODE_COMP_GD_VERSION >= 22090
    bool init(GJGameLevel* level, bool dontCreateObjects) {
        Session::get().levelOpened();
        return PlayLayer::init(level, dontCreateObjects);
    }
#else
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        Session::get().levelOpened();
        return PlayLayer::init(level, useReplay, dontCreateObjects);
    }
#endif
    void onQuit() {
        Session::get().levelClosed();
        PlayLayer::onQuit();
    }
    void resetLevel() {
        const bool ours = Session::get().controlsGame();
        if (ours) Mark::seed();
        PlayLayer::resetLevel();
        if (ours) Mark::seed();
        Session::get().levelReset(this);
    }
    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (Physics::active) { if (object != m_anticheatSpike) Physics::active->died(object); return; }
        if (Recording::active && object != m_anticheatSpike) Recording::active->died(object ? object->m_uniqueID : 0);
        if (object != m_anticheatSpike && Session::get().playerDied(this, object)) return;
        PlayLayer::destroyPlayer(player, object);
    }
    void playGravityEffect(bool flip) { if (!Physics::active) PlayLayer::playGravityEffect(flip); }
    void levelComplete() {
        if (Physics::active) return;
        if (Session::get().controlsGame() || Session::get().waiting()) return; // a scan or replay is not a completion
        PlayLayer::levelComplete();
    }
    void storeCheckpoint(CheckpointObject* checkpoint) { // the game does so by itself in practice mode, and the next flight would begin there
        if (Session::get().controlsGame()) return;
        PlayLayer::storeCheckpoint(checkpoint);
    }
    CheckpointObject* markCheckpoint() {
        if (Session::get().controlsGame()) return getLastCheckpoint();
        return PlayLayer::markCheckpoint();
    }
};

// Within a frame of several steps the game goes on counting with where the player was at the end of the last one, so what a play does could
// depend on when its frames end. Everything flown here has a frame for every step, as at 240 pictures per second.
constexpr float kFrame = 1 / 240.f;

class $modify(PlaytesterGame, GJBaseGameLayer) {
    void update(float dt) {
        auto& session = Session::get();
        if (auto layer = PlayLayer::get(); layer == static_cast<GJBaseGameLayer*>(this) && session.phase == Session::Phase::Searching) {
            // The level stands still, except for the flights that the search needs.
            session.searchFrame(layer, [&] { GJBaseGameLayer::update(kFrame); });
            session.showProgress(layer);
            return;
        }
        const auto phase = session.phase;
        const bool ours = PlayLayer::get() == static_cast<GJBaseGameLayer*>(this);
        const bool scans = ours && phase == Session::Phase::Scanning;
        const int parts = scans ? 4 : ours && session.controlsGame() ? std::clamp((int)std::lround(dt / kFrame), 1, 60) : 1; // of one picture
        const int repeat = (ours ? session.stepsPerFrame() : 1) * parts;
        for (int i = 0; i < repeat && session.phase == phase; ++i) {
            GJBaseGameLayer::update(scans ? kFrame : dt / parts);
            if (ours) session.frameOver(PlayLayer::get());
        }
        if (auto layer = PlayLayer::get(); layer && layer == static_cast<GJBaseGameLayer*>(this)) session.showProgress(layer);
    }
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        auto layer = PlayLayer::get();
        const bool ours = layer && layer == static_cast<GJBaseGameLayer*>(this) && !isHalfTick;
        if (ours) Session::get().beforeStep(layer);
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
        if (ours) Session::get().afterCommands(layer);
    }
    bool canBeActivatedByPlayer(PlayerObject* player, EffectGameObject* object) {
        // The list of what has gone off in this attempt belongs to the last flight. For a try, the marks at the object tell it. That goes for
        // portals, too: with one still in the list, it would do nothing.
        if (Physics::active && !(player == m_player2 ? object->m_activatedByPlayer2 : object->m_activatedByPlayer1)) m_effectManager->removeTriggeredID(object->m_uniqueID, player->m_uniqueID);
        const bool can = GJBaseGameLayer::canBeActivatedByPlayer(player, object);
        if (can && Physics::active) Physics::active->let(object); // dual portals are marked without `activatedByPlayer`
        return can;
    }
    void playerTouchedTrigger(PlayerObject* player, EffectGameObject* object) {
        if (Session::get().holdsBack(object)) return;
        if (Physics::active) {
            // The game keeps a list of what has gone off in this attempt. Here every play has its own: the marks at the objects.
            const bool second = player == m_player2;
            if (!object->m_isMultiActivate && (second ? object->m_activatedByPlayer2 : object->m_activatedByPlayer1)) return;
            m_effectManager->removeTriggeredID(object->m_uniqueID, player->m_uniqueID);
            if (Physics::mayTrigger(object)) {
                GJBaseGameLayer::playerTouchedTrigger(player, object);
                (second ? object->m_activatedByPlayer2 : object->m_activatedByPlayer1) = true;
                Physics::active->used(object, player);
                return;
            }
        }
        if (!Physics::mayTrigger(object)) {
            if (Physics::active) { // only noted: the level is played by the flight that is made for it
                if (!this->canBeActivatedByPlayer(player, object)) return;
                object->activatedByPlayer(player);
                if (!Physics::onlyLooks(object->m_objectID)) Physics::active->influenced(object->m_uniqueID);
                return;
            }
            if (Recording::active && Recording::active->holds()) return;
        }
        GJBaseGameLayer::playerTouchedTrigger(player, object);
    }
    int checkCollisions(PlayerObject* player, float dt, bool ignoreDamage) {
        ++Physics::touching;
        const int hit = GJBaseGameLayer::checkCollisions(player, dt, ignoreDamage);
        --Physics::touching;
        if (Recording::active && PlayLayer::get() == static_cast<GJBaseGameLayer*>(this)) Recording::active->collided(PlayLayer::get(), dt, ignoreDamage);
        return hit;
    }
    void processPlayerFollowActions(float dt) {
        auto recording = PlayLayer::get() == static_cast<GJBaseGameLayer*>(this) ? Recording::active : nullptr;
        if (recording) recording->following(PlayLayer::get(), dt, false);
        GJBaseGameLayer::processPlayerFollowActions(dt);
        if (recording) recording->following(PlayLayer::get(), dt, true);
    }
    void processMoveActions() {
        auto recording = PlayLayer::get() == static_cast<GJBaseGameLayer*>(this) ? Recording::active : nullptr;
        if (recording) recording->moving(PlayLayer::get(), false);
        GJBaseGameLayer::processMoveActions();
        if (recording) recording->moving(PlayLayer::get(), true);
    }
    void moveObjects(CCArray* objects, double x, double y, bool lock) {
        auto recording = PlayLayer::get() == static_cast<GJBaseGameLayer*>(this) ? Recording::active : nullptr;
        if (recording) recording->moves(PlayLayer::get(), objects, x, y, lock, false);
        GJBaseGameLayer::moveObjects(objects, x, y, lock);
        if (recording) recording->moves(PlayLayer::get(), objects, x, y, lock, true);
    }
    // True if the player's touch must not do anything to the level now.
    static bool heldBack(int uid) {
        if (Physics::active) { Physics::active->influenced(uid); return true; }
        return Recording::active && Physics::touching && Recording::active->holds();
    }
    // What a play that is only tried must not do to the level.
    void destroyObject(GameObject* object) { if (Physics::active) Physics::active->broke(object); else GJBaseGameLayer::destroyObject(object); }
    void toggleFlipped(bool flip, bool noEffects) { if (!Physics::active) GJBaseGameLayer::toggleFlipped(flip, noEffects); }
    void pickupItem(EffectGameObject* object) { if (!heldBack(object->m_uniqueID)) GJBaseGameLayer::pickupItem(object); }
    void gameEventTriggered(GJGameEvent event, int material, int player) {
        if (Physics::active) { if (Physics::active->hears()) Physics::active->influenced((1 << 29) + (int)event); return; }
        if (Mark::busy || (Recording::active && Recording::active->holds())) return;
        GJBaseGameLayer::gameEventTriggered(event, material, player);
    }
    void toggleGroupTriggered(int group, bool on, Keys const& keys, int trigger, int control) {
        if (heldBack(trigger)) return;
        GJBaseGameLayer::toggleGroupTriggered(group, on, keys, trigger, control);
    }
    void spawnGroup(int group, bool ordered, double delay, Keys const& keys, int trigger, int control) {
        if (heldBack(trigger)) return;
        GJBaseGameLayer::spawnGroup(group, ordered, delay, keys, trigger, control);
    }
    void handleButton(bool down, int button, bool isPlayer1) {
        auto& session = Session::get();
        if (session.controlsGame() && !session.ownInput() && !Physics::active) return; // the replay has the controls
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};

// The steps of the player: written down during a scan, and quiet while plays are only tried.
class $modify(PlaytesterPlayer, PlayerObject) {
    bool first() { auto layer = PlayLayer::get(); return layer && layer->m_player1 == this; }
    void updateInternalActions(float dt) {
        if (Recording::active && first()) Recording::active->phase(PlayLayer::get(), dt);
        PlayerObject::updateInternalActions(dt);
    }
    void update(float dt) {
        if (Recording::active && first()) Recording::active->updated(dt);
        PlayerObject::update(dt);
    }
    void updateRotation(float dt) {
        if (Recording::active && first()) Recording::active->turned(dt);
        PlayerObject::updateRotation(dt);
    }
    void ringJump(RingObject* ring, bool skipCheck) {
        ++Physics::touching;
        PlayerObject::ringJump(ring, skipCheck);
        --Physics::touching;
    }
    void incrementJumps() { if (!Physics::active) PlayerObject::incrementJumps(); }
    void spawnCircle() { if (!Physics::active) PlayerObject::spawnCircle(); }
    void spawnPortalCircle(ccColor3B color, float radius) { if (!Physics::active) PlayerObject::spawnPortalCircle(color, radius); }
    void playSpiderDashEffect(CCPoint from, CCPoint to) { if (!Physics::active) PlayerObject::playSpiderDashEffect(from, to); }
};

class $modify(EnhancedGameObject) {
    void activatedByPlayer(PlayerObject* player) {
        EnhancedGameObject::activatedByPlayer(player);
        if (Physics::active) Physics::active->used(this, player);
    }
};

class $modify(EffectGameObject) {
    void triggerObject(GJBaseGameLayer* layer, int id, Keys const* keys) {
        if (!Physics::mayTrigger(this)) {
            if (Physics::active) { Physics::active->influenced(m_uniqueID); return; }
            if (Recording::active && Physics::touching && Recording::active->holds()) return;
        }
        if (Recording::active && Physics::aims(this)) Recording::active->aimed();
        EffectGameObject::triggerObject(layer, id, keys);
    }
};

class $modify(GameObject) {
    void playShineEffect() { if (!Physics::active) GameObject::playShineEffect(); }
};

class $modify(CCNode) {
    CCAction* runAction(CCAction* action) { return Physics::active ? action : CCNode::runAction(action); }
};

class $modify(RingObject) {
    void spawnCircle() { if (!Physics::active) RingObject::spawnCircle(); }
};

class $modify(HardStreak) {
    void addPoint(CCPoint point) { if (!Physics::active) HardStreak::addPoint(point); }
};

class $modify(FMODAudioEngine) {
    int playEffect(Text path, float speed, float unknown, float volume) { return Physics::active ? 0 : FMODAudioEngine::playEffect(path, speed, unknown, volume); }
};
