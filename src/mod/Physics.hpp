// The game's own physics as a gdp::Game: a player is put back to where a play was, and the game's functions move it on.
//
// One step of the game, as far as the player is concerned, is a fixed row of calls out of GJBaseGameLayer::update.
// The rest of a step (triggers, moves, camera) belongs to the level, which the game plays, too: a Recording is one
// flight of the real game, with how the level went on in it. All plays that have not set off anything different and
// have passed the same triggers at the same steps share it. As soon as a play does something else to the level, it
// needs a recording of its own: the game flies the same inputs up to there and goes on. Nothing is put together from
// other flights. `check` flies recorded flights again and compares every member.
#pragma once
#include "../core/Game.hpp"
#include "Mark.hpp"
#include <Geode/Geode.hpp>
#include <array>
#include <atomic>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

gdp::Player readPlayer(GJBaseGameLayer* layer, PlayerObject* p, bool dual);

class Recording;
struct Press { int tick; bool down; std::shared_ptr<Press const> before; }; // a change of the button

// A player, stored as the difference to a common state, and what does not have a fixed size.
struct Flight : gdp::Shot {
    uint64_t course(int tick) const override;
    uint64_t track() const override;
    uint64_t exact() const override;
    uint64_t alike() const override;
    uint64_t loose() const override;
    uint64_t stance() const override;
    uint64_t behind(float x) const override;
    uint64_t spent(float x) const override;
    uint64_t around(float x, float lo, float hi) const override;
    uint64_t hash(uint64_t h, bool used) const;                      // `h` with what does not have a fixed size
    Flight() = default;
    Flight(Flight const& o) : gdp::Shot(), bits(o.bits), words(o.words), base(o.base), whole(o.whole), extra(o.extra), led(o.led), core(o.core), snapped(o.snapped), apart(o.apart), open(o.open), free(o.free), still(o.still), level(o.level), presses(o.presses) {}
    struct Extra {
        std::vector<int> touched[2], used[2];                        // orbs, by unique id
        std::vector<std::pair<int, bool>> forces[2];
        std::vector<GameObject*> touching[2];
        std::vector<std::pair<EnhancedGameObject*, int>> spent;      // which player has used them (1, 2, 3)
        std::vector<GameObject*> broken;
        std::vector<std::array<int, 3>> activated;                   // object, player, when: touched right now
        std::vector<double> led;                                     // x and y of the things that the player takes along
        std::vector<float> past[2];                                  // where the players have been, if something follows them later
        bool operator==(Extra const&) const = default;
        bool empty() const { return *this == Extra{}; }
    };
    std::array<uint64_t, 12> bits{}; std::vector<uint64_t> words;     // which words differ, and what they are
    std::shared_ptr<std::vector<uint64_t> const> base; uint64_t whole = 0; // to what they differ, if not to the start of the part; a hash of all of them
    std::shared_ptr<Extra const> extra; uint64_t led = 0;            // and roughly where the things are that it takes along
    uint64_t core = 0;                                               // of what decides how the play goes on, see `alike`
    std::array<uint64_t, 2> snapped{};                               // the block each player has snapped to last: only counts where there are blocks
    std::array<double, 2> apart{};                                   // and how far from its middle: on the next block the game keeps to that
    struct Reach { float since = -1e30f, until = 1e30f, lo = -1e30f, hi = 1e30f, last = 1e30f; }; // where a player has to be to touch an object; `last`: from where on it can't get back there
    struct Used { Reach at; uint64_t what, block; };                 // `block`: `what` without `apart`
    std::shared_ptr<std::vector<Used> const> open;                   // what has been used and can be touched again, if there is something
    std::span<Used const> used() const { return open ? std::span<Used const>(*open) : std::span<Used const>(); }
    uint64_t free = 0;                                               // the same without the place
    uint64_t still = 0;                                              // also without how fast it goes up or down, see `stance`
    std::shared_ptr<Recording const> level;                          // how the level goes on from here
    std::shared_ptr<Press const> presses;                            // since the start
};

