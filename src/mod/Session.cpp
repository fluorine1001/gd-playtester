#include "Session.hpp"
#include "../core/ZoneEdit.hpp"
#include "Panel.hpp"
#include "ResultStore.hpp"
#include "ZoneStore.hpp"
#include "../core/Song.hpp"
#include <algorithm>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <utility>

using namespace geode::prelude;
using gdp::Kind;

namespace {

constexpr const char* kNotExact = "The game's steps could not be repeated exactly, so nothing was searched. The report says where";
constexpr float kRad = 0.017453292f;

int speedIndex(float speed) {
    static const float values[] = {0.7f, 0.9f, 1.1f, 1.3f, 1.6f};
    int best = 1;
    for (int i = 0; i < 5; ++i) if (std::fabs(values[i] - speed) < std::fabs(values[best] - speed)) best = i;
    return best;
}

gdp::Mode modeOf(PlayerObject* p) {
    if (p->m_isShip) return gdp::Mode::Ship;
    if (p->m_isBird) return gdp::Mode::Ufo;
    if (p->m_isBall) return gdp::Mode::Ball;
    if (p->m_isDart) return gdp::Mode::Wave;
    if (p->m_isRobot) return gdp::Mode::Robot;
    if (p->m_isSpider) return gdp::Mode::Spider;
    if (p->m_isSwing) return gdp::Mode::Swing;
    return gdp::Mode::Cube;
}

// The edge pieces of 3D blocks: the game lists them as solid but lets the player through.
bool isEdge3D(int id) {
    static constexpr std::pair<int, int> edges[] = {{506, 640}, {902, 902}, {943, 951}, {980, 988}, {1006, 1006}, {1024, 1032}, {1063, 1071}, {1529, 1529}, {1531, 1540}, {1552, 1560}};
    return std::any_of(std::begin(edges), std::end(edges), [&](auto const& e) { return id >= e.first && id <= e.second; });
}

// The trigger that hands a group over to the player's button.
constexpr int kTouchTrigger = 1595;

// Whether the object can affect the player.
bool readKind(GameObject* obj, Kind& kind, int& speed) {
    const int type = (int)obj->m_objectType;
    if (isEdge3D(obj->m_objectID)) return false;
    switch (obj->m_objectID) {
        case 1755: kind = Kind::SlideBlock; return true;
        case 1813: kind = Kind::NoHoldBlock; return true;
        case 1829: kind = Kind::StopDashBlock; return true;
        case 1859: kind = Kind::HeadBlock; return true;
        case 2866: kind = Kind::FlipBlock; return true;
        case 2069: case 3645: kind = Kind::Force; return true;
        case 1917: kind = Kind::Reverse; return true;
        case 2900: kind = Kind::Rotate; return true;
        default: break;
    }
    switch (obj->m_objectType) {
        case GameObjectType::Decoration: case GameObjectType::SecretCoin: case GameObjectType::UserCoin:
        case GameObjectType::Collectible: case GameObjectType::EnterEffectObject:
        case GameObjectType::InverseMirrorPortal: case GameObjectType::NormalMirrorPortal:
            return false;
        case GameObjectType::Modifier:
            switch (obj->m_objectID) {
                case 200: speed = 0; break;
                case 201: speed = 1; break;
                case 202: speed = 2; break;
                case 203: speed = 3; break;
                case 1334: speed = 4; break;
                default: {
                    auto effect = typeinfo_cast<EffectGameObject*>(obj);
                    if (!effect || !effect->m_isTouchTriggered) return false;
                    kind = Kind::TouchTrigger;
                    return true;
                }
            }
            kind = Kind::Speed;
            return true;
        case GameObjectType::Special: return false;
        case GameObjectType::CollisionObject: return false;
        default: break;
    }
    if (type < 0 || type > 47) return false;
    kind = (Kind)type;
    return true;
}

bool isOn(GameObject* obj) { return !obj->m_isGroupDisabled && !obj->m_isDisabled && !obj->m_isDisabled2; }

void readPlace(GameObject* obj, float& x, float& y, float& w, float& h, float& angle, bool oriented) {
    if (oriented) {
        obj->updateOrientedBox();
        if (auto box = obj->getOrientedBox()) {
            auto const& c = box->m_corners;
            x = (c[0].x + c[2].x) / 2; y = (c[0].y + c[2].y) / 2;
            w = ccpDistance(c[0], c[1]); h = ccpDistance(c[1], c[2]);
            angle = std::atan2(c[1].y - c[0].y, c[1].x - c[0].x);
            return;
        }
    }
    CCRect const& r = obj->getObjectRect();
    x = r.getMidX(); y = r.getMidY(); w = r.size.width; h = r.size.height;
    angle = 0;
}

const Speed kSpeeds[] = {Speed::Slow, Speed::Normal, Speed::Fast, Speed::Faster, Speed::Fastest};

// What an object is and the space it takes up.
bool readShape(GameObject* obj, gdp::Object& o) {
    if (!readKind(obj, o.kind, o.speed)) return false;
    o.uid = obj->m_uniqueID;
    const float quarter = std::fabs(std::remainder(obj->getObjectRotation(), 90.f));
    o.radius = o.kind == Kind::Hazard || o.kind == Kind::AnimatedHazard ? obj->m_objectRadius * std::max(std::fabs(obj->getScaleX()), std::fabs(obj->getScaleY())) : 0;
    o.oriented = o.radius <= 0 && quarter > 0.5f && o.kind != Kind::Slope;
    readPlace(obj, o.x, o.y, o.w, o.h, o.angle, o.oriented);
    o.oneWay = o.kind == Kind::Breakable || (o.kind == Kind::Solid && obj->m_isPassable);
    if (o.kind == Kind::Slope) {
        const float inset = o.w * 0.1f;
        o.slopeUp = obj->slopeYPos(o.x + inset) > obj->slopeYPos(o.x - inset);
        const int d = obj->m_slopeDirection;
        o.slopeCeiling = d == 1 || d == 3 || d == 5 || d == 6;
    }
    return true;
}

// Things that send the player another way. False if the object does nothing by itself.
bool readTurn(EffectGameObject* effect, gdp::Object& o) {
    o.reverse = effect->m_isReverse && o.kind != Kind::Reverse;
    if (o.kind == Kind::Reverse || o.kind == Kind::Rotate) {
        if (effect->m_isSpawnTriggered) return false;
        if (!effect->m_isTouchTriggered) { o.x += 15; o.w = 0; o.h = 1e5f; } // goes off when the player's centre passes
    }
    return true;
}
bool readExit(PlayLayer* layer, TeleportPortalObject* portal, gdp::Object& o) {
    o.keepX = portal->m_ignoreX || portal->m_objectID == 747; // the oldest portals only change the height
    o.keepY = portal->m_ignoreY;
    if (portal->m_orangePortal) {
        auto exit = portal->m_orangePortal->getRealPosition();
        o.exitX = exit.x; o.exitY = exit.y; o.hasExit = true;
    } else if (auto target = portal->m_targetGroupID > 0 ? layer->tryGetMainObject(portal->m_targetGroupID) : nullptr) {
        o.exitX = (float)target->m_positionX; o.exitY = (float)target->m_positionY; o.hasExit = true;
    }
    return o.hasExit;
}

gdp::Place placeOf(gdp::Player const& p) {
    gdp::Place at;
    at.x = p.worldX(); at.y = p.worldY(); at.mode = p.mode; at.speed = p.speed;
    at.mini = p.mini; at.flipped = p.flipped; at.left = p.left; at.sideways = p.sideways;
    return at;
}

// Where the game plays the level's song from; empty if there is no file.
std::string songFile(GJGameLevel* level) {
    std::string path;
    if (level->m_songID > 0) {
        auto music = MusicDownloadManager::sharedState();
        if (!music->isSongDownloaded(level->m_songID)) return "";
        path = std::string(music->pathForSong(level->m_songID));
    } else path = std::string(level->getAudioFileName());
    return std::string(CCFileUtils::sharedFileUtils()->fullPathForFilename(path.c_str(), false));
}

// Notes of the song from `start` for `length` seconds, relative to `start`. A little more is read
// on both sides to know how dense the music is.
std::vector<double> readOnsets(std::string const& path, double start, double length) {
    std::vector<double> onsets;
    FMOD::Sound* sound = nullptr;
    if (path.empty() || FMODAudioEngine::sharedEngine()->m_system->createSound(path.c_str(), FMOD_OPENONLY | FMOD_ACCURATETIME, nullptr, &sound) != FMOD_OK || !sound) return onsets;
    float rate = 0; int channels = 0, bits = 0; unsigned int total = 0;
    FMOD_SOUND_FORMAT format = FMOD_SOUND_FORMAT_NONE;
    sound->getDefaults(&rate, nullptr);
    sound->getFormat(nullptr, &format, &channels, &bits);
    sound->getLength(&total, FMOD_TIMEUNIT_PCM);
    const double from = std::max(0.0, start - 5), to = std::min(rate > 0 ? total / (double)rate : 0, start + length + 5);
    const bool whole = format == FMOD_SOUND_FORMAT_PCM16, real = format == FMOD_SOUND_FORMAT_PCMFLOAT;
    if ((whole || real) && channels > 0 && to > from && sound->seekData((unsigned)(from * rate)) == FMOD_OK) {
        const size_t frame = (size_t)channels * (whole ? 2 : 4), frames = (size_t)((to - from) * rate);
        std::vector<char> raw(frame * frames);
        unsigned int got = 0;
        sound->readData(raw.data(), (unsigned)raw.size(), &got); // also reports the end of the file as an error
        std::vector<float> mono(got / frame, 0.f);
        for (size_t i = 0; i < mono.size(); ++i) for (int c = 0; c < channels; ++c) {
            if (whole) mono[i] += reinterpret_cast<int16_t const*>(raw.data())[i * channels + c] / 32768.f / channels;
            else mono[i] += reinterpret_cast<float const*>(raw.data())[i * channels + c] / channels;
        }
        onsets = gdp::findOnsets(mono, rate);
        for (double& t : onsets) t += from - start;
    }
    sound->release();
    return onsets;
}

} // namespace

