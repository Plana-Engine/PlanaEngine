#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <utility>

#include "TestRuntimeConfig.h"
#include "plana/core/Angle.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/platform/InputActionMap.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("A spring-arm rig sets the field of view and arm length of its own fields", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-fov")));
    world::World& World = Engine.GetWorld();

    const world::EntityId Target = World.Spawn("RigTarget");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("RigCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.GetOrAdd<world::ProjectionComponent>(Camera).FovYDeg = core::Degrees{90.0f};
    auto& Added = World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera);
    Added.Target = World.MakeRef(Target);
    const f32 DefaultFovDeg = Added.FovDeg.Value;
    const auto FovOf = [&World, Camera] {
        return World.Get<world::ProjectionComponent>(Camera).FovYDeg.Value;
    };
    const auto ArmOf = [&World, Camera] {
        return World.Get<gameplay::ThirdPersonCameraRuntimeComponent>(Camera).CurrentArmLengthM;
    };

    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(DefaultFovDeg));
    CHECK(ArmOf() == Catch::Approx(3.6f));

    REQUIRE(World.ApplyEntityComponentsJson(
        Camera,
        core::Json{{"ThirdPersonCamera", {{"fov_deg", 75.0}, {"arm_length_m", 5.0}}}},
        core::FieldFilter::All
    ));
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(75.0f));
    REQUIRE(Engine.StepFrames(60) == 60);
    CHECK(ArmOf() == Catch::Approx(5.0f).margin(0.01f));

    CHECK_FALSE(World.ApplyEntityComponentsJson(
        Camera,
        core::Json{{"ThirdPersonCamera", {{"pitch_min_deg", 10.0}}}},
        core::FieldFilter::All
    ));
    CHECK_FALSE(World.ApplyEntityComponentsJson(
        Camera,
        core::Json{{"ThirdPersonCamera", {{"pitch_max_deg", -5.0}}}},
        core::FieldFilter::All
    ));
}

TEST_CASE("A first-person rig takes its field of view and pitch limits from its own fields", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-first-person")));
    world::World& World = Engine.GetWorld();

    const world::EntityId Target = World.Spawn("Eyes");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("FirstPersonCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.GetOrAdd<world::ProjectionComponent>(Camera).FovYDeg = core::Degrees{90.0f};
    const auto Default = World.AddOrReplace<gameplay::FirstPersonCameraComponent>(Camera);
    World.Get<gameplay::FirstPersonCameraComponent>(Camera).Target = World.MakeRef(Target);
    const auto FovOf = [&World, Camera] {
        return World.Get<world::ProjectionComponent>(Camera).FovYDeg.Value;
    };
    const auto PitchOf = [&World, Camera] {
        return World.Get<gameplay::FirstPersonCameraRuntimeComponent>(Camera).PitchDeg.Value;
    };
    const auto AimDown = [&World, Camera] {
        World.SendRequest(
            gameplay::CameraAimRequest{
                .Camera = World.MakeRef(Camera),
                .YawDeg = core::Degrees{0.0f},
                .PitchDeg = core::Degrees{-89.0f},
            }
        );
    };

    AimDown();
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(Default.FovDeg.Value));
    CHECK(PitchOf() == Catch::Approx(Default.PitchMinDeg.Value));

    REQUIRE(World.ApplyEntityComponentsJson(
        Camera,
        core::Json{{"FirstPersonCamera", {{"fov_deg", 50.0}, {"pitch_min_deg", -30.0}}}},
        core::FieldFilter::All
    ));
    AimDown();
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(50.0f));
    CHECK(PitchOf() == Catch::Approx(-30.0f));
}

