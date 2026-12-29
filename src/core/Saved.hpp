// The result of an analysis as a file, to look at it again later without searching.
//
// What is kept is what the search and the ratings have found out about each play. The verdict over all of them
// is worked out again after reading, so it always follows the current formula of Overall.hpp.
#pragma once
#include "Gameplay.hpp"
#include "Route.hpp"
#include <cstdint>
#include <istream>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

namespace gdp {

// Raise this when the ratings of single plays (Difficulty, Gameplay) mean something else than before.
// Files from before can still be read; the window says that they are rated the old way.
constexpr int kRatingVersion = 2;

struct RatedGroup {
    Group play;
    Difficulty difficulty;
    Gameplay gameplay;
    enum class Check { None, Passed, Died } check = Check::None;
    float checkPercent = 0;     // where the game's own physics killed the play
    float drift = 0;            // largest height difference between the play as it was found and as it was flown
    bool counted = true;        // takes part in the overall rating
};

// What a list of files shows. It can be read without the rest.
struct SavedInfo {
    std::string name;
    int64_t time = 0;                 // when it was saved, seconds since 1970
    int level = 0;
    std::string levelName;
    uint64_t looks = 0;               // of the objects in the level, to notice changes
    std::string game;
    float from = 0, to = 100;
    int types = 0;                    // 0: no way through
    double rating = 0;                // the overall one, when it was saved
    int ratings = kRatingVersion;
};

struct Saved {
    SavedInfo info;
    enum class Began { Level, Checkpoint, StartPos } began = Began::Level;
    Part part;                        // for Checkpoint, `start` is a start position like it
    std::vector<float> percent;       // of the level, at every step
    double passRate = 0.5, nerve = 0, startTime = 0; // of DifficultyOptions
    std::string zones;                // the no-go areas that were in use
    bool complete = false, coarse = false;
    double seconds = 0;
    std::string message;
    std::vector<std::string> notes;
    std::vector<RatedGroup> groups;
    std::optional<RatedGroup> attempt;
};

void save(std::ostream& out, Saved const& saved);
// False if it is not such a file, damaged, or from a newer version. `saved` may then be half filled.
bool load(std::istream& in, Saved& saved);
bool load(std::istream& in, SavedInfo& info);

} // namespace gdp