gdp::Player readPlayer(GJBaseGameLayer* layer, PlayerObject* p, bool dual) {
    gdp::Player out;
    out.sideways = p->m_isSideways;
    out.left = p->m_isGoingLeft;
    out.x = out.sideways ? p->m_position.y : p->m_position.x;
    out.y = out.anchor = out.sideways ? p->m_position.x : p->m_position.y;
    out.vy = p->m_yVelocity;
    out.mode = modeOf(p);
    out.speed = (uint8_t)speedIndex(p->m_playerSpeed);
    out.mini = p->m_vehicleSize != 1.f;
    out.flipped = p->m_isUpsideDown;
    out.grounded = p->m_isOnGround;
#if GEODE_COMP_GD_VERSION >= 22090
    out.rising = p->m_isRising;
#else
    out.rising = p->m_maybeIsBoosted; // the same field under its older name
#endif
    out.robotReleased = true;
    if (out.sideways) out.floor = -1e9f;
    if (dual || (out.mode != gdp::Mode::Cube && out.mode != gdp::Mode::Robot)) {
        out.floor = std::max(out.sideways ? -1e9f : gdp::kGroundY, layer->getMinPortalY());
        out.ceil = layer->getMaxPortalY();
    }
    return out;
}

Session& Session::get() { static Session s; return s; }

int Session::stepsPerFrame() const {
    if (phase == Phase::Proving) return 240; // as many as fit, see main.cpp
    return phase == Phase::Scanning || phase == Phase::Checking ? (int)Mod::get()->getSettingValue<int64_t>("check-speed") : 1;
}

float Session::progress() const {
    float at = 0;
    if (phase == Phase::Scanning) {
        const float flown = m_run < 0 ? (m_percent.empty() ? 0.f : (m_percent.back() - m_startPercent) / std::max(0.1f, m_endPercent - m_startPercent))
                                      : (m_run + (float)m_tick / std::max(1, m_length)) / std::max<size_t>(1, m_runs.size());
        at = m_run < 0 ? 0.05f * flown : 0.05f + 0.1f * flown;
    } else if (phase == Phase::Searching && m_job) {
        at = m_job->passed.empty() ? 0.15f + (m_job->share - 0.15f) * m_job->progress : 0.97f + 0.03f * m_job->progress;
    } else if (phase == Phase::Proving && m_prover) {
        const int play = std::max(0, m_prover->next());
        const float flown = (float)m_tick / std::max(1, m_job->result.groups[play].steps);
        at = m_job->share + (0.97f - m_job->share) * (play + std::min(1.f, flown)) / std::max<size_t>(1, m_job->result.groups.size());
    }
    return m_shown = std::max(m_shown, std::clamp(at, 0.f, 1.f));
}

std::string Session::searching() const {
    if (phase != Phase::Searching || !m_job || !m_job->options.live) return "";
    auto const& live = *m_job->options.live;
    if (live.enough) return "Finishing";
    if (live.found) return fmt::format("A way was found in {:.1f} s, {} types so far{}", live.took.load(), live.types.load(), live.open ? fmt::format(", {} being led to the end", live.open.load()) : "");
    return fmt::format("Looking for a way: up to {:.1f}%, {} states", percentAt(live.farthest), live.states.load());
}

void Session::showProgress(PlayLayer* layer) {
    auto label = typeinfo_cast<CCLabelBMFont*>(layer->m_uiLayer->getChildByID("progress"_spr));
    if (phase != Phase::Scanning && phase != Phase::Searching && phase != Phase::Proving) { if (label) label->removeFromParent(); return; }
    if (!label) {
        label = CCLabelBMFont::create("", "bigFont.fnt");
        label->setID("progress"_spr);
        label->setScale(.4f);
        label->setPosition({CCDirector::get()->getWinSize().width / 2, 24});
        layer->m_uiLayer->addChild(label, 100);
    }
    label->setString((phase == Phase::Proving ? provingText() : fmt::format("Analyzing... {}%{}", (int)(progress() * 100), searching().empty() ? "" : "\n" + searching())).c_str());
}

std::string Session::provingText() const {
    const int play = m_prover ? m_prover->next() : -1;
    if (play < 0) return "";
    return fmt::format("Trying play {} of {} in the game... {}%", play + 1, m_job->result.groups.size(), (int)(progress() * 100));
}

float Session::percentAt(int tick) const {
    if (m_percent.empty()) return m_startPercent;
    return m_percent[std::clamp(tick, 0, (int)m_percent.size() - 1)];
}

void Session::joinWorker() {
    if (m_job) {
        m_job->cancel = true;
        if (m_job->game) m_job->game->close(); // the search may be waiting for it
    }
    if (m_thread.joinable()) m_thread.join();
    if (m_job) m_job->game.reset();
    Recording::active = nullptr;
    m_flying.reset();
}

void Session::levelOpened() {
    joinWorker();
    m_had.reset(); m_failed.clear(); m_checkpoint = nullptr; m_began = Began::Level; m_result = {}; m_usedZones.clear(); m_recalled = m_unsaved = false;
    name.clear(); remark.clear(); trouble.clear();
    m_prover.reset(); m_flights.clear(); m_job.reset(); m_watch.clear(); m_startAt.reset(); m_spareStart.reset(); m_endAt.reset(); m_trip.clear(); m_farthest.clear(); m_startObject = m_ownStart = nullptr; m_ownTest = false; m_flown.clear(); attempt.reset(); m_moving.clear(); m_sources.clear(); m_runs.clear(); m_turns.clear(); m_flight.clear(); m_percent.clear();
    groups.clear(); groupsChanged(); notes.clear(); message.clear(); showOverall = true;
    phase = Phase::Idle; m_waiting = false; selected = 0; m_startPercent = 0; m_endPercent = 100; m_late = 0; m_tick = 0; complete = coarse = false;
}
void Session::levelClosed() { if (auto layer = PlayLayer::get()) keep(layer); levelOpened(); }
void Session::levelReset(PlayLayer* layer) {
    m_lost = m_locked = false; m_tick = 0; m_extra = 0; m_waiting = false;
    if (Mark::busy || lastCheckpoint(layer)) return; // it goes on in the same flight
    // From a start position the clock of the game may begin at 0, although the place lies later in the level.
    m_late = layer->m_startPosObject && layer->m_gameState.m_levelTime < .05 ? timeOf(layer, layer->m_startPosObject) : 0;
}

// ---- percentages: always of the whole level, wherever the play began ------------------------------------

CheckpointObject* Session::lastCheckpoint(PlayLayer* layer) {
    if (!layer->m_isPracticeMode || !layer->m_checkpointArray || !layer->m_checkpointArray->count()) return nullptr;
    return static_cast<CheckpointObject*>(layer->m_checkpointArray->lastObject());
}

// When the player comes to a start position, coming from the beginning of the level.
double Session::timeOf(PlayLayer* layer, StartPosObject* start) {
    if (start->getPositionX() <= 0) return 0;
    auto settings = start->m_startSettings;
    return std::max(0.f, layer->timeForPos(start->getPosition(), settings ? settings->m_targetOrder : 0, settings ? settings->m_targetChannel : 0, false, 0));
}

double Session::timeNow(PlayLayer* layer) const { return layer->m_gameState.m_levelTime + m_late; }

// Levels that were verified in 2.2 count time, others the distance.
float Session::percentOf(PlayLayer* layer, double time, float x) {
    const double all = layer->m_level->m_timestamp > 0 ? layer->m_level->m_timestamp / (double)gdp::kTps : layer->m_levelLength;
    return all > 0 ? (float)std::clamp((layer->m_level->m_timestamp > 0 ? time : x) / all * 100, 0., 100.) : 0;
}

float Session::percentNow(PlayLayer* layer) const {
    if (m_late <= 0 || layer->m_level->m_timestamp <= 0) return layer->getCurrentPercent();
    return std::clamp(layer->getCurrentPercent() + (float)(m_late * gdp::kTps / layer->m_level->m_timestamp * 100), 0.f, 100.f);
}

float Session::startPercent(PlayLayer* layer) const {
    if (m_startAt) return m_startPercent;
    if (auto point = lastCheckpoint(layer)) return percentOf(layer, point->m_gameState.m_levelTime + m_late, point->m_player1Checkpoint ? point->m_player1Checkpoint->m_position.x : 0);
    if (auto start = layer->m_startPosObject) return percentOf(layer, timeOf(layer, start), start->getPositionX());
    return 0;
}

std::optional<StartAt> Session::levelStart(PlayLayer* layer) const {
    auto object = m_startAt ? m_ownStart.data() : layer->m_startPosObject;
    if (!object || !object->m_startSettings) return {};
    auto settings = object->m_startSettings;
    StartAt at;
    at.x = object->getPositionX(); at.y = object->getPositionY() - gdp::kGroundY;
    static constexpr gdp::Mode modes[] = {gdp::Mode::Cube, gdp::Mode::Ship, gdp::Mode::Ball, gdp::Mode::Ufo, gdp::Mode::Wave, gdp::Mode::Robot, gdp::Mode::Spider, gdp::Mode::Swing};
    at.mode = modes[std::clamp(settings->m_startMode, 0, 7)];
    for (int i = 0; i < 5; ++i) if (kSpeeds[i] == settings->m_startSpeed) at.speed = i;
    at.mini = settings->m_startMini; at.dual = settings->m_startDual; at.flipped = settings->m_isFlipped;
    at.reverse = settings->m_reverseGameplay; at.sideways = settings->m_rotateGameplay; at.mirror = settings->m_mirrorMode;
    at.order = settings->m_targetOrder; at.channel = settings->m_targetChannel; at.resetCamera = settings->m_resetCamera;
#if GEODE_COMP_GD_VERSION >= 22090
    at.freeMode = settings->m_freeMode; at.yVelocity = settings->m_yVelocity;
#endif
    return at;
}

float Session::levelStartPercent(PlayLayer* layer) const {
    if (!m_startAt) return startPercent(layer);
    auto object = m_ownStart.data();
    return object ? percentOf(layer, timeOf(layer, object), object->getPositionX()) : 0;
}

gdp::Part Session::part(PlayLayer* layer) const { return {m_startAt, m_endAt, startPercent(layer), m_endPercent, m_spareStart}; }

bool Session::setStart(PlayLayer* layer, std::string& error) {
    if (layer->m_player1->m_isDead) { error = "The player is dead. Resume and try again."; return false; }
    if (layer->m_player1->m_isDashing) { error = "Start before or after the dash."; return false; }
    if (!layer->m_isPracticeMode) layer->togglePracticeMode(true);
    setStartAt(layer, {});
    layer->markCheckpoint(); // the game itself restores this state for every scan and replay
    m_startPercent = percentNow(layer);
    if (m_endPercent <= m_startPercent && !m_endAt) m_endPercent = 100;
    return true;
}

