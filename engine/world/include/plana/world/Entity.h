#pragma once

#include <compare>

#include "plana/core/Types.h"

namespace plana::world {

// Generational entity handle preventing ABA use-after-destroy bugs across streaming & dynamic
// spawns.
struct EntityId {
    u32 Index = 0;
    u32 Generation = 0;

    constexpr EntityId() noexcept = default;
    constexpr EntityId(u32 InIndex, u32 InGeneration) noexcept
        : Index(InIndex)
        , Generation(InGeneration) {}

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Generation != 0;
    }

    [[nodiscard]] constexpr u64 Pack64() const noexcept {
        return (static_cast<u64>(Generation) << 32u) | static_cast<u64>(Index);
    }

    [[nodiscard]] static constexpr EntityId Unpack64(u64 Packed) noexcept {
        return EntityId{
            static_cast<u32>(Packed & 0xFFFFFFFFULL),
            static_cast<u32>((Packed >> 32u) & 0xFFFFFFFFULL),
        };
    }

    constexpr bool operator==(const EntityId&) const noexcept = default;
    constexpr std::strong_ordering operator<=>(const EntityId& Other) const noexcept {
        if (const auto Comparison = Index <=> Other.Index; Comparison != 0) {
            return Comparison;
        }
        return Generation <=> Other.Generation;
    }
};

}  // namespace plana::world
