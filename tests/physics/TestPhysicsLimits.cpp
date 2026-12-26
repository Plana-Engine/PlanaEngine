// Values Jolt itself refuses with an assertion: a body with them must still be made and move.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct OneBody {
    core::JobSystem Jobs;
    world::World World;
    physics::PhysicsWorld Physics;
    world::EntityId Entity{};

    OneBody() {
        Jobs.Initialize(2);
        physics::PhysicsWorld::RegisterComponents(World);
        Physics.Initialize(Jobs);
        Entity = World.Spawn();
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<physics::ColliderComponent>(Entity);
        auto& Body = World.AddOrReplace<physics::RigidBodyComponent>(Entity);
        Body.GravityFactor = 0.0f;
        Body.LinearDampingPerSec = 0.0f;
        Body.AngularDampingPerSec = 0.0f;
    }

    ~OneBody() {
        Physics.Shutdown();
        Jobs.Shutdown();
    }

    OneBody(const OneBody&) = delete;
    OneBody& operator=(const OneBody&) = delete;
    OneBody(OneBody&&) = delete;
    OneBody& operator=(OneBody&&) = delete;

    physics::RigidBodyRuntimeComponent Step() {
        constexpr f64 DeltaSec = 0.01;
        test::SyncPhysicsFromWorld(Physics, World, DeltaSec);
        test::StepPhysics(Physics, World, DeltaSec);
        test::SyncPhysicsToWorld(Physics, World);
        return World.Get<physics::RigidBodyRuntimeComponent>(Entity);
    }
};

}  // namespace

TEST_CASE("A body starts at most as fast as physics can move it", "[physics][limits]") {
    const test::ScopedConsoleSilence Quiet;
    OneBody Scene;
    auto& Body = Scene.World.Get<physics::RigidBodyComponent>(Scene.Entity);
    Body.InitialLinearVelocityMps = {1000.0f, 0.0f, 0.0f};
    Body.InitialAngularVelocityRadPerSec = {0.0f, 60.0f, 0.0f};
    const physics::RigidBodyRuntimeComponent Started = Scene.Step();
    CHECK(Started.LinearVelocityMps.x == Catch::Approx(500.0f));
    CHECK(Started.AngularVelocityRadPerSec.y == Catch::Approx(47.12f).margin(0.01));
}

TEST_CASE("A flat mesh collider can move as a kinematic or dynamic body", "[physics][limits]") {
    const test::ScopedConsoleSilence Quiet;
    const auto MotionKind = GENERATE(physics::BodyMotionKind::Kinematic, physics::BodyMotionKind::Dynamic);
    const auto Shape = GENERATE(physics::ColliderShapeKind::ConvexHull, physics::ColliderShapeKind::StaticTriangleMesh);
    OneBody Scene;
    auto& Collider = Scene.World.Get<physics::ColliderComponent>(Scene.Entity);
    Collider.Shape = Shape;
    Collider.MeshAssetPath = core::MeshPath{"engine://primitives/plane"};
    Scene.World.Get<physics::RigidBodyComponent>(Scene.Entity).MotionKind = MotionKind;
    CHECK(Scene.Step().HadBody);
    Scene.World.Get<physics::RigidBodyComponent>(Scene.Entity).MassKg = 3.0f;
    CHECK(Scene.Step().HadBody);
}

TEST_CASE("An enormous body is still made and pushed", "[physics][limits]") {
    const test::ScopedConsoleSilence Quiet;
    const f32 Scale = GENERATE(1.0e7f, 1.0e8f, 1.0e12f);
    const bool OffCenter = GENERATE(false, true);
    const auto Shape = GENERATE(
        physics::ColliderShapeKind::Box,
        physics::ColliderShapeKind::Sphere,
        physics::ColliderShapeKind::Capsule,
        physics::ColliderShapeKind::Cylinder,
        physics::ColliderShapeKind::ConvexHull
    );
    INFO("scale " << Scale << ", off center " << OffCenter << ", shape " << static_cast<i32>(Shape));
    OneBody Scene;
    auto& Collider = Scene.World.Get<physics::ColliderComponent>(Scene.Entity);
    Collider.Shape = Shape;
    Collider.MeshAssetPath = core::MeshPath{"engine://primitives/box"};
    const auto GrowTo = [&](f32 Factor) {
        Scene.World.Set(Scene.Entity, world::TransformComponent{.Scale = core::Vec3{Factor}});
    };
    if (OffCenter) {
        Collider.LocalOffsetM = {0.3f, 0.2f, 0.1f};
    }
    SECTION("from the start") {
        GrowTo(Scale);
    }
    SECTION("while it exists") {
        REQUIRE(Scene.Step().HadBody);
        GrowTo(Scale);
    }
    REQUIRE(Scene.Step().HadBody);
    Scene.World.SendRequest(
        physics::SetBodyVelocityRequest{
            .Target = Scene.World.MakeRef(Scene.Entity),
            .LinearVelocityMps = core::Vec3{2.0f, 0.0f, 0.0f},
        }
    );
    CHECK(Scene.Step().LinearVelocityMps.x == Catch::Approx(2.0f));
}
