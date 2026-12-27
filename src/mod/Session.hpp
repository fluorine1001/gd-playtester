// One playtest of the open level: scan the part, search on a worker thread, replay the plays.
#pragma once
#include "../core/Dump.hpp"
#include "../core/Overall.hpp"
#include "../core/Prove.hpp"
#include "../core/Route.hpp"
#include "../core/Saved.hpp"
#include "Physics.hpp"
#include "Watch.hpp"
#include <Geode/Geode.hpp>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using gdp::RatedGroup;
using gdp::StartAt;

class Session {
public:
    enum class Phase { Idle, Scanning, Searching, Proving, Playing, Checking };

    static Session& get();

    // --- called by the panel ---
    bool setStart(PlayLayer* layer, std::string& error);
    void setEnd(float percent) { m_endPercent = percent; m_endAt.reset(); }
    void setStartAt(PlayLayer* layer, std::optional<StartAt> const& at); // nothing: back to checkpoints
    std::optional<StartAt> const& startAt() const { return m_startAt; }
    static StartAt whereNow(PlayLayer* layer);
    std::string saveReport();             // writes the last analysis to a file and returns its name
    static std::filesystem::path reports();
    bool ready(PlayLayer* layer, std::string& error) const; // whether the start and the end make sense
    bool analyze(PlayLayer* layer, std::string& error);
    void play(PlayLayer* layer, int group);
    void checkAll(PlayLayer* layer);
    void stop();                          // cancels whatever is running
    void togglePaths(PlayLayer* layer);
    void drawPaths(PlayLayer* layer);

    // --- keeping results, see ResultStore.hpp ---
    // The last result of a level stays until there is a new one or the user clears it, also when the level is
    // left or the game is closed.
    bool any() const { return !groups.empty() || attempt; }
    void recall(PlayLayer* layer);        // the last result, once after the level has been opened
    void keep(PlayLayer* layer);          // writes it down if something has changed
    void clear(PlayLayer* layer);
    gdp::Saved snapshot(PlayLayer* layer) const;
    void restore(PlayLayer* layer, gdp::Saved&& saved);
    std::string name;                     // under which the result is saved; empty: only as the last one
    std::string remark;                   // what to know about a result that was read from a file
    std::string trouble;                  // to be shown once
    bool elsewhere(PlayLayer* layer) const { return any() && (std::fabs(m_result.from - startPercent(layer)) > .05f || std::fabs(m_result.to - m_endPercent) > .05f); }
    gdp::Part const& resultPart() const { return m_result; } // which may not be the part that is set up now

    // --- called by the area editor ---
    bool searchAgain();                   // with the same scan, after the areas have changed; false if there is none
    gdp::Route route(PlayLayer* layer) const; // as far as the player has got, then along the portals
    gdp::Part part(PlayLayer* layer) const;
    std::optional<StartAt> levelStart(PlayLayer* layer) const; // the start position that is in the level itself
    float levelStartPercent(PlayLayer* layer) const;           // where a play begins if nothing is chosen here
    void setPart(PlayLayer* layer, gdp::Part const& part);
    void setStartPercent(PlayLayer* layer, gdp::Route const& route, float percent); // like typing it in the editor
    bool readObject(GameObject* obj, gdp::Object& out) const; // false: cannot affect the player
    gdp::Pose whereMet(GameObject* obj, gdp::Pose const& now) const;

    // --- called by the hooks ---
    void levelOpened();
    void levelClosed();
    void levelReset(PlayLayer* layer);
    void beforeStep(PlayLayer* layer);
    void afterCommands(PlayLayer* layer);
    bool holdsBack(GameObject* trigger) const; // scans decide themselves when triggers go off
    bool playerDied(PlayLayer* layer, GameObject* killer); // true: the death is ours to handle
    enum class News { None, Finished, Proving };
    News update();                        // each once: the analysis is over; the plays have to be tried in the game now
    void prove(PlayLayer* layer);
    void searchFrame(PlayLayer* layer, std::function<void()> const& run); // instead of the level's own update; `run` is that
    void frameOver(PlayLayer* layer);     // after the level's own update
    void serve(PlayLayer* layer);         // tries what the search asks for
    bool stuck() const { return m_job && m_job->game && m_job->game->wanted(); } // the level has to run for it

    bool controlsGame() const { return phase == Phase::Searching || phase == Phase::Scanning || phase == Phase::Proving || phase == Phase::Playing || phase == Phase::Checking; }
    // The replay is over but the game has not paused or restarted yet.
    bool waiting() const { return m_waiting; }
    bool ownInput() const { return m_ownInput; }
    int stepsPerFrame() const;
    float progress() const;               // of the whole analysis, never goes back
    void showProgress(PlayLayer* layer);  // on the screen while the level is scanned and plays are tried
    std::string provingText() const;
    std::string searching() const;       // how far the search has come, in words
    std::string physics() const { return m_job ? m_job->checked + (m_before.empty() ? "" : " | before it was started over: " + m_before) : ""; } // how the comparison with the game came out
    float percentAt(int tick) const;

