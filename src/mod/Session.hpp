// One playtest of the open level: scan the part, search on a worker thread, replay the plays.
#pragma once
#include "../core/Overall.hpp"
#include <Geode/Geode.hpp>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

struct RatedGroup {
    gdp::Group play;
    gdp::Difficulty difficulty;
    gdp::Gameplay gameplay;
    enum class Check { None, Passed, Died } check = Check::None;
    float checkPercent = 0;     // where the game's own physics killed the play
    float drift = 0;            // largest height difference between simulation and game
    bool counted = true;        // takes part in the overall rating
};

class Session {
public:
    enum class Phase { Idle, Scanning, Searching, Playing, Checking };

    static Session& get();

    // --- called by the panel ---
    bool setStart(PlayLayer* layer, std::string& error);
    void setEnd(float percent) { m_endPercent = percent; }
    bool analyze(PlayLayer* layer, std::string& error);
    void play(PlayLayer* layer, int group);
    void checkAll(PlayLayer* layer);
    void stop();                          // cancels whatever is running
    void togglePaths(PlayLayer* layer);
    void drawPaths(PlayLayer* layer);

    // --- called by the area editor ---
    bool searchAgain();                   // with the same scan, after the areas have changed; false if there is none
    bool readObject(GameObject* obj, gdp::Object& out) const; // false: cannot affect the player
    gdp::Pose whereMet(GameObject* obj, gdp::Pose const& now) const;

    // --- called by the hooks ---
    void levelOpened();
    void levelClosed();
    void levelReset();
    void beforeStep(PlayLayer* layer);
    void afterCommands(PlayLayer* layer);
    bool holdsBack(GameObject* trigger) const; // scans decide themselves when triggers go off
    bool playerDied(PlayLayer* layer);    // true: the death is ours to handle
    bool update();                        // true once, when a search has just finished

    bool controlsGame() const { return phase == Phase::Scanning || phase == Phase::Playing || phase == Phase::Checking; }
    // The replay is over but the game has not paused or restarted yet.
    bool waiting() const { return m_waiting; }
    bool ownInput() const { return m_ownInput; }
    int stepsPerFrame() const;
    float progress() const;
    float percentAt(int tick) const;

    Phase phase = Phase::Idle;
    std::vector<RatedGroup> groups;       // easiest first
    int selected = 0;
    // The verdict over all types that count, and the chances of the people in kPeople to pass.
    gdp::Overall overall;
    double overallPass[std::size(gdp::kPeople)] = {};
    bool showOverall = true;              // the panel shows it instead of the selected type
    void groupsChanged();                 // call after adding, removing or sorting types
    void count(int group, bool counted);  // -1: every type
    bool showPaths = true;
    bool complete = false, coarse = false;
    double seconds = 0;
    std::string message;                  // one line about the last analysis
    std::vector<std::string> notes;       // things in the part that are not simulated
    float startPercent() const { return m_startPercent; }
    float endPercent() const { return m_endPercent; }

private:
    struct Job {
        gdp::World world; gdp::Physics physics; gdp::Section section; int minPressGap = 16; gdp::SearchOptions options; gdp::DifficultyOptions rating;
        gdp::SearchResult result; std::vector<gdp::Difficulty> difficulties; std::vector<gdp::Gameplay> gameplay;
        std::string song; double songStart = 0; // file and second at which the part starts
        std::atomic<float> progress{0}; std::atomic<bool> cancel{false}, done{false};
    };
    std::shared_ptr<Job> m_job;
    std::thread m_thread;
    // Objects in groups, which may move or be switched.
    struct Moving { GameObject* object; int index; double x = 0, y = 0; float turn = 0; bool on = false, seen = false; gdp::Track track; };
    std::vector<Moving> m_moving;
    // Trigger orbs and touch triggers. The part is flown through once for each: what differs from
    // the plain scan is the effect of that trigger.
    struct Source { GameObject* object; int index; int tick = -1; };
    std::vector<Source> m_sources;
    std::vector<int> m_runs;              // sources to try, in order
    int m_run = -1, m_length = 0;         // -1: the plain scan; its number of steps
    struct Turn { bool sideways, left, flipped; float keep, add; };
    std::map<int, Turn> m_turns;          // by unique id: what a gameplay rotation does to the player
    bool m_probed = false;
    bool m_wasLeft = false, m_wasSideways = false;
    std::vector<float> m_percent;         // level percentage at every step of the section
    float m_startPercent = 0, m_endPercent = 100;
    std::vector<gdp::Player> m_flight;    // the player during the plain scan
    int m_tick = 0, m_extra = 0;
    bool m_waiting = false, m_ownInput = false, m_savedClickBetween = false;

    int m_zones = 0;                      // no-go areas in use
    bool m_startForbidden = false;

    void begin(PlayLayer* layer, Phase next);
    void nextCheck();                     // restart with the following play
    void finish(PlayLayer* layer);        // back to the pause menu and the panel
    void captureStart(PlayLayer* layer);
    void collectObjects(PlayLayer* layer);
    void recordMoving();
    void probeTurns(PlayLayer* layer);
    void restart(PlayLayer* layer);       // the same scan section again
    void findTouches();                   // when the player reaches each source
    void fireSource(PlayLayer* layer, Source const& source);
    void compareRun();
    void endRun(PlayLayer* layer);
    void startSearch();
    void press(PlayLayer* layer, bool down);
    void joinWorker();
    void rateOverall();
    gdp::Likeness m_alike;                // of the paths of `groups`
    void logMarks(PlayLayer* layer);      // one line per analysis, to tune the marks later
};
