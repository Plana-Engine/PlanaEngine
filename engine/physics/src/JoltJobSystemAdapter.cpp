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
    WaitForDispatchedJobs();
    CoreJobs = nullptr;
    Initialized = false;
}

void JoltJobSystemAdapter::WaitForDispatchedJobs() {
    std::vector<core::JobHandle> Pending;
    {
        const std::scoped_lock Lock(DispatchedMutex);
        Pending.swap(DispatchedJobs);
    }
    if (CoreJobs != nullptr) {
        for (const core::JobHandle& Handle : Pending) {
            CoreJobs->Wait(Handle);
        }
    }
    while (InFlightWrappers.load(std::memory_order_acquire) > 0u) {
        std::this_thread::yield();
    }
}

void JoltJobSystemAdapter::RememberDispatch(const core::JobHandle& Handle) {
    const std::scoped_lock Lock(DispatchedMutex);
    DispatchedJobs.push_back(Handle);
}

i32 JoltJobSystemAdapter::GetMaxConcurrency() const {
    if (CoreJobs == nullptr) {
        return 1;
    }
    // Include calling thread (which participates via BarrierImpl::Wait) + worker pool threads.
    return static_cast<i32>(std::max(1u, CoreJobs->GetWorkerCount() + 1u));
}

JPH::JobSystem::JobHandle JoltJobSystemAdapter::CreateJob(
    const char* Name,
    JPH::ColorArg Color,
    const JobFunction& JobBody,
    JPH::uint32 DependencyCount
) {
    JPH::uint32 Index = JPH::FixedSizeFreeList<Job>::cInvalidObjectIndex;
    for (;;) {
        Index = JobsPool.ConstructObject(Name, Color, this, JobBody, DependencyCount);
        if (Index != JPH::FixedSizeFreeList<Job>::cInvalidObjectIndex) {
            break;
        }
        std::this_thread::yield();
    }

    Job* CreatedJob = &JobsPool.Get(Index);
    JobHandle Handle(CreatedJob);
    if (DependencyCount == 0) {
        QueueJob(CreatedJob);
    }
    return Handle;
}

void JoltJobSystemAdapter::CreateJobs(
    const char* Name,
    JPH::ColorArg Color,
    const JobFunction& JobBody,
    JobHandle* OutJobs,
    JPH::uint32 JobCount,
    JPH::uint32 DependencyCount
) {
    if (OutJobs == nullptr || JobCount == 0) {
        return;
    }
    std::vector<Job*> ImmediateBatch;
    if (DependencyCount == 0) {
        ImmediateBatch.reserve(JobCount);
    }
    for (JPH::uint32 JobIndex = 0; JobIndex < JobCount; ++JobIndex) {
        JPH::uint32 PoolIndex = JPH::FixedSizeFreeList<Job>::cInvalidObjectIndex;
        for (;;) {
            PoolIndex = JobsPool.ConstructObject(Name, Color, this, JobBody, DependencyCount);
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
        OutJobs[JobIndex] = JobHandle(CreatedJob);
        if (DependencyCount == 0) {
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
    if (!AcceptingDispatches.load(std::memory_order_acquire) || CoreJobs == nullptr || !CoreJobs->IsInitialized()) {
        TargetJob->Execute();
        return;
    }

    TargetJob->AddRef();
    InFlightWrappers.fetch_add(1u, std::memory_order_acq_rel);
    std::atomic<u32>* CounterPtr = &InFlightWrappers;
    RememberDispatch(CoreJobs->Dispatch([TargetJob, CounterPtr]() {
        TargetJob->Execute();
        TargetJob->Release();
        CounterPtr->fetch_sub(1u, std::memory_order_acq_rel);
    }));
}

void JoltJobSystemAdapter::QueueJobs(Job** TargetJobs, JPH::uint JobCount) {
    if (TargetJobs == nullptr || JobCount == 0) {
        return;
    }
    if (JobCount == 1) {
        QueueJob(TargetJobs[0]);
        return;
    }
    if (!AcceptingDispatches.load(std::memory_order_acquire) || CoreJobs == nullptr || !CoreJobs->IsInitialized()) {
        for (JPH::uint Index = 0; Index < JobCount; ++Index) {
            if (TargetJobs[Index] != nullptr) {
                TargetJobs[Index]->Execute();
            }
        }
        return;
    }

    auto BatchJobs = std::make_shared<std::vector<Job*>>();
    BatchJobs->reserve(JobCount);
    for (JPH::uint Index = 0; Index < JobCount; ++Index) {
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
    RememberDispatch(CoreJobs->DispatchBatch(BatchSize, [BatchJobs, CounterPtr](u32 JobIndex) {
        Job* Item = (*BatchJobs)[JobIndex];
        Item->Execute();
        Item->Release();
        CounterPtr->fetch_sub(1u, std::memory_order_acq_rel);
    }));
}

void JoltJobSystemAdapter::FreeJob(Job* TargetJob) {
    if (TargetJob != nullptr) {
        JobsPool.DestructObject(TargetJob);
    }
}

}  // namespace plana::physics
