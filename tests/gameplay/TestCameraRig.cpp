#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestRuntimeConfig.h"
#include "plana/core/Angle.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE(
    "A spring-arm rig sets the field of view of its tuning profile and eases it on a switch",
    "[gameplay][camera]"
) {
    using namespace plana;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-camera-rig-fov")));
    world::World& World = Engine.GetWorld();
    const gameplay::CameraTuningStore& Tuning = Engine.GetCameraRigEngine().GetCameraTuning();
    const f32 DefaultFovDeg = Tuning.GetProfile("default").BaseFovDeg.Value;
    const f32 FirstPersonFovDeg = Tuning.GetProfile("first_person").BaseFovDeg.Value;
    REQUIRE(DefaultFovDeg != Catch::Approx(FirstPersonFovDeg));

    const world::EntityId Target = World.Spawn("RigTarget");
    World.AddOrReplace<world::TransformComponent>(Target);
    const world::EntityId Camera = World.Spawn("RigCamera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.GetOrAdd<world::ProjectionComponent>(Camera).FovYDeg = core::Degrees{90.0f};
    World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera).Target = World.MakeRef(Target);
    const auto FovOf = [&World, Camera] {
        return World.TryGet<world::ProjectionComponent>(Camera)->FovYDeg.Value;
    };

    // The first tick puts the profile's field of view in place of the authored one.
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() == Catch::Approx(DefaultFovDeg));

    // A profile switch blends toward the new field of view over the profile blend, then holds it.
    World.TryGet<gameplay::ThirdPersonCameraComponent>(Camera)->TuningProfile = "first_person";
    REQUIRE(Engine.StepFrame());
    CHECK(FovOf() > DefaultFovDeg);
    CHECK(FovOf() < FirstPersonFovDeg);
    REQUIRE(Engine.StepFrames(60) == 60);
    CHECK(FovOf() == Catch::Approx(FirstPersonFovDeg));
}
