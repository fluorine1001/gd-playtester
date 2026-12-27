#include "Dump.hpp"
#include <algorithm>
#include <sstream>

namespace gdp {
namespace {

// Every value of the format is written and read by the same function.
struct Writer {
    std::ostream& out;
    template <class T> void operator()(T const& v) { if constexpr (std::is_enum_v<T>) out << ' ' << (int)v; else out << ' ' << +v; }
};
struct Reader {
    std::istream& in;
    template <class T> void operator()(T& v) {
        if constexpr (std::is_floating_point_v<T>) in >> v;
        else { long long n = 0; in >> n; v = (T)n; }
    }
};

template <class F> void each(F& f, auto& o) requires requires { o.slopeUp; } {
    f(o.uid); f(o.kind); f(o.x); f(o.y); f(o.w); f(o.h); f(o.angle); f(o.radius); f(o.oriented); f(o.oneWay); f(o.noBounds); f(o.flipped);
    f(o.slopeUp); f(o.slopeCeiling); f(o.slopeHazard); f(o.speed); f(o.dashAngle); f(o.exitX); f(o.exitY); f(o.hasExit); f(o.change);
    f(o.reverse); f(o.flippedSide); f(o.forceX); f(o.forceY); f(o.toSideways); f(o.toLeft); f(o.toFlipped); f(o.keepVy); f(o.addVy); f(o.players); f(o.held); f(o.heldFrom); f(o.keepX); f(o.keepY); f(o.multi);
}
template <class F> void each(F& f, auto& p) requires requires { p.robotTime; } {
    f(p.x); f(p.y); f(p.vy); f(p.floor); f(p.ceil); f(p.mode); f(p.speed); f(p.mini); f(p.flipped); f(p.grounded); f(p.rising); f(p.button);
    f(p.left); f(p.sideways); f(p.anchor);
}
template <class F> void each(F& f, auto& p) requires requires { p.angle; p.on; p.x; } { f(p.x); f(p.y); f(p.angle); f(p.on); }

} // namespace

void save(std::ostream& out, Dump const& d) {
    out.precision(9);
    Writer f{out};
    out << "playtester 1\ngame " << d.game << "\nlevel " << d.level << ' ' << d.from << ' ' << d.to << "\nnote " << d.note << '\n';
    out << "physics"; for (int i = 0; i < 5; ++i) { f(d.physics.jump[i]); f(d.physics.gravity[i]); f(d.physics.xSpeed[i]); } f(d.clickCost); f(d.physics.hangs); out << '\n';
    auto const& s = d.section;
    out << "section"; f(s.startTick); f(s.endX); f(s.endSideways); f(s.endLeft); f(s.endTurns); f(s.start.dual); f(d.world.vertical); f(d.world.sawsByMiddle); out << '\n';
    out << "player"; each(f, s.start.p1); out << "\nplayer"; each(f, s.start.p2); out << '\n';
    for (size_t t = 0, n; t < d.world.locks.size(); t += n) { // from, length, who
        for (n = 1; t + n < d.world.locks.size() && (d.world.locks[t + n] & 3) == (d.world.locks[t] & 3);) ++n;
        if (d.world.locks[t] & 3) out << "lock " << t << ' ' << n << ' ' << (d.world.locks[t] & 3) << '\n';
    }
    for (auto const& o : d.world.objects) { out << "object"; each(f, o); out << '\n'; }
    auto track = [&](Track const& t) { for (auto const& [tick, pose] : t.keys) { f(tick); each(f, pose); } out << '\n'; };
    for (size_t i = 0; i < d.world.tracks.size(); ++i) if (!d.world.tracks[i].keys.empty()) { out << "track " << i << ' ' << d.world.tracks[i].keys.size(); track(d.world.tracks[i]); }
    for (auto const& c : d.world.changes) out << "change " << c.settled << ' ' << c.onClick << '\n';
    for (size_t i = 0; i < d.world.effects.size(); ++i) for (auto const& e : d.world.effects[i]) { out << "effect " << i << ' ' << e.change << ' ' << e.track.keys.size(); track(e.track); }
    auto fly = [&](std::vector<Flown> const& steps) {
        for (auto const& p : steps) {
            out << "flown"; f(p.button); each(f, p.player); out << '\n';
            if (p.dual) { out << "other"; each(f, p.other); out << '\n'; }
        }
    };
    fly(d.flown);
    for (auto const& flight : d.flights) { out << "flight " << flight.note << '\n'; fly(flight.steps); }
}

bool load(std::istream& in, Dump& d) {
    std::string line, word;
    if (!std::getline(in, line) || line.rfind("playtester 1", 0) != 0) return false;
    int players = 0;
    while (std::getline(in, line)) {
        std::istringstream row(line);
        Reader f{row};
        row >> word;
        auto track = [&](Track& t) {
            size_t count = 0; row >> count;
            for (size_t i = 0; i < count && row; ++i) { int tick = 0; Pose p; f(tick); each(f, p); t.keys.push_back({tick, p}); }
        };
        if (word == "game") row >> d.game;
        else if (word == "level") row >> d.level >> d.from >> d.to;
        else if (word == "note") std::getline(row >> std::ws, d.note);
        else if (word == "physics") { for (int i = 0; i < 5; ++i) { f(d.physics.jump[i]); f(d.physics.gravity[i]); f(d.physics.xSpeed[i]); } f(d.clickCost); f(d.physics.hangs); }
        else if (word == "section") { auto& s = d.section; f(s.startTick); f(s.endX); f(s.endSideways); f(s.endLeft); f(s.endTurns); f(s.start.dual); f(d.world.vertical); f(d.world.sawsByMiddle); }
        else if (word == "player") each(f, players++ ? d.section.start.p2 : d.section.start.p1);
        else if (word == "lock") {
            size_t from = 0, length = 0; int who = 0; row >> from >> length >> who;
            if (from + length > 1'000'000) return false;
            d.world.locks.resize(std::max(d.world.locks.size(), from + length)); std::fill_n(d.world.locks.begin() + from, length, (uint8_t)who);
        }
        else if (word == "object") { d.world.objects.emplace_back(); each(f, d.world.objects.back()); d.world.tracks.emplace_back(); d.world.effects.emplace_back(); }
        else if (word == "track") { size_t i = 0; row >> i; if (i >= d.world.tracks.size()) return false; track(d.world.tracks[i]); }
        else if (word == "change") { d.world.changes.emplace_back(); f(d.world.changes.back().settled); f(d.world.changes.back().onClick); }
        else if (word == "effect") { size_t i = 0; row >> i; if (i >= d.world.effects.size()) return false; d.world.effects[i].emplace_back(); f(d.world.effects[i].back().change); track(d.world.effects[i].back().track); }
        else if (word == "flown") { auto& to = d.flights.empty() ? d.flown : d.flights.back().steps; to.emplace_back(); f(to.back().button); each(f, to.back().player); }
        else if (word == "other") { auto& to = d.flights.empty() ? d.flown : d.flights.back().steps; if (!to.empty()) { to.back().dual = true; each(f, to.back().other); } }
        else if (word == "flight") { d.flights.emplace_back(); std::getline(row >> std::ws, d.flights.back().note); }
    }
    return players == 2;
}

} // namespace gdp