// The players of the game, member by member.
namespace play {
void readBlock(GJBaseGameLayer* layer, std::vector<uint64_t>& block, bool down);
void writeBlock(GJBaseGameLayer* layer, std::vector<uint64_t> const& block);
std::array<uint64_t, 3> cores(std::vector<uint64_t> const& block);   // hashes of the members that decide how the play goes on: all, and without the place
void readExtra(GJBaseGameLayer* layer, Flight::Extra& e);            // what is touched; not what has been used up
void writeExtra(GJBaseGameLayer* layer, Flight::Extra const& e);
void keep(GJBaseGameLayer* layer);                                   // objects the players point to stay, however the game counts them
void bucket(GJBaseGameLayer* layer, GameObject* object, int column, int row); // the square of the level it is looked for in
inline bool usable(GameObject* o) { using enum GameObjectClassType; return o->m_classType == Effect || o->m_classType == Animated || o->m_classType == Enhanced; }
}

// One flight of the real game: how the level went on, step by step, and the player in it.
class Recording {
public:
    struct Place {                                                   // of an object that moves or is switched
        double x, y, xOffset, yOffset, xPlain, yPlain, turnX, turnY, xScale, yScale;
        float nodeX, nodeY, rotationX, rotationY, scaleX, scaleY;
        cocos2d::CCPoint last, box;
        int column, row;                                             // the square of the level it is looked for in
        bool hasBox, late, plainLate, off, offFor, gone, goneToo, flipX, flipY;
        bool operator==(Place const& o) const;
    };
    // Where something is, and from which step on. Most of a place stays as it was in the first one, so only the words that do not are kept.
    class Places {
    public:
        struct Entry { int first; Place second; };
        Places() { static std::atomic<uint64_t> all{0}; id = ++all; }
        uint64_t id;                                                 // no other one has it, not even later
        size_t size() const { return m_ticks.size(); }
        bool empty() const { return m_ticks.empty(); }
        int tick(size_t i) const { return m_ticks[i]; }
        Place place(size_t i) const {
            std::array<uint64_t, kWords> all; std::memcpy(all.data(), m_words.data(), sizeof all);
            auto from = m_words.data() + m_at[i];
            for (uint32_t b = m_which[i]; b; b &= b - 1) all[std::countr_zero(b)] = *from++;
            Place p; std::memcpy((void*)&p, all.data(), sizeof p); return p;
        }
        Entry operator[](size_t i) const { return {m_ticks[i], place(i)}; }
        Entry front() const { return (*this)[0]; }
        Entry back() const { return (*this)[size() - 1]; }
        void push_back(Entry const& e) {
            std::array<uint64_t, kWords> all{}; std::memcpy(all.data(), (void const*)&e.second, offsetof(Place, flipY) + 1);
            if (m_ticks.empty()) m_words.assign(all.begin(), all.end());
            uint32_t which = 0; const auto at = (uint32_t)m_words.size();
            for (size_t w = 0; w < kWords; ++w) if (all[w] != m_words[w]) { which |= 1u << w; m_words.push_back(all[w]); }
            m_ticks.push_back(e.first); m_at.push_back(at); m_which.push_back(which);
        }
        void trim() { m_ticks.shrink_to_fit(); m_at.shrink_to_fit(); m_which.shrink_to_fit(); m_words.shrink_to_fit(); }
        size_t bytes() const { return sizeof *this + m_ticks.capacity() * 12 + m_words.capacity() * 8; }
        struct Iterator { Places const* of; size_t i; Entry operator*() const { return (*of)[i]; } Iterator& operator++() { ++i; return *this; } bool operator!=(Iterator const& o) const { return i != o.i; } };
        Iterator begin() const { return {this, 0}; }
        Iterator end() const { return {this, size()}; }
        static std::shared_ptr<Places> none() { static const auto empty = std::make_shared<Places>(); return empty; } // never filled
    private:
        static constexpr size_t kWords = (sizeof(Place) + 7) / 8;
        static_assert(kWords <= 32);
        std::vector<int> m_ticks; std::vector<uint32_t> m_at, m_which; std::vector<uint64_t> m_words;
    };
    struct Thing { GameObject* object; int index; float reach; std::shared_ptr<Places> places; bool nearby = false; int met = -1; // when it was last near the player
        bool pulses = false; float scaleX = 1, scaleY = 1; };        // only its picture changes its size, which is this one here
    // One movement of things that the player takes along: which, by their place in `led`; the game's call that did it.
    struct Lead {
        std::shared_ptr<std::vector<int> const> things;
        std::vector<GroupCommandObject2> follows; float dt = 0;      // processPlayerFollowActions with these commands ...
        struct Part { double x, y, byX, byY; };
        std::vector<Part> parts; double x = 0, y = 0; bool lock = false, narrow = false; // ... or moveObjects; parts of it go along with the player's own movement
    };
    struct Shift { int before; int thing; double x, y; };            // what else has moved them, before which of these
    struct Step {
        double time[2] = {}; float inner = 0, update = 0, collide = 0, turn = 0; bool ignore = false, seen = false;
        bool settled = false;                                        // a frame has ended before this step
        int passed = 0;                                              // triggers the player has left behind before this step
        float x = 0, y = 0, ground[2] = {}, gravity[2] = {}; bool locked[2] = {};
        std::shared_ptr<std::vector<uint8_t>> world;
        std::vector<std::pair<int, uint64_t>> own;                   // what the level itself has changed of the player's
        std::vector<Lead> leads; std::vector<Shift> shifts, late;    // the last ones when the player has moved
        bool aims = false;                                           // a trigger has gone off that looks where the player is
    };
    // The same for all recordings of a part.
    struct Shared {
        std::vector<uint64_t> common;                                // what flights are stored against
        std::vector<GameObject*> gone;                               // switched off when the part begins
        std::vector<float> across, up;                               // where triggers go off when the player passes
        std::vector<std::pair<EffectGameObject*, float>> clicks;     // triggers that wait for the button, and from where on
        std::vector<int> led; std::vector<char> natural;             // things that move with the player; whether their square is where they are
        bool delayed = false;                                        // some of them later
        bool unsure = false;                                         // one of them has moved in a way that is not understood
        std::vector<EnhancedGameObject*> usable;                     // orbs, pads and portals
        std::vector<GameObject*> breakable;
        double clock[2] = {}, levelClock = 0; bool clocked = false;  // m_totalTime of the players and of the level at the start
        bool events = false;                                         // something waits for what happens to the player
        size_t memory = 0;                                           // what the game took up before
        int pulsing = 0;                                             // things that only their picture makes larger and smaller
        int passed(PlayerObject* p) const;
    };

