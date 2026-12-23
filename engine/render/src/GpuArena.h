#pragma once

#include <optional>
#include <span>
#include <vector>

#include "plana/core/Types.h"
#include "plana/rhi/Device.h"

namespace plana::render {

struct ArenaRange {
    u32 Offset = 0;
    u32 Count = 0;

    [[nodiscard]] u32 End() const noexcept {
        return Offset + Count;
    }
};

// Hands out ranges of [0, Capacity) and takes them back in any order.
class RangeAllocator {
public:
    explicit RangeAllocator(u32 InCapacity)
        : Capacity(InCapacity) {}

    [[nodiscard]] std::optional<ArenaRange> Allocate(u32 Count);
    void Free(ArenaRange Range);
    void GrowTo(u32 NewCapacity) noexcept {
        Capacity = NewCapacity;
    }

    [[nodiscard]] u32 GetCapacity() const noexcept {
        return Capacity;
    }
    // Every range that is handed out ends at or before this.
    [[nodiscard]] u32 GetUsedEnd() const noexcept {
        return UsedEnd;
    }

private:
    u32 Capacity = 0;
    u32 UsedEnd = 0;
    // Sorted by offset, below UsedEnd, never touching each other.
    std::vector<ArenaRange> FreeRanges;
};

struct ArenaDescription {
    u32 InitialCapacity = 0;
    u32 MinSpareAfterGrowth = 0;
    usize ElementBytes = 0;
    rhi::BufferUsage Usage{};
    rhi::ResourceState SteadyState{};
    // Shaders reach a storage buffer only up to the adapter's MaxStorageBufferRange.
    bool LimitToStorageRange = false;
    const char* DebugName = "";
};

// A GPU buffer that many meshes share. It moves to a larger buffer when it is full, so read the buffer and its bindless
// index again in every frame.
class GpuArena {
public:
    explicit GpuArena(const ArenaDescription& InDescription)
        : Description(InDescription)
        , Ranges(InDescription.InitialCapacity) {}

    [[nodiscard]] bool Create(rhi::Device& Device);
    void Destroy(rhi::Device& Device);

    [[nodiscard]] std::optional<ArenaRange> Allocate(rhi::Device& Device, u32 Count);
    // The caller waits until the GPU no longer reads the range.
    void Free(ArenaRange Range) {
        Ranges.Free(Range);
    }
    // Allocates a range for the elements in Bytes and fills it. Leaves OutRange empty when it fails.
    [[nodiscard]] bool Upload(rhi::Device& Device, std::span<const std::byte> Bytes, ArenaRange& OutRange);

    [[nodiscard]] rhi::BufferHandle GetBuffer() const noexcept {
        return Buffer;
    }
    [[nodiscard]] u32 GetBindlessIndex() const noexcept {
        return BindlessIndex;
    }
    [[nodiscard]] const RangeAllocator& GetRanges() const noexcept {
        return Ranges;
    }

private:
    [[nodiscard]] rhi::BufferHandle CreateBuffer(rhi::Device& Device, u32 Capacity) const;
    [[nodiscard]] bool GrowFor(rhi::Device& Device, u32 Count);

    ArenaDescription Description;
    RangeAllocator Ranges;
    rhi::BufferHandle Buffer{};
    u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
};

}  // namespace plana::render
