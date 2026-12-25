#pragma once

#include <compare>
#include <optional>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::core {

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

    [[nodiscard]] static Uuid FromSeed(u64 Seed, u64 Counter) noexcept;
    [[nodiscard]] static Uuid NewRandom();
    [[nodiscard]] static Uuid FromName(std::string_view LogicalName) noexcept;
    [[nodiscard]] static std::optional<Uuid> Parse(std::string_view Text) noexcept;

    [[nodiscard]] std::string ToString() const;

    // Not defaulted: MSVC's std::ranges::find and contains fail to compile under Clang for a defaulted 16-byte type.
    constexpr bool operator==(const Uuid& Other) const noexcept {
        return High == Other.High && Low == Other.Low;
    }
    constexpr std::strong_ordering operator<=>(const Uuid& Other) const noexcept {
        if (const auto Comparison = High <=> Other.High; Comparison != 0) {
            return Comparison;
        }
        return Low <=> Other.Low;
    }
};

struct UuidHasher {
    [[nodiscard]] constexpr usize operator()(const Uuid& Value) const noexcept {
        const u64 Mixed = Value.High ^ (Value.Low + 0x9E3779B97F4A7C15ULL + (Value.High << 6u) + (Value.High >> 2u));
        return static_cast<usize>(Mixed);
    }
};

}  // namespace plana::core
