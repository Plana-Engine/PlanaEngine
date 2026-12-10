#pragma once

#include <atomic>
#include <concepts>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::core {

struct JobCounter {
    std::atomic<u32> Remaining{0};
};

class JobHandle {
public:
    JobHandle() noexcept = default;
    explicit JobHandle(std::shared_ptr<JobCounter> InCounter) noexcept
        : Counter(std::move(InCounter)) {}

    [[nodiscard]] bool IsValid() const noexcept {
        return Counter != nullptr;
    }

    [[nodiscard]] bool IsComplete() const noexcept {
        return Counter == nullptr || Counter->Remaining.load(std::memory_order_acquire) == 0;
    }

private:
    friend class JobSystem;
    std::shared_ptr<JobCounter> Counter;
};

// Mutex-protected Work-Stealing JobSystem v1.
// Supports nested Dispatch/ParallelFor and help-while-waiting without deadlocks.
class JobSystem {
public:
    // An engine service (plana/world/EngineService.h): systems declare it in their view to use it.
    static constexpr std::string_view ServiceName = "JobSystem";

    JobSystem() = default;
    ~JobSystem();

    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    void Initialize(u32 RequestedWorkers = 0);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept {
        return Initialized.load(std::memory_order_acquire);
    }

    [[nodiscard]] u32 GetWorkerCount() const noexcept {
        return WorkerCount.load(std::memory_order_acquire);
    }

    JobHandle Dispatch(std::function<void()> Job);
    JobHandle DispatchBatch(u32 JobCount, std::function<void(u32 JobIndex)> JobBody);

    JobHandle ParallelForRange(u32 ItemCount, u32 GrainSize, std::function<void(u32 Begin, u32 End)> RangeFunction);

    template <typename Function>
        requires std::invocable<Function, u32, u32>
    JobHandle ParallelFor(u32 ItemCount, u32 GrainSize, Function&& RangeFunction) {
        return ParallelForRange(
            ItemCount,
            GrainSize,
            std::function<void(u32, u32)>(std::forward<Function>(RangeFunction))
        );
    }

    template <typename Function>
        requires(std::invocable<Function, u32> && !std::invocable<Function, u32, u32>)
    JobHandle ParallelFor(u32 ItemCount, u32 GrainSize, Function&& ItemFunction) {
        auto SharedFunction = std::make_shared<std::decay_t<Function>>(std::forward<Function>(ItemFunction));
        return ParallelForRange(ItemCount, GrainSize, [SharedFunction](u32 Begin, u32 End) {
            for (u32 Index = Begin; Index < End; ++Index) {
                (*SharedFunction)(Index);
            }
        });
    }

    void Wait(const JobHandle& Handle);
    // Waits until every job of this pool has finished, except the jobs the calling thread is running: a job may call
    // it.
    void WaitIdle();

    [[nodiscard]] Json Inspect() const;

private:
    struct JobItem {
        std::function<void()> Task;
        std::shared_ptr<JobCounter> Counter;
    };

    struct WorkerQueue {
        mutable std::mutex Mutex;
        std::deque<JobItem> Deque;
    };

    [[nodiscard]] bool TryReserveInFlight(u32 JobCount, std::string_view Caller);
    void WorkerLoop(u32 WorkerIndex);
    [[nodiscard]] bool TryExecuteOneJob(u32 CallerWorkerIndex);
    [[nodiscard]] bool TryPopOrSteal(u32 CallerWorkerIndex, JobItem& OutJob);
    void ExecuteJob(JobItem& Job);

    std::vector<std::unique_ptr<WorkerQueue>> Queues;
    std::vector<std::thread> Workers;

    mutable std::mutex WakeMutex;
    std::condition_variable WorkerWakeCondition;
    std::condition_variable CompletionCondition;

    std::atomic<bool> Initialized{false};
    std::atomic<bool> AcceptingJobs{false};
    std::atomic<bool> Stopping{false};
    std::atomic<u32> NextSubmitQueue{0};
    std::atomic<u64> QueuedJobs{0};
    std::atomic<u64> InFlightJobs{0};
    std::atomic<u32> IdleWaiters{0};
    std::atomic<u64> TotalDispatched{0};
    std::atomic<u64> TotalCompleted{0};
    std::atomic<u64> TotalStolen{0};

    std::atomic<u32> WorkerCount{0};
};

}  // namespace plana::core
