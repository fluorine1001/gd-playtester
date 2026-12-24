// One playtest of the open level: scan the part, search on a worker thread, replay the plays.
#pragma once
#include "../core/Difficulty.hpp"
#include <Geode/Geode.hpp>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

struct RatedGroup {
    gdp::Group play;
    gdp::Difficulty difficulty;
    enum class Check { None, Passed, Died } check = Check::None;
    float checkPercent = 0;     // where the game's own physics killed the play
    float drift = 0;            // largest height difference between simulation and game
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

    // --- called by the hooks ---
    void levelOpened();
    void levelClosed();
    void levelReset();
    void beforeStep(PlayLayer* layer);
    void afterCommands(PlayLayer* layer);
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
        gdp::SearchResult result; std::vector<gdp::Difficulty> difficulties;
        std::atomic<float> progress{0}; std::atomic<bool> cancel{false}, done{false};
    };
    std::shared_ptr<Job> m_job;
    std::thread m_thread;
    std::vector<GameObject*> m_moving;    // level objects behind world.objects[m_movingIndex[i]]
    std::vector<int> m_movingIndex;
    std::vector<float> m_percent;         // level percentage at every step of the section
    float m_startPercent = 0, m_endPercent = 100, m_endX = 0;
    int m_tick = 0, m_extra = 0;
    bool m_waiting = false, m_ownInput = false, m_savedClickBetween = false;

    void begin(PlayLayer* layer, Phase next);
    void nextCheck();                     // restart with the following play
    void finish(PlayLayer* layer);        // back to the pause menu and the panel
    void captureStart(PlayLayer* layer);
    void collectObjects(PlayLayer* layer);
    void recordMoving(PlayLayer* layer);
    void startSearch();
    void press(PlayLayer* layer, bool down);
    void joinWorker();
};
