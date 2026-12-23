#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <numeric>
#include <thread>
#include <vector>

#include "TestValueOf.h"
#include "plana/core/Assert.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/ScopeExit.h"

TEST_CASE("JobSystem basic Dispatch, ParallelFor, and zero-work edge cases", "[core][jobs]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(4);
    REQUIRE(Jobs.IsInitialized());
    REQUIRE(Jobs.GetWorkerCount() == 4);

    auto EmptyHandle = Jobs.ParallelFor(0, 64, [](plana::u32) {});
    REQUIRE(EmptyHandle.IsComplete());
    Jobs.Wait(EmptyHandle);

    constexpr plana::u32 ItemCount = 50'000;
    std::vector<plana::u32> Output(ItemCount, 0);

    auto Handle = Jobs.ParallelFor(ItemCount, 128, [&Output](plana::u32 Index) {
        Output[Index] = Index * 2 + 1;
    });
    Jobs.Wait(Handle);

    for (plana::u32 Index = 0; Index < ItemCount; ++Index) {
        if (Output[Index] != Index * 2 + 1) {
            FAIL("Mismatch at index " << Index);
        }
    }

    const plana::core::Json State = Jobs.Inspect();
    REQUIRE(State["initialized"] == true);
    REQUIRE(State["in_flight_jobs"] == 0u);
    REQUIRE(State["queued_jobs"] == 0u);
    REQUIRE(State["total_dispatched"].IsNumber());
    REQUIRE(State["total_dispatched"] == State["total_completed"]);
}

TEST_CASE("JobSystem single-worker nested Dispatch & Wait does not deadlock", "[core][jobs]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(1);
    REQUIRE(Jobs.GetWorkerCount() == 1);

    std::atomic<plana::u32> LeafSum{0};

    auto Root = Jobs.Dispatch([&]() {
        auto Mid = Jobs.ParallelFor(32, 4, [&](plana::u32 Begin, plana::u32 End) {
            for (plana::u32 Index = Begin; Index < End; ++Index) {
                auto Leaf = Jobs.Dispatch([&, Index]() {
                    LeafSum.fetch_add(Index + 1, std::memory_order_relaxed);
                });
                Jobs.Wait(Leaf);
            }
        });
        Jobs.Wait(Mid);
    });

    Jobs.Wait(Root);
    REQUIRE(LeafSum.load() == (32u * 33u) / 2u);
}

TEST_CASE("JobSystem multithreaded work-stealing and nested contention stress test", "[core][jobs][stress]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(4);

    constexpr plana::u32 ExternalProducers = 4;
    constexpr plana::u32 IterationsPerProducer = 40;
    constexpr plana::u32 ItemsPerBatch = 512;

    std::atomic<plana::u64> GlobalAccumulator{0};
    std::vector<std::thread> Producers;
    Producers.reserve(ExternalProducers);

    for (plana::u32 ProducerIndex = 0; ProducerIndex < ExternalProducers; ++ProducerIndex) {
        Producers.emplace_back([&, ProducerIndex]() {
            for (plana::u32 Iteration = 0; Iteration < IterationsPerProducer; ++Iteration) {
                auto BatchHandle = Jobs.ParallelFor(ItemsPerBatch, 16, [&](plana::u32 Begin, plana::u32 End) {
                    plana::u64 LocalSum = 0;
                    for (plana::u32 Index = Begin; Index < End; ++Index) {
                        if (((Index + ProducerIndex + Iteration) & 31u) == 0u) {
                            volatile plana::u32 Spin = 0;
                            for (plana::u32 Step = 0; Step < 200; ++Step) {
                                Spin = Spin + Step;
                            }
                        }
                        LocalSum += 1;
                    }

                    if (Begin == 0) {
                        std::atomic<bool> ChildRan{false};
                        auto Child = Jobs.Dispatch([&]() {
                            ChildRan.store(true, std::memory_order_release);
                        });
                        Jobs.Wait(Child);
                        if (!ChildRan.load(std::memory_order_acquire)) {
                            std::abort();
                        }
                    }

                    GlobalAccumulator.fetch_add(LocalSum, std::memory_order_relaxed);
                });

                Jobs.Wait(BatchHandle);
            }
        });
    }

    for (auto& ProducerThread : Producers) {
        ProducerThread.join();
    }

    Jobs.WaitIdle();

    const plana::u64 ExpectedTotal = static_cast<plana::u64>(ExternalProducers) * IterationsPerProducer * ItemsPerBatch;
    REQUIRE(GlobalAccumulator.load() == ExpectedTotal);

    const auto Snapshot = Jobs.Inspect();
    REQUIRE(Snapshot["in_flight_jobs"] == 0u);
    REQUIRE(Snapshot["queued_jobs"] == 0u);
    REQUIRE(Snapshot["total_dispatched"].IsNumber());
    REQUIRE(Snapshot["total_dispatched"] == Snapshot["total_completed"]);
}

