#include "ResultStore.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>

using namespace geode::prelude;
namespace fs = std::filesystem;

namespace {
constexpr const char* kExtension = ".playtest";

fs::path folder() {
    const auto dir = Mod::get()->getSaveDir();
#if GEODE_COMP_GD_VERSION >= 22090
    return fs::path(dir.native()) / "results"; // Geode's own kind of path; this keeps names in any language
#else
    return dir / "results";
#endif
}

uint64_t mix(uint64_t h) {
    h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ull;
    h = (h ^ (h >> 27)) * 0x94d049bb133111ebull;
    return h ^ (h >> 31);
}

// Levels in the editor have no id until they are uploaded, only a name.
fs::path lastFile(PlayLayer* layer) {
    auto level = layer->m_level;
    std::string key = std::to_string((int)level->m_levelID);
    if (level->m_levelType == GJLevelType::Editor) {
        uint64_t h = 0;
        for (unsigned char c : std::string(level->m_levelName)) h = mix(h + c + 1);
        key = fmt::format("my-{:016x}", h);
    }
    return folder() / ("last-" + key + kExtension);
}

// The old file stays until the new one is complete.
bool write(fs::path const& path, gdp::Saved const& saved) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    auto draft = path;
    draft += ".new";
    {
        std::ofstream file(draft, std::ios::binary | std::ios::trunc);
        gdp::save(file, saved);
        file.close();
        if (!file) { fs::remove(draft, error); return false; }
    }
    fs::rename(draft, path, error);
    if (!error) return true;
    std::error_code ignored;
    fs::remove(draft, ignored);
    return false;
}
} // namespace

gdp::SavedInfo describeLevel(PlayLayer* layer) {
    gdp::SavedInfo info;
    auto level = layer->m_level;
    info.level = level->m_levelType == GJLevelType::Editor ? 0 : (int)level->m_levelID;
    info.levelName = std::string(level->m_levelName);
    info.game = GEODE_GD_VERSION_STRING;
    for (auto obj : CCArrayExt<GameObject*>(layer->m_objects)) {
        if (!obj || obj == layer->m_anticheatSpike || obj == layer->m_player1CollisionBlock || obj == layer->m_player2CollisionBlock || obj->m_objectID == 31) continue; // 31: start positions
        // Where it was placed, wherever it is now. The order does not matter.
        const auto x = (uint64_t)std::llround(obj->m_startPosition.x * 10), y = (uint64_t)std::llround(obj->m_startPosition.y * 10);
        info.looks += mix(mix(mix((uint64_t)obj->m_objectID) + x) + y);
    }
    return info;
}

bool writeLast(PlayLayer* layer, gdp::Saved const& saved) { return write(lastFile(layer), saved); }
std::optional<gdp::Saved> readLast(PlayLayer* layer) { return readResult(lastFile(layer)); }
void clearLast(PlayLayer* layer) { std::error_code ignored; fs::remove(lastFile(layer), ignored); }

bool addResult(gdp::Saved const& saved) {
    std::error_code ignored;
    for (int n = 0;; ++n) {
        const auto path = folder() / fmt::format("{}-{}{}", saved.info.time, n, kExtension);
        if (!fs::exists(path, ignored)) return write(path, saved);
    }
}

std::vector<ResultFile> listResults(PlayLayer* layer) {
    std::vector<ResultFile> list;
    const auto here = describeLevel(layer);
    std::error_code error;
    for (auto it = fs::directory_iterator(folder(), error); !error && it != fs::directory_iterator(); it.increment(error)) {
        auto const& path = it->path();
        if (path.extension() != kExtension || path.filename().native().starts_with(fs::path("last-").native())) continue;
        ResultFile found{path, {}};
        std::ifstream file(path, std::ios::binary);
        if (!gdp::load(file, found.info)) continue;
        // A level that was renamed or uploaded meanwhile still has the same objects.
        const bool same = here.level ? found.info.level == here.level : !found.info.level && found.info.levelName == here.levelName;
        if (same || found.info.looks == here.looks) list.push_back(std::move(found));
    }
    std::stable_sort(list.begin(), list.end(), [](ResultFile const& a, ResultFile const& b) { return a.info.time > b.info.time; });
    return list;
}

std::optional<gdp::Saved> readResult(fs::path const& path) {
    std::ifstream file(path, std::ios::binary);
    gdp::Saved saved;
    if (!file || !gdp::load(file, saved)) return std::nullopt;
    return saved;
}

bool removeResult(fs::path const& path) { std::error_code error; return fs::remove(path, error) && !error; }
