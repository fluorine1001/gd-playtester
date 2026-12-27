#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace gdp {

// Threads that work on many short tasks in a row, together with the one that asks.
class Crew {
    std::vector<std::thread> m_threads;
    std::atomic<int> m_task{0}, m_next{0}, m_busy{0};
    std::atomic<bool> m_quit{false};
    std::function<void(int, int)> m_work;
    int m_count = 0, m_piece = 1;
    std::mutex m_mutex; std::condition_variable m_wake;
    void help() { for (int a; (a = m_next.fetch_add(m_piece)) < m_count;) m_work(a, std::min(a + m_piece, m_count)); }
    void live() {
        for (int seen = 0;;) {
            for (int spins = 0; m_task == seen && !m_quit; ++spins) { // the next task usually comes at once
                if (spins < 20000) { std::atomic_signal_fence(std::memory_order_seq_cst); continue; }
                if (spins < 20500) { std::this_thread::yield(); continue; }
                std::unique_lock lock(m_mutex);
                m_wake.wait_for(lock, std::chrono::milliseconds(50), [&] { return m_task != seen || m_quit; });
            }
            if (m_quit) return;
            seen = m_task;
            help();
            --m_busy;
        }
    }
public:
    explicit Crew(int helpers) { for (int i = 0; i < helpers; ++i) m_threads.emplace_back([this] { live(); }); }
    ~Crew() { { std::lock_guard lock(m_mutex); m_quit = true; } m_wake.notify_all(); for (auto& t : m_threads) t.join(); }
    // Calls work(from, to) for pieces of 0..count.
    void run(int count, int least, std::function<void(int, int)> work) {
        if (m_threads.empty() || count < 2 * least) { work(0, count); return; }
        m_work = std::move(work); m_count = count; m_piece = std::max(least, count / (8 * ((int)m_threads.size() + 1)));
        m_next = 0; m_busy = (int)m_threads.size();
        { std::lock_guard lock(m_mutex); ++m_task; }
        m_wake.notify_all();
        help();
        while (m_busy > 0) std::this_thread::yield();
    }
};
// How many threads a search may use besides its own; one core is left to the game.
inline int spareCores() { return (int)std::clamp(std::thread::hardware_concurrency(), 1u, 17u) - 1; }

} // namespace gdp