TEST_CASE("A camera rig follows its start values until play begins", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-start-values")));
    Engine.SetSimulationPaused(true);
    world::World& World = Engine.GetWorld();
    const world::EntityId Target = World.Spawn("RigTarget");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("RigCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera).Target = World.MakeRef(Target);
    REQUIRE(Engine.StepFrame());

    const auto EditAndRead = [&](f32 YawDeg, f32 ArmLengthM) {
        auto& Rig = World.Get<gameplay::ThirdPersonCameraComponent>(Camera);
        Rig.StartYawDeg = core::Degrees{YawDeg};
        Rig.ArmLengthM = ArmLengthM;
        REQUIRE(Engine.StepFrame());
        return World.Get<gameplay::ThirdPersonCameraRuntimeComponent>(Camera);
    };
    const gameplay::ThirdPersonCameraRuntimeComponent Edited = EditAndRead(90.0f, 6.0f);
    CHECK(Edited.OrbitYawDeg.Value == 90.0f);
    CHECK(Edited.CurrentArmLengthM == Catch::Approx(6.0f));

    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(3) == 3u);
    CHECK(EditAndRead(-90.0f, 6.0f).OrbitYawDeg.Value == 90.0f);
}

TEST_CASE("A camera follows a child entity where it is in the world", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-child-target")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Body = World.Spawn("Body");
    World.AddOrReplace<world::TransformComponent>(
        Body,
        world::TransformComponent{.Position = core::WorldPosition64{30.0, 0.0, -20.0}}
    );
    const world::EntityId Head = World.Spawn("Head");
    World.AddOrReplace<world::TransformComponent>(
        Head,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 1.5, 0.0}}
    );
    World.AddOrReplace<world::ChildOfComponent>(Head, world::ChildOfComponent{.Parent = World.MakeRef(Body)});
    const world::EntityId Camera = World.Spawn("HeadCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    auto& Rig = World.AddOrReplace<gameplay::FirstPersonCameraComponent>(Camera);
    Rig.Target = World.MakeRef(Head);
    Rig.EyeOffsetM = core::Vec3{0.0f, 0.0f, 0.0f};
    const auto CheckCameraAt = [&World, Camera](f64 X) {
        const core::WorldPosition64 At = World.Get<world::TransformComponent>(Camera).Position;
        CHECK(At.X == Catch::Approx(X));
        CHECK(At.Y == Catch::Approx(1.5));
        CHECK(At.Z == Catch::Approx(-20.0));
    };

    REQUIRE(Engine.StepFrames(2) == 2);
    CheckCameraAt(30.0);
    World.Set(Body, world::TransformComponent{.Position = core::WorldPosition64{34.0, 0.0, -20.0}});
    REQUIRE(Engine.StepFrame());
    CheckCameraAt(34.0);
}

TEST_CASE("Look input turns a camera rig only on ticks that move", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-paused-look")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Target = World.Spawn("RigTarget");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("RigCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera).Target = World.MakeRef(Target);
    World.AddOrReplace<gameplay::PlayerComponent>(World.Spawn("Player")) =
        gameplay::PlayerComponent{.Slot = 1, .Controlled = World.MakeRef(Target)};
    REQUIRE(Engine.StepFrame());
    const auto LookAndStep = [&] {
        platform::ResolvedInputActions Look{};
        Look.LookDelta = core::Vec2{10.0f, 0.0f};
        REQUIRE(Engine.SubmitPlayerInput(1u, Look));
        REQUIRE(Engine.StepFrame());
        return World.Get<gameplay::ThirdPersonCameraRuntimeComponent>(Camera).OrbitYawDeg.Value;
    };

    const f32 StartYawDeg = World.Get<gameplay::ThirdPersonCameraRuntimeComponent>(Camera).OrbitYawDeg.Value;
    Engine.SetSimulationPaused(true);
    CHECK(LookAndStep() == StartYawDeg);
    Engine.SetSimulationPaused(false);
    CHECK(LookAndStep() < StartYawDeg);
}

