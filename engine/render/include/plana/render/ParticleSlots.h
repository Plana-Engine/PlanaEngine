#pragma once

#include <optional>
#include <vector>

#include "plana/core/Types.h"

namespace plana::render {

// Hands out ranges of the GPU particle slots (one range of MaxParticles slots per emitter): first fit over the free
// ranges, which merge again when a range is freed. A failed Allocate means the slots must grow (or are too fragmented),
// so the renderer then lays every emitter out again.
class ParticleSlotAllocator {
public:
    // Forgets every range: all Capacity slots are free.
    void Reset(u32 Capacity);
    // First slot of a free range of Count slots, or nothing when no free range is that long.
    [[nodiscard]] std::optional<u32> Allocate(u32 Count);
    // Returns a range Allocate handed out.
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
    // Sorted by Offset, never adjacent (adjacent ranges are merged).
    std::vector<FreeRange> FreeRanges;
    u32 Capacity = 0;
};

}  // namespace plana::render
