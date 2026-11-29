#include "plana/core/JobSystem.h"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <nlohmann/json.hpp>

#include "plana/core/Assert.h"

namespace plana::core {

namespace {

constexpr u32 ExternalThreadIndex = std::numeric_limits<u32>::max();

struct WorkerTlsContext {
    const JobSystem* Owner = nullptr;
    u32 Index = ExternalThreadIndex;
};

thread_local WorkerTlsContext WorkerTls{};

}  // namespace

JobSystem::~JobSystem() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][JobSystem] Exception during destructor Shutdown\n", stderr);
    }
}

void JobSystem::Initialize(u32 RequestedWorkers) {
    if (Initialized.load(std::memory_order_acquire)) {
        return;
    }

    u32 Count = RequestedWorkers;
    if (Count == 0) {
        const u32 HardwareThreads = std::thread::hardware_concurrency();
        Count = (HardwareThreads > 1) ? (HardwareThreads - 1) : 1u;
    }

    Stopping.store(false, std::memory_order_release);
    QueuedJobs.store(0, std::memory_order_relaxed);
    InFlightJobs.store(0, std::memory_order_relaxed);
    TotalDispatched.store(0, std::memory_order_relaxed);
    TotalCompleted.store(0, std::memory_order_relaxed);
    TotalStolen.store(0, std::memory_order_relaxed);
    NextSubmitQueue.store(0, std::memory_order_relaxed);

    WorkerCount = Count;
    Queues.clear();
    Queues.reserve(WorkerCount);
    for (u32 Index = 0; Index < WorkerCount; ++Index) {
        Queues.push_back(std::make_unique<WorkerQueue>());
    }

    Initialized.store(true, std::memory_order_release);

    Workers.reserve(WorkerCount);
    for (u32 Index = 0; Index < WorkerCount; ++Index) {
        Workers.emplace_back([this, Index]() { WorkerLoop(Index); });
    }
}

void JobSystem::Shutdown() {
    if (!Initialized.load(std::memory_order_acquire)) {
        return;
    }

    WaitIdle();

    {
        std::scoped_lock Lock(WakeMutex);
        Stopping.store(true, std::memory_order_release);
    }
    WakeCv.notify_all();

    for (auto& Worker : Workers) {
        if (Worker.joinable()) {
            Worker.join();
        }
    }
    Workers.clear();
    Queues.clear();
    WorkerCount = 0;
    Initialized.store(false, std::memory_order_release);
}

JobHandle JobSystem::Dispatch(std::function<void()> Job) {
    PLANA_VERIFY(Initialized.load(std::memory_order_acquire),
                 "JobSystem::Dispatch called before Initialize()");
    if (!Job) {
        return JobHandle{};
    }

    auto Counter = std::make_shared<JobCounter>();
    Counter->Remaining.store(1, std::memory_order_relaxed);

    InFlightJobs.fetch_add(1, std::memory_order_acq_rel);
    TotalDispatched.fetch_add(1, std::memory_order_relaxed);

    const u32 TargetQueue =
        (WorkerTls.Owner == this && WorkerTls.Index < WorkerCount)
            ? WorkerTls.Index
            : (NextSubmitQueue.fetch_add(1, std::memory_order_relaxed) % WorkerCount);

    {
        std::scoped_lock QueueLock(Queues[TargetQueue]->Mutex);
        Queues[TargetQueue]->Deque.push_back(JobItem{
            .Task = std::move(Job),
            .Counter = Counter,
        });
        QueuedJobs.fetch_add(1, std::memory_order_release);
    }

    {
        std::scoped_lock WakeLock(WakeMutex);
    }
    WakeCv.notify_one();

    return JobHandle{std::move(Counter)};
}

