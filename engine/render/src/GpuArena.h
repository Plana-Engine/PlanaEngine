#pragma once

#include <optional>
#include <span>
#include <vector>

#include "plana/core/Types.h"
#include "plana/render/RenderGraph.h"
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
    // Shaders reach a storage buffer only up to the adapter's MaxStorageBufferRange.
    bool LimitToStorageRange = false;
    const char* DebugName = "";
};

// A GPU buffer that many meshes or particle emitters share. It moves to a larger buffer when it is full, so read its
// handle and index again in every frame.
class GpuArena {
public:
    explicit GpuArena(const ArenaDescription& InDescription)
        : Description(InDescription)
        , Ranges(InDescription.InitialCapacity) {}

    [[nodiscard]] bool Create(rhi::Device& Device);
    void Destroy(rhi::Device& Device) {
        Buffer.Destroy(Device);
    }

    [[nodiscard]] std::optional<ArenaRange> Allocate(rhi::Device& Device, u32 Count);
    // The caller waits until the GPU no longer reads the range.
    void Free(ArenaRange Range) {
        Ranges.Free(Range);
        ++Revision;
    }
    // Allocates a range for the elements in Bytes and fills it. Leaves OutRange empty when it fails.
    [[nodiscard]] bool Upload(rhi::Device& Device, std::span<const std::byte> Bytes, ArenaRange& OutRange);

    [[nodiscard]] GraphBuffer& GetBuffer() noexcept {
        return Buffer;
    }
    [[nodiscard]] const GraphBuffer& GetBuffer() const noexcept {
        return Buffer;
    }
    [[nodiscard]] const RangeAllocator& GetRanges() const noexcept {
        return Ranges;
    }
    // Changes when an address inside the buffer may no longer hold what it held: the buffer moved or a range was freed.
    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

private:
    [[nodiscard]] rhi::BufferDescription DescribeBuffer(u32 Capacity) const;
    [[nodiscard]] bool GrowFor(rhi::Device& Device, u32 Count);

    ArenaDescription Description;
    RangeAllocator Ranges;
    GraphBuffer Buffer;
    u64 Revision = 0;
};

}  // namespace plana::render
