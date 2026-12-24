#include "Session.hpp"
#include "Panel.hpp"
#include <algorithm>
#include <cmath>
#include <set>

using namespace geode::prelude;
using gdp::Kind;

namespace {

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

gdp::Player readPlayer(PlayLayer* layer, PlayerObject* p, bool dual) {
    gdp::Player out;
    out.x = p->m_position.x;
    out.y = p->m_position.y;
    out.vy = p->m_yVelocity;
    out.mode = modeOf(p);
    out.speed = (uint8_t)speedIndex(p->m_playerSpeed);
    out.mini = p->m_vehicleSize != 1.f;
    out.flipped = p->m_isUpsideDown;
    out.grounded = p->m_isOnGround;
    out.rising = p->m_isRising;
    out.robotReleased = true;
    if (dual || (out.mode != gdp::Mode::Cube && out.mode != gdp::Mode::Robot)) {
        out.floor = std::max(gdp::kGroundY, layer->getMinPortalY());
        out.ceil = layer->getMaxPortalY();
    }
    return out;
}

// Whether the simulation knows the object type. Unknown ones that matter are reported.
bool readKind(GameObject* obj, Kind& kind, int& speed, std::set<std::string>& notes) {
    const int type = (int)obj->m_objectType;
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
                default: return false;
            }
            kind = Kind::Speed;
            return true;
        case GameObjectType::CustomRing: notes.insert("trigger orbs"); return false;
        case GameObjectType::TeleportOrb: notes.insert("teleport orbs"); return false;
        case GameObjectType::Special: notes.insert("force blocks or special blocks"); return false;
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

} // namespace

Session& Session::get() { static Session s; return s; }

int Session::stepsPerFrame() const {
    return phase == Phase::Scanning || phase == Phase::Checking ? (int)Mod::get()->getSettingValue<int64_t>("check-speed") : 1;
}

float Session::progress() const { return m_job ? m_job->progress.load() : 0.f; }

float Session::percentAt(int tick) const {
    if (m_percent.empty()) return m_startPercent;
    return m_percent[std::clamp(tick, 0, (int)m_percent.size() - 1)];
}

void Session::joinWorker() {
    if (m_job) m_job->cancel = true;
    if (m_thread.joinable()) m_thread.join();
}

void Session::levelOpened() {
    joinWorker();
    m_job.reset(); m_moving.clear(); m_movingIndex.clear(); m_percent.clear();
    groups.clear(); notes.clear(); message.clear();
    phase = Phase::Idle; m_waiting = false; selected = 0; m_startPercent = 0; m_endPercent = 100; m_tick = 0; complete = coarse = false;
}
void Session::levelClosed() { levelOpened(); }
void Session::levelReset() { m_tick = 0; m_extra = 0; m_waiting = false; }

bool Session::setStart(PlayLayer* layer, std::string& error) {
    if (layer->m_player1->m_isDead) { error = "The player is dead. Resume and try again."; return false; }
    if (layer->m_player1->m_isDashing) { error = "Start before or after the dash."; return false; }
    if (!layer->m_isPracticeMode) layer->togglePracticeMode(true);
    layer->markCheckpoint(); // the game itself restores this state for every scan and replay
    m_startPercent = layer->getCurrentPercent();
    if (m_endPercent <= m_startPercent) m_endPercent = 100;
    return true;
}

void Session::begin(PlayLayer* layer, Phase next) {
    if (!layer->m_isPracticeMode) layer->togglePracticeMode(true);
    m_savedClickBetween = layer->m_clickBetweenSteps;
    layer->m_clickBetweenSteps = false;
    phase = next;
    if (auto pause = CCScene::get()->getChildByType<PauseLayer>(0)) pause->onResume(nullptr);
    layer->resetLevel();
}

void Session::finish(PlayLayer* layer) {
    press(layer, false);
    layer->m_clickBetweenSteps = m_savedClickBetween;
    if (phase != Phase::Searching) phase = Phase::Idle;
    m_waiting = true;
    queueInMainThread([] {
        Session::get().m_waiting = false;
        auto layer = PlayLayer::get();
        if (!layer) return;
        if (!layer->m_isPaused) layer->pauseGame(false);
        Panel::open();
    });
}

