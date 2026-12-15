#pragma once

#include <optional>
#include <vector>

#include "plana/core/Types.h"

namespace plana::render {

class ParticleSlotAllocator {
public:
    void Reset(u32 Capacity);
    [[nodiscard]] std::optional<u32> Allocate(u32 Count);
    void Free(u32 Offset, u32 Count);

    [[nodiscard]] u32 GetCapacity() const noexcept {
        return Capacity;
    }
    [[nodiscard]] u32 GetFreeSlotCount() const noexcept;

private:
    struct FreeRange {
        u32 Offset = 0;
        u32 Count = 0;
    };
    std::vector<FreeRange> FreeRanges;
    u32 Capacity = 0;
};

}  // namespace plana::render
