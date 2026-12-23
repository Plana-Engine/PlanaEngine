#include "GpuArena.h"

#include <algorithm>
#include <limits>

namespace plana::render {

std::optional<ArenaRange> RangeAllocator::Allocate(u32 Count) {
    if (Count == 0) {
        return ArenaRange{};
    }
    const auto Found = std::ranges::find_if(FreeRanges, [Count](ArenaRange Range) {
        return Range.Count >= Count;
    });
    if (Found != FreeRanges.end()) {
        const ArenaRange Taken{.Offset = Found->Offset, .Count = Count};
        Found->Offset += Count;
        Found->Count -= Count;
        if (Found->Count == 0) {
            FreeRanges.erase(Found);
        }
        return Taken;
    }
    if (Count > Capacity - UsedEnd) {
        return std::nullopt;
    }
    const ArenaRange Taken{.Offset = UsedEnd, .Count = Count};
    UsedEnd += Count;
    return Taken;
}

void RangeAllocator::Free(ArenaRange Range) {
    if (Range.Count == 0) {
        return;
    }
    const auto Next = std::ranges::lower_bound(FreeRanges, Range.Offset, {}, &ArenaRange::Offset);
    auto Freed = FreeRanges.insert(Next, Range);
    if (const auto After = Freed + 1; After != FreeRanges.end() && After->Offset == Freed->End()) {
        Freed->Count += After->Count;
        FreeRanges.erase(After);
    }
    if (Freed != FreeRanges.begin()) {
        if (const auto Before = Freed - 1; Before->End() == Freed->Offset) {
            Before->Count += Freed->Count;
            FreeRanges.erase(Freed);
        }
    }
    if (FreeRanges.back().End() == UsedEnd) {
        UsedEnd = FreeRanges.back().Offset;
        FreeRanges.pop_back();
    }
}

bool GpuArena::Create(rhi::Device& Device) {
    Buffer = CreateBuffer(Device, Ranges.GetCapacity());
    BindlessIndex = Device.RegisterBindlessStorageBuffer(Buffer);
    return BindlessIndex != rhi::Device::InvalidBindlessIndex;
}

void GpuArena::Destroy(rhi::Device& Device) {
    Device.UnregisterBindlessStorageBuffer(BindlessIndex);
    Device.DestroyBuffer(Buffer);
}

std::optional<ArenaRange> GpuArena::Allocate(rhi::Device& Device, u32 Count) {
    if (const std::optional<ArenaRange> Range = Ranges.Allocate(Count)) {
        return Range;
    }
    return GrowFor(Device, Count) ? Ranges.Allocate(Count) : std::nullopt;
}

bool GpuArena::Upload(rhi::Device& Device, std::span<const std::byte> Bytes, ArenaRange& OutRange) {
    if (Bytes.empty()) {
        return true;
    }
    const std::optional<ArenaRange> Range = Allocate(Device, static_cast<u32>(Bytes.size() / Description.ElementBytes));
    if (!Range.has_value()) {
        return false;
    }
    if (!Device.UploadBufferData(Buffer, Bytes.data(), Bytes.size(), Range->Offset * Description.ElementBytes)) {
        Free(*Range);
        return false;
    }
    OutRange = *Range;
    return true;
}

rhi::BufferHandle GpuArena::CreateBuffer(rhi::Device& Device, u32 Capacity) const {
    return Device.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = Capacity * Description.ElementBytes,
            .Usage = Description.Usage | rhi::BufferUsage::StagingSource,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = Description.DebugName,
        }
    );
}

bool GpuArena::GrowFor(rhi::Device& Device, u32 Count) {
    u64 MaxCapacity = std::numeric_limits<u32>::max();
    if (Description.LimitToStorageRange) {
        MaxCapacity = std::min(MaxCapacity, Device.GetProperties().MaxStorageBufferRange / Description.ElementBytes);
    }
    const u64 Required = static_cast<u64>(Ranges.GetUsedEnd()) + Count;
    if (Required > MaxCapacity) {
        return false;
    }
    const u64 Wanted =
        std::max(static_cast<u64>(Ranges.GetCapacity()) * 2u, Required + Description.MinSpareAfterGrowth);
    const u32 NewCapacity = static_cast<u32>(std::min(Wanted, MaxCapacity));

    const rhi::BufferHandle NewBuffer = CreateBuffer(Device, NewCapacity);
    if (!NewBuffer.IsValid()) {
        return false;
    }
    const u64 UsedBytes = Ranges.GetUsedEnd() * Description.ElementBytes;
    const bool Copied = UsedBytes == 0 || Device.ImmediateSubmit([&](rhi::CommandList& Command) {
        Command.BufferTransition(Buffer, Description.SteadyState, rhi::ResourceState::TransferSource);
        Command.CopyBuffer(Buffer, NewBuffer, UsedBytes, 0, 0);
        Command.BufferTransition(NewBuffer, rhi::ResourceState::TransferDestination, Description.SteadyState);
    });
    const u32 NewBindlessIndex =
        Copied ? Device.RegisterBindlessStorageBuffer(NewBuffer) : rhi::Device::InvalidBindlessIndex;
    if (NewBindlessIndex == rhi::Device::InvalidBindlessIndex) {
        Device.DestroyBuffer(NewBuffer);
        return false;
    }
    Destroy(Device);
    Buffer = NewBuffer;
    BindlessIndex = NewBindlessIndex;
    Ranges.GrowTo(NewCapacity);
    return true;
}

}  // namespace plana::render
