#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <vector>

#include "plana/core/Memory.h"

namespace {

struct alignas(64) AlignedPayload {
    std::array<plana::u64, 8> Values{};
};

struct TrackedObject {
    inline static int LiveInstances = 0;
    int Id = 0;

    explicit TrackedObject(int InId) : Id(InId) { ++LiveInstances; }
    ~TrackedObject() { --LiveInstances; }
};

}  // namespace

TEST_CASE("LinearAllocator bump allocation, alignment, rewind, and reset", "[core][memory]") {
    plana::core::LinearAllocator Arena(4096);
    REQUIRE(Arena.GetCapacityBytes() == 4096);
    REQUIRE(Arena.GetUsedBytes() == 0);

    auto* BytePtr = static_cast<plana::u8*>(Arena.Allocate(1, 1));
    REQUIRE(BytePtr != nullptr);

    const auto SavedMarker = Arena.GetMarker();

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
            TrackedObject* Obj = Pool.Create(100 + Index);
            REQUIRE(Obj != nullptr);
            REQUIRE(Obj->Id == 100 + Index);
            Items.push_back(Obj);
        }

        REQUIRE(TrackedObject::LiveInstances == 4);
        REQUIRE(Pool.GetActiveCount() == 4);
        REQUIRE(Pool.Create(999) == nullptr);

        Pool.Destroy(Items[1]);
        Pool.Destroy(Items[2]);
        REQUIRE(TrackedObject::LiveInstances == 2);
        REQUIRE(Pool.GetActiveCount() == 2);

        TrackedObject* Reused = Pool.Create(777);
        REQUIRE(Reused != nullptr);
        REQUIRE(Reused->Id == 777);
        REQUIRE(TrackedObject::LiveInstances == 3);

        Pool.Destroy(Items[0]);
        Pool.Destroy(Items[3]);
        Pool.Destroy(Reused);
        REQUIRE(TrackedObject::LiveInstances == 0);
        REQUIRE(Pool.GetActiveCount() == 0);
        REQUIRE(Pool.GetPeakCount() == 4);
    }
    REQUIRE(TrackedObject::LiveInstances == 0);
}
