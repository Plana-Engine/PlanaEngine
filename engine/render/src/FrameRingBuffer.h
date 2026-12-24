#pragma once

#include <array>
#include <span>

#include "plana/core/Types.h"
#include "plana/render/RenderGraph.h"
#include "plana/rhi/Device.h"

namespace plana::render {

inline constexpr u32 FrameRingSlots = 2;

// A buffer the CPU fills every frame. Each frame in flight has its own copy, so the CPU never overwrites what the GPU
// still reads.
class FrameRingBuffer {
public:
    FrameRingBuffer() = default;
    explicit FrameRingBuffer(
        const char* InDebugName,
        rhi::BufferUsage InUsage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress
    )
        : DebugName(InDebugName)
        , Usage(InUsage) {}

    // Makes room for SizeBytes in this frame's copy and loses what it held. Writes go to the returned memory until
    // FinishWrites. Null when the GPU has no memory left.
    [[nodiscard]] void* BeginWrites(rhi::Device& Device, u32 RingSlot, usize SizeBytes);
    void FinishWrites(rhi::Device& Device, u32 RingSlot);

    [[nodiscard]] bool Upload(rhi::Device& Device, u32 RingSlot, std::span<const std::byte> Bytes);

    [[nodiscard]] rhi::BufferHandle GetHandle(u32 RingSlot) const noexcept {
        return Copies[RingSlot].GetHandle();
    }
    [[nodiscard]] u32 GetBindlessIndex(u32 RingSlot) const noexcept {
        return Copies[RingSlot].GetIndexForGpuTable();
    }

private:
    std::array<GraphBuffer, FrameRingSlots> Copies{};
    const char* DebugName = "FrameRingBuffer";
    rhi::BufferUsage Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress;
};

}  // namespace plana::render