void Session::begin(PlayLayer* layer, Phase next) {
    if (m_startAt ? layer->m_isPracticeMode : !layer->m_isPracticeMode) layer->togglePracticeMode(!m_startAt);
    if (!controlsGame()) m_savedClickBetween = layer->m_clickBetweenSteps;
    layer->m_clickBetweenSteps = false;
    phase = next;
    if (auto pause = CCScene::get()->getChildByType<PauseLayer>(0)) pause->onResume(nullptr);
    layer->resetLevel(); // to the checkpoint or, outside practice mode, to the start position
}

StartAt Session::whereNow(PlayLayer* layer) {
    const auto p = readPlayer(layer, layer->m_player1, layer->m_gameState.m_isDualMode);
    StartAt at;
    at.x = (float)layer->m_player1->m_position.x; at.y = (float)layer->m_player1->m_position.y - gdp::kGroundY;
    at.mode = p.mode; at.speed = p.speed; at.mini = p.mini; at.dual = layer->m_gameState.m_isDualMode;
    at.flipped = p.flipped; at.reverse = p.left; at.sideways = p.sideways; at.mirror = layer->m_gameState.m_isFlipped;
#if GEODE_COMP_GD_VERSION >= 22090
    at.yVelocity = (float)layer->m_player1->m_yVelocity;
#endif
    return at;
}

void Session::setStartAt(PlayLayer* layer, std::optional<StartAt> const& at) {
    if (!at && !m_startAt) return;
    if (!m_startAt) { m_ownStart = layer->m_startPosObject; m_ownTest = layer->m_isTestMode; }
    m_startAt = at;
    m_startObject = m_ownStart; // without one from here, the level's own counts again
    if (at) {
        auto object = StartPosObject::create();
        // The level's own settings, except for what is chosen here.
        auto settings = LevelSettingsObject::objectFromString(layer->m_levelSettings->getSaveString());
        settings->m_level = layer->m_level;
        settings->m_startMode = at->mode == gdp::Mode::Wave ? 4 : at->mode == gdp::Mode::Ufo ? 3 : at->mode == gdp::Mode::Ball ? 2 : (int)at->mode;
        settings->m_startSpeed = kSpeeds[std::clamp(at->speed, 0, 4)];
        settings->m_startMini = at->mini; settings->m_startDual = at->dual;
        settings->m_isFlipped = at->flipped; settings->m_reverseGameplay = at->reverse;
        settings->m_rotateGameplay = at->sideways;
        settings->m_targetOrder = at->order; settings->m_targetChannel = at->channel; // which pass of this place
        settings->m_mirrorMode = at->mirror; settings->m_resetCamera = at->resetCamera;
#if GEODE_COMP_GD_VERSION >= 22090
        settings->m_freeMode = at->freeMode; settings->m_yVelocity = at->yVelocity;
#endif
        settings->m_disableStartPos = false; // one that is switched off does not get here
        object->setSettings(settings);
        object->setStartPos({at->x, at->y + gdp::kGroundY});
        object->setPosition({at->x, at->y + gdp::kGroundY});
        m_startObject = object;
        m_startPercent = layer->m_levelLength > 0 ? std::clamp(at->x / layer->m_levelLength * 100, 0.f, 100.f) : 0;
        if (m_endPercent <= m_startPercent && !m_endAt) m_endPercent = 100;
    }
    if (layer->m_startPosObject != m_startObject.data()) {
        if (m_startObject) m_startObject->retain();
        if (layer->m_startPosObject) layer->m_startPosObject->release();
        layer->m_startPosObject = m_startObject.data();
    }
    if (!at) m_startPercent = startPercent(layer);
    layer->m_isTestMode = at.has_value() || m_ownTest; // nothing from here counts as progress
    layer->updateTestModeLabel();
}

void Session::release(PlayLayer* layer) {
    press(layer, false);
    layer->m_clickBetweenSteps = m_savedClickBetween;
}

void Session::finish(PlayLayer* layer) {
    release(layer);
    Recording::active = nullptr;
    if (phase == Phase::Playing || phase == Phase::Checking) m_unsaved = true; // how it went in the game
    if (phase != Phase::Searching) phase = Phase::Idle;
    m_waiting = true;
    queueInMainThread([] {
        Session::get().m_waiting = false;
        auto layer = PlayLayer::get();
        if (!layer) return;
        auto& s = Session::get();
        if (!s.m_failed.empty()) s.bringBack(layer, std::exchange(s.m_failed, {}));
        s.keep(layer);
        if (!layer->m_isPaused) layer->pauseGame(false);
        Panel::open();
    });
}

// Restarting is not safe in the middle of a physics step, so it waits for the end of the frame.
void Session::again(Phase during) {
    m_waiting = true;
    queueInMainThread([during] {
        auto& s = Session::get();
        auto layer = PlayLayer::get();
        if (!layer || s.phase != during) return;
        s.press(layer, false);
        layer->resetLevel();
    });
}

void Session::nextCheck() {
    ++selected;
    again(Phase::Checking);
}

bool Session::ready(PlayLayer* layer, std::string& error) const {
    if (layer->m_isPlatformer) { error = "Platformer levels are not supported."; return false; }
    if (m_endAt ? gdp::passesUntil(route(layer), part(layer)) < 1 : m_endPercent <= startPercent(layer) + 0.05f) { error = "The end must come after the start."; return false; }
    return true;
}

bool Session::analyze(PlayLayer* layer, std::string& error) {
    if (!ready(layer, error)) return false;
    setAside(layer);
    m_endPasses = gdp::passesUntil(route(layer), part(layer));
    joinWorker();
    m_prover.reset(); m_flights.clear();
    m_job = std::make_shared<Job>();
    m_job->plain = std::make_shared<Recording>();
    m_job->plain->keep = true;
    Mark::off = false;
    groups.clear(); groupsChanged(); notes.clear(); message.clear(); selected = 0; showOverall = true; attempt.reset(); m_flown.clear(); m_shown = 0; m_percent.clear();
    complete = coarse = false; seconds = 0; m_before.clear();
    m_run = -1; m_probed = false; m_turns.clear(); m_runs.clear();
    drawPaths(layer);
    begin(layer, Phase::Scanning);
    return true;
}

void Session::play(PlayLayer* layer, int group) {
    selected = group;
    auto g = current();
    if (group < 0 || !g) return;
    g->check = RatedGroup::Check::None;
    g->drift = 0;
    m_flown.clear();
    goToStart(layer);
    begin(layer, Phase::Playing);
}

void Session::checkAll(PlayLayer* layer) {
    if (groups.empty()) return;
    for (auto& g : groups) { g.check = RatedGroup::Check::None; g.drift = 0; }
    selected = 0;
    goToStart(layer);
    begin(layer, Phase::Checking);
}

void Session::stop() {
    // Once there is a way, stopping only means that no more are looked for. A second time ends it at once.
    if (phase == Phase::Searching && m_job && !m_job->done && m_job->options.live && m_job->options.live->found && !m_job->options.live->enough) { m_job->options.live->enough = true; return; }
    if (phase == Phase::Searching) {
        joinWorker(); phase = Phase::Idle; message = "Stopped.";
        if (auto layer = PlayLayer::get()) { release(layer); bringBack(layer, "Stopped."); }
        return;
    }
    auto layer = PlayLayer::get();
    if (phase == Phase::Proving && layer) proved(layer); // with what has been tried so far
    else if (controlsGame() && layer) { if (phase == Phase::Scanning) m_failed = "Stopped."; finish(layer); }
}

void Session::press(PlayLayer* layer, bool down) {
    m_ownInput = true;
    layer->handleButton(down, (int)PlayerButton::Jump, true);
    m_ownInput = false;
}

void Session::captureStart(PlayLayer* layer) {
    auto& s = m_job->section.start;
    s.dual = layer->m_gameState.m_isDualMode;
    s.p1 = readPlayer(layer, layer->m_player1, s.dual);
    if (s.dual) s.p2 = readPlayer(layer, layer->m_player2, true);
    // Use the live values of the current speed; the others come from the built-in table.
    auto p = layer->m_player1;
    auto& ph = m_job->physics;
    ph.jump[s.p1.speed] = (float)p->m_yStart;
    ph.gravity[s.p1.speed] = (float)p->m_gravity;
    ph.xSpeed[s.p1.speed] = (float)(p->m_playerSpeed * p->m_speedMultiplier);
    ph.hangs = !layer->m_levelSettings->m_fixGravityBug;
    m_startPercent = percentNow(layer);
    m_checkpoint = m_startAt ? nullptr : lastCheckpoint(layer);
    // The level's own start position may be somewhere else next time, and checkpoints are gone when the level is left.
    m_result.start = m_checkpoint ? std::optional(whereNow(layer)) : m_startAt ? m_startAt : levelStart(layer);
    m_began = m_checkpoint ? Began::Checkpoint : m_result.start ? Began::StartPos : Began::Level;
    m_job->rating.startTime = timeNow(layer);
    m_job->song = songFile(layer->m_level);
    m_job->songStart = timeNow(layer) + layer->m_levelSettings->m_songOffset;
}

