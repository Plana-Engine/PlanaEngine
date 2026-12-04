#include "plana/core/Memory.h"

#include <cstdint>
#include <cstdlib>

#if defined(_WIN32)
#include <malloc.h>
#endif

namespace plana::core {

void* AlignedAllocate(usize Size, usize Alignment) {
    if (Size == 0) {
        return nullptr;
    }
    const usize EffectiveAlignment = std::max(Alignment, sizeof(void*));
    PLANA_ASSERT(IsPowerOfTwo(EffectiveAlignment), "Alignment must be a power of two");
    if (!IsPowerOfTwo(EffectiveAlignment)) {
        return nullptr;
    }

#if defined(_WIN32)
    return _aligned_malloc(Size, EffectiveAlignment);
#else
    usize AlignedSize = 0;
    if (!TryAlignUp(Size, EffectiveAlignment, AlignedSize)) {
        return nullptr;
    }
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
        Buffer = static_cast<u8*>(AlignedAllocate(InCapacityBytes, EffectiveAlignment));
        PLANA_VERIFY(Buffer != nullptr, "Failed to allocate LinearAllocator buffer ({} bytes)", InCapacityBytes);
    }
}

LinearAllocator::~LinearAllocator() {
    AlignedFree(Buffer);
}

LinearAllocator::LinearAllocator(LinearAllocator&& Other) noexcept
    : Buffer(std::exchange(Other.Buffer, nullptr))
    , Capacity(std::exchange(Other.Capacity, 0))
    , Offset(std::exchange(Other.Offset, 0))
    , PeakOffset(std::exchange(Other.PeakOffset, 0)) {}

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
    if (!IsPowerOfTwo(Alignment)) {
        return nullptr;
    }

    const auto BaseAddress = static_cast<usize>(reinterpret_cast<std::uintptr_t>(Buffer));
    if (Offset > (std::numeric_limits<usize>::max() - BaseAddress)) {
        return nullptr;
    }
    const usize CurrentAddress = BaseAddress + Offset;
    usize AlignedAddress = 0;
    if (!TryAlignUp(CurrentAddress, Alignment, AlignedAddress) || AlignedAddress < BaseAddress) {
        return nullptr;
    }
    const usize AlignedOffset = AlignedAddress - BaseAddress;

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
    : Alignment(std::max(BlockAlignment, alignof(FreeNode)))
    , Capacity(InCapacity) {
    PLANA_VERIFY(IsPowerOfTwo(Alignment), "Pool alignment must be a power of two");
    const bool StrideOk = TryAlignUp(std::max(BlockSize, sizeof(FreeNode)), Alignment, Stride);
    PLANA_VERIFY(StrideOk && Stride > 0, "Pool stride overflow");

    if (Capacity > 0) {
        PLANA_VERIFY(
            Capacity <= (std::numeric_limits<usize>::max() / Stride),
            "PoolAllocator capacity overflow ({} * {})",
            Stride,
            Capacity
        );
        Buffer = static_cast<u8*>(AlignedAllocate(Stride * Capacity, Alignment));
        PLANA_VERIFY(Buffer != nullptr, "Failed to allocate PoolAllocator buffer");
        OccupancyBits.assign((Capacity + 63) / 64, 0ULL);
        Reset();
    }
}

UntypedPoolAllocator::~UntypedPoolAllocator() {
    AlignedFree(Buffer);
}

UntypedPoolAllocator::UntypedPoolAllocator(UntypedPoolAllocator&& Other) noexcept
    : Buffer(std::exchange(Other.Buffer, nullptr))
    , FreeHead(std::exchange(Other.FreeHead, nullptr))
    , OccupancyBits(std::exchange(Other.OccupancyBits, {}))
    , Stride(std::exchange(Other.Stride, 0))
    , Alignment(std::exchange(Other.Alignment, 0))
    , Capacity(std::exchange(Other.Capacity, 0))
    , ActiveCount(std::exchange(Other.ActiveCount, 0))
    , PeakCount(std::exchange(Other.PeakCount, 0)) {}