JobHandle JobSystem::DispatchBatch(u32 JobCount, std::function<void(u32 JobIndex)> JobFn) {
    PLANA_VERIFY(Initialized.load(std::memory_order_acquire),
                 "JobSystem::DispatchBatch called before Initialize()");
    if (JobCount == 0 || !JobFn) {
        return JobHandle{};
    }

    auto Counter = std::make_shared<JobCounter>();
    Counter->Remaining.store(JobCount, std::memory_order_relaxed);

    auto SharedFn = std::make_shared<std::function<void(u32)>>(std::move(JobFn));

    InFlightJobs.fetch_add(JobCount, std::memory_order_acq_rel);
    TotalDispatched.fetch_add(JobCount, std::memory_order_relaxed);

    const bool FromWorker = (WorkerTls.Owner == this && WorkerTls.Index < WorkerCount);
    const u32 BaseQueue = FromWorker
                              ? WorkerTls.Index
                              : NextSubmitQueue.fetch_add(JobCount, std::memory_order_relaxed);

    if (FromWorker) {
        std::scoped_lock QueueLock(Queues[BaseQueue]->Mutex);
        for (u32 Index = 0; Index < JobCount; ++Index) {
            Queues[BaseQueue]->Deque.push_back(JobItem{
                .Task = [SharedFn, Index]() { (*SharedFn)(Index); },
                .Counter = Counter,
            });
        }
        QueuedJobs.fetch_add(JobCount, std::memory_order_release);
    } else {
        for (u32 Index = 0; Index < JobCount; ++Index) {
            const u32 QueueIndex = (BaseQueue + Index) % WorkerCount;
            std::scoped_lock QueueLock(Queues[QueueIndex]->Mutex);
            Queues[QueueIndex]->Deque.push_back(JobItem{
                .Task = [SharedFn, Index]() { (*SharedFn)(Index); },
                .Counter = Counter,
            });
            QueuedJobs.fetch_add(1, std::memory_order_release);
        }
    }

    {
        std::scoped_lock WakeLock(WakeMutex);
    }
    if (JobCount == 1) {
        WakeCv.notify_one();
    } else {
        WakeCv.notify_all();
    }

    return JobHandle{std::move(Counter)};
}

JobHandle JobSystem::ParallelForRange(u32 ItemCount, u32 GrainSize,
                                      std::function<void(u32 Begin, u32 End)> RangeFn) {
    if (ItemCount == 0 || !RangeFn) {
        return JobHandle{};
    }
    const u32 EffectiveGrain = std::max(1u, GrainSize);
    const u32 BatchCount = (ItemCount + EffectiveGrain - 1) / EffectiveGrain;

    auto SharedRangeFn = std::make_shared<std::function<void(u32, u32)>>(std::move(RangeFn));

    return DispatchBatch(BatchCount, [SharedRangeFn, ItemCount, EffectiveGrain](u32 BatchIndex) {
        const u32 Begin = BatchIndex * EffectiveGrain;
        const u32 End = std::min(ItemCount, Begin + EffectiveGrain);
        (*SharedRangeFn)(Begin, End);
    });
}

void JobSystem::Wait(const JobHandle& Handle) {
    if (Handle.IsComplete()) {
        return;
    }

    const u32 CallerIndex = (WorkerTls.Owner == this) ? WorkerTls.Index : ExternalThreadIndex;

    while (!Handle.IsComplete()) {
        if (TryExecuteOneJob(CallerIndex)) {
            continue;
        }

        std::unique_lock Lock(WakeMutex);
        WakeCv.wait(Lock, [this, &Handle]() {
            return Handle.IsComplete() || QueuedJobs.load(std::memory_order_acquire) > 0 ||
                   Stopping.load(std::memory_order_acquire);
        });
    }
}

void JobSystem::WaitIdle() {
    if (!Initialized.load(std::memory_order_acquire)) {
        return;
    }

    const u32 CallerIndex = (WorkerTls.Owner == this) ? WorkerTls.Index : ExternalThreadIndex;

    while (InFlightJobs.load(std::memory_order_acquire) > 0) {
        if (TryExecuteOneJob(CallerIndex)) {
            continue;
        }

        std::unique_lock Lock(WakeMutex);
        WakeCv.wait(Lock, [this]() {
            return InFlightJobs.load(std::memory_order_acquire) == 0 ||
                   QueuedJobs.load(std::memory_order_acquire) > 0 ||
                   Stopping.load(std::memory_order_acquire);
        });
    }
}

