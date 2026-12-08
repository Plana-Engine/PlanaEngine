#pragma once

#include <compare>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::core {

using NetId = u64;
inline constexpr NetId InvalidNetId = 0;

[[nodiscard]] constexpr u64 HashString64(std::string_view Text) noexcept {
    constexpr u64 OffsetBasis = 14695981039346656037ULL;
    constexpr u64 Prime = 1099511628211ULL;
    u64 Hash = OffsetBasis;
    for (const char Ch : Text) {
        Hash ^= static_cast<u64>(static_cast<u8>(Ch));
        Hash *= Prime;
    }
    return Hash;
}

// Stable 128-bit identifier for declarative scenes, entities, and content-addressed assets.
struct Uuid {
    u64 High = 0;
    u64 Low = 0;

    constexpr Uuid() noexcept = default;
    constexpr Uuid(u64 InHigh, u64 InLow) noexcept
        : High(InHigh)
        , Low(InLow) {}

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return High != 0 || Low != 0;
    }

    // Deterministic: the same (Seed, Counter) always gives the same Uuid. World uses it for entities a running game
    // creates, so a replay with the same seed spawns the same Uuids.
    [[nodiscard]] static Uuid FromSeed(u64 Seed, u64 Counter) noexcept;
    // Random version 4 Uuid from the operating system's entropy source. For entities made by editing (agent
    // entity_spawn without a uuid, DevTools): content from different sessions and files is combined later (prefabs,
    // streaming cells), so these must never repeat across runs the way seeded ones do.
    [[nodiscard]] static Uuid NewRandom();
    // Version 5 style hash of a name: the same name always gives the same Uuid.
    [[nodiscard]] static Uuid FromName(std::string_view LogicalName) noexcept;
    [[nodiscard]] static bool TryParse(std::string_view Text, Uuid& OutUuid) noexcept;

    [[nodiscard]] std::string ToString() const;

    constexpr bool operator==(const Uuid&) const noexcept = default;
    constexpr std::strong_ordering operator<=>(const Uuid& Other) const noexcept {
        if (const auto Comparison = High <=> Other.High; Comparison != 0) {
            return Comparison;
        }
        return Low <=> Other.Low;
    }
};

struct UuidHasher {
    [[nodiscard]] constexpr usize operator()(const Uuid& Value) const noexcept {
        // 64-bit golden-ratio mix of High and Low words.
        const u64 Mixed = Value.High ^ (Value.Low + 0x9E3779B97F4A7C15ULL + (Value.High << 6u) + (Value.High >> 2u));
        return static_cast<usize>(Mixed);
    }
};

}  // namespace plana::core