TEST_CASE(
    "A rig's pitch tilts the view like a Transform rotation's pitch, and moving the look down lowers it",
    "[gameplay][camera]"
) {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-pitch-sign")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Target = World.Spawn("Eyes");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("FirstPersonCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<gameplay::FirstPersonCameraComponent>(Camera).Target = World.MakeRef(Target);
    World.AddOrReplace<gameplay::PlayerComponent>(World.Spawn("Player")) =
        gameplay::PlayerComponent{.Slot = 1, .Controlled = World.MakeRef(Target)};
    World.SendRequest(
        gameplay::CameraAimRequest{
            .Camera = World.MakeRef(Camera),
            .YawDeg = core::Degrees{30.0f},
            .PitchDeg = core::Degrees{20.0f},
        }
    );
    REQUIRE(Engine.StepFrame());
    const core::Vec3 Forward = World.Get<world::TransformComponent>(Camera).GetForward();
    const core::Vec3 Expected = core::QuatFromPitchYawRollDeg(core::Vec3{20.0f, 30.0f, 0.0f}) * core::Axis::Forward;
    CHECK(Forward.x == Catch::Approx(Expected.x).margin(1e-4f));
    CHECK(Forward.y == Catch::Approx(Expected.y).margin(1e-4f));
    CHECK(Forward.z == Catch::Approx(Expected.z).margin(1e-4f));

    platform::ResolvedInputActions LookDown{};
    LookDown.LookDelta = core::Vec2{0.0f, 10.0f};
    REQUIRE(Engine.SubmitPlayerInput(1u, LookDown));
    REQUIRE(Engine.StepFrame());
    CHECK(World.Get<gameplay::FirstPersonCameraRuntimeComponent>(Camera).PitchDeg.Value < 20.0f);
    CHECK(World.Get<world::TransformComponent>(Camera).GetForward().y < Forward.y);
}

TEST_CASE("A wall beside or behind the character keeps the camera out of it", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-wall")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Target = World.Spawn("RigTarget");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("RigCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    auto& Rig = World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera);
    Rig.Target = World.MakeRef(Target);
    Rig.StartPitchDeg = core::Degrees{0.0f};
    const auto AddWall = [&World](const char* Name, core::WorldPosition64 Middle, core::Vec3 HalfExtentsM) {
        const world::EntityId Wall = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Wall, world::TransformComponent{.Position = Middle});
        World.AddOrReplace<physics::ColliderComponent>(Wall) =
            physics::ColliderComponent{.Shape = physics::ColliderShapeKind::Box, .HalfExtentsM = HalfExtentsM};
    };
    // A character's capsule keeps its middle this far from a wall it touches.
    constexpr f64 TouchingM = 0.37;
    constexpr f64 NearPlaneM = 0.1;
    const auto SettledPosition = [&] {
        REQUIRE(Engine.StepFrames(60) == 60u);
        return World.Get<world::TransformComponent>(Camera).Position;
    };
    const f32& ArmLengthM = World.Get<gameplay::ThirdPersonCameraRuntimeComponent>(Camera).CurrentArmLengthM;

    SECTION("beside it, looking along the wall") {
        AddWall("RightWall", {TouchingM + 0.5, 0.0, 0.0}, {0.5f, 5.0f, 20.0f});
        CHECK(SettledPosition().X < TouchingM - NearPlaneM);
        CHECK(ArmLengthM == Catch::Approx(Rig.ArmLengthM));
    }
    SECTION("beside it, looking a little away from the wall") {
        AddWall("RightWall", {TouchingM + 0.5, 0.0, 0.0}, {0.5f, 5.0f, 20.0f});
        Rig.StartYawDeg = core::Degrees{2.0f};
        CHECK(SettledPosition().X < TouchingM - NearPlaneM);
        CHECK(ArmLengthM > 3.0f);
    }
    SECTION("beside it, looking away from the wall") {
        AddWall("RightWall", {TouchingM + 0.5, 0.0, 0.0}, {0.5f, 5.0f, 20.0f});
        Rig.StartYawDeg = core::Degrees{20.0f};
        CHECK(SettledPosition().X < TouchingM - NearPlaneM);
    }
    SECTION("behind it") {
        AddWall("BackWall", {0.0, 0.0, TouchingM + 0.5}, {20.0f, 5.0f, 0.5f});
        CHECK(SettledPosition().Z < TouchingM - NearPlaneM);
    }
    SECTION("in a corner") {
        AddWall("RightWall", {TouchingM + 0.5, 0.0, 0.0}, {0.5f, 5.0f, 20.0f});
        AddWall("BackWall", {0.0, 0.0, TouchingM + 0.5}, {20.0f, 5.0f, 0.5f});
        const core::WorldPosition64 Position = SettledPosition();
        CHECK(Position.X < TouchingM - NearPlaneM);
        CHECK(Position.Z < TouchingM - NearPlaneM);
    }
}

