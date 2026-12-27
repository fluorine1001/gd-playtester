#include "Game.hpp"
#include <thread>

namespace gdp {
namespace {
constexpr int kMostStored = 150'000;  // steps remembered, some 200 MB

// Most answers take less time than putting a thread to sleep and waking it up.
template <class Ready> bool soon(Ready const& ready) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(60);
    do { for (int i = 0; i < 8; ++i) { if (ready()) return true; std::this_thread::yield(); } } while (std::chrono::steady_clock::now() < until);
    return ready();
}
}

// Long chains must not be taken down by recursion. `ahead` is only touched with the lock: another thread can still get hold of
// a shot that nobody else seems to have, through the list of what is stored.
Shot::~Shot() {
    std::vector<std::unique_ptr<Ahead>> rest;
    for (auto& a : ahead) if (a) rest.push_back(std::move(a));
    while (!rest.empty()) {
        const ShotPtr s = std::move(rest.back()->s.shot); rest.pop_back();
        if (!s || s.use_count() != 1) continue;
        std::lock_guard lock(Game::known(s.get()));
        for (auto& a : s->ahead) if (a) rest.push_back(std::move(a));
    }
}

ShotPtr const& Game::live() { static const ShotPtr shot = std::make_shared<Shot>(); return shot; }

// The object that a player stands on, by where it is; 0 for the ground.
int Game::under(Player const& p, int tick, Activations const& acts) const {
    int found = 0; float closest = 4;
    const float foot = p.y - p.half() * p.dir();
    m_like.world->around(p.x, p.y, tick, acts, p.sideways, [&](Object const& o) {
        if ((o.kind != Kind::Solid && o.kind != Kind::Breakable && o.kind != Kind::Slope) || std::fabs(o.x - p.x) > o.w / 2 + p.half()) return;
        const float off = o.kind == Kind::Slope ? (std::fabs(foot - o.y) <= o.h / 2 + 1 ? 2.f : 99.f) : std::fabs(foot - (o.y + o.h / 2 * p.dir()));
        if (off < closest) { closest = off; found = o.kind == Kind::Slope ? o.uid : o.surface; }
    });
    return found;
}

void Game::single(State& s, bool button, int tick, bool keep, StepInfo& info) {
    // Nothing here comes from the simulation. What the game does not show stays as it was.
    Seen seen;
    seen.p1 = s.p1; seen.p2 = s.p2;
    seen.p1.button = seen.p2.button = button;
    ShotPtr shot = advance(s, button, tick, keep, seen);
    ++m_steps;
    const State before = s;
    s.p1.button = s.p2.button = button;
    auto put = [&](Player& p, Player const& g) {
        const auto used = p.used; const auto usedPos = p.usedPos;
        const Player was = p;
        p = g;
        p.used = used; p.usedPos = usedPos; p.surface = was.surface; p.strain = was.strain; p.wait = was.wait; p.dead = false;
        // For how long a robot has been going up, and whether something has been stood on since the last jump.
        p.robotTime = g.mode == Mode::Robot && g.rising ? (was.rising ? was.robotTime : 0) + 0.9f / kTps * 6 : 0;
        p.robotReleased = g.rising && (was.robotReleased || !button);
        p.stood = g.grounded || (was.stood && was.mode == g.mode && was.flipped == g.flipped);
        if (g.grounded) p.surface = under(p, tick, s.acts);
    };
    s.dual = seen.dual;
    put(s.p1, seen.p1);
    if (s.dual) put(s.p2, seen.p2);
    s.turns = before.turns;
    if (s.p1.left != before.p1.left || s.p1.sideways != before.p1.sideways) s.turns += s.turns < 255;
    s.p1.strain = before.p1.strain; s.p1.wait = before.p1.wait;
    s.acts = before.acts;
    info = {};
    auto use = [&](Player& p, int uid) {
        if (std::find(p.used.begin(), p.used.end(), uid) != p.used.end()) return;
        p.used[p.usedPos] = uid; p.usedPos = (uint8_t)((p.usedPos + 1) % p.used.size());
    };
    for (int i = 0; i < seen.count; ++i) {
        Event e = seen.events[i];
        if (e.kind == EventKind::Jump || e.kind == EventKind::Flip) e.id = before.p1.surface; // where from, or where to
        else if (e.kind == EventKind::SpiderJump) e.id = s.p1.surface;
        info.events[info.count++] = e;
        info.transitions += e.kind == EventKind::Portal;
        const int uid = e.id < 0 ? -e.id - 1 : e.id;
        if (e.kind == EventKind::Trigger) { for (auto const& o : m_like.world->objects) if (o.uid == uid && o.change >= 0) s.acts.add(o.change, tick); }
        else if (e.kind == EventKind::Orb || e.kind == EventKind::Pad || e.kind == EventKind::Teleport) use(e.id < 0 ? s.p2 : s.p1, uid);
    }
    m_like.world->forget(s.p1, tick, s.acts); if (s.dual) m_like.world->forget(s.p2, tick, s.acts);
    info.killer = seen.killer;
    if (const int area = seen.dead ? 0 : m_like.forbidden(s, tick)) { seen.dead = true; info.killer = area; }
    if (seen.dead) s.p1.dead = true;
    if (study) note(before, s, button, seen);
    s.shot = std::move(shot);
}

