#pragma once

// Single-producer / single-consumer ring of interleaved float frames between the tick thread (ReadFrames mixes
// into it) and the sound card callback (pulls from it). Lock-free: the producer owns WriteCount, the consumer owns
// ReadCount, both monotonic frame counters.

#include <algorithm>
#include <atomic>
#include <span>
#include <vector>

#include "plana/core/Types.h"

namespace plana::audio {

class OutputRing final {
public:
    void Reset(u32 CapacityFrames, u32 Channels) {
        ChannelCount = std::max(1u, Channels);
        Capacity = std::max(1u, CapacityFrames);
        Samples.assign(static_cast<usize>(Capacity) * ChannelCount, 0.0f);
        WriteCount.store(0, std::memory_order_relaxed);
        ReadCount.store(0, std::memory_order_relaxed);
    }

    [[nodiscard]] u32 GetCapacityFrames() const noexcept {
        return Capacity;
    }

    [[nodiscard]] u64 GetBufferedFrames() const noexcept {
        return WriteCount.load(std::memory_order_acquire) - ReadCount.load(std::memory_order_acquire);
    }

    // Producer: copies up to Frames frames; returns how many fit.
    u64 Write(std::span<const f32> Interleaved, u64 Frames) {
        const u64 Written = WriteCount.load(std::memory_order_relaxed);
        const u64 Free = Capacity - (Written - ReadCount.load(std::memory_order_acquire));
        const u64 Count = std::min({Frames, Free, static_cast<u64>(Interleaved.size() / ChannelCount)});
        for (u64 Frame = 0; Frame < Count; ++Frame) {
            const usize Slot = static_cast<usize>((Written + Frame) % Capacity) * ChannelCount;
            std::copy_n(
                Interleaved.begin() + static_cast<std::ptrdiff_t>(Frame * ChannelCount),
                ChannelCount,
                Samples.begin() + static_cast<std::ptrdiff_t>(Slot)
            );
        }
        WriteCount.store(Written + Count, std::memory_order_release);
        return Count;
    }

    // Consumer: copies up to Frames frames into Out; returns how many were available.
    u64 Read(std::span<f32> Out, u64 Frames) {
        const u64 Consumed = ReadCount.load(std::memory_order_relaxed);
        const u64 Available = WriteCount.load(std::memory_order_acquire) - Consumed;
        const u64 Count = std::min({Frames, Available, static_cast<u64>(Out.size() / ChannelCount)});
        for (u64 Frame = 0; Frame < Count; ++Frame) {
            const usize Slot = static_cast<usize>((Consumed + Frame) % Capacity) * ChannelCount;
            std::copy_n(
                Samples.begin() + static_cast<std::ptrdiff_t>(Slot),
                ChannelCount,
                Out.begin() + static_cast<std::ptrdiff_t>(Frame * ChannelCount)
            );
        }
        ReadCount.store(Consumed + Count, std::memory_order_release);
        return Count;
    }

private:
    std::vector<f32> Samples;
    u32 ChannelCount = 2;
    u32 Capacity = 1;
    std::atomic<u64> WriteCount{0};
    std::atomic<u64> ReadCount{0};
};

}  // namespace plana::audio
