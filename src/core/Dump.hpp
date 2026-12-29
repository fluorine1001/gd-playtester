// A part of a level as a text file, to look at a search that went wrong outside the game.
#pragma once
#include "Search.hpp"
#include <istream>
#include <ostream>

namespace gdp {

// The player during one step in the game itself.
struct Flown { bool button = false; Player player; bool dual = false; Player other{}; };
struct Flight { std::string note; std::vector<Flown> steps; };

struct Dump {
    int level = 0;
    std::string game;                 // game version
    float from = 0, to = 0;           // percent
    World world;
    Speeds speeds; Player::Sizes sizes{};
    Section section;
    int clickCost = 0;
    std::vector<Flown> flown;         // a play as the game ran it, if there is one
    std::vector<Flight> flights;      // attempts at plays that went differently in the game
    std::string note;                 // what the search said
};

void save(std::ostream& out, Dump const& dump);
bool load(std::istream& in, Dump& dump);

} // namespace gdp