static uint32_t manner(Player const& p) {
    return (uint32_t)p.mode | (uint32_t)p.speed << 4 | (uint32_t)p.mini << 8 | (uint32_t)p.flipped << 9 | (uint32_t)p.grounded << 10 | (uint32_t)p.rising << 11 | (uint32_t)p.boosted << 12
        | (uint32_t)p.buffered << 13 | (uint32_t)p.fresh << 14 | (uint32_t)p.dashing << 15 | (uint32_t)p.onSlope << 16 | (uint32_t)p.left << 17 | (uint32_t)p.sideways << 18;
}

void Game::note(State const& before, State const& after, bool button, Seen const& seen) {
    Player const &a = before.p1, &b = after.p1;
    uint64_t h = (uint64_t)manner(a) | (uint64_t)a.button << 32 | (uint64_t)button << 33 | (uint64_t)before.dual << 34;
    for (uint64_t v : {std::bit_cast<uint64_t>(a.vy == 0 ? 0. : a.vy), (uint64_t)std::bit_cast<uint32_t>(a.robotTime) | (uint64_t)std::bit_cast<uint32_t>(a.dash) << 32, (uint64_t)std::bit_cast<uint32_t>(a.slopeVy)}) {
        h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); h = (h ^ h >> 32) * 0xff51afd7ed558ccdull; h ^= h >> 29;
    }
    bool touched = seen.dead || a.grounded != b.grounded || a.mode != b.mode || a.speed != b.speed || a.mini != b.mini || a.floor != b.floor || a.ceil != b.ceil;
    for (int i = 0; i < seen.count; ++i) touched |= seen.events[i].kind != EventKind::Jump && seen.events[i].kind != EventKind::Flip;
    const float dx = b.x - a.x, dy = b.y - a.y; const uint32_t flags = manner(b);
    auto& all = m_motions[(int)a.mode & 7][h];
    for (auto& o : all) if (o.touched == touched && o.flags == flags && (seen.dead || (o.vy == b.vy && std::fabs(o.dy - dy) < 0.001f && std::fabs(o.dx - dx) < 0.001f))) {
        ++o.times; o.spread = std::max(o.spread, std::fabs(o.dy - dy)); return;
    }
    if (all.size() < 32) all.push_back({b.vy, dx, dy, 0, flags, touched, 1}); else ++all.back().times;
}

