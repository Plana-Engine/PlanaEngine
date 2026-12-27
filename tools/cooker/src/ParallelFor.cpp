#include "plana/cooker/ParallelFor.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

#include "plana/core/Thread.h"

namespace plana::cooker {

namespace {

[[nodiscard]] std::atomic<i64>& IdleCores() {
    static std::atomic<i64> Count{std::max<i64>(std::thread::hardware_concurrency(), 1) - 1};
    return Count;
}

[[nodiscard]] bool TryTakeIdleCore() {
    if (IdleCores().fetch_sub(1) > 0) {
        return true;
    }
    IdleCores().fetch_add(1);
    return false;
}

}  // namespace

void ParallelFor(usize Count, const std::function<void(usize Index)>& Body) {
    std::atomic<usize> Next{0};
    const auto Work = [&] {
        for (usize Index = Next.fetch_add(1); Index < Count; Index = Next.fetch_add(1)) {
            Body(Index);
        }
    };
    std::vector<std::jthread> Helpers;
    while (Helpers.size() + 1u < Count && TryTakeIdleCore()) {
        Helpers.push_back(core::StartThread([&Work] {
            Work();
            IdleCores().fetch_add(1);
        }));
    }
    Work();
}

}  // namespace plana::cooker
