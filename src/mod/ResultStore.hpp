#pragma once
#include "../core/Saved.hpp"
#include <Geode/Geode.hpp>
#include <filesystem>
#include <optional>
#include <vector>

// Results as files in the folder `results` of the mod: the last one of each level, which is written by itself,
// and those that the user has saved under a name.

gdp::SavedInfo describeLevel(PlayLayer* layer); // the fields that tell levels apart

bool writeLast(PlayLayer* layer, gdp::Saved const& saved);
std::optional<gdp::Saved> readLast(PlayLayer* layer);
void clearLast(PlayLayer* layer);

struct ResultFile { std::filesystem::path path; gdp::SavedInfo info; };
bool addResult(gdp::Saved const& saved);
std::vector<ResultFile> listResults(PlayLayer* layer); // of this level, newest first
std::optional<gdp::Saved> readResult(std::filesystem::path const& path);
bool removeResult(std::filesystem::path const& path);