void Session::collectObjects(PlayLayer* layer) {
    m_moving.clear(); m_sources.clear(); m_watch.clear();
    auto& world = m_job->world;
    world = {};
    world.sawsByMiddle = layer->m_levelSettings->m_fixRadiusCollision;
    world.vertical = m_job->section.start.p1.sideways;
    std::set<std::string> found;
    std::vector<EffectGameObject*> holds;
    const float from = m_job->section.start.p1.x - 200;
    // The end position is only known as a percentage, so take a generous range for now.
    float to = m_job->section.start.p1.x + (m_endPercent - m_startPercent) / 100.f * layer->m_levelLength * 1.6f + 1500;
    if (m_endAt) to = std::max(to, m_endAt->x + 1500);
    // A player who can turn may come back to anything.
    bool turns = m_job->section.start.p1.left || world.vertical, songTriggers = false;
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        if (!obj) continue;
        turns |= obj->m_objectID == 1917 || obj->m_objectID == 2900;
        songTriggers |= obj->m_objectID == 1934;
        if (obj->m_objectID == 1932 && obj->m_positionX >= from && obj->m_positionX <= to) found.insert("player control triggers");
        if (auto effect = typeinfo_cast<EffectGameObject*>(obj)) turns |= effect->m_isReverse;
    }
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        // The game keeps one invisible block glued to each player among the level's objects.
        if (!obj || obj == layer->m_anticheatSpike || obj == layer->m_player1CollisionBlock || obj == layer->m_player2CollisionBlock || obj->m_isNoTouch) continue;
        const bool moves = obj->m_groupCount > 0;
        const float at = (float)obj->m_positionX;
        if (!moves && !turns && (at < from || at > to)) continue;
        gdp::Object o;
        const auto touch = obj->m_objectID == kTouchTrigger ? typeinfo_cast<EffectGameObject*>(obj) : nullptr;
        if (touch && touch->m_touchHoldMode) { holds.push_back(touch); continue; }
        if (touch && !touch->m_isTouchTriggered) {
            if (touch->m_isSpawnTriggered) { found.insert("spawned touch triggers"); continue; }
            o.kind = Kind::TouchTrigger; // passing it is enough
            o.uid = obj->m_uniqueID; o.x = at + 15; o.y = 0; o.w = 0; o.h = 1e5f;
            world.objects.push_back(o);
            m_sources.push_back({obj, (int)world.objects.size() - 1});
            continue;
        }
        if (!readShape(obj, o)) continue;
        const float spin = obj->getObjectRotation();
        if (o.radius <= 0 && (o.w <= 0 || o.h <= 0)) continue;
        o.flipped = obj->isFacingDown();
        o.flippedSide = obj->isFacingLeft();
        if (o.kind == Kind::Slope) o.slopeHazard = obj->m_slopeIsHazard;
        if (auto more = typeinfo_cast<EnhancedGameObject*>(obj)) o.multi = more->m_isMultiActivate;
        if (o.kind == Kind::DashOrb || o.kind == Kind::GravityDashOrb)
            o.dashAngle = -std::remainder(spin + (obj->isFlipX() ? 180.f : 0.f), 180.f) * kRad;
        if (auto effect = typeinfo_cast<EffectGameObject*>(obj)) {
            o.noBounds = effect->m_cameraIsFreeMode;
            if (!readTurn(effect, o)) { found.insert("turns set off by other triggers"); continue; }
            if (o.kind == Kind::Rotate) {
                world.vertical = true;
                auto known = m_turns.find(o.uid);
                if (known == m_turns.end()) m_turns[o.uid] = {};
                else {
                    Turn const& t = known->second;
                    o.toSideways = t.sideways; o.toLeft = t.left; o.toFlipped = t.flipped; o.keepVy = t.keep; o.addVy = t.add;
                }
            }
        }
        if (o.kind == Kind::Force) if (auto force = typeinfo_cast<ForceBlockGameObject*>(obj)) {
            const CCPoint push = force->calculateForceToTarget(layer->m_player1);
            o.forceX = push.x; o.forceY = push.y;
        }
        if (auto portal = typeinfo_cast<TeleportPortalObject*>(obj); portal && (o.kind == Kind::Teleport || o.kind == Kind::TeleportOrb)) {
            if (portal->m_isYellowPortal) continue; // the exit side does nothing by itself
            if (!readExit(layer, portal, o)) found.insert("teleports without a fixed exit");
        }
        world.objects.push_back(o);
        const int index = (int)world.objects.size() - 1;
        if (moves) m_moving.push_back({obj, index});
        m_watch.add(obj, index, o);
        if (o.kind == Kind::TriggerOrb || o.kind == Kind::TouchTrigger) m_sources.push_back({obj, index});
    }
    // Groups that are only there while the button is down, or only while it is up.
    for (auto touch : holds) {
        if (touch->m_isSpawnTriggered || touch->m_isTouchTriggered) { found.insert("spawned touch triggers"); continue; }
        auto group = layer->getGroup(touch->m_targetGroupID);
        for (auto const& m : m_moving) if (group && group->containsObject(m.object)) {
            world.objects[m.index].held = touch->m_touchToggleMode == TouchTriggerType::ToggleOn ? 1 : -1;
            world.objects[m.index].heldFrom = (float)touch->m_positionX;
        }
    }
    // What keeps an eye on the player is somewhere else in every play. The rest of it is dealt with in Physics.
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        auto effect = typeinfo_cast<EffectGameObject*>(obj);
        if (!effect || !(effect->m_lockToCameraY || ((effect->m_targetPlayer1 || effect->m_targetPlayer2) && !Physics::aims(effect)))) continue;
        auto group = layer->getGroup(effect->m_targetGroupID);
        if (group && std::any_of(m_moving.begin(), m_moving.end(), [&](Moving const& m) { return group->containsObject(m.object); })) { found.insert("every way past objects that follow the player"); break; }
    }
    if (songTriggers) found.insert("song triggers (sync)");
    notes.assign(found.begin(), found.end());
}

void Session::recordMoving() {
    for (auto& m : m_moving) {
        auto obj = m.object;
        const bool on = isOn(obj);
        const float turn = obj->getObjectRotation();
        if (m.seen && m.on == on && m.x == obj->m_positionX && m.y == obj->m_positionY && m.turn == turn) continue;
        m.seen = true; m.on = on; m.x = obj->m_positionX; m.y = obj->m_positionY; m.turn = turn;
        gdp::Pose pose; float w, h;
        readPlace(obj, pose.x, pose.y, w, h, pose.angle, m_job->world.objects[m.index].oriented);
        pose.on = on || m_job->world.objects[m.index].held; // the search looks at the button itself
        m.track.push(m_tick - 1, pose); // where it was when the previous step tested collisions
    }
}

// Lets the game itself rotate the player and reads the result.
void Session::probeTurns(PlayLayer* layer) {
    auto p = layer->m_player1;
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        auto turn = typeinfo_cast<RotateGameplayGameObject*>(obj);
        if (!turn || !m_turns.contains(turn->m_uniqueID)) continue;
        float after[2];
        for (int k = 0; k < 2; ++k) {
            p->m_yVelocity = k * 4.0;
            p->rotateGameplay(turn->m_moveDirection, turn->m_groundDirection, turn->m_editVelocity, turn->m_velocityModX, turn->m_velocityModY, turn->m_overrideVelocity, turn->m_dontSlide);
            after[k] = (float)p->m_yVelocity;
        }
        m_turns[turn->m_uniqueID] = {p->m_isSideways, p->m_isGoingLeft, p->m_isUpsideDown, (after[1] - after[0]) / 4, after[0]};
    }
    m_probed = true;
}

void Session::restart(PlayLayer* layer) {
    m_waiting = true;
    queueInMainThread([] {
        auto& s = Session::get();
        auto layer = PlayLayer::get();
        if (layer && s.phase == Phase::Scanning) layer->resetLevel();
    });
}

void Session::findTouches() {
    m_runs.clear();
    for (size_t i = 0; i < m_sources.size(); ++i) {
        auto& source = m_sources[i];
        gdp::Object const& o = m_job->world.objects[source.index];
        gdp::Track const* track = nullptr;
        for (auto const& m : m_moving) if (m.index == source.index) track = &m.track;
        source.tick = -1;
        for (int t = 1; t < (int)m_flight.size() && source.tick < 0; ++t) {
            auto const& p = m_flight[t];
            const gdp::Pose at = track && !track->keys.empty() ? track->at(t) : gdp::Pose{o.x, o.y, 0, 1};
            const float gap = p.sideways ? std::fabs(at.y - p.x) - o.h / 2 : std::fabs(at.x - p.x) - o.w / 2;
            if (gap <= p.half()) source.tick = t;
        }
        if (source.tick >= 0) m_runs.push_back((int)i);
    }
    std::sort(m_runs.begin(), m_runs.end(), [&](int a, int b) { return m_sources[a].tick < m_sources[b].tick; });
    const size_t most = Mod::get()->getSettingValue<int64_t>("max-triggers");
    if (m_runs.size() > most) { notes.push_back(fmt::format("{} of {} triggers", m_runs.size() - most, m_runs.size())); m_runs.resize(most); }
}

void Session::fireSource(PlayLayer* layer, Source const& source) {
    if (auto ring = typeinfo_cast<RingObject*>(source.object); ring && ring->m_objectType == GameObjectType::CustomRing) {
#if GEODE_COMP_GD_VERSION >= 22090
        const std::vector<int> noKeys;
#else
        const gd::vector<int> noKeys;
#endif
        if (ring->m_isSpawnOnly) layer->spawnGroup(ring->m_targetGroupID, false, 0, noKeys, ring->m_uniqueID, ring->m_controlID);
        else layer->toggleGroupTriggered(ring->m_targetGroupID, ring->m_activateGroup, noKeys, ring->m_uniqueID, ring->m_controlID);
    } else if (auto effect = typeinfo_cast<EffectGameObject*>(source.object); effect && effect->m_objectID == kTouchTrigger) {
        // It waits for a click; what the click does to the group is what counts.
        auto group = layer->getGroup(effect->m_targetGroupID);
        auto first = group && group->count() ? typeinfo_cast<GameObject*>(group->objectAtIndex(0)) : nullptr;
        const bool on = effect->m_touchToggleMode == TouchTriggerType::Normal ? first && first->m_isGroupDisabled : effect->m_touchToggleMode == TouchTriggerType::ToggleOn;
        layer->toggleGroup(effect->m_targetGroupID, on);
    } else if (effect) {
        effect->triggerObject(layer, layer->m_player1->m_uniqueID, nullptr);
    }
}

// Stores how this run differed from the plain scan as the effect of its trigger.
void Session::compareRun() {
    auto& world = m_job->world;
    auto& source = m_sources[m_runs[m_run]];
    const int id = (int)world.changes.size();
    int settled = 0; bool any = false;
    for (auto& m : m_moving) {
        auto const& base = world.tracks[m.index];
        if (base.keys.empty() || m.track.keys.empty()) continue;
        gdp::Effect effect{id, {}};
        for (int t = source.tick; t < m_length; ++t) {
            const gdp::Pose a = base.at(t), b = m.track.at(t);
            auto clean = [](float d) { return std::fabs(d) < 0.005f ? 0.f : d; };
            gdp::Pose d{clean(b.x - a.x), clean(b.y - a.y), clean(b.angle - a.angle), (int8_t)(a.on == b.on ? 0 : b.on ? 1 : -1)};
            effect.track.push(t - source.tick, d);
        }
        if (effect.track.keys.size() < 2 && effect.track.keys[0].second == gdp::Pose{0, 0, 0, 0}) continue;
        any = true;
        settled = std::max(settled, effect.track.keys.back().first);
        world.effects[m.index].push_back(std::move(effect));
    }
    if (!any) return; // changes nothing that can be touched
    world.changes.push_back({settled});
    world.objects[source.index].change = id;
    if (source.object->m_objectID == kTouchTrigger) { // touching it only gets it ready for the next click
        world.changes.push_back({0, id});
        world.objects[source.index].change = id + 1;
    }
}

