/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <utility>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace nagi {
struct StreetTile {
    static constexpr unsigned width = 256, rows = 513;
    static constexpr unsigned pitch = width * 4, bytes = pitch * rows;
    static constexpr unsigned slots = 10, lap = 20, ticks = 132;
    static constexpr unsigned ahead = 5, visible = ahead + 2;
    static_assert(lap % slots == 0 && slots >= visible);
    unsigned index = 0;
    std::vector<uint32_t> pixels = std::vector<uint32_t>(width * rows);
    unsigned slot() const { return index % slots; }
    unsigned top() const { return slot() * rows; }

    static uint32_t Noise(unsigned x, unsigned z) {
        uint32_t v = 0x50303230u ^ (x * 0x9e3779b9u) ^ (z * 0x85ebca6bu);
        v ^= v >> 16;
        v *= 0x7feb352du;
        v ^= v >> 15;
        v *= 0x846ca68bu;
        return v ^ (v >> 16);
    }

    // Bilinear value noise. Both cell sizes divide the length of the loop.
    static unsigned Field(unsigned x, unsigned z, unsigned dx, unsigned dz) {
        constexpr unsigned length = lap * (rows - 1);
        auto line = [&](unsigned r) {
            unsigned a = Noise(x / dx, r) >> 24;
            unsigned b = Noise(x / dx + 1, r) >> 24;
            return (a * (dx - x % dx) + b * (x % dx)) / dx;
        };
        unsigned a = line(z / dz);
        unsigned b = line((z / dz + 1) % (length / dz));
        return (a * (dz - z % dz) + b * (z % dz)) / dz;
    }

    void Fill(unsigned chunk) {
        index = chunk % lap;
        for (unsigned y = 0; y < rows; ++y) {
            unsigned z = (index * (rows - 1) + y) % (lap * (rows - 1));
            for (unsigned x = 0; x < width; ++x) {
                unsigned grit = Noise(x, z) >> 24;
                unsigned wet = (2 * Field(x,z,16,64) + Field(x,z,4,16)) / 3;
                unsigned bank = (3 * Field(x,z,32,128) + Field(x,z,8,32)) / 4;
                unsigned sand = (Field(x,z,8,8) + grit) / 2;
                pixels[y * width + x] = wet | grit << 8 | bank << 16 | sand << 24;
            }
        }
    }
};

// One consumer owns the resident tiles. The worker writes only the spare.
// Pointers in a batch stay valid until the consumer calls Advance again.
class StreetStream {
    using Tile = StreetTile;
    std::array<Tile, Tile::slots> resident;
    Tile spare;
    std::mutex guard;
    std::condition_variable changed;
    unsigned request = 0;
    bool busy = false, quit = false;
    uint64_t current = 0;
    bool started = false;
    std::thread worker;

    void Run() {
        std::unique_lock lock(guard);
        for (;;) {
            changed.wait(lock,[&]{ return busy || quit; });
            if (quit) return;
            unsigned index = request;
            lock.unlock();
            spare.Fill(index);
            lock.lock();
            busy = false;
            changed.notify_one();
        }
    }

    void Start(uint64_t index) {
        std::lock_guard lock(guard);
        request = unsigned(index % Tile::lap);
        busy = true;
        changed.notify_one();
    }
public:
    struct Batch {
        std::array<const Tile*, Tile::visible> tiles{};
        unsigned count = 0;
        bool stalled = false;
        static constexpr size_t capacity = size_t(Tile::visible) * Tile::bytes;
        static constexpr size_t Offset(size_t end) {
            static_assert(Tile::bytes % 512 == 0 && Tile::pitch % 256 == 0);
            return (end + 511u) & ~size_t(511u);
        }
        void Stage(uint8_t* output) const {
            for (unsigned i = 0; i < count; ++i)
                std::memcpy(output + i * Tile::bytes, tiles[i]->pixels.data(), Tile::bytes);
        }
    };
    StreetStream() : worker(&StreetStream::Run,this) {}
    ~StreetStream() {
        {
            std::lock_guard lock(guard);
            quit = true;
            changed.notify_one();
        }
        worker.join();
    }
    StreetStream(const StreetStream&) = delete;
    StreetStream& operator=(const StreetStream&) = delete;

    Batch Advance(uint64_t frame) {
        const uint64_t next = frame / Tile::ticks;
        Batch result;
        if (started && current == next) return result;
        if (started && next != current + 1)
            throw std::logic_error("Street stream needs consecutive chunks");
        if (!started) Start(next + Tile::lap - 1);
        const unsigned count = started ? 1 : Tile::visible;
        for (unsigned i = 0; i < count; ++i) {
            std::unique_lock lock(guard);
            if (started && busy) result.stalled = true;
            changed.wait(lock,[&]{ return !busy; });
            Tile& ready = resident[spare.slot()];
            std::swap(ready,spare);
            result.tiles[result.count++] = &ready;
            unsigned following = ready.index + 1;
            lock.unlock();
            Start(following);
        }
        current = next;
        started = true;
        return result;
    }
};
} // namespace nagi