    std::shared_ptr<Shared> shared;
    std::vector<Step> steps; int from = 0;                           // the first one is step `from`
    std::vector<Thing> things;
    std::vector<char> inputs;                                        // the button in every step; up after that
    int allowed = -1;                                                // the last step in which the player may set something off
    std::vector<char> buttons; std::vector<int> deaths; std::vector<gdp::ShotPtr> seen; // the player before every step, with `keep`
    bool keep = false;
    std::string problem;                                             // why it cannot be used

    // Where it branches off, for the ones made during a search: in step `allowed`, the play that has been in `before`
    // and does `down` with the button takes the place of the player.
    std::shared_ptr<Recording const> origin; gdp::ShotPtr before; bool down = false;
    int until = 1 << 30;                                             // flown up to there
    std::shared_ptr<Mark const> start;                               // and from there; else from the start of the part, with `inputs`
    std::vector<std::shared_ptr<Mark>> marks; int m_apart = 96;      // and how far apart, for the plain flight
    std::shared_ptr<Recording> longer, again;                        // the one this goes on with, or repeats to compare
    std::shared_ptr<Recording const> parent; int depth = 0;          // what it is compared with: complete
    std::vector<int> changed;                                        // things that are ever somewhere else than in `parent`
    int expectedAt = 0; gdp::ShotPtr expected;                       // the player as the search knows it at that step ...
    gdp::ShotPtr came;                                               // ... and as the flight has shown it
    bool wanted = false, refused = false, flown = false;
    bool whole = false;                                              // flown from the start: until `allowed`, with the play itself
    std::atomic<bool> known{false};                                  // up to the end of the part
    // The first step nobody has asked `course` for yet; kSaid is added once it is final. What has been said of a step has to stay true.
    static constexpr int kSaid = 1 << 30; mutable std::atomic<int> asked{0};
    std::atomic<uint64_t> kind{0}; uint64_t end = 0; int still = 0;  // see Flight::course; the second one once all has come to rest

