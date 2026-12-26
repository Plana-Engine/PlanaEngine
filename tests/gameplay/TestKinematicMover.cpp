#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Math.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct MoverRun {
    runtime::Runtime Engine;
    world::EntityId Door{};
    u32 ReachedCount = 0;

    MoverRun() {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-kinematic-mover");
        Config.DeterministicClock = true;
        REQUIRE(Engine.Initialize(Config));
        world::World& WorldRef = Engine.GetWorld();
        Door = WorldRef.Spawn("Door");
        WorldRef.AddOrReplace<world::TransformComponent>(
            Door,
            world::TransformComponent{.Position = core::WorldPosition64{1.0, 0.0, 0.0}}
        );
        WorldRef.AddOrReplace<physics::RigidBodyComponent>(Door).MotionKind = physics::BodyMotionKind::Kinematic;
        WorldRef.AddOrReplace<physics::ColliderComponent>(Door);
        WorldRef.AddOrReplace<gameplay::KinematicMoverComponent>(Door).MoveDurationSec =
            10.0f * static_cast<f32>(Config.GetFixedTimestepSec());
    }

    [[nodiscard]] u64 GetTicks() {
        return Engine.Inspect()["stats"]["sim_ticks_executed"].AsU64().value_or(0);
    }

    void StepTicks(u64 Ticks) {
        world::World& WorldRef = Engine.GetWorld();
        const u64 Until = GetTicks() + Ticks;
        while (GetTicks() < Until) {
            const u64 Before = GetTicks();
            REQUIRE(Engine.StepFrame());
            REQUIRE(GetTicks() - Before <= 1u);
            for (const gameplay::MoverReachedMessage& Reached :
                 std::as_const(WorldRef).ReadMessages<gameplay::MoverReachedMessage>()) {
                CHECK(WorldRef.Resolve(Reached.Mover) == Door);
                ++ReachedCount;
            }
        }
    }

    [[nodiscard]] const world::TransformComponent& GetTransform() {
        return *std::as_const(Engine.GetWorld()).TryGet<world::TransformComponent>(Door);
    }
};

}  // namespace

TEST_CASE("A kinematic mover moves to an offset from its rest pose and back, saying when it arrives", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    MoverRun Run;
    world::World& WorldRef = Run.Engine.GetWorld();
    Run.StepTicks(2);
    CHECK(Run.GetTransform().Position.X == Catch::Approx(1.0));

    const core::Quat Open = glm::angleAxis(glm::radians(90.0f), core::Axis::Up);
    WorldRef.SendRequest(
        gameplay::MoverMoveRequest{
            .Mover = WorldRef.MakeRef(Run.Door),
            .OffsetM = core::Vec3{0.0f, 2.0f, 0.0f},
            .RotationOffset = Open,
        }
    );
    Run.StepTicks(5);
    CHECK(Run.GetTransform().Position.Y == Catch::Approx(1.0).margin(0.01));
    CHECK(Run.ReachedCount == 0u);
    Run.StepTicks(10);
    CHECK(Run.GetTransform().Position.X == Catch::Approx(1.0));
    CHECK(Run.GetTransform().Position.Y == Catch::Approx(2.0));
    CHECK(glm::abs(glm::dot(Run.GetTransform().Rotation, Open)) == Catch::Approx(1.0f));
    CHECK(Run.ReachedCount == 1u);
    CHECK(
        glm::length(std::as_const(WorldRef).Get<physics::RigidBodyRuntimeComponent>(Run.Door).LinearVelocityMps) ==
        Catch::Approx(0.0f).margin(1e-4)
    );

    REQUIRE(WorldRef.SendRequestJson("MoverMoveRequest", {{"mover", WorldRef.GetUuid(Run.Door).ToString()}}));
    Run.StepTicks(15);
    CHECK(Run.GetTransform().Position.Y == Catch::Approx(0.0).margin(1e-6));
    CHECK(glm::abs(Run.GetTransform().Rotation.w) == Catch::Approx(1.0f));
    CHECK(Run.ReachedCount == 2u);
}

