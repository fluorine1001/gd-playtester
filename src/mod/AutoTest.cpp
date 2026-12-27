// Runs analyses without anybody at the screen, to try the mod on real levels. Off unless the environment variable
// GDP_AUTOTEST names a text file with one analysis per line:
//
//     level-id  from-percent  to-percent  [profile]  [seconds | every [states] | regions [check]]
//
// The level is downloaded by the game as usual. With a number of seconds the analysis is stopped after them, as with the button; else it takes as long as it takes.
// With "regions" only the regions that get through are worked out, see gdp::regions; "check" asks
// the game about every range that has been looked up, too. With "every" all plays are counted instead, see gdp::every, up to so many states at one step.
// "profile" adds which functions the time goes to, see Profile.hpp. What
// happens is written to the same file name with ".log" added; its last line is "done".
#include "Profile.hpp"
#include "Session.hpp"
#include <cstdlib>
#include <deque>
#include <fstream>
#include <Geode/modify/MenuLayer.hpp>

using namespace geode::prelude;

namespace {
class AutoTest : public CCNode, public LevelDownloadDelegate {
    using Clock = std::chrono::steady_clock;
    struct Task { int level = 0; float from = 0, to = 100; double limit = 0; int every = 0; bool profile = false; };
    enum class State { Next, Loading, Opening, Running, Leaving, Done } m_state = State::Next;
    std::deque<Task> m_tasks;
    std::ofstream m_log;
    Clock::time_point m_since = Clock::now(), m_said = Clock::now();
    const Clock::time_point m_began = Clock::now();
    Session::Phase m_phase = Session::Phase::Idle;
    bool m_stopped = false;

    double waited() const { return std::chrono::duration<double>(Clock::now() - m_since).count(); }
    void go(State state) { m_state = state; m_since = Clock::now(); }
    void say(std::string const& text) {
        m_log << fmt::format("{:8.2f}  {}", std::chrono::duration<double>(Clock::now() - m_began).count(), text) << std::endl;
    }
    void skip(std::string const& why) { say("skipped: " + why); m_tasks.pop_front(); go(State::Next); }
    static const char* nameOf(Session::Phase phase) {
        switch (phase) {
            case Session::Phase::Scanning: return "scanning";
            case Session::Phase::Searching: return "searching";
            default: return "idle";
        }
    }

    void levelDownloadFinished(GJGameLevel* level) override {
        if (m_state != State::Loading) return;
        GameLevelManager::get()->m_levelDownloadDelegate = nullptr;
        say(fmt::format("downloaded {}", level->m_levelID.value()));
        open(level);
    }
    void levelDownloadFailed(int code) override {
        if (m_state != State::Loading) return;
        GameLevelManager::get()->m_levelDownloadDelegate = nullptr;
        skip(fmt::format("the download failed ({})", code));
    }
    void open(GJGameLevel* level) {
        go(State::Opening);
        Ref<GJGameLevel> keep = level;
        queueInMainThread([keep] {
#if GEODE_COMP_GD_VERSION >= 22090
            CCDirector::get()->replaceScene(PlayLayer::scene(keep, false));
#else
            CCDirector::get()->replaceScene(PlayLayer::scene(keep, false, false));
#endif
        });
    }
    void results(PlayLayer*) {
        auto& s = Session::get();
        say(fmt::format("result: {} ways, {}{}, search {:.2f} s, {}", s.groups.size(), s.complete ? "all of them" : "maybe not all", s.coarse ? ", coarse" : "", s.seconds, s.message));
        if (m_tasks.front().profile) say("profile: " + profile::stop());
        say("game physics: " + s.physics());
        for (auto const& note : s.notes) say("note: " + note);
        for (auto const& g : s.groups) say(fmt::format("way: {} clicks, {} steps, rating {:.1f}, {}", g.play.clicks, g.play.steps, g.difficulty.rating, g.check == RatedGroup::Check::Passed ? "played through" : "found"));
        if (s.attempt) say(fmt::format("farthest: {} steps", s.attempt->play.steps));
        say("report: " + s.saveReport());
    }

public:
    static AutoTest* create(std::string const& file) {
        auto node = new AutoTest();
        gdp::Game::study = false;
        node->init(); // kept for as long as the game runs
        std::ifstream in(file);
        for (std::string line; std::getline(in, line);) {
            std::istringstream words(line); Task t;
            if (words >> t.level) { words >> t.from >> t.to; if (std::string what; words >> what && (what != "profile" || ((t.profile = true) && words >> what))) { if (what == "regions") { t.every = -1; if (words >> what && what == "check") t.every = -2; } else if (what == "every") { t.every = 50'000; words >> t.every; } else t.limit = std::atof(what.c_str()); } node->m_tasks.push_back(t); }
        }
        node->m_log.open(file + ".log");
        node->say(fmt::format("{} analyses, {}", node->m_tasks.size(), GEODE_GD_VERSION_STRING));
        CCDirector::get()->getScheduler()->scheduleUpdateForTarget(node, 0, false);
        return node;
    }
    void update(float) override {
        auto& s = Session::get();
        auto layer = PlayLayer::get();
        switch (m_state) {
            case State::Next: {
                if (waited() < 2) return;
                if (m_tasks.empty()) { say("done"); go(State::Done); return; }
                auto const& t = m_tasks.front();
                say(fmt::format("level {} from {} to {} %{}", t.level, t.from, t.to, t.limit > 0 ? fmt::format(", at most {} s", t.limit) : ""));
                go(State::Loading);
                auto manager = GameLevelManager::get();
                manager->m_levelDownloadDelegate = this;
                manager->downloadLevel(t.level, false, 0);
                return;
            }
            case State::Loading: if (waited() > 60) { GameLevelManager::get()->m_levelDownloadDelegate = nullptr; skip("no answer to the download"); } return;
            case State::Opening: {
                if (!layer || !layer->m_started) { if (waited() > 120) skip("the level does not open"); return; }
                if (waited() < 3) return;
                auto const& t = m_tasks.front();
                if (t.from > 0) s.setStartPercent(layer, s.route(layer), t.from);
                s.setEnd(t.to);
                s.every = t.every; gdp::Game::study = t.every > 0 || t.every == -2;
                std::string error;
                m_stopped = false; m_phase = Session::Phase::Idle;
                if (!s.analyze(layer, error)) { say("cannot analyse: " + error); go(State::Leaving); return; }
                if (t.profile) profile::start();
                go(State::Running);
                return;
            }
            case State::Running: {
                if (!layer) { profile::stop(); skip("the level has closed"); return; }
                if (s.phase != m_phase || Clock::now() - m_said > std::chrono::seconds(5)) {
                    m_phase = s.phase; m_said = Clock::now();
                    say(fmt::format("{} {:.1f} %{}", nameOf(s.phase), s.progress() * 100, s.searching().empty() ? "" : ", " + s.searching()));
                }
                if (s.phase == Session::Phase::Idle && !s.waiting()) { results(layer); go(State::Leaving); return; }
                if (m_tasks.front().limit > 0 && waited() > m_tasks.front().limit && !m_stopped) { m_stopped = true; say("time is up"); s.stop(); }
                return;
            }
            case State::Leaving:
                if (waited() < 1) return;
                m_tasks.pop_front(); go(State::Next);
                if (layer) layer->onQuit();
                return;
            case State::Done: return;
        }
    }
};
}

class $modify(MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        static AutoTest* test = nullptr;
        if (const char* file = std::getenv("GDP_AUTOTEST"); file && *file && !test) test = AutoTest::create(file);
        return true;
    }
};