    bool button(int tick) const;
    bool enter(PlayLayer* layer, int tick);                          // puts the play in, if this is the step
    void mark(PlayLayer* layer, int tick, bool down, double perStep); // at the end of a frame, if one is due
    int last() const { return from + (int)steps.size(); }

    // Called while the game runs. Steps count from the start of the part.
    void begin(PlayLayer* layer, std::vector<std::pair<GameObject*, int>> const& things); // the first one
    void like(Recording const& other);                               // the same part again
    void clear(Recording const& like);                               // to fly it once more
    void step(PlayLayer* layer, int tick, bool button);              // before the button is handled
    void finish();                                                   // it has landed
    void settle(std::shared_ptr<Recording const> const& plain);      // compares it with the others
    void append(Recording const& more);
    std::string strays(bool& world) const;                           // what is different before it leaves the one it branches off from
    std::string unlike(Recording const& real, int a, int b, bool& world) const; // what is different in these steps

    // From the hooks.
    void phase(PlayLayer* layer, float inner);
    void following(PlayLayer* layer, float dt, bool done);           // around GJBaseGameLayer::processPlayerFollowActions
    void moving(PlayLayer* layer, bool done);                        // around GJBaseGameLayer::processMoveActions
    void moves(PlayLayer* layer, cocos2d::CCArray* objects, double x, double y, bool lock, bool done); // around moveObjects
    void aimed() { if (auto s = now()) s->aims = true; }
    void updated(float dt) { if (auto s = now()) s->update = dt; }
    void collided(PlayLayer* layer, float dt, bool ignore);
    void turned(float dt) { if (auto s = now()) s->turn = dt; }
    void died(int killer) { if (const size_t i = m_tick - from; m_tick >= from && i < deaths.size() && !deaths[i]) deaths[i] = killer ? killer : -1; }
    bool placed() const;                                             // the plays are put in, not flown with their buttons: many exist only as a place and a state
    bool holds() const;                                              // what the player touches now does nothing to the level
    static Recording* active;                                        // the one that is being made

    Step const& at(int tick) const { return steps[std::clamp(tick - from, 0, (int)steps.size() - 1)]; }
    std::vector<int> const& cell(float x) const;                     // things that may come near there
private:
    int m_tick = 0; size_t m_stored = 0;
    std::vector<uint64_t> m_after;
    std::vector<std::vector<int>> m_cells; float m_left = 0;
    Step* now() { return m_tick >= from && m_tick - from < (int)steps.size() ? &steps[m_tick - from] : nullptr; }
    void index();
    std::vector<double> m_led; std::unordered_map<void*, std::shared_ptr<std::vector<int> const>> m_members;
    bool m_moves = false; std::vector<GroupCommandObject2 const*> m_locked; // while the game moves things; what goes along with the player
    void shifted(std::vector<Shift>& to, int before);
    std::shared_ptr<std::vector<int> const> const& members(cocos2d::CCArray* objects);
};

class Physics : public gdp::Game {
    using What = std::vector<int>;                                   // what a play does to the level: unique ids, the button, triggers passed
public:
    Physics(PlayLayer* layer, gdp::Simulator const& like, gdp::World const& world, std::shared_ptr<Recording const> plain);
    ~Physics() override;

    // Flies a recorded flight once more. True if every step comes out the same as in the game.
    bool check(std::shared_ptr<Recording const> const& flight);
    std::string const& report() const { return m_report; }
    bool unsure() const { return m_plain->shared->unsure; }          // things go along with the player in some other way
    bool hears() const { return m_plain->shared->events; }
    bool exact() const { return !m_wrong; }                          // so far
    int cut() const { return m_cut; }                                // ways that were not followed because there were too many
    std::string summary() const;

    void serveFor(std::chrono::microseconds time);                   // some work, in between frames