TEST_CASE("A move asked for during a pause waits for the simulation to go on", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    MoverRun Run;
    world::World& WorldRef = Run.Engine.GetWorld();
    Run.StepTicks(1);
    WorldRef.Get<gameplay::KinematicMoverComponent>(Run.Door).MoveDurationSec = 0.0f;
    Run.Engine.SetSimulationPaused(true);
    WorldRef.SendRequest(
        gameplay::MoverMoveRequest{.Mover = WorldRef.MakeRef(Run.Door), .OffsetM = core::Vec3{0.0f, 0.0f, -4.0f}}
    );
    REQUIRE(Run.Engine.StepFrames(3) == 3ULL);
    CHECK(Run.GetTransform().Position.Z == Catch::Approx(0.0));

    Run.Engine.SetSimulationPaused(false);
    Run.StepTicks(1);
    CHECK(Run.GetTransform().Position.Z == Catch::Approx(-4.0));
    CHECK(Run.ReachedCount == 1u);
}

TEST_CASE("A request during a move starts from where the mover is; one for another entity is dropped", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    MoverRun Run;
    world::World& WorldRef = Run.Engine.GetWorld();
    Run.StepTicks(1);

    WorldRef.SendRequest(
        gameplay::MoverMoveRequest{.Mover = WorldRef.MakeRef(Run.Door), .OffsetM = core::Vec3{0.0f, 0.0f, -4.0f}}
    );
    Run.StepTicks(5);
    const f64 Halfway = Run.GetTransform().Position.Z;
    CHECK(Halfway == Catch::Approx(-2.0).margin(0.01));

    WorldRef.SendRequest(gameplay::MoverMoveRequest{.Mover = WorldRef.MakeRef(Run.Door)});
    const world::EntityId Wall = WorldRef.Spawn("Wall");
    WorldRef.AddOrReplace<world::TransformComponent>(Wall);
    WorldRef.SendRequest(
        gameplay::MoverMoveRequest{.Mover = WorldRef.MakeRef(Wall), .OffsetM = core::Vec3{5.0f, 0.0f, 0.0f}}
    );
    Run.StepTicks(1);
    CHECK(Run.GetTransform().Position.Z > Halfway);
    CHECK(Run.GetTransform().Position.Z == Catch::Approx(Halfway * 0.9).margin(0.01));
    CHECK(std::as_const(WorldRef).Get<world::TransformComponent>(Wall).Position.X == Catch::Approx(0.0));
    Run.StepTicks(10);
    CHECK(Run.GetTransform().Position.Z == Catch::Approx(0.0).margin(1e-6));
    CHECK(Run.ReachedCount == 1u);
}

TEST_CASE("A kinematic mover placed elsewhere moves from its new place", "[gameplay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    MoverRun Run;
    world::World& WorldRef = Run.Engine.GetWorld();
    Run.StepTicks(1);
    WorldRef.Get<gameplay::KinematicMoverComponent>(Run.Door).MoveDurationSec = 0.0f;
    const auto MoveUp = [&](f32 UpM) {
        WorldRef.SendRequest(
            gameplay::MoverMoveRequest{.Mover = WorldRef.MakeRef(Run.Door), .OffsetM = core::Vec3{0.0f, UpM, 0.0f}}
        );
        Run.StepTicks(1);
    };
    MoveUp(2.0f);
    WorldRef.AddOrReplace<world::TransformComponent>(
        Run.Door,
        world::TransformComponent{.Position = Run.GetTransform().Position.Translated(core::Vec3{5.0f, 0.0f, 0.0f})}
    );
    MoveUp(0.0f);
    CHECK(Run.GetTransform().Position.X == Catch::Approx(6.0));
    CHECK(Run.GetTransform().Position.Y == Catch::Approx(0.0).margin(1e-6));
}