// Restarting is not safe in the middle of a physics step, so it waits for the end of the frame.
void Session::nextCheck() {
    ++selected;
    m_waiting = true;
    queueInMainThread([] {
        auto& s = Session::get();
        auto layer = PlayLayer::get();
        if (!layer || s.phase != Phase::Checking) return;
        s.press(layer, false);
        layer->resetLevel();
    });
}

bool Session::analyze(PlayLayer* layer, std::string& error) {
    if (layer->m_isPlatformer) { error = "Platformer levels are not supported."; return false; }
    if (m_endPercent <= m_startPercent + 0.05f) { error = "The end must come after the start."; return false; }
    joinWorker();
    m_job = std::make_shared<Job>();
    groups.clear(); notes.clear(); message.clear(); m_percent.clear(); selected = 0;
    drawPaths(layer);
    begin(layer, Phase::Scanning);
    return true;
}

void Session::play(PlayLayer* layer, int group) {
    if (group < 0 || group >= (int)groups.size()) return;
    selected = group;
    groups[group].check = RatedGroup::Check::None;
    groups[group].drift = 0;
    begin(layer, Phase::Playing);
}

void Session::checkAll(PlayLayer* layer) {
    if (groups.empty()) return;
    for (auto& g : groups) { g.check = RatedGroup::Check::None; g.drift = 0; }
    selected = 0;
    begin(layer, Phase::Checking);
}

void Session::stop() {
    if (phase == Phase::Searching) { joinWorker(); phase = Phase::Idle; message = "Stopped."; return; }
    if (controlsGame()) if (auto layer = PlayLayer::get()) finish(layer);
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
    m_startPercent = layer->getCurrentPercent();
    m_job->rating.startTime = layer->m_gameState.m_levelTime;
}

void Session::collectObjects(PlayLayer* layer) {
    m_moving.clear(); m_movingIndex.clear();
    auto& world = m_job->world;
    std::set<std::string> found;
    const float from = m_job->section.start.p1.x - 200;
    // The end position is only known as a percentage, so take a generous range for now.
    const float to = m_job->section.start.p1.x + (m_endPercent - m_startPercent) / 100.f * layer->m_levelLength * 1.6f + 1500;
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        if (!obj || obj == layer->m_anticheatSpike || obj->m_isNoTouch) continue;
        const bool moves = obj->m_groupCount > 0;
        const float at = (float)obj->m_positionX;
        if (!moves && (at < from || at > to)) continue;
        gdp::Object o;
        if (!readKind(obj, o.kind, o.speed, found)) continue;
        o.uid = obj->m_uniqueID;
        const float spin = obj->getObjectRotation();
        const float quarter = std::fabs(std::remainder(spin, 90.f));
        o.radius = o.kind == Kind::Hazard || o.kind == Kind::AnimatedHazard ? obj->m_objectRadius * std::fabs(obj->getScale()) : 0;
        o.oriented = o.radius <= 0 && quarter > 0.5f && o.kind != Kind::Slope;
        readPlace(obj, o.x, o.y, o.w, o.h, o.angle, o.oriented);
        o.flipped = obj->isFacingDown();
        if (o.kind == Kind::Slope) {
            const float inset = o.w * 0.1f;
            o.slopeUp = obj->slopeYPos(o.x + inset) > obj->slopeYPos(o.x - inset);
            const int d = obj->m_slopeDirection;
            o.slopeCeiling = d == 1 || d == 3 || d == 5 || d == 6;
            o.slopeHazard = obj->m_slopeIsHazard;
        }
        if (o.kind == Kind::DashOrb || o.kind == Kind::GravityDashOrb)
            o.dashAngle = -std::remainder(spin + (obj->isFlipX() ? 180.f : 0.f), 180.f) * kRad;
        if (auto effect = typeinfo_cast<EffectGameObject*>(obj)) {
            o.noBounds = effect->m_cameraIsFreeMode;
            if (effect->m_isReverse) found.insert("direction changes");
        }
        if (auto portal = typeinfo_cast<TeleportPortalObject*>(obj); portal && o.kind == Kind::Teleport) {
            if (portal->m_isYellowPortal) continue; // the exit side does nothing by itself
            if (portal->m_orangePortal) {
                auto exit = portal->m_orangePortal->getRealPosition();
                o.exitX = portal->m_ignoreX ? o.x : exit.x; o.exitY = exit.y; o.hasExit = true;
            }
        }
        world.objects.push_back(o);
        world.moving.push_back(moves);
        if (moves) { m_moving.push_back(obj); m_movingIndex.push_back((int)world.objects.size() - 1); }
    }
    notes.assign(found.begin(), found.end());
}

