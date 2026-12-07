#include "plana/core/JobSystem.h"

#include <algorithm>
#include <cstdio>
#include <format>
#include <limits>
#include <nlohmann/json.hpp>

#include "plana/core/Assert.h"
#include "plana/core/Profiler.h"
#include "plana/core/ScopeExit.h"

namespace plana::core {

namespace {

constexpr u32 ExternalThreadIndex = std::numeric_limits<u32>::max();

struct WorkerThreadLocalContext {
    const JobSystem* Owner = nullptr;
    u32 Index = ExternalThreadIndex;
};

thread_local WorkerThreadLocalContext WorkerThreadLocal{};

// The jobs this thread is running right now (a job that waits helps run others, so they nest). WaitIdle leaves
// these out: they cannot finish while their own thread waits inside them.
struct RunningJobsContext {
    const JobSystem* Owner = nullptr;
    u64 Depth = 0;
};

thread_local RunningJobsContext RunningJobs{};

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

    WorkerCount.store(Count, std::memory_order_release);
    Queues.clear();
    Queues.reserve(Count);
    for (u32 Index = 0; Index < Count; ++Index) {
        Queues.push_back(std::make_unique<WorkerQueue>());
    }

    AcceptingJobs.store(true, std::memory_order_release);
    Initialized.store(true, std::memory_order_release);