    // Flights that the real game has to make before the search can go on; none while there is something else to do.
    std::shared_ptr<Recording> wanted() const { return stuck() && !m_wanted.empty() && !m_faulty ? m_wanted.front() : nullptr; }
    void flown(double seconds, std::string const& problem = ""); // the first one has been made

    bool faulty() const { return m_faulty; }                         // flights from marks have gone wrong: start over without

    // From the hooks: what may not happen while a play is only tried.
    static Physics* active;
    // Where a player can touch an object again after having used it. Never again if it changes nothing about how a play goes
    // on; always if it is not in here, as it moves, or the level can lead back.
    bool amend() override;
    void measure();                                                  // works out `reaches` and `leaps`
    size_t m_memory = 0;                                             // and before the search
    std::set<int> m_sources;                                         // what a play can set off, by unique id
    std::set<GameObject*> m_astray;                                  // and what may be somewhere else because of that
    bool sources(GJBaseGameLayer* layer);                            // finds them; false if that is not clear
    bool m_follows = false; std::atomic<bool> m_varies{false};       // things that move are where the recording has them in every play; not so any more
    static inline std::unordered_map<GameObject*, Flight::Reach> reaches;
    std::string m_snapsText;                                         // for the report
    void snaps();                                                    // works out `joins`
    static inline std::unordered_map<GameObject*, float> joins;      // up to where a block that a player has snapped to still counts for the next one
    static inline std::vector<std::pair<float, float>> leaps; // between which x something can take a player to another place at once
    void died(GameObject* killer) { if (!m_dead) { m_dead = true; m_killer = killer ? killer->m_uniqueID : 0; } }
    void used(EnhancedGameObject* object, PlayerObject* player);
    void let(EnhancedGameObject* object) { m_noted.push_back(object); } // it may be marked as used in this step
    void broke(GameObject* object);
    void influenced(int uid) { m_influences.push_back(uid * 2 + m_second); } // the player has set something off
    // Those that only do something to the player, so a play that is only tried may set them off: reverse, rotate, speed.
    static bool mayTrigger(EffectGameObject* object) {
        const int id = object->m_objectID;
        return id == 1917 || id == 2900 || (id >= 200 && id <= 203) || id == 1334;
    }
    static bool aims(EffectGameObject* o) { return o->m_objectID == 901 && (o->m_targetPlayer1 || o->m_targetPlayer2) && !o->m_isDynamicMode; } // at the player, once
    static bool onlyLooks(int id);                                   // triggers that cannot change what a player can do
    static inline int touching = 0;                                  // a trigger that goes off now has been touched by the player

protected:
    gdp::ShotPtr advance(gdp::State const& s, bool button, int tick, bool keep, Seen& seen) override;
    bool moving() const override { return m_moving; }
public:
    gdp::ShotPtr moved(gdp::State const& s, std::array<float, 4> const& to) const override;
    bool usual(gdp::State const& before, gdp::State const& after, int tick) const override;
    void differs(gdp::Shot const& a, gdp::Shot const& b, Words& out) const override;
    void kept(gdp::Shot const& before, gdp::Shot const& after, Words& io) const override;
    gdp::ShotPtr overlaid(gdp::Shot const& s, std::pair<int, uint64_t> const* words, size_t count, uint64_t only) const override;
    // What has been learned so far about what tells plays apart, by name, and taken up again. It is only quicker: what is missing is found anew.
    static std::string learned();
    static void recall(std::string const& from);
    void sorts(gdp::Shot const& own, Words const& over, std::vector<uint64_t>& out) const override;
    void fill(gdp::Shot const& own, Words& io, Words const& more) const override;
    std::vector<uint64_t> members(int word) const override;
    bool tell(int word, uint64_t bits, gdp::Shot const& s, uint64_t other) override;
    std::string called(int word, uint64_t bits) const override;
    gdp::ShotPtr made(gdp::Shot const& origin, gdp::State const& example, gdp::State const& now, float y, Trail const* since) const override;
protected:
    bool ready(gdp::State const& s, bool button, int tick) override;

private:
    void open();                                                     // takes the level over ...
    void shut();                                                     // ... and leaves it as it was
    void load(Flight const& flight);
    gdp::ShotPtr store();
    void setWorld(int tick);
    void setThings(int tick);
    void put(int thing, Recording::Place const& p);
    void enter(std::shared_ptr<Recording const> const& level, int tick);
    void lead(int tick);                                             // the game moves what goes along with this player
    void step(int tick, bool button);
    std::shared_ptr<Recording> branch(std::shared_ptr<Recording const> const& level, int tick, What const& what, uint64_t aim = 0);
    What clicked(Flight const& flight) const;                        // what a press does to the level in the next step
    bool have(std::shared_ptr<Recording const> const& level, int tick, std::shared_ptr<Press const> const& presses); // or orders it
    void prepare(Recording& flight, std::shared_ptr<Recording const> const& source, int limit, bool whole);
    void rewind(Recording& level, bool button);                      // finds the play as it was before the last step
    bool waits(float x) const;                                       // whether the button does something to the level
    std::vector<std::string> compare(Flight const& real, std::map<std::string, int>& others);
    void press(bool down);
    void showMode(PlayerObject* p, gdp::Mode mode, bool mini);
    Recording::Step const& at(int tick) const { return m_level->at(tick); }
    std::vector<uint64_t> const& common() const { return m_plain->shared->common; }