void Session::endRun(PlayLayer* layer) {
    auto& world = m_job->world;
    if (m_run < 0) {
        m_length = m_tick;
        world.tracks.assign(world.objects.size(), {});
        world.effects.assign(world.objects.size(), {});
        m_job->screen = m_watch.finish();
        findTouches();
        for (auto& m : m_moving) world.tracks[m.index] = m.track;
    } else if (m_run < (int)m_runs.size()) compareRun();
    for (auto& m : m_moving) { m.track = {}; m.seen = false; }
    // One more flight than there are triggers, with the button going up and down, to compare the physics with.
    Recording::active = nullptr;
    if (++m_run <= (int)m_runs.size()) { restart(layer); return; }
    press(layer, false);
    m_job->plain->finish(); m_job->other->finish();
    if (m_job->plain->problem.empty()) m_job->plain->settle(m_job->plain);
    // Triggers without an effect must not tell types of play apart.
    for (auto const& source : m_sources)
        if (world.objects[source.index].change < 0) world.objects[source.index].kind = Kind::Decoration;
    startSearch();
}

bool Session::holdsBack(GameObject* trigger) const {
    if (phase != Phase::Scanning) return false;
    return std::any_of(m_sources.begin(), m_sources.end(), [&](Source const& s) { return s.object == trigger; });
}

void Session::beforeStep(PlayLayer* layer) {
    if (!controlsGame() || m_waiting) return;
    if (phase == Phase::Searching) {
        if (!m_flying) return;
        if (m_tick >= m_flying->until) { // the rest of the frame does not matter any more
            Recording::active = nullptr;
            m_flying.reset();
            if (m_job->game) m_job->game->flown(std::chrono::duration<double>(std::chrono::steady_clock::now() - m_flyingSince).count());
            return;
        }
        if (m_flying->enter(layer, m_tick)) { auto const& held = layer->m_player1->m_holdingButtons; auto it = held.find(1); m_down = it != held.end() && it->second; }
        const bool now = m_flying->button(m_tick);
        m_change = now != m_down; m_down = now;
        m_flying->step(layer, m_tick, now);
        return;
    }
    layer->m_tryPlaceCheckpoint = false;
    if (phase == Phase::Scanning) {
        if (m_tick == 0) {
            press(layer, false);
            if (m_run < 0) {
                captureStart(layer);
                collectObjects(layer);
                if (!m_turns.empty() && !m_probed) { probeTurns(layer); restart(layer); return; }
                m_watch.begin(layer);
                std::vector<std::pair<GameObject*, int>> things;
                for (auto const& m : m_moving) things.push_back({m.object, m.index});
                m_job->plain->begin(layer, things);
                Recording::active = m_job->plain.get();
                m_percent.clear(); m_flight.clear(); m_extra = 0;
                auto& section = m_job->section;
                section.endTurns = 0; m_passed = 0;
                m_wasLeft = section.start.p1.left; m_wasSideways = section.start.p1.sideways;
            }
            else if (m_run >= (int)m_runs.size()) {
                m_chance = 12345; m_until = 20; m_trialDown = false;
                m_job->other = std::make_shared<Recording>();
                m_job->other->like(*m_job->plain); m_job->other->keep = true;
                Recording::active = m_job->other.get();
            }
        } else if (m_run < (int)m_runs.size()) recordMoving();
        if (m_run >= (int)m_runs.size()) {
            if (m_tick >= m_length) { endRun(layer); return; }
            if (m_tick >= m_until) {
                m_chance = m_chance * 1664525u + 1013904223u;
                m_trialDown = !m_trialDown; m_until = m_tick + 3 + (int)((m_chance >> 16) % 45);
                m_change = true;
            }
            Recording::active->step(layer, m_tick, m_trialDown);
            return;
        }
        if (Recording::active) Recording::active->step(layer, m_tick, false);
        if (m_run >= 0) {
            if (m_tick == m_sources[m_runs[m_run]].tick) fireSource(layer, m_sources[m_runs[m_run]]);
            if (m_tick >= m_length) endRun(layer);
            return;
        }
        m_watch.step(layer);
        const float percent = percentNow(layer);
        m_percent.push_back(percent);
        m_flight.push_back(readPlayer(layer, layer->m_player1, false));
        auto const& p = m_flight.back();
        auto& section = m_job->section;
        if (!m_extra) {
            section.endTurns += p.left != m_wasLeft || p.sideways != m_wasSideways;
            m_wasLeft = p.left; m_wasSideways = p.sideways;
            const bool over = !p.sideways && !p.left && p.x >= layer->m_levelLength;
            bool there = over || percent >= std::min(m_endPercent, 99.9f);
            if (m_endAt) {
                const size_t n = m_flight.size();
                there = n > 1 && gdp::crosses(placeOf(m_flight[n - 2]), placeOf(p), {m_endAt->x, m_endAt->y}) && ++m_passed == m_endPasses;
                if (there) m_endPercent = percent;
                else if (over || percent >= 100) { m_failed = "The player did not come past the end. Place it again."; finish(layer); return; }
            }
            if (there) {
                section.endX = p.x; section.endSideways = p.sideways; section.endLeft = p.left;
                m_extra = 1;
            }
        }
        // Record a little past the end, so that plays that die right after it can be sorted out.
        if (m_extra && ++m_extra > gdp::kTps / 4) endRun(layer);
        else if (m_tick > gdp::kTps * 180) { m_failed = "The end was not reached within three minutes."; finish(layer); }
        return;
    }
    if (phase == Phase::Proving) {
        if (m_prover->next() < 0) { proved(layer); return; }
        if (m_prover->through(m_tick)) {
            const int play = m_prover->next();
            m_prover->passed();
            auto const& r = m_prover->result(play);
            if (r.drift > 1 || m_flights.empty()) keepFlight(fmt::format("play {} passed at flight {}, {:.2f} units off the search", play + 1, r.flights, r.drift));
            flightOver();
            return;
        }
        gdp::State seen;
        seen.dual = layer->m_gameState.m_isDualMode;
        seen.p1 = readPlayer(layer, layer->m_player1, seen.dual);
        if (seen.dual) seen.p2 = readPlayer(layer, layer->m_player2, true);
        const bool was = m_down;
        m_down = m_prover->button(m_tick, seen, locks(layer));
        if (m_tick == 0) m_flown.clear();
        m_flown.push_back({m_tick > 0 && was, seen.p1, seen.dual, seen.p2});
        m_change = m_tick == 0 || was != m_down;
        return;
    }
    if (!current()) { finish(layer); return; }
    auto& g = *current();
    const auto& path = g.play.path;
    if (m_tick < (int)path.size()) {
        if (phase == Phase::Playing) m_flown.push_back({path[m_tick].button, readPlayer(layer, layer->m_player1, layer->m_gameState.m_isDualMode), layer->m_gameState.m_isDualMode, readPlayer(layer, layer->m_player2, true)});
        auto const& at = layer->m_player1->m_position;
        g.drift = std::max({g.drift, std::fabs(at.y - path[m_tick].y), std::fabs(at.x - path[m_tick].x)});
    }
    if (m_tick >= g.play.steps) {
        g.check = RatedGroup::Check::Passed;
        if (phase == Phase::Checking && selected + 1 < (int)groups.size()) {
            nextCheck();
            return;
        }
        if (phase == Phase::Checking) selected = 0;
        else if (attempt) saveReport();
        finish(layer);
    }
}

void Session::afterCommands(PlayLayer* layer) {
    if (!controlsGame() && !m_waiting) record(layer);
    if (!controlsGame() || m_waiting) return;
    const bool freed = m_locked && !(locks(layer) & 1); // the game has not heard of a button that is down
    m_locked = locks(layer) & 1;
    if (phase == Phase::Scanning && m_run < 0 && m_job) {
        auto& all = m_job->world.locks;
        all.resize(m_tick + 1); all[m_tick] = locks(layer);
    }
    if (phase == Phase::Searching) {
        if (!m_flying) return;
        if (m_change) press(layer, m_down);
        ++m_tick;
        return;
    }
    if (phase == Phase::Scanning && m_run >= 0 && m_run >= (int)m_runs.size() && m_change) { m_change = false; press(layer, m_trialDown); }
    if (phase == Phase::Proving) { if (m_change || (freed && m_down)) press(layer, m_down); }
    else if (phase != Phase::Scanning && current()) {
        auto const& path = current()->play.path;
        if (m_tick + 1 < (int)path.size()) {
            const bool now = path[m_tick + 1].button;
            if (m_tick == 0 || now != path[m_tick].button || (freed && now)) press(layer, now);
        }
    }
    ++m_tick;
}

uint8_t Session::locks(PlayLayer* layer) {
    return (layer->m_player1->m_controlsDisabled ? 1 : 0) | (layer->m_player2->m_controlsDisabled ? 2 : 0);
}

void Session::flightOver() {
    // Working out other inputs has already happened; a new flight always starts at the beginning of the part.
    again(Phase::Proving);
}

// The first flights that went wrong are the ones that show why.
void Session::keepFlight(std::string note) {
    if (m_flights.size() < 12) m_flights.push_back({std::move(note), m_flown});
    else m_flights.push_back({std::move(note), {}});
}

void Session::prove(PlayLayer* layer) {
    if (phase != Phase::Proving) return;
    m_down = m_change = false;
    begin(layer, Phase::Proving);
}