    Workers.reserve(Count);
    for (u32 Index = 0; Index < Count; ++Index) {
        Workers.emplace_back([this, Index]() {
            WorkerLoop(Index);
        });
    }
}

void JobSystem::Shutdown() {
    if (!AcceptingJobs.exchange(false, std::memory_order_seq_cst)) {
        return;
    }

    WaitIdle();

    {
        std::scoped_lock Lock(WakeMutex);
        Stopping.store(true, std::memory_order_release);
    }
    WorkerWakeCondition.notify_all();
    CompletionCondition.notify_all();

    for (auto& Worker : Workers) {
        if (Worker.joinable()) {
            Worker.join();
        }
    }
    Workers.clear();
    Queues.clear();
    WorkerCount.store(0, std::memory_order_release);
    Initialized.store(false, std::memory_order_release);
}

bool JobSystem::TryReserveInFlight(u32 JobCount, std::string_view Caller) {
    // Count the jobs as in flight before the one AcceptingJobs check. Shutdown clears AcceptingJobs and then waits
    // for InFlightJobs to reach zero before it clears Queues, so (both sides sequentially consistent) either this
    // check sees the shutdown and backs out, or Shutdown sees these jobs and waits for them. The same check reports
    // a refused dispatch, so every refusal is reported.
    InFlightJobs.fetch_add(JobCount, std::memory_order_seq_cst);
    const bool Accepting = AcceptingJobs.load(std::memory_order_seq_cst);
    if (Accepting) {
        return true;
    }
    InFlightJobs.fetch_sub(JobCount, std::memory_order_seq_cst);
    {
        std::scoped_lock WakeLock(WakeMutex);
    }
    CompletionCondition.notify_all();
    PLANA_VERIFY(Accepting, "{} called before Initialize() or during Shutdown()", Caller);
    return false;
}

JobHandle JobSystem::Dispatch(std::function<void()> Job) {
    if (!Job || !TryReserveInFlight(1, "JobSystem::Dispatch")) {
        return JobHandle{};
    }
    // Initialize sets WorkerCount before AcceptingJobs, and Shutdown clears it only after the reserved job is done.
    const u32 Count = WorkerCount.load(std::memory_order_acquire);

    auto Counter = std::make_shared<JobCounter>();
    Counter->Remaining.store(1, std::memory_order_relaxed);
    TotalDispatched.fetch_add(1, std::memory_order_relaxed);

    const u32 TargetQueue = (WorkerThreadLocal.Owner == this && WorkerThreadLocal.Index < Count)
        ? WorkerThreadLocal.Index
        : (NextSubmitQueue.fetch_add(1, std::memory_order_relaxed) % Count);

    {
        std::scoped_lock QueueLock(Queues[TargetQueue]->Mutex);
        Queues[TargetQueue]->Deque.push_back(
            JobItem{
                .Task = std::move(Job),
                .Counter = Counter,
            }
        );
        QueuedJobs.fetch_add(1, std::memory_order_release);
    }

    {
        std::scoped_lock WakeLock(WakeMutex);
    }
    WorkerWakeCondition.notify_one();
    CompletionCondition.notify_all();

    return JobHandle{std::move(Counter)};
}

JobHandle JobSystem::DispatchBatch(u32 JobCount, std::function<void(u32 JobIndex)> JobBody) {
    if (JobCount == 0 || !JobBody || !TryReserveInFlight(JobCount, "JobSystem::DispatchBatch")) {
        return JobHandle{};
    }
    // Initialize sets WorkerCount before AcceptingJobs, and Shutdown clears it only after the reserved jobs are done.
    const u32 Count = WorkerCount.load(std::memory_order_acquire);

    auto Counter = std::make_shared<JobCounter>();
    Counter->Remaining.store(JobCount, std::memory_order_relaxed);

    auto SharedFunction = std::make_shared<std::function<void(u32)>>(std::move(JobBody));
    TotalDispatched.fetch_add(JobCount, std::memory_order_relaxed);

    const bool FromWorker = (WorkerThreadLocal.Owner == this && WorkerThreadLocal.Index < Count);
    const u32 BaseQueue =
        FromWorker ? WorkerThreadLocal.Index : NextSubmitQueue.fetch_add(JobCount, std::memory_order_relaxed);

    if (FromWorker) {
        std::scoped_lock QueueLock(Queues[BaseQueue]->Mutex);
        for (u32 Index = 0; Index < JobCount; ++Index) {
            Queues[BaseQueue]->Deque.push_back(
                JobItem{
                    .Task =
                        [SharedFunction, Index]() {
                            (*SharedFunction)(Index);
                        },
                    .Counter = Counter,
                }
            );
        }
        QueuedJobs.fetch_add(JobCount, std::memory_order_release);
    } else {
        for (u32 Index = 0; Index < JobCount; ++Index) {
            const u32 QueueIndex = (BaseQueue + Index) % Count;
            std::scoped_lock QueueLock(Queues[QueueIndex]->Mutex);
            Queues[QueueIndex]->Deque.push_back(
                JobItem{
                    .Task =
                        [SharedFunction, Index]() {
                            (*SharedFunction)(Index);
                        },
                    .Counter = Counter,
                }
            );
            QueuedJobs.fetch_add(1, std::memory_order_release);
        }
    }

    {
        std::scoped_lock WakeLock(WakeMutex);
    }
    if (JobCount == 1) {
        WorkerWakeCondition.notify_one();
    } else {
        WorkerWakeCondition.notify_all();
    }
    CompletionCondition.notify_all();

    return JobHandle{std::move(Counter)};
}

JobHandle JobSystem::ParallelForRange(
    u32 ItemCount,
    u32 GrainSize,
    std::function<void(u32 Begin, u32 End)> RangeFunction
) {
    if (ItemCount == 0 || !RangeFunction) {
        return JobHandle{};
    }
    const u32 EffectiveGrain = std::max(1u, GrainSize);
    const u32 BatchCount = ((ItemCount - 1u) / EffectiveGrain) + 1u;

    auto SharedRangeFunction = std::make_shared<std::function<void(u32, u32)>>(std::move(RangeFunction));

    return DispatchBatch(BatchCount, [SharedRangeFunction, ItemCount, EffectiveGrain](u32 BatchIndex) {
        const u32 Begin = BatchIndex * EffectiveGrain;
        const u32 End = Begin + std::min(EffectiveGrain, ItemCount - Begin);
        (*SharedRangeFunction)(Begin, End);
    });
}

void JobSystem::Wait(const JobHandle& Handle) {
    if (Handle.IsComplete()) {
        return;
    }

    const u32 CallerIndex = (WorkerThreadLocal.Owner == this) ? WorkerThreadLocal.Index : ExternalThreadIndex;

    while (!Handle.IsComplete()) {
        if (TryExecuteOneJob(CallerIndex)) {
            continue;
        }
        if (Stopping.load(std::memory_order_acquire) && QueuedJobs.load(std::memory_order_acquire) == 0) {
            break;
        }

        std::unique_lock Lock(WakeMutex);
        CompletionCondition.wait(Lock, [this, &Handle]() {
            return Handle.IsComplete() || QueuedJobs.load(std::memory_order_acquire) > 0 ||
                Stopping.load(std::memory_order_acquire);
        });
    }
}

void JobSystem::WaitIdle() {
    if (!Initialized.load(std::memory_order_acquire)) {
        return;
    }

    const u32 CallerIndex = (WorkerThreadLocal.Owner == this) ? WorkerThreadLocal.Index : ExternalThreadIndex;
    // Any thread can be inside jobs of this pool: a worker, or another thread that ran jobs while it waited.
    const u64 TargetInFlight = (RunningJobs.Owner == this) ? RunningJobs.Depth : 0ULL;

    IdleWaiters.fetch_add(1, std::memory_order_seq_cst);
    const ScopeExit LeaveWaiters([this] {
        IdleWaiters.fetch_sub(1, std::memory_order_seq_cst);
    });

    // Sequentially consistent so Shutdown sees every job a racing TryReserveInFlight let through.
    while (InFlightJobs.load(std::memory_order_seq_cst) > TargetInFlight) {
        if (TryExecuteOneJob(CallerIndex)) {
            continue;
        }
        if (Stopping.load(std::memory_order_acquire) && QueuedJobs.load(std::memory_order_acquire) == 0) {
            break;
        }

        std::unique_lock Lock(WakeMutex);
        CompletionCondition.wait(Lock, [this, TargetInFlight]() {
            return InFlightJobs.load(std::memory_order_seq_cst) <= TargetInFlight ||
                QueuedJobs.load(std::memory_order_acquire) > 0 || Stopping.load(std::memory_order_acquire);
        });
    }
}

nlohmann::json JobSystem::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::core::JobSystem"},
        {"initialized", Initialized.load(std::memory_order_acquire)},
        {"worker_count", WorkerCount.load(std::memory_order_relaxed)},
        {"queued_jobs", QueuedJobs.load(std::memory_order_relaxed)},
        {"in_flight_jobs", InFlightJobs.load(std::memory_order_relaxed)},
        {"total_dispatched", TotalDispatched.load(std::memory_order_relaxed)},
        {"total_completed", TotalCompleted.load(std::memory_order_relaxed)},
        {"total_stolen", TotalStolen.load(std::memory_order_relaxed)},
    };
}

