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
        PlayLayer::resetLevel();
        Session::get().levelReset();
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
    CheckpointObject* markCheckpoint() {
        if (Session::get().controlsGame()) return getLastCheckpoint();
        return PlayLayer::markCheckpoint();
    }
};

class $modify(PlaytesterGame, GJBaseGameLayer) {
    void update(float dt) {
        auto& session = Session::get();
        const int repeat = PlayLayer::get() == static_cast<GJBaseGameLayer*>(this) ? session.stepsPerFrame() : 1;
        const auto phase = session.phase;
        // Plays are tried as fast as the computer allows, with some 30 pictures per second.
        const auto begin = std::chrono::steady_clock::now();
        const bool ours = PlayLayer::get() == static_cast<GJBaseGameLayer*>(this);
        for (int i = 0; i < repeat && session.phase == phase; ++i) {
            GJBaseGameLayer::update(dt);
            if (ours && phase == Session::Phase::Proving && (session.waiting() || std::chrono::steady_clock::now() - begin > std::chrono::milliseconds(28))) break;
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
    void playerTouchedTrigger(PlayerObject* player, EffectGameObject* object) {
        if (Session::get().holdsBack(object)) return;
        if (Physics::active && !Physics::active->mayTrigger(object)) { // only noted: what it does to the level is known
            if (this->canBeActivatedByPlayer(player, object)) object->activatedByPlayer(player);
            return;
        }
        GJBaseGameLayer::playerTouchedTrigger(player, object);
    }
    int checkCollisions(PlayerObject* player, float dt, bool ignoreDamage) {
        const int hit = GJBaseGameLayer::checkCollisions(player, dt, ignoreDamage);
        if (Recording::active && PlayLayer::get() == static_cast<GJBaseGameLayer*>(this)) Recording::active->collided(PlayLayer::get(), dt, ignoreDamage);
        return hit;
    }
    // What a play that is only tried must not do to the level.
    void destroyObject(GameObject* object) { if (Physics::active) Physics::active->broke(object); else GJBaseGameLayer::destroyObject(object); }
    void toggleFlipped(bool flip, bool noEffects) { if (!Physics::active) GJBaseGameLayer::toggleFlipped(flip, noEffects); }
    void pickupItem(EffectGameObject* object) { if (!Physics::active) GJBaseGameLayer::pickupItem(object); }
    void gameEventTriggered(GJGameEvent event, int material, int player) { if (!Physics::active) GJBaseGameLayer::gameEventTriggered(event, material, player); }
    void toggleGroupTriggered(int group, bool on, Keys const& keys, int trigger, int control) {
        if (Physics::active || (Recording::active && Physics::inRing)) return;
        GJBaseGameLayer::toggleGroupTriggered(group, on, keys, trigger, control);
    }
    void spawnGroup(int group, bool ordered, double delay, Keys const& keys, int trigger, int control) {
        if (Physics::active || (Recording::active && Physics::inRing)) return;
        GJBaseGameLayer::spawnGroup(group, ordered, delay, keys, trigger, control);
    }
    void handleButton(bool down, int button, bool isPlayer1) {
        auto& session = Session::get();
        if (session.controlsGame() && !session.ownInput()) return; // the replay has the controls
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
        ++Physics::inRing;
        PlayerObject::ringJump(ring, skipCheck);
        --Physics::inRing;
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
        if (Physics::active && !Physics::active->mayTrigger(this)) return;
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
