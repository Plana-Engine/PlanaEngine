#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <limits>
#include <vector>

#include "plana/core/Memory.h"

namespace {

struct alignas(64) AlignedPayload {
    std::array<plana::u64, 8> Values{};
};

struct TrackedObject {
    inline static int LiveInstances = 0;
    int Id = 0;

    explicit TrackedObject(int InId)
        : Id(InId) {
        ++LiveInstances;
    }
    ~TrackedObject() {
        --LiveInstances;
    }
    TrackedObject(const TrackedObject&) = delete;
    TrackedObject& operator=(const TrackedObject&) = delete;
};

}  // namespace

TEST_CASE("LinearAllocator bump allocation, alignment, rewind, and reset", "[core][memory]") {
    plana::core::LinearAllocator Arena(4096);
    REQUIRE(Arena.GetCapacityBytes() == 4096);
    REQUIRE(Arena.GetUsedBytes() == 0);

    auto* BytePtr = static_cast<plana::u8*>(Arena.Allocate(1, 1));
    REQUIRE(BytePtr != nullptr);

    const plana::core::LinearAllocator::Marker SavedMarker = Arena.GetMarker();

    auto* AlignedPtr = Arena.Make<AlignedPayload>();
    REQUIRE(AlignedPtr != nullptr);
    REQUIRE((reinterpret_cast<std::uintptr_t>(AlignedPtr) % 64) == 0);

    auto Span = Arena.AllocateSpan<plana::u32>(32);
    REQUIRE(Span.size() == 32);
    for (plana::usize Index = 0; Index < Span.size(); ++Index) {
        Span[Index] = static_cast<plana::u32>(Index * 3);
    }
    REQUIRE(Span[10] == 30);

    const plana::usize PeakBeforeRewind = Arena.GetPeakBytes();
    REQUIRE(PeakBeforeRewind >= sizeof(AlignedPayload) + 32 * sizeof(plana::u32));

    Arena.Rewind(SavedMarker);
    REQUIRE(Arena.GetUsedBytes() == SavedMarker);
    REQUIRE(Arena.GetPeakBytes() == PeakBeforeRewind);

    REQUIRE(Arena.Allocate(8192, 16) == nullptr);

    Arena.Reset();
    REQUIRE(Arena.GetUsedBytes() == 0);
    REQUIRE(Arena.GetPeakBytes() == PeakBeforeRewind);
}

TEST_CASE("PoolAllocator lifecycle, free-list reuse, and exhaustion", "[core][memory]") {
    TrackedObject::LiveInstances = 0;
    {
        plana::core::PoolAllocator<TrackedObject> Pool(4);
        REQUIRE(Pool.GetCapacity() == 4);
        REQUIRE(Pool.GetActiveCount() == 0);

        std::vector<TrackedObject*> Items;
        for (int Index = 0; Index < 4; ++Index) {
            TrackedObject* Object = Pool.Create(100 + Index);
            REQUIRE(Object != nullptr);
            REQUIRE(Object->Id == 100 + Index);
            Items.push_back(Object);
        }

        REQUIRE(TrackedObject::LiveInstances == 4);
        REQUIRE(Pool.GetActiveCount() == 4);
        REQUIRE(Pool.Create(999) == nullptr);

        CHECK(Pool.Destroy(Items[1]));
        CHECK(Pool.Destroy(Items[2]));
        REQUIRE(TrackedObject::LiveInstances == 2);
        REQUIRE(Pool.GetActiveCount() == 2);

        TrackedObject* Reused = Pool.Create(777);
        REQUIRE(Reused != nullptr);
        REQUIRE(Reused->Id == 777);
        REQUIRE(TrackedObject::LiveInstances == 3);

        CHECK(Pool.Destroy(Items[0]));
        CHECK(Pool.Destroy(Items[3]));
        CHECK(Pool.Destroy(Reused));
        REQUIRE(TrackedObject::LiveInstances == 0);
        REQUIRE(Pool.GetActiveCount() == 0);
        REQUIRE(Pool.GetPeakCount() == 4);
    }
    REQUIRE(TrackedObject::LiveInstances == 0);
}

TEST_CASE("Memory allocators guard arithmetic overflow, double-free, and live destructors", "[core][memory]") {
    plana::usize Aligned = 0;
    REQUIRE_FALSE(plana::core::TryAlignUp(std::numeric_limits<plana::usize>::max(), 64, Aligned));
    REQUIRE_FALSE(plana::core::TryAlignUp(128, 0, Aligned));
    REQUIRE_FALSE(plana::core::TryAlignUp(128, 3, Aligned));
    REQUIRE(plana::core::TryAlignUp(65, 64, Aligned));
    REQUIRE(Aligned == 128);

    plana::core::LinearAllocator Arena(256);
    REQUIRE(Arena.AllocateSpan<plana::u64>(std::numeric_limits<plana::usize>::max()).empty());

    // UntypedPoolAllocator occupancy bitset deterministically rejects double-free & foreign ptrs.
    plana::core::UntypedPoolAllocator RawPool(32, 16, 4);
    void* BlockA = RawPool.Allocate();
    void* BlockB = RawPool.Allocate();
    REQUIRE(BlockA != nullptr);
    REQUIRE(BlockB != nullptr);
    REQUIRE(RawPool.IsAllocated(BlockA));
    REQUIRE(RawPool.IsAllocated(BlockB));

    plana::u64 StackDummy = 0;
    REQUIRE_FALSE(RawPool.Owns(&StackDummy));
    REQUIRE_FALSE(RawPool.TryDeallocate(&StackDummy));

    REQUIRE(RawPool.TryDeallocate(BlockA));
    REQUIRE_FALSE(RawPool.IsAllocated(BlockA));
    // Double-free must be rejected without corrupting FreeHead or ActiveCount!
    REQUIRE_FALSE(RawPool.TryDeallocate(BlockA));
    REQUIRE(RawPool.GetActiveCount() == 1);
    REQUIRE(RawPool.TryDeallocate(BlockB));
    REQUIRE(RawPool.GetActiveCount() == 0);

    // PoolAllocator<T> automatically invokes ~T() on remaining live objects during Reset() & dtor.
    TrackedObject::LiveInstances = 0;
    {
        plana::core::PoolAllocator<TrackedObject> ScopedPool(4);
        TrackedObject* Object0 = ScopedPool.Create(10);
        TrackedObject* Object1 = ScopedPool.Create(20);
        REQUIRE(Object0 != nullptr);
        REQUIRE(Object1 != nullptr);
        REQUIRE(TrackedObject::LiveInstances == 2);

        ScopedPool.Reset();
        REQUIRE(TrackedObject::LiveInstances == 0);
        REQUIRE(ScopedPool.GetActiveCount() == 0);

        REQUIRE(ScopedPool.Create(30) != nullptr);
        REQUIRE(ScopedPool.Create(40) != nullptr);
        REQUIRE(TrackedObject::LiveInstances == 2);
    }
    REQUIRE(TrackedObject::LiveInstances == 0);
}