void JobSystem::WorkerLoop(u32 WorkerIndex) {
    WorkerThreadLocal.Owner = this;
    WorkerThreadLocal.Index = WorkerIndex;
    const std::string WorkerName = std::format("PlanaWorker-{}", WorkerIndex);
    PLANA_PROFILE_THREAD(WorkerName.c_str());

    while (true) {
        if (TryExecuteOneJob(WorkerIndex)) {
            continue;
        }

        std::unique_lock Lock(WakeMutex);
        WorkerWakeCondition.wait(Lock, [this]() {
            return Stopping.load(std::memory_order_acquire) || QueuedJobs.load(std::memory_order_acquire) > 0;
        });

        if (Stopping.load(std::memory_order_acquire) && QueuedJobs.load(std::memory_order_acquire) == 0) {
            break;
        }
    }

    WorkerThreadLocal = WorkerThreadLocalContext{};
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
    const u32 Count = WorkerCount.load(std::memory_order_acquire);
    if (Count == 0) {
        return false;
    }

    // 1. Local LIFO pop for cache locality if called from a worker thread.
    if (CallerWorkerIndex < Count) {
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
    const u32 StartOffset = (CallerWorkerIndex < Count) ? (CallerWorkerIndex + 1) : 0u;
    for (u32 Offset = 0; Offset < Count; ++Offset) {
        const u32 Victim = (StartOffset + Offset) % Count;
        if (Victim == CallerWorkerIndex) {
            continue;
        }
        std::scoped_lock Lock(Queues[Victim]->Mutex);
        auto& Deque = Queues[Victim]->Deque;
        if (!Deque.empty()) {
            OutJob = std::move(Deque.front());
            Deque.pop_front();
            QueuedJobs.fetch_sub(1, std::memory_order_acq_rel);
            if (CallerWorkerIndex < Count) {
                TotalStolen.fetch_add(1, std::memory_order_relaxed);
            }
            return true;
        }
    }

    return false;
}

void JobSystem::ExecuteJob(JobItem& Job) {
    const RunningJobsContext OuterRunningJobs = RunningJobs;
    RunningJobs = RunningJobsContext{
        .Owner = this,
        .Depth = (OuterRunningJobs.Owner == this) ? OuterRunningJobs.Depth + 1 : 1,
    };

    const ScopeExit Finalizer([this, OuterRunningJobs, Counter = std::move(Job.Counter)] {
        RunningJobs = OuterRunningJobs;
        // Pool accounting comes before the handle's counter: a thread that sees the handle complete (Wait) must
        // also see this job gone from InFlightJobs and counted in TotalCompleted.
        TotalCompleted.fetch_add(1, std::memory_order_relaxed);
        InFlightJobs.fetch_sub(1, std::memory_order_seq_cst);
        const bool HasIdleWaiters = IdleWaiters.load(std::memory_order_seq_cst) > 0;
        const u32 PreviousCounter = Counter ? Counter->Remaining.fetch_sub(1, std::memory_order_acq_rel) : 0u;

        if (PreviousCounter == 1 || HasIdleWaiters) {
            try {
                std::scoped_lock Lock(WakeMutex);
            } catch (...) {
                std::fputs("[ERROR][JobSystem] Failed to lock WakeMutex\n", stderr);
            }
            CompletionCondition.notify_all();
        }
    });

    if (Job.Task) {
        PLANA_PROFILE_SCOPE("JobSystem::ExecuteJob");
        Job.Task();
    }
}

}  // namespace plana::core
