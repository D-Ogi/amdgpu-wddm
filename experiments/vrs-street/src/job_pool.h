/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace nagi {

// Worker threads for the simulation and for the recording of command lists. Idle workers sleep: a spin loop would add CPU
// time that belongs to no API and would hide the cost that the CPU segments measure.
class JobPool {
public:
    using Job = std::function<void(uint32_t job, uint32_t worker)>;

    // The caller of Run is worker 0, so a pool of N workers starts N - 1 threads.
    explicit JobPool(uint32_t workers) : m_workers(workers ? workers : 1u) {
        for (uint32_t w = 1; w < m_workers; ++w) m_threads.emplace_back([this, w] { ThreadMain(w); });
    }
    ~JobPool() {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stop = true;
        }
        m_wake.notify_all();
        for (auto& t : m_threads) t.join();
    }
    JobPool(const JobPool&) = delete;
    JobPool& operator=(const JobPool&) = delete;

    uint32_t Workers() const { return m_workers; }

    // Runs fn for each job in [0, jobs) on at most maxWorkers workers. Returns when all jobs are complete.
    void Run(uint32_t jobs, uint32_t maxWorkers, const Job& fn) {
        const uint32_t helpers = std::min(std::min(maxWorkers ? maxWorkers : 1u, m_workers), jobs ? jobs : 1u) - 1u;
        if (helpers == 0) {
            for (uint32_t j = 0; j < jobs; ++j) fn(j, 0);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_fn = &fn;
            m_jobs = jobs;
            m_next.store(0, std::memory_order_relaxed);
            m_helpers = helpers;
            m_running = helpers;
            ++m_generation;
        }
        m_wake.notify_all();
        Drain(fn, jobs, 0);
        std::unique_lock<std::mutex> lock(m_mutex);
        m_done.wait(lock, [this] { return m_running == 0; });
        m_fn = nullptr;
    }

private:
    void Drain(const Job& fn, uint32_t jobs, uint32_t worker) {
        for (uint32_t j = m_next.fetch_add(1); j < jobs; j = m_next.fetch_add(1)) fn(j, worker);
    }

    void ThreadMain(uint32_t worker) {
        uint64_t seen = 0;
        for (;;) {
            const Job* fn = nullptr;
            uint32_t jobs = 0;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_wake.wait(lock, [&] { return m_stop || (m_generation != seen && worker <= m_helpers); });
                if (m_stop) return;
                seen = m_generation;
                fn = m_fn;
                jobs = m_jobs;
            }
            Drain(*fn, jobs, worker);
            bool last = false;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                last = (--m_running == 0);
            }
            if (last) m_done.notify_one();
        }
    }

    const uint32_t           m_workers;
    std::vector<std::thread> m_threads;
    std::mutex               m_mutex;
    std::condition_variable  m_wake;
    std::condition_variable  m_done;
    const Job*               m_fn = nullptr;
    uint32_t                 m_jobs = 0;
    uint32_t                 m_helpers = 0;
    uint32_t                 m_running = 0;
    uint64_t                 m_generation = 0;
    std::atomic<uint32_t>    m_next{ 0 };
    bool                     m_stop = false;
};

// Game work that does not belong to the frame (streaming, physics, audio, AI) and that keeps the other cores busy. The number
// of finished work units shows how much CPU time the graphics driver leaves for the game.
class BackgroundLoad {
public:
    explicit BackgroundLoad(uint32_t threads) {
        for (uint32_t t = 0; t < threads; ++t) m_threads.emplace_back([this, t] { ThreadMain(t); });
    }
    ~BackgroundLoad() {
        m_stop.store(true);
        for (auto& t : m_threads) t.join();
    }
    BackgroundLoad(const BackgroundLoad&) = delete;
    BackgroundLoad& operator=(const BackgroundLoad&) = delete;

    uint64_t Units() const { return m_units.load(std::memory_order_relaxed); }

private:
    void ThreadMain(uint32_t seed) {
        float a[16], b[16], r[16];
        for (int i = 0; i < 16; ++i) {
            a[i] = 0.01f * (float)(i + 1 + (int)seed);
            b[i] = (i % 5 == 0) ? 0.99f : 0.001f;
        }
        while (!m_stop.load(std::memory_order_relaxed)) {
            for (int n = 0; n < 2000; ++n) {
                for (int i = 0; i < 4; ++i)
                    for (int j = 0; j < 4; ++j)
                        r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
                for (int i = 0; i < 16; ++i) a[i] = r[i] * 0.5f + 0.01f;
            }
            m_sink.store(a[0], std::memory_order_relaxed);
            m_units.fetch_add(1, std::memory_order_relaxed);
        }
    }

    std::vector<std::thread> m_threads;
    std::atomic<bool>        m_stop{ false };
    std::atomic<uint64_t>    m_units{ 0 };
    std::atomic<float>       m_sink{ 0.0f };
};

} // namespace nagi