std::string Game::motions() const {
    std::string out;
    for (int m = 0; m < 8; ++m) {
        if (m_motions[m].empty()) continue;
        long long steps = 0, usual = 0, touched = 0, odd = 0, split = 0; float spread = 0; std::string odds;
        for (auto const& [h, all] : m_motions[m]) {
            Outcome const* main = nullptr;
            for (auto const& o : all) { steps += o.times; if (!o.touched && (!main || o.times > main->times)) main = &o; }
            for (auto const& o : all) {
                if (&o == main) { usual += o.times; spread = std::max(spread, o.spread); }
                else if (o.touched) touched += o.times;
                else {
                    odd += o.times; ++split;
                    char text[200];
                    if (split <= 4) { std::snprintf(text, sizeof text, " [dy %.5f vy %.5f flags %x x%lld, usual dy %.5f vy %.5f flags %x x%lld]", o.dy, o.vy, o.flags, o.times, main->dy, main->vy, main->flags, main->times); odds += text; }
                }
            }
        }
        char text[260];
        std::snprintf(text, sizeof text, "; motion %s: %lld steps, %zu ways to begin, %lld as usual (dy within %.6f), %lld with contact, %lld different without (%lld kinds)",
            modeName((Mode)m), steps, m_motions[m].size(), usual, spread, touched, odd, split);
        out += text + odds;
    }
    return out;
}

bool Game::piece(Work& w) {
    auto one = [&](size_t i, int k, bool keep) {
        Try& t = w.tries[i];
        StepInfo info;
        single(*t.s, t.button, t.tick + k, keep, info);
        if (!(*w.after)(i, k, info) || t.s->dead()) { w.ended[i] = 1; return false; }
        return k + 1 < t.steps;
    };
    if (!moving()) {
        for (int n = 0; n < 32 && w.next < w.count; ++n, ++w.next) {
            Try const& t = w.tries[w.next];
            // A try that is ended early is only of use for what it has shown, so only the last step has to last.
            do { if (!ready(*t.s, t.button, t.tick + w.step)) { w.held = true; return false; } } while (w.step++, one(w.next, w.step - 1, t.all || w.step == t.steps));
            w.step = 0;
        }
        return w.next >= w.count;
    }
    // All of them one step on, then the next one: so everything that moves has to be moved only once.
    for (int n = 0; n < 32;) {
        if (w.next >= w.count) { w.next = 0; ++w.stage; if (!w.over) return true; w.over = 0; }
        Try const& t = w.tries[w.next];
        if (!w.ended[w.next] && w.stage < t.steps) { if (!ready(*t.s, t.button, t.tick + w.stage)) { w.held = true; return false; } w.over += one(w.next, w.stage, true); ++n; }
        ++w.next;
    }
    return false;
}

void Game::serve(std::chrono::steady_clock::time_point until) {
    using Clock = std::chrono::steady_clock;
    std::unique_lock lock(m_mutex);
    m_stuck = false;
    while (!m_closed) {
        if (m_works.empty()) {
            const auto since = Clock::now();
            lock.unlock();
            soon([&] { return m_waiting > 0 || m_closed; });
            lock.lock();
            const bool asked = m_asked.wait_until(lock, until, [&] { return !m_works.empty() || m_closed; });
            m_idle += std::chrono::duration<double>(Clock::now() - since).count();
            if (!asked || m_closed) break;
        }
        // What starts at the same step or soon after it.
        auto after = [&](Work const* w) { const int d = w->tries[0].tick - m_at; return d >= 0 ? d : d + (1 << 28); };
        Work* w = *std::min_element(m_works.begin(), m_works.end(), [&](Work const* a, Work const* b) { return a->held != b->held ? b->held : after(a) < after(b); });
        if (w->held) { m_stuck = true; break; }
        lock.unlock();
        const auto begin = Clock::now();
        m_at = w->tries[0].tick;
        const bool done = piece(*w);
        const auto now = Clock::now();
        m_seconds += std::chrono::duration<double>(now - begin).count();
        lock.lock();
        if (done) { std::erase(m_works, w); --m_waiting; w->done = true; w->done.notify_one(); }
        if (now >= until) break;
    }
}

