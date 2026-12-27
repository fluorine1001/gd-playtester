// Where the game's thread spends its time while plays are tried, function by function. Only for the automatic test.
#pragma once
#include <atomic>
#include <string>

namespace profile {
inline std::atomic<bool> busy{false};                                // samples are only taken meanwhile
void start();                                                        // on the thread that is looked at
std::string stop();                                                  // the functions that were seen most, by address in their module
}
