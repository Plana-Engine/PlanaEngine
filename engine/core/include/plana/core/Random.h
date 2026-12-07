#pragma once

#include <initializer_list>

#include "plana/core/Types.h"

namespace plana::core {

// Small deterministic random stream (SplitMix64). Same keys -> same values on every platform and build, so it is
// safe for simulation, replays, rewinds and network peers. Build one where it is used from stable keys (world seed,
// tick, entity Uuid, a per-use salt; GameWorld::MakeTickRandom) instead of keeping a generator alive across ticks.
class RandomStream {
public:
    constexpr RandomStream() noexcept = default;
    explicit constexpr RandomStream(u64 InState) noexcept
        : State(InState) {}

    // Mixes every key into one starting state; the order of keys matters.
    [[nodiscard]] static constexpr RandomStream FromKeys(std::initializer_list<u64> Keys) noexcept {
        u64 Mixed = 0x9E3779B97F4A7C15ULL;
        for (const u64 Key : Keys) {
            Mixed = Mix(Mixed ^ Key);
        }
        return RandomStream(Mixed);
    }

    [[nodiscard]] constexpr u64 NextU64() noexcept {
        State += 0x9E3779B97F4A7C15ULL;
        return Mix(State);
    }

    // Uniform in [0, 1).
    [[nodiscard]] constexpr f32 NextFloat01() noexcept {
        return static_cast<f32>(NextU64() >> 40U) * (1.0f / 16777216.0f);
    }

    // Uniform in [Min, Max).
    [[nodiscard]] constexpr f32 NextFloatInRange(f32 Min, f32 Max) noexcept {
        return Min + ((Max - Min) * NextFloat01());
    }

    // Uniform integer in [Min, Max] (inclusive). Returns Min when Max < Min.
    [[nodiscard]] constexpr i32 NextIntInRange(i32 Min, i32 Max) noexcept {
        if (Max <= Min) {
            return Min;
        }
        const u64 Span = static_cast<u64>(static_cast<i64>(Max) - static_cast<i64>(Min)) + 1U;
        return static_cast<i32>(static_cast<i64>(Min) + static_cast<i64>(NextU64() % Span));
    }

private:
    [[nodiscard]] static constexpr u64 Mix(u64 Value) noexcept {
        Value = (Value ^ (Value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        Value = (Value ^ (Value >> 27U)) * 0x94D049BB133111EBULL;
        return Value ^ (Value >> 31U);
    }

    u64 State = 0;
};

}  // namespace plana::core