bool Session::playerDied(PlayLayer* layer, GameObject* killer) {
    if (m_waiting) return true;
    if (!controlsGame()) { if (!m_lost) gdp::lose(m_trip); m_lost = true; return false; }
    if (phase == Phase::Searching) return true;
    if (phase == Phase::Scanning) return true; // the scan flies through everything
    if (phase == Phase::Proving) {
        const int play = m_prover->next();
        gdp::State seen;
        seen.dual = layer->m_gameState.m_isDualMode;
        seen.p1 = readPlayer(layer, layer->m_player1, seen.dual);
        if (seen.dual) seen.p2 = readPlayer(layer, layer->m_player2, true);
        gdp::Object shape;
        const bool known = killer && readShape(killer, shape);
        m_prover->died(seen, known ? &shape : nullptr);
        auto const& r = m_prover->result(play);
        std::string note = fmt::format("play {} died at flight {}, step {}, {:.3f}%, player at {:.2f} {:.2f}, {:.2f} units off the search", play + 1, r.flights, r.diedAt,
            percentNow(layer), layer->m_player1->m_position.x, layer->m_player1->m_position.y, r.drift);
        if (killer) note += fmt::format(", killed by id {} uid {} type {} at {:.2f} {:.2f}", (int)killer->m_objectID, (int)killer->m_uniqueID, (int)killer->m_objectType, (double)killer->m_positionX, (double)killer->m_positionY);
        if (known) note += fmt::format(", box {:.2f} {:.2f} {:.2f} {:.2f} radius {:.2f}", shape.x, shape.y, shape.w, shape.h, shape.radius);
        keepFlight(std::move(note));
        flightOver();
        return true;
    }
    if (!current()) { finish(layer); return true; }
    auto& g = *current();
    g.check = RatedGroup::Check::Died;
    g.checkPercent = percentNow(layer);
    if (phase == Phase::Checking && selected + 1 < (int)groups.size()) {
        nextCheck();
    } else {
        if (phase == Phase::Checking) selected = 0;
        else if (attempt || g.drift > 1) saveReport(); // how the game and the simulation came apart
        finish(layer);
    }
    return true;
}

std::filesystem::path Session::reports() { return std::filesystem::path(Mod::get()->getSaveDir().string()) / "reports"; }

std::string Session::saveReport() {
    if (!m_job || !m_job->done) return "";
    gdp::Dump d;
    if (auto layer = PlayLayer::get()) d.level = (int)layer->m_level->m_levelID;
    d.game = GEODE_GD_VERSION_STRING;
    d.from = m_startPercent; d.to = m_endPercent;
    d.world = m_job->world; d.physics = m_job->physics; d.section = m_job->section; d.clickCost = m_job->clickCost;
    d.flown = m_flown; d.flights = m_flights; d.note = message + (m_job->checked.empty() ? "" : " | game physics: " + m_job->checked);
    std::error_code ignored;
    std::filesystem::create_directories(reports(), ignored);
    const auto name = fmt::format("{}_{:.1f}-{:.1f}.txt", d.level, d.from, d.to);
    std::ofstream file(reports() / name);
    gdp::save(file, d);
    return file ? name : "";
}

void Session::startSearch() {
    auto layer = PlayLayer::get();
    auto job = m_job;
    const auto zones = loadZones(layer->m_level);
    m_result.end = m_endAt; m_result.from = m_startPercent; m_result.to = m_endPercent;
    m_usedZones = gdp::writeZones(zones);
    gdp::place(zones, job->world, m_percent, job->section.startTick);
    auto const& p1 = job->section.start.p1;
    m_zones = (int)std::count_if(zones.begin(), zones.end(), [](gdp::Zone const& z) { return z.on; });
    m_startForbidden = std::any_of(zones.begin(), zones.end(), [&](gdp::Zone const& z) {
        return z.on && (z.players & 1) && z.from <= m_startPercent && z.to >= m_startPercent && gdp::touches(z.shape, p1.worldX(), p1.worldY(), p1.half());
    });
    job->world.build();
    job->options.live = std::make_shared<gdp::SearchLive>();
    job->options.maxGroups = (int)Mod::get()->getSettingValue<int64_t>("max-types");
    job->rating.passRate = Mod::get()->getSettingValue<int64_t>("pass-rate") / 100.0;
    job->rating.nerve = -std::log(1 - Mod::get()->getSettingValue<double>("nerves") / 100) / 60;
    job->clickCost = (int)std::ceil((double)gdp::kTps / Mod::get()->getSettingValue<int64_t>("max-cps"));
    job->share = Mod::get()->getSettingValue<bool>("try-plays") ? 0.7f : 1.f;
    phase = Phase::Searching;
    // Not in the middle of a step.
    queueInMainThread([job] {
        auto& s = Session::get();
        auto layer = PlayLayer::get();
        if (s.m_job != job || s.phase != Phase::Searching || !layer) return;
        if (layer->m_isPaused) { // searched again out of the window
            s.phase = Phase::Idle;
            s.begin(layer, Phase::Searching);
        }
        if (s.takeOver()) { s.work(true); return; }
        // Anything else would only be an imitation.
        job->done = true;
        s.m_failed = s.message = kNotExact;
        job->game.reset();
        s.saveReport();
        s.phase = Phase::Idle;
        s.finish(layer);
    });
}

bool Session::takeOver() {
    auto& job = *m_job;
    gdp::Simulator like(job.world);
    like.physics = job.physics;
    if (!job.plain->problem.empty()) { job.checked = job.plain->problem; return false; }
    job.game = std::make_unique<Physics>(PlayLayer::get(), like, job.world, job.plain);
    const bool plain = job.game->check(job.plain), other = job.game->check(job.other);
    job.checked = job.game->summary();
    if (job.game->unsure()) { const std::string note = "every way past objects that move with the player"; if (std::find(notes.begin(), notes.end(), note) == notes.end()) notes.push_back(note); }
    auto start = std::make_shared<Flight>(static_cast<Flight const&>(*job.plain->seen[0]));
    start->level = job.plain;
    job.section.start.shot = start;
    job.options.maxWork = std::numeric_limits<long long>::max();
    return plain && other;
}

void Session::serve(PlayLayer*) {
    if (phase == Phase::Searching && !m_flying && m_job && m_job->game && !m_job->done) m_job->game->serveFor(std::chrono::milliseconds(28)); // some 30 pictures per second are left
}

void Session::frameOver(PlayLayer* layer) {
    if (phase == Phase::Scanning && m_run < 0 && !m_waiting && m_tick > 0 && !m_extra && Recording::active) Recording::active->mark(layer, m_tick, false, m_perStep);
}

// This is called in between two frames, so the level can be restarted here.
void Session::takeOff(PlayLayer* layer) {
    m_flyingSince = std::chrono::steady_clock::now();
    if (auto const& start = m_flying->start) {
        start->load(layer);
        m_tick = start->tick; m_down = start->down;
    } else {
        press(layer, false);
        layer->resetLevel();
        press(layer, false);
        m_tick = 0; m_down = false;
    }
    m_waiting = m_change = false;
    Recording::active = m_flying.get();
}

void Session::startOver() {
    if (m_job->game) m_before = m_job->game->summary();
    joinWorker();
    Mark::off = true;
    m_job->cancel = false; m_job->result = {}; m_job->plain->marks.clear();
    notes.push_back("found without the game's checkpoints, which leave something out in this level");
    if (takeOver()) work(true);
    else { m_job->done = true; m_job->result = {}; m_failed = message = kNotExact; }
}

void Session::searchFrame(PlayLayer* layer, std::function<void()> const& run) {
    using Clock = std::chrono::steady_clock;
    if (m_waiting || !m_job || !m_job->game) return;
    FMODAudioEngine::sharedEngine()->pauseAllMusic(true);
    const auto until = Clock::now() + std::chrono::milliseconds(28); // some 30 pictures per second are left
    while (phase == Phase::Searching && !m_job->done && Clock::now() < until) {
        if (m_flying) {
            const int before = m_tick;
            const auto begin = Clock::now();
            run();
            if (!m_flying) continue;
            if (m_tick > before) m_perStep = m_perStep * .95 + .05 * std::chrono::duration<double>(Clock::now() - begin).count() / (m_tick - before);
            m_flying->mark(layer, m_tick, m_down, m_perStep);
        } else if (m_job->game->faulty()) startOver();
        else if ((m_flying = m_job->game->wanted())) takeOff(layer);
        else m_job->game->serveFor(std::chrono::duration_cast<std::chrono::microseconds>(until - Clock::now()));
    }
    if (phase == Phase::Searching && !m_flying && m_job->done && update() == News::Proving) queueInMainThread([] { if (auto layer = PlayLayer::get()) Session::get().prove(layer); });
}

void Session::rateAll(Job& job, std::vector<int> const& which) {
    gdp::Simulator sim(job.world);
    sim.physics = job.physics;
    sim.clickCost = job.clickCost;
    sim.game = job.game.get();
    std::atomic<size_t> next{0};
    auto rate = [&] {
        for (size_t k; !job.cancel && (k = next++) < which.size();) {
            const int i = which[k];
            auto const& play = job.result.groups[i];
            job.difficulties[i] = gdp::rate(play, job.result, sim.physics, job.rating);
            job.gameplay[i] = gdp::judge(play, job.result, job.difficulties[i], sim, job.section, job.onsets, &job.screen);
        }
    };
    std::vector<std::thread> helpers;
    for (size_t i = 1; i < std::min<size_t>(which.size(), std::clamp(std::thread::hardware_concurrency(), 2u, 16u) - 1); ++i) helpers.emplace_back(rate);
    rate();
    for (auto& t : helpers) t.join();
}

void Session::work(bool search) {
    if (m_thread.joinable()) m_thread.join();
    auto job = m_job;
    job->done = false; job->progress = 0;
    m_thread = std::thread([job, search] {
        std::vector<int> which;
        auto const& plays = job->result.groups;
        if (search) {
            gdp::Simulator sim(job->world);
            sim.physics = job->physics;
            sim.clickCost = job->clickCost;
            sim.game = job->game.get();
            job->result = gdp::findPlays(sim, job->section, job->options, [&](float f) { job->progress = f * 0.96f; }, &job->cancel);
            int steps = 0;
            for (auto const& g : plays) steps = std::max(steps, g.steps);
            job->onsets = steps && !job->cancel ? readOnsets(job->song, job->songStart, (double)steps / gdp::kTps) : std::vector<double>{};
            job->difficulties.assign(plays.size(), {}); job->gameplay.assign(plays.size(), {}); job->rated.assign(plays.size(), 0);
        }
        // Plays that are the same as before keep their ratings.
        for (int i = 0; i < (int)plays.size(); ++i) if (!job->rated[i]) which.push_back(i);
        rateAll(*job, which);
        job->rated.assign(plays.size(), 1);
        job->progress = 1.f;
        job->done = true;
    });
}

