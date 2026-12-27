// The game's own physics as a gdp::Game: a player is put back to where a play was, and the game's functions move it on.
//
// One step of the game, as far as the player is concerned, is a fixed row of calls out of GJBaseGameLayer::update.
// Everything else that happens in a step (triggers, moves, camera) does not depend on how the part is played, so it is
// recorded once while the part is scanned and put back for the step that is needed. Whether all of this comes to the
// same as the real thing is not taken for granted: `check` flies a recorded flight again and compares every member.
#pragma once
#include "../core/Game.hpp"
#include <Geode/Geode.hpp>
#include <array>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

gdp::Player readPlayer(GJBaseGameLayer* layer, PlayerObject* p, bool dual);

// A player, stored as the difference to a common state, and what does not have a fixed size.
struct Flight : gdp::Shot {
    struct Extra {
        std::vector<int> touched[2], used[2];                        // orbs, by unique id
        std::vector<std::pair<int, bool>> forces[2];
        std::vector<GameObject*> touching[2];
        std::vector<std::pair<EnhancedGameObject*, int>> spent;      // which player has used them (1, 2, 3)
        std::vector<GameObject*> broken;
        std::vector<std::array<int, 3>> activated;                   // object, player, when: touched right now
        bool operator==(Extra const&) const = default;
        bool empty() const { return *this == Extra{}; }
    };
    std::vector<uint64_t> bits, words;                               // which words differ, and what they are
    std::shared_ptr<Extra const> extra;
};

// What a scan has seen of the level, step by step.
class Recording {
public:
    struct Place {                                                   // of an object that moves or is switched
        double x, y, xOffset, yOffset, xPlain, yPlain, turnX, turnY, xScale, yScale;
        float nodeX, nodeY, rotationX, rotationY, scaleX, scaleY;
        cocos2d::CCPoint last, box;
        bool hasBox, late, plainLate, off, offFor, gone, goneToo, flipX, flipY;
        bool operator==(Place const& o) const;
    };
    struct Thing { GameObject* object; int index; float reach; std::vector<std::pair<int, Place>> places; bool nearby = false; };
    struct Step {
        double time[2] = {}; float inner = 0, update = 0, collide = 0, turn = 0; bool ignore = false, seen = false;
        float ground[2] = {}, gravity[2] = {}; bool locked[2] = {};
        std::vector<uint8_t> world;
        std::vector<std::pair<int, uint64_t>> own;                   // what the level itself has changed of the player's
    };
    struct Trial { std::vector<char> buttons, settled; std::vector<int> deaths; std::vector<gdp::ShotPtr> seen; }; // a flight of the real player

    std::vector<Step> steps;
    std::vector<Thing> things;
    std::vector<Trial> trials;
    std::vector<uint64_t> common;                                    // what flights are stored against
    gdp::ShotPtr start;
    std::vector<GameObject*> gone;                                   // switched off when the part begins
    std::string problem;                                             // why it cannot be used

    // Called while the game runs. Steps count from the start of the part.
    void begin(PlayLayer* layer, std::vector<std::pair<GameObject*, int>> const& things);
    void startTrial(bool world);                                     // `world`: also how the level goes on
    void step(PlayLayer* layer, int tick, bool button);              // before the button is handled
    void finish();

    // From the hooks.
    void phase(PlayLayer* layer, float inner);
    void updated(float dt) { if (auto s = now()) s->update = dt; }
    void collided(PlayLayer* layer, float dt, bool ignore);
    void turned(float dt) { if (auto s = now()) s->turn = dt; }
    void died(int killer) { if (m_on && !trials.empty() && m_tick < (int)trials.back().deaths.size() && !trials.back().deaths[m_tick]) trials.back().deaths[m_tick] = killer ? killer : -1; }
    static Recording* active;                                        // the one that is being made
private:
    bool m_on = false, m_world = false; int m_tick = 0; size_t m_stored = 0;
    std::vector<uint64_t> m_after;
    Step* now() { return m_on && m_world && m_tick < (int)steps.size() ? &steps[m_tick] : nullptr; }
};

class Physics : public gdp::Game {
public:
    Physics(PlayLayer* layer, gdp::Simulator const& like, gdp::World const& world, std::shared_ptr<Recording const> recording);
    ~Physics() override;

    // Flies the recorded flights once more. True if every step comes out the same as in the game.
    bool check();
    std::string const& report() const { return m_report; }
    float wrong() const { return m_wrong; }                          // share of steps that came out differently

    void serveFor(std::chrono::microseconds time);                   // some work, in between frames

    // From the hooks: what may not happen while a play is only tried.
    static Physics* active;
    void died(GameObject* killer) { if (!m_dead) { m_dead = true; m_killer = killer ? killer->m_uniqueID : 0; } }
    void used(EnhancedGameObject* object, PlayerObject* player);
    void broke(GameObject* object);
    bool mayTrigger(EffectGameObject* object) const;
    static inline int inRing = 0;                                    // a trigger that goes off now belongs to an orb

protected:
    gdp::ShotPtr advance(gdp::State const& s, bool button, int tick, bool keep, Seen& seen) override;
    bool moving() const override { return m_moving; }

private:
    void open();                                                     // takes the level over ...
    void shut();                                                     // ... and leaves it as it was
    void load(Flight const& flight);
    gdp::ShotPtr store();
    void setWorld(int tick);
    bool settled(int tick) const;                                    // whether a frame has ended before this step
    void setThings(int tick, bool button, gdp::Activations const& acts);
    void put(int thing, Recording::Place const& p);
    void step(int tick, bool button, gdp::Activations const& acts);
    void press(bool down);
    void showMode(PlayerObject* p, gdp::Mode mode, bool mini);
    Recording::Step const& at(int tick) const { return m_rec->steps[std::clamp(tick, 0, (int)m_rec->steps.size() - 1)]; }

    PlayLayer* m_layer; gdp::World const& m_world; std::shared_ptr<Recording const> m_rec;
    int m_first = 0;
    std::unordered_map<int, gdp::Kind> m_kinds;                      // by unique id
    Seen* m_seen = nullptr;
    int m_trial = 0;                                                 // whose frames count
    bool m_dead = false, m_moving = false; int m_killer = 0;
    std::vector<uint64_t> m_block;
    Flight::Extra m_now; std::shared_ptr<Flight::Extra const> m_loaded;
    std::vector<EnhancedGameObject*> m_noted;

    // Things that move: where they have been put, for the ones that have been touched since `open`.
    struct Spot { int place = -1; gdp::Pose by; bool moved = false; Recording::Place before; };
    std::vector<Spot> m_spots; std::vector<int> m_touched, m_cursor;
    std::vector<char> m_special;                                     // depends on what the player does
    std::vector<std::vector<int>> m_cells; float m_left = 0; std::vector<int> m_strays;
    std::vector<int> const& cell(float x) const;
    struct Gate { EffectGameObject* object; float x; };              // goes off when the player passes it
    std::vector<Gate> m_gates;

    // The level as it was before `open`.
    std::vector<EnhancedGameObject*> m_usable; std::vector<GameObject*> m_all;
    std::vector<std::pair<GameObject*, bool>> m_still;                // not among the things; whether it is switched off at first
    struct Before {
        std::vector<uint64_t> block; Flight::Extra extra; std::unique_ptr<GJGameState> state;
        std::vector<char> spent; std::vector<std::pair<GameObject*, int>> gone; std::vector<unsigned> held; cocos2d::CCPoint ground[2]; bool performance, visible[2]; gdp::Mode mode[2]; bool mini[2];
    } m_before;
    std::string m_report; float m_wrong = 0;
};