nlohmann::json JobSystem::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::core::JobSystem"},
        {"initialized", Initialized.load(std::memory_order_acquire)},
        {"worker_count", WorkerCount},
        {"queued_jobs", QueuedJobs.load(std::memory_order_relaxed)},
        {"in_flight_jobs", InFlightJobs.load(std::memory_order_relaxed)},
        {"total_dispatched", TotalDispatched.load(std::memory_order_relaxed)},
        {"total_completed", TotalCompleted.load(std::memory_order_relaxed)},
        {"total_stolen", TotalStolen.load(std::memory_order_relaxed)},
    };
}

void JobSystem::WorkerLoop(u32 WorkerIndex) {
    WorkerTls.Owner = this;
    WorkerTls.Index = WorkerIndex;

    while (true) {
        if (TryExecuteOneJob(WorkerIndex)) {
            continue;
        }

        std::unique_lock Lock(WakeMutex);
        WakeCv.wait(Lock, [this]() {
            return Stopping.load(std::memory_order_acquire) ||
                   QueuedJobs.load(std::memory_order_acquire) > 0;
        });

        if (Stopping.load(std::memory_order_acquire) &&
            QueuedJobs.load(std::memory_order_acquire) == 0) {
            break;
        }
    }

    WorkerTls = WorkerTlsContext{};
}

bool JobSystem::TryExecuteOneJob(u32 CallerWorkerIndex) {
    if (QueuedJobs.load(std::memory_order_acquire) == 0) {
        return false;
    }

    JobItem Job;
    if (!TryPopOrSteal(CallerWorkerIndex, Job)) {
        return false;
    }

    ExecuteJob(Job);
    return true;
}

bool JobSystem::TryPopOrSteal(u32 CallerWorkerIndex, JobItem& OutJob) {
    if (WorkerCount == 0) {
        return false;
    }

    // 1. Local LIFO pop for cache locality if called from a worker thread.
    if (CallerWorkerIndex < WorkerCount) {
        std::scoped_lock Lock(Queues[CallerWorkerIndex]->Mutex);
        auto& Deque = Queues[CallerWorkerIndex]->Deque;
        if (!Deque.empty()) {
            OutJob = std::move(Deque.back());
            Deque.pop_back();
            QueuedJobs.fetch_sub(1, std::memory_order_acq_rel);
            return true;
        }
    }

    // 2. Work-stealing FIFO pop from other worker queues.
    const u32 StartOffset = (CallerWorkerIndex < WorkerCount) ? (CallerWorkerIndex + 1) : 0u;
    for (u32 Offset = 0; Offset < WorkerCount; ++Offset) {
        const u32 Victim = (StartOffset + Offset) % WorkerCount;
        if (Victim == CallerWorkerIndex) {
            continue;
        }
        std::scoped_lock Lock(Queues[Victim]->Mutex);
        auto& Deque = Queues[Victim]->Deque;
        if (!Deque.empty()) {
            OutJob = std::move(Deque.front());
            Deque.pop_front();
            QueuedJobs.fetch_sub(1, std::memory_order_acq_rel);
            if (CallerWorkerIndex < WorkerCount) {
                TotalStolen.fetch_add(1, std::memory_order_relaxed);
            }
            return true;
        }
    }

    return false;
}

void JobSystem::ExecuteJob(JobItem& Job) {
    struct ScopeFinalizer {
        JobSystem* Self;
        std::shared_ptr<JobCounter> Counter;

        ~ScopeFinalizer() {
            Self->TotalCompleted.fetch_add(1, std::memory_order_relaxed);
            const u32 PrevCounter =
                Counter ? Counter->Remaining.fetch_sub(1, std::memory_order_acq_rel) : 0u;
            const u64 PrevInFlight = Self->InFlightJobs.fetch_sub(1, std::memory_order_acq_rel);

            if (PrevCounter == 1 || PrevInFlight == 1) {
                try {
                    std::scoped_lock Lock(Self->WakeMutex);
                } catch (...) {
                    std::fputs("[ERROR][JobSystem] Failed to lock WakeMutex\n", stderr);
                }
                Self->WakeCv.notify_all();
            }
        }
    } Finalizer{.Self = this, .Counter = std::move(Job.Counter)};

    if (Job.Task) {
        Job.Task();
    }
}

}  // namespace plana::core
