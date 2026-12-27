// The quality of the gameplay, one mark from 0 to 10 for each thing players judge it by.
//
// 10 is the best that can be reached: every click on a note, no trap, no spike in difficulty and so
// on. The marks describe one type of play and do not depend on other levels. README.md lists what
// each mark is based on. Numbers that are not from a publication are marked "assumed".
#pragma once
#include "Difficulty.hpp"
#include "Sight.hpp"
#include <mutex>
#include <unordered_map>

namespace gdp {

enum class Element { Sync, Flow, Control, Readability, Fairness, Balance, Variety, Fun, Count };
const char* elementName(Element e);

struct GameplayOptions {
    // Sync
    double syncSpread = 0.04;    // s; musicians notice 102 ms on average (PLoS ONE 9(2) e87176), which counts as off here. Size assumed
    double syncFreedom = 0.05;   // s; how far a player bends a wide window towards the music, assumed
    double songAround = 4;       // s of music on both sides that give the chance level
    // Flow
    double phrase = 1.8;         // s; clicks further apart are not one rhythm (Repp & Su 2013)
    double ratioCost = 0.25;     // a gap ratio p:q is worth (p q)^-ratioCost, assumed
    double rhythmSpread = 0.1;   // octaves by which a gap may miss a simple ratio, assumed
    double tap = 0.09, tapSpread = 0.02;    // s; how long a quick tap lasts, assumed
    double rest = 0.07, restSpread = 0.015; // s between release and press: half a cycle of the fastest tapping (7.1 Hz)
    // Control
    double reaction = 0.25, reactionSpread = 0.08; // s; simple reactions to something seen, with the spread assumed
    double slip = 0.03;          // s; standard deviation of a click, assumed
    double promise = 150;        // units; up to about this size a gap is taken as a measure of the timing, assumed
    double kept = 0.25;          // share of the suggested timing at which the promise is mostly kept, assumed
    // Readability
    double look = 0.5;           // s; time scale of taking in a view, assumed
    double fate = 1.5;           // s after a mistimed input in which the obstacle that punishes it is looked for
    double leap = 45;            // units in one step at which the eye loses the player, assumed
    double twoIcons = 1.49;      // timing spread with a second task (PMC12550904)
    double ownWay = 15;          // units by which one icon leaves the path the other suggests, assumed
    // Variety and fun
    double memory = 10;          // s; time scale on which a pattern is forgotten, assumed
    double visible = 3;          // units; a change of the path of this size is an effect, assumed
    double pace = 1.2;           // moves per second; 94 % busy at 2 per second, the tempo people like best
    double width = 0.75;         // s; how local the curves are
    // What draws players to a way. The directions are known, the sizes are all assumed
    double led = 0.15;           // share of clicks that are led by the music
    double single = 0.25;        // s; clicks closer together than this are not chosen one by one
    double offer = 0.5;          // share of players who follow an orb, pad or portal in full view
    double reach = 60;           // units from the icon at which an object still looks as if it was meant for it
    double fear = 0.2;           // share who turn away from half a second right next to something deadly
    double close = 15;           // units; how close that is
    double stray = 0.2;          // share who turn away from a second outside the structures
    double outside = 300;        // units without anything above or below that count as outside, one screen
    double effort = 0.1;         // how much each click puts off
};

// Why a way is taken less often than others.
enum class Reason { None, Harder, Unseen, OffBeat, Objects, Danger, Outside, Effort, Count };
const char* reasonText(Reason r); // "because ..."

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
    // What draws players to this way or keeps them off it, besides how hard it is. For Overall.
    struct Pull { int tick; Reason why; double log; };     // by which factor it is taken more often
    struct Sign { int tick; double clear; };               // 0-1, whether what a click depends on was seen in time
    std::vector<Pull> pulls; std::vector<Sign> signs;
    GameplayMark const& operator[](Element e) const { return marks[(int)e]; }
    GameplayMark& operator[](Element e) { return marks[(int)e]; }
};

// What has been worked out for one play, for the others of the same part that are equal around the same place.
struct JudgeMemory { std::mutex mutex; std::unordered_map<uint64_t, std::vector<double>> values; long long used = 0; };

// `onsets`: notes of the song in seconds from the start of the part, sorted; empty if there is no song.
// `screen`: what was visible; without it everything up to a usual distance counts as seen.
Gameplay judge(Group const& group, SearchResult const& result, Difficulty const& difficulty, Simulator const& sim,
               Section const& section, std::vector<double> const& onsets, Screen const* screen = nullptr, GameplayOptions const& options = {}, JudgeMemory* memory = nullptr);

} // namespace gdp
