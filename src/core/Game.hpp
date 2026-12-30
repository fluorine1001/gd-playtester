// The game's own physics, for the search to go on with.
//
// What a step leads to is never worked out here: among millions of tried states even the smallest difference to the game would be
// found and made use of. The mod restores a real player, runs the game's own functions for one step and keeps the result.
//
// The game can only be used on its own thread. Other threads hand in what they want to try and wait, while the
// game's thread works through all of it in `serve`.
#pragma once
#include "Sim.hpp"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace gdp {

struct Shot; class Game;
// Steps that are known already (Region.hpp). A state whose shot belongs to one is never handed to the game.
struct Atlas {
    int clickCost = 0;                                      // for which `through` holds
    virtual ~Atlas() = default;
    // One step on. With `through`, a state that does not get to the end any more counts as dead.
    virtual void step(State& s, bool button, int tick, bool through, StepInfo& info) const = 0;
};

// A player as the game keeps it. What has been tried from here before is remembered.
struct Shot : std::enable_shared_from_this<Shot> {
    virtual ~Shot();
    virtual uint64_t course(int tick) const { (void)tick; return 0; } // tells apart plays for which the level goes on differently
    // Tells apart any two that can go on differently: everything the game keeps about the play.
    // The flight that shows how the level goes on for this play; 0: the one that has been there from the beginning. Each costs time.
    virtual uint64_t track() const { return 0; }
    virtual uint64_t exact() const { return (uint64_t)(uintptr_t)this; }
    // The same without what the game only remembers of the way here, such as when the last jump was or at which angle the icon
    // is. Two plays alike in this hardly ever go on differently; whether they can is never taken for granted, they are only tried last.
    virtual uint64_t alike() const { return exact(); }
    // For plays that only differ in where they are (Region.hpp): what decides how it goes on where nothing can be touched, without the
    // place; and what it has used, which only counts where that can be touched again by a player who is at `x` along the level or further.
    virtual uint64_t loose() const { return alike(); }
    virtual uint64_t stance() const { return loose(); } // also without how fast it goes up or down
    virtual uint64_t behind(float x) const { (void)x; return 0; }
    virtual uint64_t spent(float x) const { return behind(x); } // the same, but not how far from the middle it has landed on a block
    // Only those of them that a player at `x`, somewhere between the heights `lo` and `hi`, may touch in the next step.
    virtual uint64_t around(float x, float lo, float hi) const { (void)lo; (void)hi; return behind(x); }
    virtual Atlas const* atlas() const { return nullptr; }
    struct Ahead;
    mutable std::unique_ptr<Ahead> ahead[2];
};

struct Shot::Ahead {
    State s; StepInfo info;
    static inline std::atomic<int> count{0};
    Ahead(State const& s, StepInfo const& info) : s(s), info(info) { ++count; }
    Ahead(Ahead const& o) : s(o.s), info(o.info) { ++count; }
    ~Ahead() { --count; }
};

class Game {
public:
    // `State::shot` says where to go on; `s` ends up `steps` later, or where the player dies. Only the state after the
    // last step can be gone on from, or every one with `all`. `through`: only what gets to the end is of interest, see Atlas.
    struct Try { State* s; bool button; int tick, steps; bool all = false; bool through = false; };
    // Called on the thread of the game after every step, also a deadly one; false ends this try: (which one, step
    // within it, what happened).
    using After = std::function<bool(size_t, int, StepInfo const&)>;

    explicit Game(Simulator const& like) : m_like(like) { m_like.game = nullptr; m_like.clickCost = 0; }
    virtual ~Game() = default;
    // Between two searches: whether something assumed about the level has turned out wrong. It is put right then, and the search has to be
    // done again, because it may have taken plays for the same that are not.
    virtual bool amend() { return false; }

    // For other threads. After `close` nothing moves any more: every play counts as over.
    void fly(Try* tries, size_t count, After const& after);
    void step(State& s, bool button, int tick, StepInfo& info); // clicks are not counted here
    static inline thread_local int ahead = 1;              // how many steps the button is going to stay like that; flown at once
    void close();
    bool closed() const { return m_closed; }
    // The same play at another height; none if more hangs on the height than where the player is. For any thread.
    ShotPtr lifted(State const& s, float y) const { return moved(s, {y, s.p1.x, s.p2.y, s.p2.x}); }
    // The same with both players put somewhere: `to` is across and along for the first, then for the second.
    virtual ShotPtr moved(State const& s, std::array<float, 4> const& to) const { (void)s; (void)to; return nullptr; }
    // Whether a step has done nothing but move the player, so that others can take it over.
    virtual bool usual(State const& before, State const& after, int tick) const { (void)before; (void)after; (void)tick; return false; }
    // A play that has made such steps since `origin`, put together: as `example` at the height `y`, as far along and as late as `now`,
    // with what `origin` has behind it. `since`: when the button has changed on the way.
    struct Trail {
        int tick; bool down; std::shared_ptr<Trail const> before;
        Trail(int tick, bool down, std::shared_ptr<Trail const> before) : tick(tick), down(down), before(std::move(before)) {}
        // What the game has made of it, so that all plays with this trail share that.
        mutable std::mutex busy; mutable std::shared_ptr<void const> own;
    };
    virtual ShotPtr made(Shot const& origin, State const& example, State const& now, float y, Trail const* since) const {
        (void)origin; (void)example; (void)now; (void)y; (void)since; return nullptr;
    }

