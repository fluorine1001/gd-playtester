#include "Profile.hpp"
#include <Geode/Geode.hpp>
#ifdef GEODE_IS_WINDOWS
#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <set>
#include <thread>
#include <vector>
#include <Windows.h>

namespace {
constexpr size_t kDeep = 1536;                                       // words of the stack that are looked at

struct Sampler {
    HANDLE thread = nullptr; uintptr_t top = 0;
    std::atomic<bool> ended{false}; std::thread worker;
    std::map<uintptr_t, int> self, within; int samples = 0;

    // The beginning of the function around an address, also for one that the compiler has cut into pieces.
    static uintptr_t functionAt(uintptr_t at) {
        DWORD64 base = 0;
        auto f = RtlLookupFunctionEntry(at, &base, nullptr);
        if (!f) return at & ~(uintptr_t)0xFFF;
        for (int n = 0; n < 8; ++n) {
            auto info = reinterpret_cast<uint8_t const*>(base + f->UnwindData);
            if (!(info[0] >> 3 & UNW_FLAG_CHAININFO)) break;
            f = reinterpret_cast<PRUNTIME_FUNCTION>(const_cast<uint8_t*>(info + 4 + ((info[2] + 1) & ~1) * 2));
        }
        return base + f->BeginAddress;
    }
    static std::string nameOf(uintptr_t at) {
        HMODULE module = nullptr; char path[MAX_PATH] = "";
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(at), &module)) return "hook";
        GetModuleFileNameA(module, path, MAX_PATH);
        const char* name = std::strrchr(path, '\\');
        return fmt::format("{}+{:x}", name ? name + 1 : path, at - reinterpret_cast<uintptr_t>(module));
    }
    // Whether a word on the stack is where a function goes on after a call.
    static bool returns(uintptr_t at, uintptr_t from, uintptr_t to) {
        if (at < from + 8 || at >= to) return false;
        auto p = reinterpret_cast<uint8_t const*>(at);
        if (p[-5] == 0xE8) return true;
        for (int n : {2, 3, 4, 6, 7}) if (p[-n] == 0xFF && (p[1 - n] >> 3 & 7) == 2) return true;
        return false;
    }
    static std::pair<uintptr_t, uintptr_t> code(HMODULE module) {
        auto base = reinterpret_cast<uintptr_t>(module);
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS const*>(base + reinterpret_cast<IMAGE_DOS_HEADER const*>(base)->e_lfanew);
        auto section = IMAGE_FIRST_SECTION(nt);
        for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
            if (!std::memcmp(section->Name, ".text", 6)) return {base + section->VirtualAddress, base + section->VirtualAddress + section->Misc.VirtualSize};
        return {0, 0};
    }

    void run() {
        HMODULE own = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(&Sampler::nameOf), &own);
        const auto game = code(GetModuleHandleA(nullptr)), mod = code(own);
        std::vector<uintptr_t> stack(kDeep);
        while (!ended) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (!profile::busy) continue;
            CONTEXT c{}; c.ContextFlags = CONTEXT_CONTROL; size_t deep = 0;
            // Nothing here may wait for the other thread or allocate anything while that one stands still.
            if (SuspendThread(thread) == (DWORD)-1) continue;
            const bool known = GetThreadContext(thread, &c);
            if (known && c.Rsp < top) { deep = std::min(kDeep, (top - c.Rsp) / 8); std::memcpy(stack.data(), reinterpret_cast<void const*>(c.Rsp), deep * 8); }
            ResumeThread(thread);
            if (!known) continue;
            ++samples;
            const auto here = functionAt(c.Rip);
            ++self[here];
            std::set<uintptr_t> seen{here};
            for (size_t i = 0; i < deep; ++i) if (returns(stack[i], game.first, game.second) || returns(stack[i], mod.first, mod.second)) seen.insert(functionAt(stack[i]));
            for (auto f : seen) ++within[f];
        }
    }
};
Sampler* s_sampler = nullptr;
}

void profile::start() {
    if (s_sampler) return;
    auto s = s_sampler = new Sampler();
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s->thread, 0, FALSE, DUPLICATE_SAME_ACCESS)) { delete s; s_sampler = nullptr; return; }
    s->top = reinterpret_cast<uintptr_t>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
    s->worker = std::thread([s] { s->run(); });
}

std::string profile::stop() {
    auto s = std::exchange(s_sampler, nullptr);
    if (!s) return "";
    s->ended = true; s->worker.join(); CloseHandle(s->thread);
    auto list = [&](std::map<uintptr_t, int> const& all) {
        std::vector<std::pair<int, uintptr_t>> most;
        for (auto const& [f, n] : all) most.push_back({n, f});
        std::sort(most.rbegin(), most.rend());
        std::string out;
        for (size_t i = 0; i < std::min<size_t>(most.size(), 60); ++i) out += fmt::format(" {} {:.2f}%", Sampler::nameOf(most[i].second), most[i].first * 100. / std::max(1, s->samples));
        return out;
    };
    auto out = fmt::format("{} samples; in the function itself:{}; with what it calls:{}", s->samples, list(s->self), list(s->within));
    delete s;
    return out;
}
#else
void profile::start() {}
std::string profile::stop() { return ""; }
#endif
