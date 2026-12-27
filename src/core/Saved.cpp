#include "Saved.hpp"
#include <cstring>
#include <type_traits>

namespace gdp {
namespace {

constexpr char kMagic[8] = {'g', 'd', 'p', 's', 'a', 'v', 'e', '\n'};
constexpr uint32_t kFormat = 1; // raise it when `each` changes; what is new is then read only `if (f.format >= ...)`

// Lists that may get new entries are stored by name. The order has to be that of the enums.
constexpr const char* kFactors[] = {"precision", "consistency", "speed", "rhythm", "reading", "traps", "endurance", "nerves"};
constexpr const char* kElements[] = {"sync", "flow", "control", "readability", "fairness", "balance", "variety", "fun"};
constexpr const char* kReasons[] = {"none", "harder", "unseen", "offbeat", "objects", "danger", "outside", "effort"};
static_assert(std::size(kFactors) == (size_t)Factor::Count && std::size(kElements) == (size_t)Element::Count && std::size(kReasons) == (size_t)Reason::Count);
template <size_t N> int indexOf(const char* const (&names)[N], std::string const& name) {
    for (size_t i = 0; i < N; ++i) if (name == names[i]) return (int)i;
    return -1;
}

uint64_t checksum(std::string const& data) {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : data) h = (h ^ c) * 1099511628211ull;
    return h;
}

// Every value of the format is written and read by the same function.
struct Writer {
    static constexpr bool reads = false;
    std::string out;
    uint32_t format = kFormat;
    bool ok = true;
    void raw(void const* p, size_t n) { out.append((char const*)p, n); }
    template <class T> requires(std::is_arithmetic_v<T> || std::is_enum_v<T>) void operator()(T const& v) { raw(&v, sizeof v); }
    void operator()(std::string const& s) { size(s.size()); raw(s.data(), s.size()); }
    size_t size(size_t n, size_t = 1) { (*this)((uint32_t)n); return n; }
};
struct Reader {
    static constexpr bool reads = true;
    std::string const& in;
    uint32_t format = kFormat;
    size_t at = 0;
    bool ok = true;
    void raw(void* p, size_t n) { if (n > in.size() - at) { ok = false; at = in.size(); return; } std::memcpy(p, in.data() + at, n); at += n; }
    template <class T> requires(std::is_arithmetic_v<T> || std::is_enum_v<T>) void operator()(T& v) {
        if constexpr (std::is_same_v<T, bool>) { uint8_t b = 0; raw(&b, 1); v = b != 0; } else raw(&v, sizeof v);
    }
    void operator()(std::string& s) { s.resize(size(0)); raw(s.data(), s.size()); }
    // How many entries follow; `least` bytes each, so that a damaged file cannot ask for more than it holds.
    size_t size(size_t, size_t least = 1) {
        uint32_t n = 0; (*this)(n);
        if (n > (in.size() - at) / least) { ok = false; return 0; }
        return n;
    }
};

template <class F> void each(F& f, auto& list, size_t least, auto&& one) {
    const size_t n = f.size(list.size(), least);
    if constexpr (F::reads) list.resize(n);
    for (auto& v : list) { if (!f.ok) return; one(v); }
}
template <class F> void numbers(F& f, auto& list) { each(f, list, sizeof(list[0]), [&](auto& v) { f(v); }); }
template <class F> void maybe(F& f, auto& value, auto&& one) {
    bool there = value.has_value(); f(there);
    if constexpr (F::reads) { if (there) value.emplace(); else value.reset(); }
    if (there) one(*value);
}
// A value for each name.
template <class F, size_t N> void named(F& f, const char* const (&names)[N], auto&& write, auto&& read) {
    const size_t n = f.size(N);
    for (size_t i = 0; i < n && f.ok; ++i) {
        std::string name = F::reads ? "" : names[i];
        f(name);
        if constexpr (F::reads) read(indexOf(names, name)); else write((int)i);
    }
}

template <class F> void events(F& f, auto& list) { each(f, list, 5, [&](auto& e) { f(e.kind); f(e.id); }); }

template <class F> void group(F& f, auto& g) {
    events(f, g.type); events(f, g.events); numbers(f, g.eventTicks);
    each(f, g.inputs, 14, [&](auto& i) { f(i.tick); f(i.press); f(i.early); f(i.late); f(i.free); });
    each(f, g.path, 12, [&](auto& p) {
        uint8_t flags = (uint8_t)(p.dual | p.button << 1 | p.mini << 2 | p.flipped << 3 | (p.transitions != 0) << 4);
        f(p.x); f(p.y); f(p.mode); f(p.speed); f(flags);
        if constexpr (F::reads) { p.x2 = p.y2 = 0; p.transitions = 0; p.dual = flags & 1; p.button = flags & 2; p.mini = flags & 4; p.flipped = flags & 8; }
        if (flags & 1) { f(p.x2); f(p.y2); }
        if (flags & 16) f(p.transitions);
    });
    f(g.exact); f(g.clicks); f(g.steps);
}

template <class F> void rating(F& f, auto& d) {
    f(d.rating); f(d.precision24h);
    double spare = 0;
    named(f, kFactors, [&](int i) { auto v = d.share[i]; f(v); }, [&](int i) { if constexpr (F::reads) f(i < 0 ? spare : d.share[i]); });
    each(f, d.inputs, 14 * 8 + 1, [&](auto& i) {
        f(i.time); f(i.window); f(i.cue); f(i.cueRhythm); f(i.cueReading); f(i.cueBoth); f(i.motor); f(i.endurance); f(i.nerves); f(i.second); f(i.unusual); f(i.trap); f(i.needed); f(i.press);
    });
    numbers(f, d.curve); f(d.peak); f(d.peakTick);
}

template <class F> void marks(F& f, auto& g) {
    auto mark = [&](auto& m) { f(m.known); f(m.value); f(m.worstTick); numbers(f, m.curve); };
    GameplayMark spare;
    named(f, kElements, [&](int i) { mark(g.marks[i]); }, [&](int i) { if constexpr (F::reads) mark(i < 0 ? spare : g.marks[i]); });
    f(g.engaged);
    const size_t n = f.size(g.pulls.size(), 16);
    for (size_t i = 0; i < n && f.ok; ++i) {
        typename Gameplay::Pull p{};
        std::string why;
        if constexpr (!F::reads) { p = g.pulls[i]; why = kReasons[(int)p.why]; }
        f(p.tick); f(why); f(p.log);
        if constexpr (F::reads) if (const int k = indexOf(kReasons, why); f.ok && k >= 0) { p.why = (Reason)k; g.pulls.push_back(p); }
    }
    each(f, g.signs, 12, [&](auto& s) { f(s.tick); f(s.clear); });
}

template <class F> void rated(F& f, auto& g) {
    group(f, g.play); rating(f, g.difficulty); marks(f, g.gameplay);
    f(g.check); f(g.checkPercent); f(g.drift); f(g.counted);
}

template <class F> void place(F& f, auto& s) {
    f(s.x); f(s.y); f(s.mode); f(s.speed); f(s.mini); f(s.dual); f(s.flipped); f(s.reverse); f(s.sideways); f(s.order); f(s.channel);
    f(s.mirror); f(s.resetCamera); f(s.freeMode); f(s.yVelocity); f(s.pass); f(s.own);
}

template <class F> void head(F& f, auto& i) {
    f(i.name); f(i.time); f(i.level); f(i.levelName); f(i.looks); f(i.game); f(i.from); f(i.to); f(i.types); f(i.rating); f(i.ratings);
}

template <class F> void body(F& f, auto& s) {
    f(s.began);
    maybe(f, s.part.start, [&](auto& at) { place(f, at); });
    maybe(f, s.part.end, [&](auto& at) { f(at.x); f(at.y); f(at.pass); });
    maybe(f, s.part.spare, [&](auto& at) { place(f, at); });
    f(s.part.from); f(s.part.to);
    numbers(f, s.percent); f(s.passRate); f(s.nerve); f(s.startTime); f(s.zones); f(s.complete); f(s.coarse); f(s.seconds); f(s.message);
    each(f, s.notes, 4, [&](auto& n) { f(n); });
    each(f, s.groups, 100, [&](auto& g) { rated(f, g); });
    maybe(f, s.attempt, [&](auto& g) { rated(f, g); });
}

// A piece of the file with its length and checksum in front.
void put(std::ostream& out, std::string const& data) {
    const uint64_t numbers[2] = {data.size(), checksum(data)};
    out.write((char const*)numbers, sizeof numbers);
    out.write(data.data(), (std::streamsize)data.size());
}
bool take(std::istream& in, std::string& data) {
    uint64_t numbers[2];
    if (!in.read((char*)numbers, sizeof numbers) || numbers[0] > (1ull << 31)) return false;
    data.clear();
    // Bit by bit: the length may be nonsense.
    for (uint64_t left = numbers[0]; left;) {
        const size_t n = (size_t)std::min<uint64_t>(left, 1 << 22), had = data.size();
        data.resize(had + n);
        if (!in.read(data.data() + had, (std::streamsize)n)) return false;
        left -= n;
    }
    return checksum(data) == numbers[1];
}

bool start(std::istream& in, uint32_t& format) {
    char magic[sizeof kMagic];
    return in.read(magic, sizeof magic) && !std::memcmp(magic, kMagic, sizeof magic) && in.read((char*)&format, sizeof format) && format >= 1 && format <= kFormat;
}
bool readHead(std::istream& in, SavedInfo& info, uint32_t& format) {
    std::string data;
    if (!start(in, format) || !take(in, data)) return false;
    Reader f{data, format};
    head(f, info);
    return f.ok;
}

// Whether the numbers that are used as places in lists are such places.
bool sound(RatedGroup const& g) {
    auto const& p = g.play;
    const int n = (int)p.path.size();
    if (p.steps < 0 || p.steps > n) return false;
    for (auto const& i : p.inputs) if (i.tick < 0) return false;
    return g.difficulty.peakTick >= 0 && g.check >= RatedGroup::Check::None && g.check <= RatedGroup::Check::Died;
}

} // namespace

void save(std::ostream& out, Saved const& saved) {
    out.write(kMagic, sizeof kMagic);
    out.write((char const*)&kFormat, sizeof kFormat);
    Writer h; head(h, saved.info); put(out, h.out);
    Writer b; body(b, saved); put(out, b.out);
}

bool load(std::istream& in, SavedInfo& info) {
    uint32_t format = 0;
    return readHead(in, info, format);
}

bool load(std::istream& in, Saved& saved) {
    uint32_t format = 0;
    std::string data;
    saved = {};
    if (!readHead(in, saved.info, format) || !take(in, data)) return false;
    Reader f{data, format};
    body(f, saved);
    if (!f.ok || f.at != data.size()) return false;
    for (auto const& g : saved.groups) if (!sound(g)) return false;
    return !saved.attempt || sound(*saved.attempt);
}

} // namespace gdp
