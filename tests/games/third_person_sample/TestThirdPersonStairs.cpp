#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "ThirdPersonMovementStations.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE(
    "Third person character climbs stairs and the spring arm pulls in behind a wall",
    "[third_person_sample][character][camera][slow]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::RuntimeConfig Config =
        plana::test::MakeHeadlessConfig("plana-stairs-and-spring-arm", "game://scenes/third_person_sample.scene.json");

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    test::StepJoinTick(Engine);
    test::SpawnMovementStations(Engine.GetWorld());

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Player = WorldRef.FindEntityByName("PlayerMannequin");
    const world::EntityId CameraEntity = WorldRef.FindEntityByName("PlayerCamera");
    REQUIRE(Player.IsValid());
    REQUIRE(CameraEntity.IsValid());

    REQUIRE(Engine.StepFrames(10) == 10);
    CHECK(WorldRef.Get<physics::CharacterControllerRuntimeComponent>(Player).IsGrounded);
    WorldRef.SendRequest(
        physics::TeleportRequest{
            .Target = WorldRef.MakeRef(Player),
            .Position = core::WorldPosition64{-7.0, 0.02, -1.8},
            .Rotation = WorldRef.Get<world::TransformComponent>(Player).Rotation,
        }
    );
    WorldRef.Get<gameplay::ThirdPersonCameraComponent>(CameraEntity).StartYawDeg = core::Degrees{0.0f};
    f64 HighestY = 0.0;
    for (plana::i32 Tick = 0; Tick < 180; ++Tick) {
        platform::InputFrame WalkFrame{};
        WalkFrame.MoveAxis = core::Vec2{0.0f, 1.0f};
        Engine.GetPlatform().InjectInput(WalkFrame);
        REQUIRE(Engine.StepFrame());
        HighestY = std::max(HighestY, WorldRef.Get<world::TransformComponent>(Player).Position.Y);
    }
    CHECK(HighestY > 0.75);

    WorldRef.SendRequest(
        physics::TeleportRequest{
            .Target = WorldRef.MakeRef(Player),
            .Position = core::WorldPosition64{0.0, 0.02, 8.0},
            .Rotation = WorldRef.Get<world::TransformComponent>(Player).Rotation,
        }
    );
    REQUIRE(Engine.StepFrames(10) == 10);
    auto* CameraRigComponent = WorldRef.TryGet<gameplay::ThirdPersonCameraComponent>(CameraEntity);
    REQUIRE(CameraRigComponent != nullptr);
    const auto* CameraRigRun = WorldRef.TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(CameraEntity);
    REQUIRE(CameraRigRun != nullptr);
    for (plana::i32 Tick = 0; Tick < 60 && CameraRigRun->WallOccluded; ++Tick) {
        REQUIRE(Engine.StepFrame());
    }
    const f32 DesiredArm = CameraRigComponent->ArmLengthM;
    REQUIRE_FALSE(CameraRigRun->WallOccluded);
    REQUIRE(CameraRigRun->CurrentArmLengthM == Catch::Approx(DesiredArm).margin(1e-3));

    const f32 YawRad = core::ToRadians(CameraRigRun->OrbitYawDeg).Value;
    const f32 PitchRad = core::ToRadians(CameraRigRun->OrbitPitchDeg).Value;
    const core::Vec3 LookDirection = core::YawPitchForward(YawRad, PitchRad);
    const core::WorldPosition64 CameraPosition = WorldRef.Get<world::TransformComponent>(CameraEntity).Position;
    const core::WorldPosition64 PivotPosition =
        CameraPosition.Translated(LookDirection * CameraRigRun->CurrentArmLengthM);
    const core::WorldPosition64 PlayerPositionBeforeOcclusion =
        WorldRef.Get<world::TransformComponent>(Player).Position;

    const world::EntityId CameraWall = WorldRef.Spawn("CameraOccluderWall");
    world::TransformComponent CameraWallTransform{};
    CameraWallTransform.Position = PivotPosition.Translated(-LookDirection * (DesiredArm * 0.45f));
    CameraWallTransform.Rotation = glm::angleAxis(YawRad, core::Axis::Up);
    WorldRef.AddOrReplace<world::TransformComponent>(CameraWall, CameraWallTransform);
    auto& CameraWallCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(CameraWall);
    CameraWallCollider.Shape = physics::ColliderShapeKind::Box;
    CameraWallCollider.HalfExtentsM = core::Vec3{0.9f, 0.6f, 0.15f};

    f64 MaxPlayerDriftSquared = 0.0;
    auto StepAndTrackDrift = [&](plana::i32 Frames) {
        for (plana::i32 Tick = 0; Tick < Frames; ++Tick) {
            REQUIRE(Engine.StepFrame());
            MaxPlayerDriftSquared = std::max(
                MaxPlayerDriftSquared,
                WorldRef.Get<world::TransformComponent>(Player).Position.DistanceSquaredTo(
                    PlayerPositionBeforeOcclusion
                )
            );
        }
    };

    StepAndTrackDrift(4);
    CHECK(CameraRigRun->WallOccluded);
    CHECK(CameraRigRun->CurrentArmLengthM < DesiredArm * 0.75f);

    REQUIRE(WorldRef.IsAlive(CameraWall));
    WorldRef.Despawn(CameraWall);
    StepAndTrackDrift(30);
    CHECK_FALSE(CameraRigRun->WallOccluded);
    CHECK(CameraRigRun->CurrentArmLengthM > DesiredArm * 0.97f);
    CHECK(MaxPlayerDriftSquared < 0.05 * 0.05);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
