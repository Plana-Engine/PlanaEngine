#include "FrameRingBuffer.h"

#include <algorithm>
#include <cstring>

#include "plana/core/Profiler.h"

namespace plana::render {

void* FrameRingBuffer::BeginWrites(rhi::Device& Device, u32 RingSlot, usize SizeBytes) {
    GraphBuffer& Copy = Copies[RingSlot];
    if (!Copy.IsValid() || Copy.GetSizeBytes() < SizeBytes) {
        PLANA_PROFILE_SCOPE("FrameRingBuffer::Grow");
        constexpr usize MinSizeBytes = 4096;
        const bool Created = Copy.Create(
            Device,
            rhi::BufferDescription{
                .SizeBytes = std::max(SizeBytes * 2u, MinSizeBytes),
                .Usage = Usage,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = DebugName,
            }
        );
        if (!Created) {
            return nullptr;
        }
    }
    return Device.MapBuffer(Copy.GetHandle());
}

void FrameRingBuffer::FinishWrites(rhi::Device& Device, u32 RingSlot) {
    Device.UnmapBuffer(Copies[RingSlot].GetHandle());
}

bool FrameRingBuffer::Upload(rhi::Device& Device, u32 RingSlot, std::span<const std::byte> Bytes) {
    void* const Memory = BeginWrites(Device, RingSlot, Bytes.size());
    if (Memory == nullptr) {
        return false;
    }
    if (!Bytes.empty()) {
        std::memcpy(Memory, Bytes.data(), Bytes.size());
    }
    FinishWrites(Device, RingSlot);
    return true;
}

}  // namespace plana::render
