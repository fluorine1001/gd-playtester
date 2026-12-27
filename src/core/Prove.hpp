// Flies the plays the search has found in the real game and puts right what does not work there.
//
// The simulation is close to the game but not the same, and a play that passes a spike by a hair in one can
// die in the other. So no play counts until the game itself has let it through:
//
// 1. While a play is flown, the simulated player is set to what the game shows. When the two come apart, the
//    next second is looked at from the real state, and the inputs are changed so that they lead back to the
//    planned path. The type of the play stays the same.
// 2. If the player dies all the same, the place counts as deadly from then on, for all plays. The inputs before
//    it are changed and the play is flown again.
// 3. A play that still does not get through after some tries is left out.
//
// Nothing here knows the game, so tests/prove.cpp can stand in for it with a simulation that is a little off.
#pragma once
#include "Search.hpp"

namespace gdp {

class Prover {
public:
    struct Options {
        int tries = 10;            // flights per play
        int ahead = kTps * 3 / 2;  // steps that are looked at after a difference
        int width = 500;           // states kept per layer while looking for a way back
        float noticed = 0.05f;     // units; smaller differences between game and simulation are rounding
        bool asTheyAre = false;    // the plays come from the game's own physics (Game.hpp): they are only flown, once
    };
    struct Result {
        bool flown = false, passed = false, changed = false; // changed: other inputs than the search had found
        int flights = 0, diedAt = 0;   // the step of the last death
        float drift = 0;               // largest difference between the path of the search and the game
    };

    Prover(World world, Physics const& physics, Section const& section, int clickCost, std::vector<Group> const& plays, Options const& options);
    Prover(World world, Physics const& physics, Section const& section, int clickCost, std::vector<Group> const& plays)
        : Prover(std::move(world), physics, section, clickCost, plays, Options{}) {}

    // The play to fly now, -1 when all are done. It stays the same until it has passed or was given up.
    int next();
    // The button for step `tick`, counted from the start of the part. `seen` is the player before that step.
    // `locks`: whom the game does not listen to now, as in World.
    bool button(int tick, State const& seen, uint8_t locks);
    // Whether the play is over at this step.
    bool through(int tick) const { return tick >= m_end; }
    void passed();
    // The last step asked for was the last one. `killer`: what the game says it was, in level coordinates, if that is known.
    void died(State const& seen, Object const* killer);

    Result const& result(int play) const { return m_results[play]; }
    // The play as the game ran it.
    Group const& play(int play) const { return m_plays[play]; }
    World const& world() const { return m_world; }

private:
    using Buttons = std::vector<char>;
    void load(int play);                                          // plan and planned states of a play
    void plan(int from, State const& s);                          // planned states from there on, as far as they lead
    bool works(State s, int tick, int steps) const;               // whether the plan goes on well from this state
    bool lead(State const& from, int tick, int after, int until); // new inputs that lead back to the plan
    bool like(State const& a, State const& b) const;
    void follow(State& model, State const& seen) const;           // takes over what the game shows
    bool escape(int tick);                                        // other inputs before a death at this step
    void settle(Group& g);                                        // writes the flown play down
    void addPoint(Player const& p, uint8_t players, float reach);

    World m_world; Simulator m_sim, m_free;                       // the second one without a click limit
    Section m_section; Options m_options;
    std::vector<Group> m_plays; std::vector<Result> m_results;
    int m_now = -1, m_end = 0, m_points = 0, m_pause = 0;
    float m_seenAt = 0;
    Buttons m_plan; std::vector<State> m_planned, m_flown;        // the state before every step
    bool m_apart = false, m_stale = false, m_new = false, m_waits = false;
};

} // namespace gdp