    // What plays that are taken for the same differ in, without knowing what it is for: numbered pieces of what the game keeps about a player.
    // Where the player is and how it is turned is not among them. The search tries in the game whether they change anything (Region.cpp).
    using Words = std::vector<std::pair<int, uint64_t>>;
    virtual void differs(Shot const& a, Shot const& b, Words& out) const { (void)a; (void)b; out.clear(); } // as they are in `b`
    virtual void kept(Shot const& before, Shot const& after, Words& io) const { (void)before; (void)after; io.clear(); } // what this step has not written over
    virtual ShotPtr overlaid(Shot const& s, std::pair<int, uint64_t> const* words, size_t count, uint64_t only = ~0ull) const { (void)s; (void)words; (void)count; (void)only; return nullptr; } // `only`: these bits of them
    // What sort of difference each of these makes to `own`: which member, and roughly from what to what. In order.
    virtual void sorts(Shot const& own, Words const& over, std::vector<uint64_t>& out) const { (void)own; out.clear(); for (auto const& o : over) out.push_back((uint64_t)o.first); }
    virtual void fill(Shot const& own, Words& io, Words const& more) const { (void)own; (void)io; (void)more; } // members in which the words in `io` are like `own` take what `more` has
    virtual std::vector<uint64_t> members(int word) const { (void)word; return {}; } // which bits of it belong together
    virtual bool tell(int word, uint64_t bits, Shot const& s, uint64_t other) { (void)word; (void)bits; (void)s; (void)other; return false; } // seen in `s`, which goes otherwise with `other`;  // from now on plays that differ in it are never the same; false if that was so already
    virtual std::string called(int word, uint64_t bits) const { (void)bits; return std::to_string(word); }

    // For the thread of the game: works until `until`, and waits for more to do as long as there is time.
    void serve(std::chrono::steady_clock::time_point until);
    // Whether what the game does in one step depends on anything but how the player moves: every step of a search is compared
    // with the ones before it that began alike at another place. Tells how many steps a table of them could take over.
    static inline bool study = false;
    std::string motions() const;
    long long steps() const { return m_steps; }
    long long looked() const { return m_looked; }          // steps taken from an atlas
    double busy() const { return m_seconds; }              // spent on them
    double idle() const { return m_idle; }                 // spent on waiting for something to do

protected:
    // What the game shows after a step.
    struct Seen {
        Player p1, p2; bool dual = false, dead = false; int killer = 0;
        std::array<Event, 8> events; int count = 0;        // as in StepInfo; a jump is an event, too
        void add(EventKind k, int id) { if (count < (int)events.size()) events[count++] = {k, id}; }
    };
    // Goes one step on from `s.shot`, or from the player as it is if that is `live()`. With `keep`, the result has to
    // last: it is stored as a new shot. Without it, the next call goes on from it.
    virtual ShotPtr advance(State const& s, bool button, int tick, bool keep, Seen& seen) = 0;
    virtual bool moving() const { return false; }          // going from one step to another takes time
    // False if something has to happen before the game can go on from `s`. Whoever asked waits until `resume`.
    virtual bool ready(State const& s, bool button, int tick) { (void)s; (void)button; (void)tick; return true; }
    void resume();                                         // on the thread of the game: looks at everything again
    bool stuck() const { return m_stuck; }                 // `serve` has ended because nothing at all is ready
    static ShotPtr const& live();

private:
    struct Work { Try* tries; size_t count, next = 0, over = 0; int stage = 0, step = 0; bool held = false; After const* after; std::vector<char> ended; std::atomic<bool> done{false}; };
    int under(Player const& p, int tick, Activations const& acts) const;
    void single(State& s, bool button, int tick, bool keep, StepInfo& info);
    bool piece(Work& w);                                   // does a little of it; true when it is done
    Simulator m_like;                                      // the level, for what to call things; it takes no steps
    std::mutex m_mutex; std::condition_variable m_asked;
    std::vector<Work*> m_works; std::atomic<int> m_waiting{0}; std::atomic<bool> m_closed{false};
    struct Outcome { double vy = 0; float dx = 0, dy = 0, spread = 0; uint32_t flags = 0; bool touched = false; long long times = 0; };
    std::unordered_map<uint64_t, std::vector<Outcome>> m_motions[8];
    void note(State const& before, State const& after, bool button, Seen const& seen);
    std::deque<std::weak_ptr<Shot const>> m_stored;        // where steps are remembered, the oldest first
    int m_at = 0; bool m_stuck = false;
    std::atomic<long long> m_steps{0}, m_looked{0}; double m_seconds = 0, m_idle = 0;
    friend struct Shot;
    static inline std::mutex m_known[64];
    static std::mutex& known(Shot const* s) { return m_known[(reinterpret_cast<uintptr_t>(s) >> 6) % 64]; }
};

} // namespace gdp