void Game::resume() {
    std::lock_guard lock(m_mutex);
    for (Work* w : m_works) w->held = false;
}

void Game::fly(Try* tries, size_t count, After const& after) {
    if (!count) return;
    if (tries[0].s->shot->atlas()) { // all of one search are
        for (size_t i = 0; i < count && !m_closed; ++i) {
            Try& t = tries[i];
            for (int k = 0; k < t.steps; ++k) {
                StepInfo info;
                t.s->shot->atlas()->step(*t.s, t.button, t.tick + k, t.through, info); ++m_looked;
                if (!after(i, k, info) || t.s->dead()) break;
            }
        }
        if (m_closed) for (size_t i = 0; i < count; ++i) tries[i].s->p1.dead = true;
        return;
    }
    Work w; w.tries = tries; w.count = count; w.after = &after; w.ended.assign(count, 0);
    bool asked = false;
    {
        std::lock_guard lock(m_mutex);
        if (!m_closed) { asked = true; m_works.push_back(&w); if (!m_waiting++) m_asked.notify_one(); }
    }
    if (asked) {
        if (!soon([&] { return w.done.load(); })) w.done.wait(false);
        std::lock_guard lock(m_mutex); // whoever has set it is through with `w`
    }
    if (m_closed) for (size_t i = 0; i < count; ++i) tries[i].s->p1.dead = true;
}

void Game::close() {
    std::lock_guard lock(m_mutex);
    m_closed = true;
    for (Work* w : m_works) { w->done = true; w->done.notify_one(); }
    m_works.clear(); m_waiting = 0;
    m_asked.notify_all();
}

void Game::step(State& s, bool button, int tick, StepInfo& info) {
    if (auto const* atlas = s.shot->atlas()) { atlas->step(s, button, tick, false, info); ++m_looked; if (m_closed) s.p1.dead = true; return; }
    const uint8_t strain = s.p1.strain, wait = s.p1.wait;
    auto known = [&] {
        State next;
        {
            std::lock_guard lock(Game::known(s.shot.get()));
            auto const& a = s.shot->ahead[button];
            if (!a) return false;
            info = a->info; next = a->s;
        }
        s = std::move(next); // may give up the shot, which needs the locks
        return true;
    };
    if (!known()) {
        const int most = std::clamp(ahead, 1, 16);
        std::vector<Shot::Ahead> steps; steps.reserve(most);
        State t = s;
        Try one{&t, button, tick, most, true};
        fly(&one, 1, [&](size_t, int, StepInfo const& i) { steps.emplace_back(t, i); return true; });
        if (steps.empty()) { s.p1.dead = true; info = {}; return; } // closed
        while (Shot::Ahead::count > kMostStored) {
            ShotPtr first;
            { std::lock_guard lock(m_mutex); if (m_stored.empty()) break; first = m_stored.front().lock(); m_stored.pop_front(); }
            if (first) {
                std::unique_ptr<Shot::Ahead> gone[2]; // what hangs on it goes without the lock
                std::lock_guard lock(Game::known(first.get()));
                for (int b = 0; b < 2; ++b) gone[b] = std::move(first->ahead[b]);
            }
        }
        ShotPtr at = s.shot;
        std::vector<std::weak_ptr<Shot const>> added;
        for (auto const& a : steps) {
            {
                std::lock_guard lock(Game::known(at.get()));
                if (!at->ahead[button]) { at->ahead[button] = std::make_unique<Shot::Ahead>(a); added.push_back(at); }
            }
            if (a.s.dead()) break;
            at = a.s.shot;
        }
        { std::lock_guard lock(m_mutex); m_stored.insert(m_stored.end(), added.begin(), added.end()); }
        info = steps[0].info; s = steps[0].s;
    }
    s.p1.strain = strain; s.p1.wait = wait;
}

} // namespace gdp
