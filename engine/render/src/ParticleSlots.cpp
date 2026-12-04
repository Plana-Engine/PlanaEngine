#include "plana/render/ParticleSlots.h"

#include <algorithm>
#include <iterator>

namespace plana::render {

void ParticleSlotAllocator::Reset(u32 InCapacity) {
    Capacity = InCapacity;
    FreeRanges.clear();
    if (Capacity > 0u) {
        FreeRanges.push_back(FreeRange{.Offset = 0u, .Count = Capacity});
    }
}

std::optional<u32> ParticleSlotAllocator::Allocate(u32 Count) {
    if (Count == 0u) {
        return std::nullopt;
    }
    for (auto Range = FreeRanges.begin(); Range != FreeRanges.end(); ++Range) {
        if (Range->Count < Count) {
            continue;
        }
        const u32 Offset = Range->Offset;
        Range->Offset += Count;
        Range->Count -= Count;
        if (Range->Count == 0u) {
            FreeRanges.erase(Range);
        }
        return Offset;
    }
    return std::nullopt;
}

void ParticleSlotAllocator::Free(u32 Offset, u32 Count) {
    if (Count == 0u) {
        return;
    }
    auto Next = std::ranges::lower_bound(FreeRanges, Offset, {}, &FreeRange::Offset);
    Next = FreeRanges.insert(Next, FreeRange{.Offset = Offset, .Count = Count});
    // Merge with the following range, then with the preceding one.
    if (const auto After = std::next(Next); After != FreeRanges.end() && Next->Offset + Next->Count == After->Offset) {
        Next->Count += After->Count;
        FreeRanges.erase(After);
    }
    if (Next != FreeRanges.begin()) {
        const auto Before = std::prev(Next);
        if (Before->Offset + Before->Count == Next->Offset) {
            Before->Count += Next->Count;
            FreeRanges.erase(Next);
        }
    }
}

u32 ParticleSlotAllocator::GetFreeSlotCount() const noexcept {
    u32 Total = 0;
    for (const FreeRange& Range : FreeRanges) {
        Total += Range.Count;
    }
    return Total;
}

}  // namespace plana::render