TEST_CASE("A fixed-angle rig keeps its angle and distance to the target and ignores look input", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-fixed-angle")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Target = World.Spawn("RigTarget");
    World.AddOrReplace<world::TransformComponent>(
        Target,
        world::TransformComponent{.Position = core::WorldPosition64{5.0, 0.0, 3.0}}
    );
    const world::EntityId Camera = World.Spawn("RigCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.GetOrAdd<world::ProjectionComponent>(Camera);
    auto& Rig = World.AddOrReplace<gameplay::FixedAngleCameraComponent>(Camera);
    Rig.FollowPlayerSlot = 1;
    Rig.PitchDeg = core::Degrees{-90.0f};
    Rig.DistanceM = 10.0f;
    Rig.PivotOffsetM = core::Vec3{0.0f, 1.0f, 0.0f};
    Rig.FovDeg = core::Degrees{35.0f};
    World.AddOrReplace<gameplay::PlayerComponent>(World.Spawn("Player")) =
        gameplay::PlayerComponent{.Slot = 1, .Controlled = World.MakeRef(Target)};

    const auto CameraTransform = [&]() -> const world::TransformComponent& {
        return World.Get<world::TransformComponent>(Camera);
    };
    REQUIRE(Engine.StepFrame());
    CHECK(CameraTransform().Position.X == Catch::Approx(5.0).margin(1e-4));
    CHECK(CameraTransform().Position.Y == Catch::Approx(11.0).margin(1e-4));
    CHECK(CameraTransform().Position.Z == Catch::Approx(3.0).margin(1e-4));
    CHECK(CameraTransform().GetForward().y == Catch::Approx(-1.0f).margin(1e-4f));
    CHECK(World.Get<world::ProjectionComponent>(Camera).FovYDeg.Value == Catch::Approx(35.0f));

    SECTION("Look input does not turn it") {
        platform::ResolvedInputActions Look{};
        Look.LookDelta = core::Vec2{50.0f, 20.0f};
        REQUIRE(Engine.SubmitPlayerInput(1u, Look));
        REQUIRE(Engine.StepFrame());
        CHECK(CameraTransform().GetForward().y == Catch::Approx(-1.0f).margin(1e-4f));
    }

    SECTION("A side view looks level along its yaw and follows the target") {
        REQUIRE(World.ApplyEntityComponentsJson(
            Camera,
            core::Json{{"FixedAngleCamera", {{"yaw_deg", 90.0}, {"pitch_deg", 0.0}}}},
            core::FieldFilter::All
        ));
        auto MovedTarget = World.Get<world::TransformComponent>(Target);
        MovedTarget.Position.X = 8.0;
        World.Set(Target, MovedTarget);
        REQUIRE(Engine.StepFrame());
        const core::Vec3 Forward = CameraTransform().GetForward();
        CHECK(Forward.x == Catch::Approx(-1.0f).margin(1e-4f));
        CHECK(Forward.y == Catch::Approx(0.0f).margin(1e-4f));
        CHECK(CameraTransform().Position.X == Catch::Approx(18.0).margin(1e-4));
        CHECK(CameraTransform().Position.Y == Catch::Approx(1.0).margin(1e-4));
        CHECK(CameraTransform().Position.Z == Catch::Approx(3.0).margin(1e-4));
    }

    CHECK_FALSE(World.ApplyEntityComponentsJson(
        Camera,
        core::Json{{"FixedAngleCamera", {{"pitch_deg", 95.0}}}},
        core::FieldFilter::All
    ));
}

TEST_CASE("A camera with a lag trails a moving target, catches up and never enters a wall", "[gameplay][camera]") {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-follow-lag")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Target = World.Spawn("RigTarget");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("RigCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    auto& Lag = World.AddOrReplace<world::FollowLagComponent>(Camera);
    const auto CameraX = [&] {
        return World.Get<world::TransformComponent>(Camera).Position.X;
    };
    const auto TargetX = [&] {
        return World.Get<world::TransformComponent>(Target).Position.X;
    };
    const auto MoveTarget = [&](f64 MovedXM, bool Teleported = false) {
        auto Moved = World.Get<world::TransformComponent>(Target);
        Moved.Position.X += MovedXM;
        if (Teleported) {
            Moved.MarkTeleported();
        }
        World.Set(Target, Moved);
        REQUIRE(Engine.StepFrame());
    };
    constexpr f64 SpeedMps = 3.0;
    constexpr f64 StepM = SpeedMps / 60.0;
    const auto Run = [&](u32 Ticks) {
        for (u32 Tick = 0; Tick < Ticks; ++Tick) {
            MoveTarget(StepM);
        }
    };
    const auto CheckTrails = [&](f64 OffsetXM) {
        REQUIRE(Engine.StepFrame());
        CHECK(CameraX() - TargetX() == Catch::Approx(OffsetXM).margin(1e-4));

        Run(120);
        const f64 BehindM = TargetX() + OffsetXM - CameraX();
        CHECK(BehindM == Catch::Approx(SpeedMps / Lag.CatchUpRatePerSec).epsilon(0.1));

        SECTION("the camera catches up once the target stops") {
            REQUIRE(Engine.StepFrames(90) == 90u);
            CHECK(CameraX() - TargetX() == Catch::Approx(OffsetXM).margin(1e-3));
        }
        SECTION("a fast target does not get farther away than the limit") {
            Lag.MaxDistanceM = 0.1f;
            Run(2);
            CHECK(TargetX() + OffsetXM - CameraX() == Catch::Approx(0.1).margin(1e-4));
        }
        SECTION("a teleport takes the camera along at once") {
            MoveTarget(100.0, true);
            CHECK(CameraX() - TargetX() == Catch::Approx(OffsetXM).margin(1e-4));
        }
        SECTION("a camera cut starts at the target") {
            World.Get<world::CameraComponent>(Camera).MarkCut();
            MoveTarget(StepM);
            CHECK(CameraX() - TargetX() == Catch::Approx(OffsetXM).margin(1e-4));
        }
        SECTION("a pause holds it still") {
            Engine.SetSimulationPaused(true);
            const f64 PausedX = CameraX();
            REQUIRE(Engine.StepFrames(5) == 5u);
            CHECK(CameraX() == Catch::Approx(PausedX).margin(1e-6));
        }
        SECTION("taking the lag off ends it") {
            World.Remove<world::FollowLagComponent>(Camera);
            MoveTarget(StepM);
            CHECK(CameraX() - TargetX() == Catch::Approx(OffsetXM).margin(1e-4));
        }
    };

    SECTION("behind the shoulder") {
        auto& Rig = World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera);
        Rig.Target = World.MakeRef(Target);
        CheckTrails(static_cast<f64>(Rig.ShoulderOffsetM.x));
    }
    SECTION("from a fixed angle") {
        World.AddOrReplace<gameplay::FixedAngleCameraComponent>(Camera).Target = World.MakeRef(Target);
        CheckTrails(0.0);
    }
    SECTION("around the corner of a wall") {
        auto& Rig = World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera);
        Rig.Target = World.MakeRef(Target);
        Rig.StartPitchDeg = core::Degrees{0.0f};
        Lag.CatchUpRatePerSec = 2.0f;
        Run(60);
        // The target has just passed the wall that the point 1 m behind it is still in.
        constexpr f64 TouchingM = 0.37;
        const f64 WallFaceX = TargetX() - TouchingM;
        const world::EntityId Wall = World.Spawn("PassedWall");
        World.AddOrReplace<world::TransformComponent>(
            Wall,
            world::TransformComponent{.Position = core::WorldPosition64{WallFaceX - 0.5, 0.0, 0.0}}
        );
        World.AddOrReplace<physics::ColliderComponent>(Wall) =
            physics::ColliderComponent{.Shape = physics::ColliderShapeKind::Box, .HalfExtentsM = {0.5f, 5.0f, 20.0f}};
        REQUIRE(Engine.StepFrames(2) == 2u);
        const auto& Trailing = std::as_const(World).Get<world::FollowLagRuntimeComponent>(Camera);
        const f64 PivotX = TargetX() + static_cast<f64>(Trailing.BehindM.x);
        CHECK(PivotX > WallFaceX + static_cast<f64>(Rig.ProbeSphereRadiusM));
        CHECK(PivotX < TargetX());
        CHECK(CameraX() > WallFaceX);
    }
}
