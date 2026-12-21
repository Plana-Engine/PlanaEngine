// ECS scale baseline: what spawning, despawning, going over and ticking 1k, 10k and 100k entities costs,
// so the change-detection question (docs/research/BEVY_ECS_COMPARISON.md 2.4) is answered with numbers. Times are only
// logged: scripts/capture/benchmark.ps1 -Benchmark World runs these in a Release build on the reference PC, since
// hosted CI runners differ too much in speed.

#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <vector>

#include "TestRuntimeConfig.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

template <typename Work>
f64 MeasureMs(Work&& Run) {
    const auto Start = std::chrono::steady_clock::now();
    Run();
    return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - Start).count();
}

struct ScaleTimes {
    f64 SpawnMs = 1.0e9;
    f64 EachMs = 1.0e9;
    f64 StillTickMs = 1.0e9;
    f64 MovedTickMs = 1.0e9;
    f64 DespawnMs = 1.0e9;
};

// Count entities with a Transform, spread on a grid, in a headless Runtime (the engine's own systems run each tick);
// best of Runs for each step.
ScaleTimes MeasureScale(runtime::Runtime& Engine, u32 Count, u32 Runs) {
    world::World& World = Engine.GetWorld();
    constexpr u32 GridWidth = 316u;
    ScaleTimes Best{};
    std::vector<world::EntityId> Entities;
    Entities.reserve(Count);
    for (u32 Run = 0; Run < Runs; ++Run) {
        Entities.clear();
        Best.SpawnMs =
            std::min(Best.SpawnMs, MeasureMs([&] {
                         for (u32 Index = 0; Index < Count; ++Index) {
                             const world::EntityId Entity = World.Spawn();
                             // The grid is about square at 100k.
                             const u32 Row = Index / GridWidth;
                             World.AddOrReplace<world::TransformComponent>(
                                 Entity,
                                 world::TransformComponent{
                                     .Position = {static_cast<f64>(Index - Row * GridWidth), 0.0, static_cast<f64>(Row)}
                                 }
                             );
                             Entities.push_back(Entity);
                         }
                     }));
        // The first tick after the spawns sets the engine's own state up; it is not timed.
        REQUIRE(Engine.StepFrames(1) == 1ULL);

        u32 Visits = 0;
        f64 SumX = 0.0;
        Best.EachMs =
            std::min(Best.EachMs, MeasureMs([&] {
                         World.Each<world::TransformComponent>([&](world::EntityId /*Entity*/,
                                                                   const world::TransformComponent& Transform) {
                             ++Visits;
                             SumX += Transform.Position.X;
                         });
                     }));
        CHECK(Visits == Count);
        f64 ExpectedSumX = 0.0;
        for (u32 Index = 0; Index < Count; ++Index) {
            ExpectedSumX += static_cast<f64>(Index % GridWidth);
        }
        CHECK(SumX == ExpectedSumX);

        // A tick where nothing changed: what change detection would let the engine's systems skip.
        Best.StillTickMs = std::min(Best.StillTickMs, MeasureMs([&] {
                                        REQUIRE(Engine.StepFrames(1) == 1ULL);
                                    }));
        // A tick after every entity moved: the work that has to happen either way.
        for (const world::EntityId Entity : Entities) {
            {
                auto Edited = World.Get<world::TransformComponent>(Entity);
                Edited.Position.Y += 0.01;
                World.Set(Entity, Edited);
            }
        }
        Best.MovedTickMs = std::min(Best.MovedTickMs, MeasureMs([&] {
                                        REQUIRE(Engine.StepFrames(1) == 1ULL);
                                    }));

        Best.DespawnMs = std::min(Best.DespawnMs, MeasureMs([&] {
                                      for (const world::EntityId Entity : Entities) {
                                          REQUIRE(World.Despawn(Entity));
                                      }
                                  }));
        REQUIRE(Engine.StepFrames(1) == 1ULL);
    }
    return Best;
}

}  // namespace

TEST_CASE("World scale timing with a sparse component in either query position", "[world][perf]") {
    world::World World;
    constexpr u32 Count = 100'000;
    constexpr u32 Stride = 100;
    for (u32 Index = 0; Index < Count; ++Index) {
        const world::EntityId Entity = World.Spawn("object");
        if (Index % Stride == 0) {
            World.AddOrReplace<world::TagComponent>(Entity);
        }
    }
    const auto Measure = [&World]<typename... Components>(u32 Expected) {
        f64 BestMs = 1.0e9;
        for (u32 Run = 0; Run < 5; ++Run) {
            u32 Visits = 0;
            BestMs = std::min(BestMs, MeasureMs([&] {
                                  World.Each<Components...>([&](world::EntityId, const Components&...) {
                                      ++Visits;
                                  });
                              }));
            REQUIRE(Visits == Expected);
        }
        return BestMs;
    };
    const f64 DenseMs = Measure.operator()<world::NameComponent>(Count);
    const f64 DenseFirstMs = Measure.operator()<world::NameComponent, world::TagComponent>(Count / Stride);
    const f64 SparseFirstMs = Measure.operator()<world::TagComponent, world::NameComponent>(Count / Stride);
    PLANA_LOG_INFO(
        "World scale perf: {} names and {} tags: names {:.4f} ms, names first {:.4f} ms, tags first {:.4f} ms",
        Count,
        Count / Stride,
        DenseMs,
        DenseFirstMs,
        SparseFirstMs
    );
}

TEST_CASE("A grid of entities survives still and moving ticks and despawns cleanly", "[world][ecs]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-world-grid")));
    (void)MeasureScale(Engine, 1'000u, 1u);
    Engine.Shutdown();
}

TEST_CASE("World scale timing with 1k, 10k and 100k entities", "[world][perf][.benchmark]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-world-scale-perf")));
    // The empty world's tick, for the cost per entity on top of it.
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    f64 EmptyTickMs = 1.0e9;
    for (u32 Run = 0; Run < 5; ++Run) {
        EmptyTickMs = std::min(EmptyTickMs, MeasureMs([&] {
                                   REQUIRE(Engine.StepFrames(1) == 1ULL);
                               }));
    }
    PLANA_LOG_INFO("World scale perf: empty tick {:.3f} ms", EmptyTickMs);

    constexpr std::array<u32, 3> Counts{1'000u, 10'000u, 100'000u};
    for (const u32 Count : Counts) {
        const ScaleTimes Times = MeasureScale(Engine, Count, 3);
        PLANA_LOG_INFO(
            "World scale perf: {} entities: spawn {:.3f} ms, each {:.3f} ms, still tick {:.3f} ms, moved tick {:.3f} "
            "ms, despawn {:.3f} ms",
            Count,
            Times.SpawnMs,
            Times.EachMs,
            Times.StillTickMs,
            Times.MovedTickMs,
            Times.DespawnMs
        );
    }
    Engine.Shutdown();
}
