// The quality of the gameplay, one mark from 0 to 10 for each thing players judge it by.
//
// 10 is the best that can be reached: every click on a note, no trap, no spike in difficulty and so
// on. The marks describe one type of play and do not depend on other levels. README.md lists what
// each mark is based on. Numbers that are not from a publication are marked "assumed".
#pragma once
#include "Difficulty.hpp"

namespace gdp {

enum class Element { Sync, Flow, Control, Readability, Fairness, Balance, Variety, Fun, Count };
const char* elementName(Element e);

struct GameplayOptions {
    double syncSpread = 0.04;    // s; musicians notice 102 ms on average (PLoS ONE 9(2) e87176), which counts as off here. Size assumed
    double syncFreedom = 0.05;   // s; how far a player bends a wide window towards the music, assumed
    double songAround = 4;       // s of music on both sides that give the chance level
    double phrase = 1.8;         // s; clicks further apart are not one rhythm (Repp & Su 2013)
    double rest = 0.07;          // s between a hold and the next press: half a cycle of the fastest tapping (7.1 Hz)
    double reaction = 0.25;      // s; simple reactions to something seen
    double prompt = 0.1;         // s; an effect that shows this soon feels immediate
    double tap = 0.1;            // s; having to let go sooner than this is a micro click, assumed
    double twoIcons = 1.49;      // two icons that move on their own: timing spread with a second task (PMC12550904)
    double leap = 45;            // units in one step; the eye has to look for the player again
    double slip = 0.05;          // s; clicks this far off must not live and die by turns, assumed
    double memory = 10;          // s in which a repeated pattern is still felt as repeated, assumed
    double pace = 2;             // moves per second (clicks, and releases that steer) that count as fully busy: the tempo people like best is near 2 Hz
    double width = 0.75;         // s; how local the curves are
};

struct GameplayMark {
    bool known = false;
    double value = 0;            // 0-10
    int worstTick = 0;
    std::vector<float> curve;    // 0-10, one value every Gameplay::kStride steps
};

struct Gameplay {
    static constexpr int kStride = 12;
    GameplayMark marks[(int)Element::Count];
    double engaged = 0;          // 0-1, how much the player has to do
    GameplayMark const& operator[](Element e) const { return marks[(int)e]; }
    GameplayMark& operator[](Element e) { return marks[(int)e]; }
};

// `onsets`: notes of the song in seconds from the start of the part, sorted; empty if there is no song.
Gameplay judge(Group const& group, SearchResult const& result, Difficulty const& difficulty, Simulator const& sim,
               Section const& section, std::vector<double> const& onsets, GameplayOptions const& options = {});

} // namespace gdp
