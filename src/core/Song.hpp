// Finds the notes and drum hits in a piece of a song.
#pragma once
#include <vector>

namespace gdp {

// Times in seconds from the first sample at which something in the music starts, found as peaks of
// the spectral flux: the rise in loudness summed over all frequencies (peak picking as in Boeck et
// al., ISMIR 2012).
std::vector<double> findOnsets(std::vector<float> const& mono, double rate);

} // namespace gdp