void Session::recordMoving(PlayLayer* layer) {
    std::vector<gdp::Placement> now;
    const float x = layer->m_player1->m_position.x;
    for (size_t i = 0; i < m_moving.size(); ++i) {
        auto obj = m_moving[i];
        if (!isOn(obj) || std::fabs(obj->m_positionX - x) > 900) continue;
        auto const& o = m_job->world.objects[m_movingIndex[i]];
        gdp::Placement p{m_movingIndex[i], 0, 0, 0};
        float w, h;
        readPlace(obj, p.x, p.y, w, h, p.angle, o.oriented);
        if (std::fabs(p.x - x) < 700) now.push_back(p);
    }
    m_job->world.timeline.push_back(std::move(now));
}

void Session::beforeStep(PlayLayer* layer) {
    if (!controlsGame() || m_waiting) return;
    layer->m_tryPlaceCheckpoint = false;
    if (phase == Phase::Scanning) {
        if (m_tick == 0) {
            press(layer, false);
            captureStart(layer);
            collectObjects(layer);
        } else {
            recordMoving(layer); // where things were when the previous step tested collisions
        }
        const float percent = layer->getCurrentPercent();
        m_percent.push_back(percent);
        if (m_extra == 0 && (percent >= std::min(m_endPercent, 99.9f) || layer->m_player1->m_position.x >= layer->m_levelLength)) {
            m_endX = layer->m_player1->m_position.x;
            m_extra = 1;
        }
        // Record a little past the end, so that plays that die right after it can be sorted out.
        if (m_extra && ++m_extra > gdp::kTps / 4) startSearch();
        return;
    }
    auto& g = groups[selected];
    const auto& path = g.play.path;
    const int last = std::min((int)path.size() - 1, (int)m_percent.size() - 1);
    if (m_tick <= last) g.drift = std::max(g.drift, std::fabs(layer->m_player1->m_position.y - path[m_tick].y));
    if (m_tick >= last || path[m_tick].x >= m_endX) {
        g.check = RatedGroup::Check::Passed;
        if (phase == Phase::Checking && selected + 1 < (int)groups.size()) {
            nextCheck();
            return;
        }
        if (phase == Phase::Checking) selected = 0;
        finish(layer);
    }
}

void Session::afterCommands(PlayLayer* layer) {
    if (!controlsGame() || m_waiting) return;
    if (phase != Phase::Scanning) {
        auto const& path = groups[selected].play.path;
        if (m_tick + 1 < (int)path.size()) {
            const bool now = path[m_tick + 1].button;
            if (m_tick == 0 || now != path[m_tick].button) press(layer, now);
        }
    }
    ++m_tick;
}

bool Session::playerDied(PlayLayer* layer) {
    if (m_waiting) return true;
    if (!controlsGame()) return false;
    if (phase == Phase::Scanning) return true; // the scan flies through everything
    auto& g = groups[selected];
    g.check = RatedGroup::Check::Died;
    g.checkPercent = layer->getCurrentPercent();
    if (phase == Phase::Checking && selected + 1 < (int)groups.size()) {
        nextCheck();
    } else {
        if (phase == Phase::Checking) selected = 0;
        finish(layer);
    }
    return true;
}