void Session::proved(PlayLayer* layer) {
    auto& job = *m_job;
    std::vector<gdp::Group> plays; std::vector<gdp::Difficulty> difficulties; std::vector<gdp::Gameplay> gameplay;
    std::vector<char> passed, rated;
    const int unfinished = m_prover->next(); // stopped in the middle
    int lost = 0, farthest = -1;
    for (int i = 0; i < (int)job.result.groups.size(); ++i) {
        auto const& r = m_prover->result(i);
        const bool given = !r.passed && r.diedAt > 0 && i != unfinished;
        if (given) { ++lost; if (farthest < 0 || r.diedAt > m_prover->result(farthest).diedAt) farthest = i; continue; }
        plays.push_back(r.passed ? m_prover->play(i) : job.result.groups[i]);
        difficulties.push_back(r.changed ? gdp::Difficulty{} : std::move(job.difficulties[i]));
        gameplay.push_back(r.changed ? gdp::Gameplay{} : std::move(job.gameplay[i]));
        passed.push_back(r.passed); rated.push_back(!r.changed);
    }
    job.lost += lost;
    if (plays.empty() && farthest >= 0) {
        job.result.attempt = job.result.groups[farthest];
        job.result.furthestTick = m_prover->result(farthest).diedAt;
    }
    if (passed.empty()) passed.push_back(0); // tells that this has been done
    job.passed = std::move(passed);
    job.rated = std::move(rated);
    job.result.groups = std::move(plays); job.difficulties = std::move(difficulties); job.gameplay = std::move(gameplay);
    m_prover.reset();
    phase = Phase::Searching;
    work(false);
}

Session::News Session::update() {
    if (phase != Phase::Searching || !m_job || !m_job->done) return News::None;
    if (m_thread.joinable()) m_thread.join();
    if (!m_failed.empty()) {
        m_job->game.reset();
        saveReport();
        phase = Phase::Idle;
        if (auto layer = PlayLayer::get()) { bringBack(layer, std::exchange(m_failed, {})); finish(layer); }
        return News::Finished;
    }
    auto& r = m_job->result;
    if (m_job->passed.empty() && !r.groups.empty() && Mod::get()->getSettingValue<bool>("try-plays")) {
        complete = r.complete; coarse = r.coarse; seconds = r.seconds;
        gdp::Prover::Options options;
        options.asTheyAre = true; // they come from the game
        m_prover = std::make_unique<gdp::Prover>(m_job->world, m_job->physics, m_job->section, m_job->clickCost, r.groups, options);
        phase = Phase::Proving;
        return News::Proving;
    }
    phase = Phase::Idle;
    bool exact = false, cut = false;
    if (m_job->game) {
        m_job->checked = m_job->game->summary();
        exact = m_job->game->exact(); cut = m_job->game->cut();
        if (!exact) notes.push_back("a few steps exactly as in the game, see the report");
        if (cut) notes.push_back("some ways past triggers, there are too many");
        m_job->game.reset();
    }
    complete = r.complete && !cut; coarse = r.coarse; seconds = r.seconds;
    auto const& passed = m_job->passed;
    int waiting = 0;
    for (size_t i = 0; i < r.groups.size() && i < m_job->gameplay.size(); ++i) {
        groups.push_back({std::move(r.groups[i]), std::move(m_job->difficulties[i]), std::move(m_job->gameplay[i])});
        if (i < passed.size() && passed[i]) groups.back().check = RatedGroup::Check::Passed;
        else ++waiting;
    }
    std::stable_sort(groups.begin(), groups.end(), [](RatedGroup const& a, RatedGroup const& b) { return a.difficulty.rating < b.difficulty.rating; });
    groupsChanged();
    if (groups.empty()) {
        // Where it ends, and what stands there.
        message = m_startForbidden ? "The start touches a no-go area." : fmt::format("No way through{}: every play ends by {:.1f}%", m_zones ? " outside the no-go areas" : "", percentAt(r.furthestTick));
        const int cps = m_job->clickCost > 0 ? gdp::kTps / m_job->clickCost : 0;
        if (m_startForbidden) {}
        else if (m_job->lost) message = fmt::format("None of the {} plays found gets through in the game", m_job->lost);
        else if (r.tooFast) message = fmt::format("Only possible faster than {} CPS", cps);
        else for (auto const& o : m_job->world.objects) if (o.uid == r.blocker) { message += fmt::format(" at an object at X {:.0f}, Y {:.0f}", o.x, o.y - gdp::kGroundY); break; }
        if (!r.attempt.path.empty()) attempt = RatedGroup{std::move(r.attempt), {}, {}};
    } else {
        message = fmt::format("{}{} types in {:.1f} s", groups.size(), complete ? "" : "+", seconds);
        if (exact) message += ", with the game's own physics";
        if (!passed.empty()) {
            if (waiting) message += fmt::format(", {} not tried in the game", waiting);
            if (m_job->lost) message += fmt::format(". {} more died in the game", m_job->lost);
        }
    }
    if (groups.empty() || !m_flights.empty() || !m_job->checked.empty()) saveReport();
    m_had.reset(); m_unsaved = true;
    if (auto layer = PlayLayer::get()) { drawPaths(layer); logMarks(layer); finish(layer); }
    return News::Finished;
}

static std::vector<gdp::RatedPlay> playsOf(std::vector<RatedGroup> const& groups) {
    std::vector<gdp::RatedPlay> plays;
    for (auto const& g : groups) plays.push_back({&g.play, &g.difficulty, &g.gameplay});
    return plays;
}

void Session::groupsChanged() {
    rateOverall();
}

void Session::count(int group, bool counted) {
    for (int i = 0; i < (int)groups.size(); ++i) if (group < 0 || i == group) groups[i].counted = counted;
    m_unsaved = true;
    rateOverall();
}

void Session::rateOverall() {
    const auto plays = playsOf(groups);
    const auto options = m_job ? m_job->rating : gdp::DifficultyOptions{};
    std::vector<char> counts;
    for (auto const& g : groups) counts.push_back(g.counted);
    ways = gdp::compare(plays, counts);
    overall = gdp::combine(plays, ways, options);
    for (size_t i = 0; i < std::size(gdp::kPeople); ++i)
        overallPass[i] = overall.known ? gdp::passChance(plays, ways, gdp::kPeople[i].c, options) : 0;
}

void Session::logMarks(PlayLayer* layer) {
    if (!overall.known) return;
    const auto path = std::filesystem::path(Mod::get()->getSaveDir().string()) / "gameplay.csv";
    std::string header = "level,from,to,types,ways,difficulty,engaged", known;
    for (int e = 0; e < (int)gdp::Element::Count; ++e) header += std::string(",") + gdp::elementName((gdp::Element)e);
    std::getline(std::ifstream(path), known);
    if (!known.empty() && known != header) { // written by a version with other marks
        std::error_code ignored;
        std::filesystem::rename(path, std::filesystem::path(path).replace_filename("gameplay-old.csv"), ignored);
        known.clear();
    }
    std::ofstream file(path, std::ios::app);
    if (known.empty()) file << header << '\n';
    file << (int)layer->m_level->m_levelID << ',' << m_startPercent << ',' << m_endPercent << ',' << groups.size() << ',' << overall.ways << ',' << overall.rating << ',' << overall.gameplay.engaged;
    for (auto const& m : overall.gameplay.marks) { file << ','; if (m.known) file << m.value; }
    file << '\n';
}

void Session::togglePaths(PlayLayer* layer) { showPaths = !showPaths; drawPaths(layer); }

void Session::drawPaths(PlayLayer* layer) {
    auto old = typeinfo_cast<CCDrawNode*>(layer->m_objectLayer->getChildByID("paths"_spr));
    if (old) old->removeFromParent();
    if (!showPaths || !current()) return;
    auto node = CCDrawNode::create();
    node->setID("paths"_spr);
    node->m_bUseArea = false;
    layer->m_objectLayer->addChild(node, 10000);
    auto line = [&](RatedGroup const& g, ccColor4F color, float width, bool inputs) {
        auto const& p = g.play.path;
        for (size_t i = 4; (int)i <= g.play.steps && i < p.size(); i += 4) {
            ccColor4F c = color;
            if (!p[i].button) c.a *= 0.55f; // held parts are brighter
            node->drawSegment({p[i - 4].x, p[i - 4].y}, {p[i].x, p[i].y}, width, c);
            if (p[i].dual && p[i - 4].dual) node->drawSegment({p[i - 4].x2, p[i - 4].y2}, {p[i].x2, p[i].y2}, width, c);
        }
        if (inputs) for (auto const& in : g.play.inputs) {
            if (in.free || in.tick >= g.play.steps) continue;
            node->drawDot({p[in.tick].x, p[in.tick].y}, in.press ? 3.f : 2.f, in.press ? ccColor4F{1, 1, 1, 1} : ccColor4F{0, 0, 0, .8f});
        }
    };
    auto solid = [](int i, float alpha) { auto c = Panel::colorOf(i); return ccColor4F{c.r / 255.f, c.g / 255.f, c.b / 255.f, alpha}; };
    if (showOverall) { // every type that counts, the brighter the more players take it
        int drawn = 0;
        for (int i = 0; i < (int)groups.size() && drawn < 12; ++i)
            if (groups[i].counted) { line(groups[i], solid(i, .3f + .7f * (float)overall.shares[i]), .9f, false); ++drawn; }
        return;
    }
    for (int i = 0; i < (int)groups.size() && i < 12; ++i)
        if (i != selected) line(groups[i], {1, 1, 1, .25f}, 0.5f, false);
    line(*current(), solid(selected, 1), 1.2f, true);
}

// ---- for the area editor ----------------------------------------------------------------------------

bool Session::readObject(GameObject* obj, gdp::Object& o) const { return readShape(obj, o); }

// Where the player has been, to know which moment a place stands for.
void Session::record(PlayLayer* layer) {
    if (++m_steps % 4 || layer->m_player1->m_isDead) return;
    const double now = timeNow(layer);
    if (!m_trip.empty() && m_trip.back().time >= now) { // back at the beginning or at a checkpoint
        if (m_farthest.empty() || m_trip.back().time > m_farthest.back().time) m_farthest = m_trip;
        while (!m_trip.empty() && m_trip.back().time >= now) m_trip.pop_back();
    }
    if (!m_trip.empty() && now - m_trip.back().time > .25) { // started somewhere else
        if (m_farthest.empty() || m_trip.back().time > m_farthest.back().time) m_farthest = m_trip;
        m_trip.clear();
    }
    auto place = placeOf(readPlayer(layer, layer->m_player1, false));
    place.time = now; place.percent = percentNow(layer);
    place.dual = layer->m_gameState.m_isDualMode; place.flown = true; place.lost = m_lost;
    m_trip.push_back(place);
}

