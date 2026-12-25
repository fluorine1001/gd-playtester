#include "ZoneStore.hpp"

using namespace geode::prelude;

namespace {
// Levels in the editor have no id until they are uploaded, only a name.
std::string keyOf(GJGameLevel* level) {
    if (level->m_levelType == GJLevelType::Editor) return "zones-my-" + std::string(level->m_levelName);
    return fmt::format("zones-{}", (int)level->m_levelID);
}
} // namespace

std::vector<gdp::Zone> loadZones(GJGameLevel* level) {
    return gdp::readZones(Mod::get()->getSavedValue<std::string>(keyOf(level), ""));
}

void saveZones(GJGameLevel* level, std::vector<gdp::Zone> const& zones) {
    Mod::get()->setSavedValue<std::string>(keyOf(level), gdp::writeZones(zones));
}