void Session::startSearch() {
    auto layer = PlayLayer::get();
    auto job = m_job;
    job->section.endX = m_endX;
    job->world.build();
    job->options.maxGroups = (int)Mod::get()->getSettingValue<int64_t>("max-types");
    job->rating.passRate = Mod::get()->getSettingValue<int64_t>("pass-rate") / 100.0;
    job->rating.nerve = -std::log(1 - Mod::get()->getSettingValue<double>("nerves") / 100) / 60;
    job->minPressGap = (int)std::ceil((double)gdp::kTps / Mod::get()->getSettingValue<int64_t>("max-cps"));
    phase = Phase::Searching;
    m_thread = std::thread([job] {
        gdp::Simulator sim(job->world);
        sim.physics = job->physics;
        sim.minPressGap = job->minPressGap;
        job->result = gdp::findPlays(sim, job->section, job->options, [&](float f) { job->progress = f * 0.95f; }, &job->cancel);
        for (auto const& g : job->result.groups) {
            if (job->cancel) break;
            job->difficulties.push_back(gdp::rate(g, job->result, sim.physics, job->section.endX, job->rating));
        }
        job->progress = 1.f;
        job->done = true;
    });
    finish(layer);
}

bool Session::update() {
    if (phase != Phase::Searching || !m_job || !m_job->done) return false;
    if (m_thread.joinable()) m_thread.join();
    phase = Phase::Idle;
    auto& r = m_job->result;
    complete = r.complete; coarse = r.coarse; seconds = r.seconds;
    for (size_t i = 0; i < r.groups.size() && i < m_job->difficulties.size(); ++i)
        groups.push_back({std::move(r.groups[i]), std::move(m_job->difficulties[i])});
    std::stable_sort(groups.begin(), groups.end(), [](RatedGroup const& a, RatedGroup const& b) { return a.difficulty.rating < b.difficulty.rating; });
    if (groups.empty()) {
        int tick = 0; // furthest point as a percentage: walk the scan at the same distance
        const float span = m_endX - m_job->section.start.p1.x;
        if (span > 0) tick = (int)((r.furthestX - m_job->section.start.p1.x) / span * m_percent.size());
        message = fmt::format("No way through. Furthest point: {:.1f}%", percentAt(tick));
    } else {
        message = fmt::format("{}{} types in {:.1f} s", groups.size(), complete ? "" : "+", seconds);
    }
    if (auto layer = PlayLayer::get()) drawPaths(layer);
    return true;
}

void Session::togglePaths(PlayLayer* layer) { showPaths = !showPaths; drawPaths(layer); }

void Session::drawPaths(PlayLayer* layer) {
    auto old = typeinfo_cast<CCDrawNode*>(layer->m_objectLayer->getChildByID("paths"_spr));
    if (old) old->removeFromParent();
    if (!showPaths || groups.empty()) return;
    auto node = CCDrawNode::create();
    node->setID("paths"_spr);
    node->m_bUseArea = false;
    layer->m_objectLayer->addChild(node, 10000);
    auto line = [&](RatedGroup const& g, ccColor4F color, float width, bool inputs) {
        auto const& p = g.play.path;
        for (size_t i = 4; i < p.size() && p[i - 4].x < m_endX; i += 4) {
            ccColor4F c = color;
            if (!p[i].button) c.a *= 0.55f; // held parts are brighter
            node->drawSegment({p[i - 4].x, p[i - 4].y}, {p[i].x, p[i].y}, width, c);
            if (p[i].dual && p[i - 4].dual) node->drawSegment({p[i - 4].x, p[i - 4].y2}, {p[i].x, p[i].y2}, width, c);
        }
        if (inputs) for (auto const& in : g.play.inputs) {
            if (in.free || in.tick >= (int)p.size() || p[in.tick].x >= m_endX) continue;
            node->drawDot({p[in.tick].x, p[in.tick].y}, in.press ? 3.f : 2.f, in.press ? ccColor4F{1, 1, 1, 1} : ccColor4F{0, 0, 0, .8f});
        }
    };
    for (int i = 0; i < (int)groups.size() && i < 12; ++i)
        if (i != selected) line(groups[i], {1, 1, 1, .25f}, 0.5f, false);
    auto c = Panel::colorOf(selected);
    line(groups[selected], {c.r / 255.f, c.g / 255.f, c.b / 255.f, 1}, 1.2f, true);
}
