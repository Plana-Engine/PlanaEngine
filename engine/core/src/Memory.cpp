#include "plana/core/Memory.h"

#include <cstdint>
#include <cstdlib>

#if defined(_WIN32)
#include <malloc.h>
#endif

namespace plana::core {

void* AlignedAlloc(usize Size, usize Alignment) {
    if (Size == 0) {
        return nullptr;
    }
    const usize EffectiveAlignment = std::max(Alignment, sizeof(void*));
    PLANA_ASSERT(IsPowerOfTwo(EffectiveAlignment), "Alignment must be a power of two");

#if defined(_WIN32)
    return _aligned_malloc(Size, EffectiveAlignment);
#else
    const usize AlignedSize = AlignUp(Size, EffectiveAlignment);
    return std::aligned_alloc(EffectiveAlignment, AlignedSize);
#endif
}

void AlignedFree(void* Ptr) noexcept {
    if (Ptr == nullptr) {
        return;
    }
#if defined(_WIN32)
    _aligned_free(Ptr);
#else
    std::free(Ptr);
#endif
}

LinearAllocator::LinearAllocator(usize InCapacityBytes, usize BaseAlignment)
    : Capacity(InCapacityBytes) {
    if (InCapacityBytes > 0) {
        const usize EffectiveAlignment = std::max<usize>(BaseAlignment, alignof(std::max_align_t));
        Buffer = static_cast<u8*>(AlignedAlloc(InCapacityBytes, EffectiveAlignment));
        PLANA_VERIFY(Buffer != nullptr, "Failed to allocate LinearAllocator buffer ({} bytes)",
                     InCapacityBytes);
    }
}

LinearAllocator::~LinearAllocator() {
    AlignedFree(Buffer);
}

LinearAllocator::LinearAllocator(LinearAllocator&& Other) noexcept
    : Buffer(std::exchange(Other.Buffer, nullptr)),
      Capacity(std::exchange(Other.Capacity, 0)),
      Offset(std::exchange(Other.Offset, 0)),
      PeakOffset(std::exchange(Other.PeakOffset, 0)) {}

LinearAllocator& LinearAllocator::operator=(LinearAllocator&& Other) noexcept {
    if (this != &Other) {
        AlignedFree(Buffer);
        Buffer = std::exchange(Other.Buffer, nullptr);
        Capacity = std::exchange(Other.Capacity, 0);
        Offset = std::exchange(Other.Offset, 0);
        PeakOffset = std::exchange(Other.PeakOffset, 0);
    }
    return *this;
}

void* LinearAllocator::Allocate(usize Size, usize Alignment) noexcept {
    if (Size == 0 || Buffer == nullptr) {
        return nullptr;
    }
    PLANA_ASSERT(IsPowerOfTwo(Alignment), "Alignment must be a power of two");

    const auto BaseAddr = reinterpret_cast<std::uintptr_t>(Buffer);
    const auto CurrentAddr = BaseAddr + Offset;
    const auto AlignedAddr = AlignUp(static_cast<usize>(CurrentAddr), Alignment);
    const usize AlignedOffset = AlignedAddr - static_cast<usize>(BaseAddr);

    if (AlignedOffset > Capacity || Size > (Capacity - AlignedOffset)) {
        return nullptr;
    }

    Offset = AlignedOffset + Size;
    PeakOffset = std::max(PeakOffset, Offset);
    return Buffer + AlignedOffset;
}

void LinearAllocator::Rewind(Marker SavedMarker) noexcept {
    PLANA_ASSERT(SavedMarker <= Offset, "Cannot rewind forward past current offset");
    if (SavedMarker <= Offset) {
        Offset = SavedMarker;
    }
}

void LinearAllocator::Reset() noexcept {
    Offset = 0;
}

UntypedPoolAllocator::UntypedPoolAllocator(usize BlockSize, usize BlockAlignment, usize InCapacity)
    : Alignment(std::max(BlockAlignment, alignof(FreeNode))), Capacity(InCapacity) {
    PLANA_ASSERT(IsPowerOfTwo(Alignment), "Pool alignment must be a power of two");
    Stride = AlignUp(std::max(BlockSize, sizeof(FreeNode)), Alignment);

    if (Capacity > 0) {
        Buffer = static_cast<u8*>(AlignedAlloc(Stride * Capacity, Alignment));
        PLANA_VERIFY(Buffer != nullptr, "Failed to allocate PoolAllocator buffer");
        Reset();
    }
}

UntypedPoolAllocator::~UntypedPoolAllocator() {
    AlignedFree(Buffer);
}

UntypedPoolAllocator::UntypedPoolAllocator(UntypedPoolAllocator&& Other) noexcept
    : Buffer(std::exchange(Other.Buffer, nullptr)),
      FreeHead(std::exchange(Other.FreeHead, nullptr)),
      Stride(std::exchange(Other.Stride, 0)),
      Alignment(std::exchange(Other.Alignment, 0)),
      Capacity(std::exchange(Other.Capacity, 0)),
      ActiveCount(std::exchange(Other.ActiveCount, 0)),
      PeakCount(std::exchange(Other.PeakCount, 0)) {}

UntypedPoolAllocator& UntypedPoolAllocator::operator=(UntypedPoolAllocator&& Other) noexcept {
    if (this != &Other) {
        AlignedFree(Buffer);
        Buffer = std::exchange(Other.Buffer, nullptr);
        FreeHead = std::exchange(Other.FreeHead, nullptr);
        Stride = std::exchange(Other.Stride, 0);
        Alignment = std::exchange(Other.Alignment, 0);
        Capacity = std::exchange(Other.Capacity, 0);
        ActiveCount = std::exchange(Other.ActiveCount, 0);
        PeakCount = std::exchange(Other.PeakCount, 0);
    }
    return *this;
}

void* UntypedPoolAllocator::Allocate() noexcept {
    if (FreeHead == nullptr) {
        return nullptr;
    }
    FreeNode* Node = FreeHead;
    FreeHead = Node->Next;
    ++ActiveCount;
    PeakCount = std::max(PeakCount, ActiveCount);
    return Node;
}

void UntypedPoolAllocator::Deallocate(void* Ptr) noexcept {
    if (Ptr == nullptr) {
        return;
    }
    PLANA_ASSERT(Owns(Ptr), "Pointer does not belong to this PoolAllocator");
    PLANA_ASSERT(ActiveCount > 0, "PoolAllocator underflow on Deallocate");

    auto* Node = static_cast<FreeNode*>(Ptr);
    Node->Next = FreeHead;
    FreeHead = Node;
    --ActiveCount;
}

void UntypedPoolAllocator::Reset() noexcept {
    FreeHead = nullptr;
    ActiveCount = 0;
    if (Buffer == nullptr || Capacity == 0) {
        return;
    }
    for (usize Index = Capacity; Index > 0; --Index) {
        auto* Node = reinterpret_cast<FreeNode*>(Buffer + (Index - 1) * Stride);
        Node->Next = FreeHead;
        FreeHead = Node;
    }
}

bool UntypedPoolAllocator::Owns(const void* Ptr) const noexcept {
    if (Ptr == nullptr || Buffer == nullptr || Capacity == 0) {
        return false;
    }
    const auto Base = reinterpret_cast<std::uintptr_t>(Buffer);
    const auto End = Base + Stride * Capacity;
    const auto Addr = reinterpret_cast<std::uintptr_t>(Ptr);
    return Addr >= Base && Addr < End && ((Addr - Base) % Stride == 0);
}

}  // namespace plana::core