gdp::Route Session::route(PlayLayer* layer) const {
    const bool current = m_farthest.empty() || (!m_trip.empty() && m_trip.back().time >= m_farthest.back().time);
    gdp::Route route = current ? m_trip : m_farthest, head;
    if (route.empty() || route.front().time > .25) { // what comes before a start in the middle
        head = current ? m_farthest : m_trip;
        if (!head.empty() && head.front().time > .25) head.clear();
    }
    if (route.empty() || (route.front().time > .25 && head.empty())) {
        auto settings = layer->m_levelSettings;
        gdp::Place first;
        first.x = 0; first.y = gdp::kGroundY + 15;
        first.mode = (gdp::Mode)std::clamp(settings->m_startMode, 0, 7);
        for (int i = 0; i < 5; ++i) if (kSpeeds[i] == settings->m_startSpeed) first.speed = (uint8_t)i;
        first.mini = settings->m_startMini; first.dual = settings->m_startDual; first.flipped = settings->m_isFlipped;
        first.left = settings->m_reverseGameplay; first.sideways = settings->m_rotateGameplay;
        head.push_back(first);
    }
    std::vector<gdp::Sign> signs;
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        if (!obj || obj->m_isNoTouch) continue;
        auto effect = typeinfo_cast<EffectGameObject*>(obj); // everything of interest is one
        gdp::Sign sign;
        if (obj->m_objectType == GameObjectType::InverseMirrorPortal || obj->m_objectType == GameObjectType::NormalMirrorPortal) {
            readPlace(obj, sign.what.x, sign.what.y, sign.what.w, sign.what.h, sign.what.angle, false);
            sign.mirror = obj->m_objectType == GameObjectType::InverseMirrorPortal;
            signs.push_back(sign);
            continue;
        }
        if (!effect || !readShape(obj, sign.what) || !readTurn(effect, sign.what)) continue;
        sign.order = effect->m_ordValue;
        if (sign.what.kind == Kind::Teleport) {
            auto portal = typeinfo_cast<TeleportPortalObject*>(obj);
            if (!portal || portal->m_isYellowPortal || !readExit(layer, portal, sign.what)) continue;
        }
        if (auto turn = typeinfo_cast<RotateGameplayGameObject*>(obj)) {
            if (turn->m_changeChannel) sign.channel = turn->m_targetChannelID;
            if (auto known = m_turns.find(obj->m_uniqueID); m_probed && known != m_turns.end()) {
                sign.what.toSideways = known->second.sideways; sign.what.toLeft = known->second.left; sign.what.toFlipped = known->second.flipped;
            } else { // up, down, left, right
                sign.what.toSideways = turn->m_moveDirection == 1 || turn->m_moveDirection == 2;
                sign.what.toLeft = turn->m_moveDirection == 2 || turn->m_moveDirection == 3;
                sign.what.toFlipped = turn->m_groundDirection == 1;
            }
        }
        signs.push_back(sign);
    }
    gdp::Journey journey;
    journey.length = layer->m_levelLength;
    if (layer->m_level->m_timestamp > 0) journey.seconds = layer->m_level->m_timestamp / (double)gdp::kTps;
    if (!head.empty()) {
        gdp::walk(head, signs, journey);
        gdp::lead(route, head);
    }
    gdp::walk(route, signs, journey);
    return route;
}

void Session::setPart(PlayLayer* layer, gdp::Part const& part) {
    if (part.start != m_startAt) setStartAt(layer, part.start);
    if (part.start) m_startPercent = part.from;
    m_endAt = part.end;
    m_endPercent = part.to;
    m_spareStart = part.spare;
}

// The percentage alone does not say at which height and in which state, so the rest is what the player has there.
void Session::setStartPercent(PlayLayer* layer, gdp::Route const& route, float percent) {
    if (phase != Phase::Idle || route.empty()) return;
    gdp::ZoneEdit edit;
    edit.route = route;
    edit.part = part(layer);
    const float x = gdp::exactly(route, percent).x;
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) { // what there is to stand on
        gdp::Object o;
        if (obj && !obj->m_isNoTouch && std::fabs((float)obj->m_positionX - x) < 300 && isOn(obj) && readShape(obj, o)) edit.objects.push_back(o);
    }
    edit.placeAt(percent);
    setPart(layer, edit.part);
}

gdp::Pose Session::whereMet(GameObject* obj, gdp::Pose const& now) const {
    if (!m_job || m_flight.empty()) return now;
    for (auto const& m : m_moving) {
        if (m.object != obj || m.index >= (int)m_job->world.tracks.size()) continue;
        auto const& track = m_job->world.tracks[m.index];
        return track.keys.size() > 1 ? gdp::poseWhenMet(track, m_flight) : now;
    }
    return now;
}

// ---- keeping results --------------------------------------------------------------------------------

gdp::Saved Session::snapshot(PlayLayer* layer) const {
    gdp::Saved s;
    s.info = describeLevel(layer);
    s.info.name = name;
    s.info.time = std::time(nullptr);
    s.info.from = m_result.from; s.info.to = m_result.to;
    s.info.types = (int)groups.size(); s.info.rating = overall.known ? overall.rating : 0;
    s.info.ratings = m_ratings;
    s.began = m_began; s.part = m_result; s.percent = m_percent;
    const auto rating = m_job ? m_job->rating : gdp::DifficultyOptions{};
    s.passRate = rating.passRate; s.nerve = rating.nerve; s.startTime = rating.startTime;
    s.zones = m_usedZones; s.complete = complete; s.coarse = coarse; s.seconds = seconds;
    s.message = message; s.notes = notes; s.groups = groups; s.attempt = attempt;
    return s;
}

void Session::restore(PlayLayer* layer, gdp::Saved&& s) {
    joinWorker();
    m_prover.reset(); m_flights.clear(); m_flown.clear(); m_moving.clear(); m_sources.clear(); m_runs.clear(); m_flight.clear(); m_watch.clear();
    m_job = std::make_shared<Job>(); // only for the options; there is no scan to search again with
    m_job->rating.passRate = s.passRate; m_job->rating.nerve = s.nerve; m_job->rating.startTime = s.startTime;
    m_began = s.began; m_result = s.part; m_percent = std::move(s.percent); m_checkpoint = nullptr; m_usedZones = std::move(s.zones);
    m_ratings = s.info.ratings;
    complete = s.complete; coarse = s.coarse; seconds = s.seconds;
    name = std::move(s.info.name); message = std::move(s.message); notes = std::move(s.notes); groups = std::move(s.groups); attempt = std::move(s.attempt);
    selected = 0; showOverall = true; m_unsaved = false;
    groupsChanged();
    remark = s.info.looks != describeLevel(layer).looks ? "The level may have changed since"
        : m_usedZones != gdp::writeZones(loadZones(layer->m_level)) ? "The no-go areas have changed since"
        : m_ratings != gdp::kRatingVersion ? "Rated by an older version of the mod"
        : m_began == Began::Checkpoint ? "Its checkpoint is gone: plays start from a start position there and may come apart" : "";
    drawPaths(layer);
}

void Session::recall(PlayLayer* layer) {
    if (!layer || m_recalled || phase != Phase::Idle || any()) return;
    m_recalled = true;
    auto last = readLast(layer);
    if (!last) return;
    // Nothing is set up yet, so go on with the same part. The start is only offered: using it at once would
    // turn the attempt that is going on into a test.
    if (!m_startAt && !m_spareStart && !m_endAt && m_endPercent == 100) {
        if (last->part.start != levelStart(layer)) m_spareStart = last->part.start;
        m_endAt = last->part.end; m_endPercent = last->part.to;
    }
    restore(layer, std::move(*last));
}

void Session::keep(PlayLayer* layer) {
    if (!m_unsaved || phase != Phase::Idle || !any()) return;
    m_unsaved = false;
    if (!writeLast(layer, snapshot(layer))) trouble = "The result could not be written to the mod's folder.";
}

void Session::clear(PlayLayer* layer) {
    if (phase != Phase::Idle) return;
    groups.clear(); attempt.reset(); groupsChanged();
    message.clear(); notes.clear(); name.clear(); remark.clear(); m_flown.clear(); m_flights.clear(); m_percent.clear();
    selected = 0; showOverall = true; m_unsaved = false; m_recalled = true;
    clearLast(layer);
    drawPaths(layer);
}

void Session::setAside(PlayLayer* layer) {
    keep(layer);
    m_had.reset(); m_failed.clear();
    if (any()) m_had = Had{snapshot(layer), m_checkpoint};
    m_recalled = true; m_ratings = gdp::kRatingVersion; name.clear(); remark.clear();
}

// An analysis that was stopped or did not work out leaves the result before it in place.
void Session::bringBack(PlayLayer* layer, std::string const& why) {
    if (!m_had) { message = why; return; }
    auto had = std::move(*m_had);
    m_had.reset();
    restore(layer, std::move(had.saved));
    m_checkpoint = had.checkpoint;
    if (m_began == Began::Checkpoint && atStart(layer)) remark.clear();
    trouble = why;
}

bool Session::atStart(PlayLayer* layer) const {
    if (m_startAt) return m_began == Began::StartPos && m_startAt == m_result.start;
    auto last = lastCheckpoint(layer);
    if (m_began == Began::Checkpoint) return last && last == m_checkpoint.data();
    return !last && levelStart(layer) == m_result.start; // both nothing: the beginning of the level
}

// Another part may have been set up since, or the level left. Watching a play sets its own part up again.
void Session::goToStart(PlayLayer* layer) {
    if (atStart(layer)) return;
    auto part = m_result;
    part.spare = m_spareStart;
    if (m_began == Began::Level && lastCheckpoint(layer)) layer->togglePracticeMode(false); // its checkpoints would count
    setPart(layer, part);
    if (m_began == Began::Level && levelStart(layer)) setStartPercent(layer, route(layer), 0); // the level has got a start position since
}

// The areas are the only thing that has changed, so the level does not have to be scanned again.
bool Session::searchAgain() {
    auto layer = PlayLayer::get();
    // The part may have been changed since, and a result out of a file has no scan.
    if (!layer || phase != Phase::Idle || !m_job || !m_job->done || !m_job->plain || m_percent.empty()) return false;
    if (!atStart(layer) || m_endAt != m_result.end || m_endPercent != m_result.to) return false;
    setAside(layer);
    m_prover.reset(); m_flights.clear();
    auto old = m_job;
    m_job = std::make_shared<Job>();
    m_job->world = old->world; m_job->physics = old->physics; m_job->section = old->section; m_job->screen = old->screen;
    m_job->plain = old->plain; m_job->other = old->other;
    m_job->rating = old->rating; m_job->song = old->song; m_job->songStart = old->songStart;
    groups.clear(); groupsChanged(); message.clear(); selected = 0; showOverall = true;
    startSearch();
    return true;
}
