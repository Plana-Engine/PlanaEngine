#pragma once

#include <atomic>
#include <mutex>
#include <vector>

#include "JoltHeaders.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Types.h"

namespace plana::physics {

class JoltJobSystemAdapter final : public JPH::JobSystemWithBarrier {
public:
    static constexpr u32 DefaultMaxJobs = 2048;
    static constexpr u32 DefaultMaxBarriers = 16;

    JoltJobSystemAdapter() = default;
    ~JoltJobSystemAdapter() override;

    JoltJobSystemAdapter(const JoltJobSystemAdapter&) = delete;
    JoltJobSystemAdapter& operator=(const JoltJobSystemAdapter&) = delete;

    void Initialize(core::JobSystem& InJobSystem, u32 MaxJobs = DefaultMaxJobs, u32 MaxBarriers = DefaultMaxBarriers);
    void Shutdown();
    void WaitForDispatchedJobs();

    [[nodiscard]] i32 GetMaxConcurrency() const override;
    JobHandle CreateJob(
        const char* Name,
        JPH::ColorArg Color,
        const JobFunction& JobBody,
        JPH::uint32 DependencyCount = 0
    ) override;
    void CreateJobs(
        const char* Name,
        JPH::ColorArg Color,
        const JobFunction& JobBody,
        JobHandle* OutJobs,
        JPH::uint32 JobCount,
        JPH::uint32 DependencyCount = 0
    ) override;

protected:
    void QueueJob(Job* TargetJob) override;
    void QueueJobs(Job** TargetJobs, JPH::uint JobCount) override;
    void FreeJob(Job* TargetJob) override;

private:
    void RememberDispatch(const core::JobHandle& Handle);

    core::JobSystem* CoreJobs = nullptr;
    JPH::FixedSizeFreeList<Job> JobsPool;
    std::atomic<u32> InFlightWrappers{0};
    std::mutex DispatchedMutex;
    std::vector<core::JobHandle> DispatchedJobs;
    std::atomic<bool> AcceptingDispatches{false};
    bool Initialized = false;
};

}  // namespace plana::physics
