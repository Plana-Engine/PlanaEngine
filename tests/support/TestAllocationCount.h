#pragma once

#include "plana/core/Types.h"

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PLANA_TEST_COUNTS_ALLOCATIONS 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define PLANA_TEST_COUNTS_ALLOCATIONS 0
#endif
#endif
#ifndef PLANA_TEST_COUNTS_ALLOCATIONS
#define PLANA_TEST_COUNTS_ALLOCATIONS 1
#endif

namespace plana::test {

// Every operator new of this test program so far, on all threads. Stays 0 in sanitizer builds, which need their own
// operator new to check how memory is freed.
[[nodiscard]] u64 GetAllocationCount() noexcept;

}  // namespace plana::test
