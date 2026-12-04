#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/Types.h"

namespace plana::core {

[[nodiscard]] constexpr bool IsPowerOfTwo(usize Value) noexcept {
    return Value != 0 && (Value & (Value - 1)) == 0;
}

[[nodiscard]] constexpr bool TryAlignUp(usize Value, usize Alignment, usize& OutAligned) noexcept {
    if (!IsPowerOfTwo(Alignment)) {
        OutAligned = 0;
        return false;
    }
    const usize Mask = Alignment - 1;
    if (Value > (std::numeric_limits<usize>::max() - Mask)) {
        OutAligned = 0;
        return false;
    }
    OutAligned = (Value + Mask) & ~Mask;
    return true;
}

[[nodiscard]] constexpr usize AlignUp(usize Value, usize Alignment) noexcept {
    usize Aligned = 0;
    const bool Ok = TryAlignUp(Value, Alignment, Aligned);
    PLANA_ASSERT(Ok, "AlignUp invalid alignment or arithmetic overflow");
    return Aligned;
}

[[nodiscard]] void* AlignedAllocate(usize Size, usize Alignment);
void AlignedFree(void* Ptr) noexcept;

// Fast bump-pointer allocator for per-frame / scratch allocations.
class LinearAllocator {
public:
    using Marker = usize;

    explicit LinearAllocator(usize InCapacityBytes, usize BaseAlignment = 64);
    ~LinearAllocator();

    LinearAllocator(const LinearAllocator&) = delete;
    LinearAllocator& operator=(const LinearAllocator&) = delete;
    LinearAllocator(LinearAllocator&& Other) noexcept;
    LinearAllocator& operator=(LinearAllocator&& Other) noexcept;

    [[nodiscard]] void* Allocate(usize Size, usize Alignment = alignof(std::max_align_t)) noexcept;

    template <typename T, typename... Args>
    [[nodiscard]] T* Make(Args&&... ConstructArgs) {
        static_assert(
            std::is_trivially_destructible_v<T>,
            "LinearAllocator::Make requires trivially destructible types; Reset() does "
            "not invoke destructors"
        );
        void* Storage = Allocate(sizeof(T), alignof(T));
        if (Storage == nullptr) {
            return nullptr;
        }
        return std::construct_at(static_cast<T*>(Storage), std::forward<Args>(ConstructArgs)...);
    }

    template <typename T>
    [[nodiscard]] std::span<T> AllocateSpan(usize Count) {
        static_assert(
            std::is_trivially_destructible_v<T>,
            "LinearAllocator::AllocateSpan requires trivially destructible types"
        );
        if (Count == 0 || Count > (std::numeric_limits<usize>::max() / sizeof(T))) {
            return {};
        }
        void* Storage = Allocate(sizeof(T) * Count, alignof(T));
        if (Storage == nullptr) {
            return {};
        }
        T* Ptr = static_cast<T*>(Storage);
        for (usize Index = 0; Index < Count; ++Index) {
            std::construct_at(Ptr + Index);
        }
        return std::span<T>(Ptr, Count);
    }

    [[nodiscard]] Marker GetMarker() const noexcept {
        return Offset;
    }
    void Rewind(Marker SavedMarker) noexcept;
    void Reset() noexcept;

    [[nodiscard]] usize GetUsedBytes() const noexcept {
        return Offset;
    }
    [[nodiscard]] usize GetPeakBytes() const noexcept {
        return PeakOffset;
    }
    [[nodiscard]] usize GetCapacityBytes() const noexcept {
        return Capacity;
    }

private:
    u8* Buffer = nullptr;
    usize Capacity = 0;
    usize Offset = 0;
    usize PeakOffset = 0;
};

// Fixed-block O(1) free-list pool allocator.
class UntypedPoolAllocator {
public:
    UntypedPoolAllocator(usize BlockSize, usize BlockAlignment, usize InCapacity);
    ~UntypedPoolAllocator();

    UntypedPoolAllocator(const UntypedPoolAllocator&) = delete;
    UntypedPoolAllocator& operator=(const UntypedPoolAllocator&) = delete;
    UntypedPoolAllocator(UntypedPoolAllocator&& Other) noexcept;
    UntypedPoolAllocator& operator=(UntypedPoolAllocator&& Other) noexcept;