TEST_CASE("JobSystem concurrent Waiters and single-shot Dispatch never lose worker wakeups", "[core][jobs][stress]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(4);

    std::atomic<plana::u32> CompletedSingleShots{0};
    constexpr plana::u32 Rounds = 150;

    for (plana::u32 Round = 0; Round < Rounds; ++Round) {
        std::atomic<bool> ReleaseBlocker{false};
        auto BlockingJob = Jobs.Dispatch([&]() {
            while (!ReleaseBlocker.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
        });

        std::thread ExternalWaiter([&]() {
            Jobs.Wait(BlockingJob);
        });

        auto TailJob = Jobs.Dispatch([&]() {
            CompletedSingleShots.fetch_add(1u, std::memory_order_acq_rel);
        });
        ReleaseBlocker.store(true, std::memory_order_release);

        ExternalWaiter.join();
        Jobs.Wait(TailJob);
    }

    REQUIRE(CompletedSingleShots.load(std::memory_order_acquire) == Rounds);
}

TEST_CASE("JobSystem Shutdown racing Dispatch and DispatchBatch runs or rejects every job", "[core][jobs][stress]") {
    // Dispatch after Shutdown starts is a caller error that PLANA_VERIFY reports; this test ignores the report and
    // checks that the race never touches the cleared queues (ASan / TSan builds catch that) and loses no job.
    std::atomic<plana::u32> RejectedReports{0};
    plana::core::SetAssertionHandler([&RejectedReports](const plana::core::AssertionInfo&) {
        RejectedReports.fetch_add(1u, std::memory_order_relaxed);
        return plana::core::AssertionAction::Ignore;
    });
    const plana::core::ScopeExit RestoreHandler([] {
        plana::core::ResetAssertionHandler();
    });

    constexpr plana::u32 Rounds = 40;
    constexpr plana::u32 SubmitterCount = 3;
    constexpr plana::u32 BatchSize = 4;
    for (plana::u32 Round = 0; Round < Rounds; ++Round) {
        plana::core::JobSystem Jobs;
        Jobs.Initialize(2);

        std::atomic<plana::u64> AcceptedJobs{0};
        std::atomic<plana::u64> RanJobs{0};
        std::atomic<bool> StartSubmitting{false};
        std::vector<std::thread> Submitters;
        Submitters.reserve(SubmitterCount);
        std::vector<std::vector<plana::core::JobHandle>> Handles(SubmitterCount);
        for (plana::u32 Submitter = 0; Submitter < SubmitterCount; ++Submitter) {
            Submitters.emplace_back([&, Submitter]() {
                while (!StartSubmitting.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                for (plana::u32 Attempt = 0; Attempt < 2'000; ++Attempt) {
                    plana::core::JobHandle Handle;
                    plana::u64 JobCount = 1;
                    if (Attempt % 2 == 0) {
                        Handle = Jobs.Dispatch([&RanJobs]() {
                            RanJobs.fetch_add(1u, std::memory_order_relaxed);
                        });
                    } else {
                        JobCount = BatchSize;
                        Handle = Jobs.DispatchBatch(BatchSize, [&RanJobs](plana::u32) {
                            RanJobs.fetch_add(1u, std::memory_order_relaxed);
                        });
                    }
                    if (!Handle.IsValid()) {
                        break;
                    }
                    AcceptedJobs.fetch_add(JobCount, std::memory_order_relaxed);
                    Handles[Submitter].push_back(std::move(Handle));
                }
            });
        }

        StartSubmitting.store(true, std::memory_order_release);
        std::this_thread::yield();
        Jobs.Shutdown();
        for (auto& Submitter : Submitters) {
            Submitter.join();
        }

        REQUIRE_FALSE(Jobs.IsInitialized());
        REQUIRE(RanJobs.load() == AcceptedJobs.load());
        for (const auto& SubmitterHandles : Handles) {
            for (const auto& Handle : SubmitterHandles) {
                REQUIRE(Handle.IsComplete());
            }
        }
    }
}

TEST_CASE("JobSystem Dispatch during Shutdown's wait is refused and leaves no job counted", "[core][jobs]") {
    std::atomic<plana::u32> Reports{0};
    plana::core::SetAssertionHandler([&Reports](const plana::core::AssertionInfo&) {
        Reports.fetch_add(1u, std::memory_order_relaxed);
        return plana::core::AssertionAction::Ignore;
    });
    const plana::core::ScopeExit RestoreHandler([] {
        plana::core::ResetAssertionHandler();
    });

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    std::atomic<bool> ReleaseBlocker{false};
    const plana::core::JobHandle Blocker = Jobs.Dispatch([&ReleaseBlocker]() {
        while (!ReleaseBlocker.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    });
    std::thread ShutdownThread([&Jobs]() {
        Jobs.Shutdown();
    });

    std::atomic<plana::u32> RanJobs{0};
    std::vector<plana::core::JobHandle> Accepted;
    while (true) {
        const plana::core::JobHandle Single = Jobs.Dispatch([&RanJobs]() {
            RanJobs.fetch_add(1u, std::memory_order_relaxed);
        });
        const plana::core::JobHandle Batch = Jobs.DispatchBatch(3, [&RanJobs](plana::u32) {
            RanJobs.fetch_add(1u, std::memory_order_relaxed);
        });
        if (!Single.IsValid() && !Batch.IsValid()) {
            break;
        }
        Accepted.push_back(Single);
        Accepted.push_back(Batch);
        std::this_thread::yield();
    }
    CHECK(Reports.load() >= 2u);
    CHECK(plana::test::ValueOf(Jobs.Inspect()["in_flight_jobs"].AsU64()) >= 1u);

    ReleaseBlocker.store(true, std::memory_order_release);
    ShutdownThread.join();
    CHECK(Blocker.IsComplete());
    for (const plana::core::JobHandle& Handle : Accepted) {
        CHECK(Handle.IsComplete());
    }
    CHECK_FALSE(Jobs.IsInitialized());
}

TEST_CASE("JobSystem counts a job finished before Wait sees its handle complete", "[core][jobs][stress]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(4);

    for (plana::u32 Iteration = 0; Iteration < 500; ++Iteration) {
        const plana::core::JobHandle Handle = Jobs.ParallelFor(4'096, 64, [](plana::u32) {});
        Jobs.Wait(Handle);
        const plana::core::Json State = Jobs.Inspect();
        REQUIRE(State["in_flight_jobs"] == 0u);
        REQUIRE(State["total_dispatched"].IsNumber());
        REQUIRE(State["total_dispatched"] == State["total_completed"]);
    }
}

TEST_CASE("JobSystem WaitIdle inside a job run by a waiting thread does not wait for itself", "[core][jobs]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(1);

    // Keep the only worker busy so the main thread runs Inner itself while it waits.
    std::atomic<bool> BlockerStarted{false};
    std::atomic<bool> ReleaseBlocker{false};
    const plana::core::JobHandle Blocker = Jobs.Dispatch([&]() {
        BlockerStarted.store(true, std::memory_order_release);
        while (!ReleaseBlocker.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    });
    while (!BlockerStarted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    std::atomic<bool> InnerReturned{false};
    const plana::core::JobHandle Inner = Jobs.Dispatch([&]() {
        ReleaseBlocker.store(true, std::memory_order_release);
        Jobs.WaitIdle();
        InnerReturned.store(true, std::memory_order_release);
    });
    Jobs.Wait(Inner);

    CHECK(InnerReturned.load(std::memory_order_acquire));
    Jobs.Wait(Blocker);
    CHECK(Jobs.Inspect()["in_flight_jobs"] == 0u);
}

TEST_CASE("JobSystem WaitIdle inside a nested job leaves out every job of its thread", "[core][jobs]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(1);

    // Keep the only worker busy so the main thread runs Outer, and Inner nested inside it.
    std::atomic<bool> BlockerStarted{false};
    std::atomic<bool> ReleaseBlocker{false};
    const plana::core::JobHandle Blocker = Jobs.Dispatch([&]() {
        BlockerStarted.store(true, std::memory_order_release);
        while (!ReleaseBlocker.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    });
    while (!BlockerStarted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    std::atomic<bool> InnerReturned{false};
    const plana::core::JobHandle Outer = Jobs.Dispatch([&]() {
        const plana::core::JobHandle Inner = Jobs.Dispatch([&]() {
            ReleaseBlocker.store(true, std::memory_order_release);
            Jobs.WaitIdle();
            InnerReturned.store(true, std::memory_order_release);
        });
        Jobs.Wait(Inner);
    });
    Jobs.Wait(Outer);

    CHECK(InnerReturned.load(std::memory_order_acquire));
    Jobs.Wait(Blocker);
}

TEST_CASE("JobSystem wakes WaitIdle when a job finishes but its handle is still running", "[core][jobs]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);

    std::atomic<bool> SiblingStarted{false};
    std::atomic<bool> WaiterStarted{false};
    std::atomic<bool> WaiterReturned{false};
    const plana::core::JobHandle Batch = Jobs.DispatchBatch(2, [&](plana::u32 JobIndex) {
        if (JobIndex == 0) {
            SiblingStarted.store(true, std::memory_order_release);
            while (!WaiterStarted.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return;
        }
        while (!SiblingStarted.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        WaiterStarted.store(true, std::memory_order_release);
        Jobs.WaitIdle();
        WaiterReturned.store(true, std::memory_order_release);
    });
    while (!WaiterStarted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    Jobs.Wait(Batch);

    CHECK(WaiterReturned.load(std::memory_order_acquire));
}

// Runtime keeps asset loading on its own pool for this: a frame waiting on its own jobs must never pick up a queued
// file decode.
TEST_CASE("JobSystem Wait never runs a second pool's queued jobs", "[core][jobs]") {
    plana::core::JobSystem FrameJobs;
    plana::core::JobSystem BackgroundJobs;
    FrameJobs.Initialize(2);
    BackgroundJobs.Initialize(1);

    std::atomic<bool> BlockerStarted{false};
    std::atomic<bool> ReleaseBlocker{false};
    const plana::core::JobHandle Blocker = BackgroundJobs.Dispatch([&]() {
        BlockerStarted.store(true, std::memory_order_release);
        while (!ReleaseBlocker.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    });
    while (!BlockerStarted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::atomic<bool> QueuedRan{false};
    const plana::core::JobHandle Queued = BackgroundJobs.Dispatch([&]() {
        QueuedRan.store(true, std::memory_order_release);
    });

    std::atomic<plana::u32> FrameItems{0};
    FrameJobs.Wait(FrameJobs.ParallelFor(64u, 1u, [&](plana::u32) {
        FrameItems.fetch_add(1, std::memory_order_relaxed);
    }));

    CHECK(FrameItems.load(std::memory_order_relaxed) == 64u);
    CHECK_FALSE(QueuedRan.load(std::memory_order_acquire));

    ReleaseBlocker.store(true, std::memory_order_release);
    BackgroundJobs.Wait(Queued);
    BackgroundJobs.Wait(Blocker);
    CHECK(QueuedRan.load(std::memory_order_acquire));
}

TEST_CASE("A job that runs during Shutdown can still dispatch the jobs it waits for", "[core][jobs]") {
    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    std::atomic<bool> ReleaseOuter{false};
    std::atomic<plana::u32> InnerRuns{0};
    const plana::core::JobHandle Outer = Jobs.Dispatch([&]() {
        while (!ReleaseOuter.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
        Jobs.Wait(Jobs.DispatchBatch(8, [&InnerRuns](plana::u32) {
            InnerRuns.fetch_add(1u, std::memory_order_relaxed);
        }));
    });
    std::thread ShutdownThread([&Jobs]() {
        Jobs.Shutdown();
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    ReleaseOuter.store(true, std::memory_order_release);
    ShutdownThread.join();
    CHECK(Outer.IsComplete());
    CHECK(InnerRuns.load() == 8u);
}