UntypedPoolAllocator& UntypedPoolAllocator::operator=(UntypedPoolAllocator&& Other) noexcept {
    if (this != &Other) {
        AlignedFree(Buffer);
        Buffer = std::exchange(Other.Buffer, nullptr);
        FreeHead = std::exchange(Other.FreeHead, nullptr);
        OccupancyBits = std::exchange(Other.OccupancyBits, {});
        Stride = std::exchange(Other.Stride, 0);
        Alignment = std::exchange(Other.Alignment, 0);
        Capacity = std::exchange(Other.Capacity, 0);
        ActiveCount = std::exchange(Other.ActiveCount, 0);
        PeakCount = std::exchange(Other.PeakCount, 0);
    }
    return *this;
}

bool UntypedPoolAllocator::TryResolveSlotIndex(const void* Ptr, usize& OutIndex) const noexcept {
    OutIndex = 0;
    if (Ptr == nullptr || Buffer == nullptr || Capacity == 0 || Stride == 0) {
        return false;
    }
    const auto Base = reinterpret_cast<std::uintptr_t>(Buffer);
    const auto Address = reinterpret_cast<std::uintptr_t>(Ptr);
    if (Address < Base) {
        return false;
    }
    const auto ByteOffset = static_cast<usize>(Address - Base);
    if ((ByteOffset % Stride) != 0) {
        return false;
    }
    const usize SlotIndex = ByteOffset / Stride;
    if (SlotIndex >= Capacity) {
        return false;
    }
    OutIndex = SlotIndex;
    return true;
}

void* UntypedPoolAllocator::Allocate() noexcept {
    if (FreeHead == nullptr) {
        return nullptr;
    }
    FreeNode* Node = FreeHead;
    usize SlotIndex = 0;
    if (!TryResolveSlotIndex(Node, SlotIndex)) {
        PLANA_ASSERT(false, "Corrupted PoolAllocator FreeHead");
        return nullptr;
    }
    const usize WordIndex = SlotIndex / 64;
    const u64 BitMask = 1ULL << (SlotIndex % 64);
    PLANA_ASSERT(
        (OccupancyBits[WordIndex] & BitMask) == 0,
        "PoolAllocator FreeHead pointed to an already-allocated slot"
    );

    FreeHead = Node->Next;
    OccupancyBits[WordIndex] |= BitMask;
    ++ActiveCount;
    PeakCount = std::max(PeakCount, ActiveCount);
    return Node;
}

bool UntypedPoolAllocator::TryDeallocate(void* Ptr) noexcept {
    usize SlotIndex = 0;
    if (!TryResolveSlotIndex(Ptr, SlotIndex)) {
        return false;
    }
    const usize WordIndex = SlotIndex / 64;
    const u64 BitMask = 1ULL << (SlotIndex % 64);
    if ((OccupancyBits[WordIndex] & BitMask) == 0 || ActiveCount == 0) {
        return false;
    }

    OccupancyBits[WordIndex] &= ~BitMask;
    auto* Node = static_cast<FreeNode*>(Ptr);
    Node->Next = FreeHead;
    FreeHead = Node;
    --ActiveCount;
    return true;
}

void UntypedPoolAllocator::Deallocate(void* Ptr) noexcept {
    if (Ptr == nullptr) {
        return;
    }
    const bool Freed = TryDeallocate(Ptr);
    PLANA_ASSERT(Freed, "PoolAllocator::Deallocate called on unowned or double-freed pointer");
}

void UntypedPoolAllocator::Reset() noexcept {
    FreeHead = nullptr;
    ActiveCount = 0;
    std::ranges::fill(OccupancyBits, 0ULL);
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
    usize SlotIndex = 0;
    return TryResolveSlotIndex(Ptr, SlotIndex);
}

bool UntypedPoolAllocator::IsAllocated(const void* Ptr) const noexcept {
    usize SlotIndex = 0;
    if (!TryResolveSlotIndex(Ptr, SlotIndex)) {
        return false;
    }
    const usize WordIndex = SlotIndex / 64;
    const u64 BitMask = 1ULL << (SlotIndex % 64);
    return WordIndex < OccupancyBits.size() && (OccupancyBits[WordIndex] & BitMask) != 0;
}

}  // namespace plana::core