    [[nodiscard]] void* Allocate() noexcept;
    void Deallocate(void* Ptr) noexcept;
    [[nodiscard]] bool TryDeallocate(void* Ptr) noexcept;
    void Reset() noexcept;

    [[nodiscard]] bool Owns(const void* Ptr) const noexcept;
    [[nodiscard]] bool IsAllocated(const void* Ptr) const noexcept;
    [[nodiscard]] usize GetStrideBytes() const noexcept {
        return Stride;
    }
    [[nodiscard]] usize GetCapacity() const noexcept {
        return Capacity;
    }
    [[nodiscard]] usize GetActiveCount() const noexcept {
        return ActiveCount;
    }
    [[nodiscard]] usize GetPeakCount() const noexcept {
        return PeakCount;
    }

    template <typename CallbackFunction>
    void ForEachActiveSlot(CallbackFunction&& Callback) noexcept {
        if (Buffer == nullptr || Capacity == 0) {
            return;
        }
        for (usize WordIndex = 0; WordIndex < OccupancyBits.size(); ++WordIndex) {
            u64 Bits = OccupancyBits[WordIndex];
            while (Bits != 0) {
                const auto BitIndex = static_cast<usize>(std::countr_zero(Bits));
                const usize SlotIndex = WordIndex * 64 + BitIndex;
                if (SlotIndex < Capacity) {
                    Callback(Buffer + SlotIndex * Stride);
                }
                Bits &= (Bits - 1);
            }
        }
    }

private:
    struct FreeNode {
        FreeNode* Next = nullptr;
    };

    [[nodiscard]] bool TryResolveSlotIndex(const void* Ptr, usize& OutIndex) const noexcept;

    u8* Buffer = nullptr;
    FreeNode* FreeHead = nullptr;
    std::vector<u64> OccupancyBits;
    usize Stride = 0;
    usize Alignment = 0;
    usize Capacity = 0;
    usize ActiveCount = 0;
    usize PeakCount = 0;
};

template <typename T>
class PoolAllocator {
public:
    explicit PoolAllocator(usize InCapacity)
        : Pool(sizeof(T), alignof(T), InCapacity) {}

    ~PoolAllocator() {
        Reset();
    }

    PoolAllocator(const PoolAllocator&) = delete;
    PoolAllocator& operator=(const PoolAllocator&) = delete;
    PoolAllocator(PoolAllocator&&) noexcept = default;
    PoolAllocator& operator=(PoolAllocator&& Other) noexcept {
        if (this != &Other) {
            Reset();
            Pool = std::move(Other.Pool);
        }
        return *this;
    }

    template <typename... Args>
    [[nodiscard]] T* Create(Args&&... ConstructArgs) {
        void* Memory = Pool.Allocate();
        if (Memory == nullptr) {
            return nullptr;
        }
        try {
            return std::construct_at(static_cast<T*>(Memory), std::forward<Args>(ConstructArgs)...);
        } catch (...) {
            (void)Pool.TryDeallocate(Memory);
            throw;
        }
    }

    [[nodiscard]] bool Destroy(T* Object) noexcept {
        if (Object == nullptr) {
            return false;
        }
        if (!Pool.IsAllocated(Object)) {
            PLANA_ASSERT(false, "PoolAllocator::Destroy called on unowned or already-freed object");
            return false;
        }
        std::destroy_at(Object);
        return Pool.TryDeallocate(Object);
    }

    void Reset() noexcept {
        Pool.ForEachActiveSlot([](void* SlotMemory) noexcept {
            std::destroy_at(static_cast<T*>(SlotMemory));
        });
        Pool.Reset();
    }

    [[nodiscard]] bool IsLive(const T* Object) const noexcept {
        return Pool.IsAllocated(Object);
    }
    [[nodiscard]] usize GetCapacity() const noexcept {
        return Pool.GetCapacity();
    }
    [[nodiscard]] usize GetActiveCount() const noexcept {
        return Pool.GetActiveCount();
    }
    [[nodiscard]] usize GetPeakCount() const noexcept {
        return Pool.GetPeakCount();
    }

private:
    UntypedPoolAllocator Pool;
};

}  // namespace plana::core
