#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/JobPool.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/PathText.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using plana::f32;
using plana::f64;
using plana::u32;
using plana::usize;
using plana::core::Vec3;

}  // namespace

TEST_CASE("Colliders can use built-in ramp, cone and cylinder keys as mesh shapes", "[asset][physics][primitives]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);
    plana::world::World SimWorld;
    plana::physics::PhysicsWorld::RegisterComponents(SimWorld);
    plana::physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const auto AddStatic = [&SimWorld](
                               const char* Name,
                               const plana::core::WorldPosition64& Position,
                               const Vec3& Scale,
                               plana::physics::ColliderShapeKind Shape,
                               std::string_view MeshAssetPath
                           ) {
        const plana::world::EntityId Entity = SimWorld.Spawn(Name);
        plana::world::TransformComponent Transform{};
        Transform.Position = Position;
        Transform.Scale = Scale;
        SimWorld.AddOrReplace<plana::world::TransformComponent>(Entity, Transform);
        auto& Collider = SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Entity);
        Collider.Shape = Shape;
        Collider.MeshAssetPath = plana::core::MeshPath(plana::core::PathText{MeshAssetPath});
        return Entity;
    };

    const plana::core::WorldPosition64 RampCenter{0.0, 0.5, 0.0};
    const plana::world::EntityId Ramp = AddStatic(
        "Ramp",
        RampCenter,
        {2.0f, 1.0f, 4.0f},
        plana::physics::ColliderShapeKind::ConvexHull,
        plana::asset::BuiltinRampMeshPath
    );
    const plana::core::WorldPosition64 ConeCenter{10.0, 0.5, 0.0};
    const plana::world::EntityId Cone = AddStatic(
        "Cone",
        ConeCenter,
        {1.0f, 1.0f, 1.0f},
        plana::physics::ColliderShapeKind::ConvexHull,
        plana::asset::BuiltinConeMeshPath
    );
    const plana::core::WorldPosition64 CylinderCenter{20.0, 0.5, 0.0};
    const plana::world::EntityId Cylinder = AddStatic(
        "Cylinder",
        CylinderCenter,
        {1.0f, 1.0f, 1.0f},
        plana::physics::ColliderShapeKind::StaticTriangleMesh,
        plana::asset::BuiltinCylinderMeshPath
    );

    constexpr f64 DeltaSec = 1.0 / 60.0;
    plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
    plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
    plana::test::SyncPhysicsToWorld(Physics, SimWorld);

    const auto CastDown = [&Physics](f64 X, f64 Z) {
        plana::physics::RaycastQuery Query{};
        Query.Origin = plana::core::WorldPosition64{X, 5.0, Z};
        Query.Direction = Vec3{0.0f, -1.0f, 0.0f};
        Query.MaxDistance = 10.0;
        return Physics.RaycastClosest(Query);
    };

    for (const f64 LocalZ : {-1.0, 0.0, 1.0}) {
        const plana::physics::RaycastHit Hit = CastDown(RampCenter.X, RampCenter.Z + LocalZ);
        REQUIRE(Hit.Hit);
        CHECK(Hit.Entity == Ramp);
        CHECK(Hit.Position.Y == Catch::Approx(0.5 - LocalZ / 4.0).margin(0.03));
        CHECK(Hit.Normal.z > 0.1f);
    }

    const plana::physics::RaycastHit ConeTip = CastDown(ConeCenter.X, ConeCenter.Z);
    REQUIRE(ConeTip.Hit);
    CHECK(ConeTip.Entity == Cone);
    CHECK(ConeTip.Position.Y == Catch::Approx(1.0).margin(0.06));
    const plana::physics::RaycastHit ConeSide = CastDown(ConeCenter.X + 0.25, ConeCenter.Z);
    REQUIRE(ConeSide.Hit);
    CHECK(ConeSide.Entity == Cone);
    CHECK(ConeSide.Position.Y == Catch::Approx(0.5).margin(0.04));

    const plana::physics::RaycastHit CylinderTop = CastDown(CylinderCenter.X + 0.3, CylinderCenter.Z);
    REQUIRE(CylinderTop.Hit);
    CHECK(CylinderTop.Entity == Cylinder);
    CHECK(CylinderTop.Position.Y == Catch::Approx(1.0).margin(0.01));
    CHECK_FALSE(CastDown(CylinderCenter.X + 0.6, CylinderCenter.Z).Hit);

    Physics.Shutdown();
    Jobs.Shutdown();
}
