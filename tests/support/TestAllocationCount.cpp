#include "TestAllocationCount.h"

#include <atomic>
#include <cstdlib>
#include <new>

namespace {

std::atomic<plana::u64> AllocationCount = 0;

}  // namespace

namespace plana::test {

u64 GetAllocationCount() noexcept {
    return AllocationCount.load(std::memory_order_relaxed);
}

}  // namespace plana::test

#if PLANA_TEST_COUNTS_ALLOCATIONS
// The array and nothrow forms of the standard library call these two.
void* operator new(std::size_t SizeBytes) {
    AllocationCount.fetch_add(1, std::memory_order_relaxed);
    if (void* const Memory = std::malloc(SizeBytes == 0 ? 1 : SizeBytes); Memory != nullptr) {
        return Memory;
    }
    throw std::bad_alloc();
}

void operator delete(void* Memory) noexcept {
    std::free(Memory);
}

void operator delete(void* Memory, std::size_t) noexcept {
    std::free(Memory);
}
#endif
