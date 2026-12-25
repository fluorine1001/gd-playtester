#include "Panel.hpp"
#include "Session.hpp"
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>

using namespace geode::prelude;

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
        if (object != m_anticheatSpike && Session::get().playerDied(this)) return;
        PlayLayer::destroyPlayer(player, object);
    }
    void levelComplete() {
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
        for (int i = 0; i < repeat && session.phase == phase; ++i) GJBaseGameLayer::update(dt);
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
        GJBaseGameLayer::playerTouchedTrigger(player, object);
    }
    void handleButton(bool down, int button, bool isPlayer1) {
        auto& session = Session::get();
        if (session.controlsGame() && !session.ownInput()) return; // the replay has the controls
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }
};