    PlayLayer* m_layer; gdp::World const& m_world; std::shared_ptr<Recording const> m_plain, m_level;
    std::map<std::pair<Recording const*, std::pair<int, What>>, std::shared_ptr<Recording>> m_branches;
    std::vector<std::shared_ptr<Recording>> m_wanted; size_t m_room = 2000;
    What m_influences; bool m_second = false;
    std::shared_ptr<Press const> m_presses;
    int m_first = 0;
    std::unordered_map<int, gdp::Kind> m_kinds;                      // by unique id
    Seen* m_seen = nullptr;
    bool m_dead = false, m_moving = false; int m_killer = 0;
    std::vector<uint64_t> m_block;
    gdp::ShotPtr m_anchor; int m_anchorAt = 0; std::vector<char> m_since; // what was loaded last, and the button since
    Flight::Extra m_now; std::shared_ptr<Flight::Extra const> m_loaded;
    std::vector<EnhancedGameObject*> m_noted;

    // Things that move: where they have been put, for the ones that have been touched since `open`.
    struct Spot { uint64_t of = 0; int place = -1; bool moved = false; Recording::Place before; };
    std::vector<Spot> m_spots; std::vector<int> m_touched, m_cursor;
    std::unordered_map<std::shared_ptr<std::vector<int> const>, geode::Ref<cocos2d::CCArray>> m_groups; // things that are moved together
    std::vector<GameObject*> m_ours;                                 // put into one of these since `open`
    struct Gate { EffectGameObject* object; float x; };              // goes off when the player passes it
    std::vector<Gate> m_gates;

    // The level as it was before `open`.
    std::vector<EnhancedGameObject*> m_usable; std::vector<GameObject*> m_all;
    std::vector<std::pair<GameObject*, bool>> m_still;                // not among the things; whether it is switched off at first
    struct Before {
        std::vector<uint64_t> block; Flight::Extra extra; std::unique_ptr<GJGameState> state;
        std::vector<char> spent; std::vector<std::pair<GameObject*, int>> gone; std::vector<std::pair<GameObject*, cocos2d::CCPoint>> pushed; std::vector<unsigned> held; cocos2d::CCPoint ground[2]; bool performance, visible[2]; gdp::Mode mode[2]; bool mini[2];
    } m_before;
    std::string m_report; int m_wrong = 0, m_compared = 0, m_cut = 0, m_flights = 0, m_marked = 0, m_longer = 0, m_repeated = 0, m_unlike = 0, m_worlds = 0; bool m_faulty = false; long long m_flownSteps = 0; double m_loadTime = 0, m_placeTime = 0, m_playerTime = 0, m_storeTime = 0, m_placed = 0, m_parts[4] = {}; int m_timed = 0; bool m_timing = false; double m_checkTime = 0, m_flightTime = 0;
    double m_openTime = 0, m_shutTime = 0; int m_turns = 0; std::chrono::steady_clock::time_point m_began; // of `serveFor`
    std::map<std::string, int> m_others;
};
