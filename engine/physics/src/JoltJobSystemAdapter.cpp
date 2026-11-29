#include "JoltJobSystemAdapter.h"

#include <algorithm>
#include <memory>
#include <thread>
#include <vector>

namespace plana::physics {

JoltJobSystemAdapter::~JoltJobSystemAdapter() {
    Shutdown();
}

void JoltJobSystemAdapter::Initialize(core::JobSystem& InJobSystem, u32 MaxJobs, u32 MaxBarriers) {
    if (Initialized) {
        return;
    }
    CoreJobs = &InJobSystem;
    const u32 ClampedMaxJobs = std::clamp(MaxJobs, 64u, 2048u);
    JPH::JobSystemWithBarrier::Init(std::max(1u, MaxBarriers));
    JobsPool.Init(ClampedMaxJobs, ClampedMaxJobs);
    InFlightWrappers.store(0u, std::memory_order_release);
    AcceptingDispatches.store(true, std::memory_order_release);
    Initialized = true;
}

void JoltJobSystemAdapter::Shutdown() {
    if (!Initialized) {
        return;
    }
    AcceptingDispatches.store(false, std::memory_order_release);
    if (CoreJobs != nullptr && CoreJobs->IsInitialized()) {
        CoreJobs->WaitIdle();
    }
    while (InFlightWrappers.load(std::memory_order_acquire) > 0u) {
        std::this_thread::yield();
    }
    CoreJobs = nullptr;
    Initialized = false;
}

int JoltJobSystemAdapter::GetMaxConcurrency() const {
    if (CoreJobs == nullptr) {
        return 1;
    }
    // Include calling thread (which participates via BarrierImpl::Wait) + worker pool threads.
    return static_cast<int>(std::max(1u, CoreJobs->GetWorkerCount() + 1u));
}

JPH::JobSystem::JobHandle JoltJobSystemAdapter::CreateJob(const char* Name, JPH::ColorArg Color,
                                                          const JobFunction& JobFn,
                                                          JPH::uint32 NumDependencies) {
    JPH::uint32 Index = JPH::FixedSizeFreeList<Job>::cInvalidObjectIndex;
    for (;;) {
        Index = JobsPool.ConstructObject(Name, Color, this, JobFn, NumDependencies);
        if (Index != JPH::FixedSizeFreeList<Job>::cInvalidObjectIndex) {
            break;
        }
        std::this_thread::yield();
    }

    Job* CreatedJob = &JobsPool.Get(Index);
    JobHandle Handle(CreatedJob);
    if (NumDependencies == 0) {
        QueueJob(CreatedJob);
    }
    return Handle;
}

void JoltJobSystemAdapter::CreateJobs(const char* Name, JPH::ColorArg Color,
                                      const JobFunction& JobFn, JobHandle* OutJobs,
                                      JPH::uint32 NumJobs, JPH::uint32 NumDependencies) {
    if (OutJobs == nullptr || NumJobs == 0) {
        return;
    }
    std::vector<Job*> ImmediateBatch;
    if (NumDependencies == 0) {
        ImmediateBatch.reserve(NumJobs);
    }
    for (JPH::uint32 JobIdx = 0; JobIdx < NumJobs; ++JobIdx) {
        JPH::uint32 PoolIndex = JPH::FixedSizeFreeList<Job>::cInvalidObjectIndex;
        for (;;) {
            PoolIndex = JobsPool.ConstructObject(Name, Color, this, JobFn, NumDependencies);
            if (PoolIndex != JPH::FixedSizeFreeList<Job>::cInvalidObjectIndex) {
                break;
            }
            if (!ImmediateBatch.empty()) {
                QueueJobs(ImmediateBatch.data(), static_cast<JPH::uint>(ImmediateBatch.size()));
                ImmediateBatch.clear();
            }
            std::this_thread::yield();
        }
        Job* CreatedJob = &JobsPool.Get(PoolIndex);
        OutJobs[JobIdx] = JobHandle(CreatedJob);
        if (NumDependencies == 0) {
            ImmediateBatch.push_back(CreatedJob);
        }
    }
    if (!ImmediateBatch.empty()) {
        QueueJobs(ImmediateBatch.data(), static_cast<JPH::uint>(ImmediateBatch.size()));
    }
}

void JoltJobSystemAdapter::QueueJob(Job* TargetJob) {
    if (TargetJob == nullptr) {
        return;
    }
    if (!AcceptingDispatches.load(std::memory_order_acquire) || CoreJobs == nullptr ||
        !CoreJobs->IsInitialized()) {
        TargetJob->Execute();
        return;
    }

    TargetJob->AddRef();
    InFlightWrappers.fetch_add(1u, std::memory_order_acq_rel);
    std::atomic<u32>* CounterPtr = &InFlightWrappers;
    (void)CoreJobs->Dispatch([TargetJob, CounterPtr]() {
        TargetJob->Execute();
        TargetJob->Release();
        CounterPtr->fetch_sub(1u, std::memory_order_acq_rel);
    });
}

void JoltJobSystemAdapter::QueueJobs(Job** TargetJobs, JPH::uint NumJobs) {
    if (TargetJobs == nullptr || NumJobs == 0) {
        return;
    }
    if (NumJobs == 1) {
        QueueJob(TargetJobs[0]);
        return;
    }
    if (!AcceptingDispatches.load(std::memory_order_acquire) || CoreJobs == nullptr ||
        !CoreJobs->IsInitialized()) {
        for (JPH::uint Index = 0; Index < NumJobs; ++Index) {
            if (TargetJobs[Index] != nullptr) {
                TargetJobs[Index]->Execute();
            }
        }
        return;
    }

    auto BatchJobs = std::make_shared<std::vector<Job*>>();
    BatchJobs->reserve(NumJobs);
    for (JPH::uint Index = 0; Index < NumJobs; ++Index) {
        Job* Item = TargetJobs[Index];
        if (Item != nullptr) {
            Item->AddRef();
            BatchJobs->push_back(Item);
        }
    }

    if (BatchJobs->empty()) {
        return;
    }

    const auto BatchSize = static_cast<u32>(BatchJobs->size());
    InFlightWrappers.fetch_add(BatchSize, std::memory_order_acq_rel);
    std::atomic<u32>* CounterPtr = &InFlightWrappers;
    (void)CoreJobs->DispatchBatch(BatchSize, [BatchJobs, CounterPtr](u32 JobIdx) {
        Job* Item = (*BatchJobs)[JobIdx];
        Item->Execute();
        Item->Release();
        CounterPtr->fetch_sub(1u, std::memory_order_acq_rel);
    });
}

void JoltJobSystemAdapter::FreeJob(Job* TargetJob) {
    if (TargetJob != nullptr) {
        JobsPool.DestructObject(TargetJob);
    }
}

}  // namespace plana::physics