    Phase phase = Phase::Idle;
    std::vector<RatedGroup> groups;       // easiest first
    std::optional<RatedGroup> attempt;    // how far one gets if there is no way through
    int selected = 0;
    // The verdict over all types that count, and the chances of the people in kPeople to pass.
    gdp::Overall overall;
    gdp::Ways ways;                       // what the choice between `groups` depends on
    double overallPass[std::size(gdp::kPeople)] = {};
    bool showOverall = true;              // the panel shows it instead of the selected type
    void groupsChanged();                 // call after adding, removing or sorting types
    void count(int group, bool counted);  // -1: every type
    bool showPaths = true;
    bool complete = false, coarse = false;
    double seconds = 0;
    std::string message;                  // one line about the last analysis
    std::vector<std::string> notes;       // things in the part that are not simulated
    float startPercent(PlayLayer* layer) const; // where the next analysis begins: the chosen start, a checkpoint, the level's start position
    float percentNow(PlayLayer* layer) const;   // of the whole level, also when the play began in the middle
    float endPercent() const { return m_endPercent; }

private:
    struct Job {
        gdp::World world; gdp::Physics physics; gdp::Section section; int clickCost = 16; gdp::SearchOptions options; gdp::DifficultyOptions rating;
        gdp::SearchResult result; std::vector<gdp::Difficulty> difficulties; std::vector<gdp::Gameplay> gameplay;
        gdp::Screen screen;                     // what was visible during the plain scan
        std::string song; double songStart = 0; // file and second at which the part starts
        std::vector<double> onsets;
        std::vector<char> rated;                // per play
        std::vector<char> passed;               // per play, once they have been tried in the game
        int lost = 0, round = 0;                // plays that did not get through there; searches so far
        float share = 1;                        // of the progress that the search takes up
        std::atomic<float> progress{0}; std::atomic<bool> cancel{false}, done{false};
        std::shared_ptr<Recording> plain, other; // the plain scan, and the flight with the button going up and down
        std::unique_ptr<Physics> game;          // works out every step of the search
        std::string checked;                    // how the comparison with the game came out
    };
    std::shared_ptr<Job> m_job;
    // Where the result comes from.
    using Began = gdp::Saved::Began;
    Began m_began = Began::Level;
    gdp::Part m_result;
    std::string m_usedZones;
    int m_ratings = gdp::kRatingVersion;  // which version rated the plays
    geode::Ref<CheckpointObject> m_checkpoint;
    struct Had { gdp::Saved saved; geode::Ref<CheckpointObject> checkpoint; };
    std::optional<Had> m_had;             // the result before, while a new one is worked out
    std::string m_failed;                 // why there will be no new one
    bool m_recalled = false, m_unsaved = false;
    void setAside(PlayLayer* layer);
    void bringBack(PlayLayer* layer, std::string const& why);
    bool atStart(PlayLayer* layer) const; // whether an attempt would begin where the result does
    void goToStart(PlayLayer* layer);
    std::optional<StartAt> m_startAt, m_spareStart; // the second one is switched off
    std::optional<gdp::EndAt> m_endAt;    // instead of the percentage
    int m_endPasses = 0, m_passed = 0;    // how often the scan has to come past it, and has so far
    gdp::Route m_trip, m_farthest;        // the user's own attempt and the one that got farthest
    int m_steps = 0;
    void record(PlayLayer* layer);
    bool m_lost = false;                  // the user has died in this attempt; with a noclip it goes on
    geode::Ref<StartPosObject> m_startObject, m_ownStart; // the one in use, the level's own
    bool m_ownTest = false;
    std::vector<gdp::Flown> m_flown;      // the last play as the game ran it
    mutable float m_shown = 0;            // progress so far
    RatedGroup* current() { return selected < (int)groups.size() ? &groups[selected] : attempt ? &*attempt : nullptr; }
    std::thread m_thread;
    std::unique_ptr<gdp::Prover> m_prover;
    std::vector<gdp::Flight> m_flights;   // for the report
    static uint8_t locks(PlayLayer* layer); // as in gdp::World
    bool m_locked = false;
    bool m_down = false, m_change = false; // the button in the flight that is being tried
    bool takeOver();                      // gets the game's functions ready and compares them with recorded flights
    std::chrono::steady_clock::time_point m_flyingSince;
    double m_perStep = 0;                 // seconds that the game takes
    void takeOff(PlayLayer* layer);
    void startOver();                     // the search, without marks
    std::shared_ptr<Recording> m_flying;  // the flight that is made for the search
    uint32_t m_chance = 0; int m_until = 0; bool m_trialDown = false; // presses of the flight that is only there to compare
    void again(Phase during);             // restarts the flight after this frame, if that still goes on
    void flightOver();                    // on to the next one
    void keepFlight(std::string note);
    void proved(PlayLayer* layer);        // drops the plays that did not get through and rates the others
    void release(PlayLayer* layer);       // gives the controls back
    void work(bool search);               // on the worker thread
    static void rateAll(Job& job, std::vector<int> const& plays);
    // Objects in groups, which may move or be switched.
    struct Moving { GameObject* object; int index; double x = 0, y = 0; float turn = 0; bool on = false, seen = false; gdp::Track track; };
    std::vector<Moving> m_moving;
    Watch m_watch;
    // Trigger orbs and touch triggers. The part is flown through once for each: what differs from
    // the plain scan is the effect of that trigger.
    struct Source { GameObject* object; int index; int tick = -1; };
    std::vector<Source> m_sources;
    std::vector<int> m_runs;              // sources to try, in order
    int m_run = -1, m_length = 0;         // -1: the plain scan; its number of steps
    struct Turn { bool sideways, left, flipped; float keep, add; };
    std::map<int, Turn> m_turns;          // by unique id: what a gameplay rotation does to the player
    std::string m_before;                 // about the game physics of the search that was given up
    bool m_probed = false;
    bool m_wasLeft = false, m_wasSideways = false;
    std::vector<float> m_percent;         // level percentage at every step of the section
    float m_startPercent = 0, m_endPercent = 100;
    double m_late = 0;                    // seconds that the clock of the game lacks after a start in the middle
    static CheckpointObject* lastCheckpoint(PlayLayer* layer);
    static double timeOf(PlayLayer* layer, StartPosObject* start);
    static float percentOf(PlayLayer* layer, double time, float x);
    double timeNow(PlayLayer* layer) const;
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
    void logMarks(PlayLayer* layer);      // one line per analysis, to tune the marks later
};
