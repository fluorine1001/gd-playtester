#pragma once
#include "../core/Zones.hpp"
#include <Geode/Geode.hpp>

// The forbidden areas of a level, kept in the mod's save data.
std::vector<gdp::Zone> loadZones(GJGameLevel* level);
void saveZones(GJGameLevel* level, std::vector<gdp::Zone> const& zones);
