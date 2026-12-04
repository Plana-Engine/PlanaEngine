#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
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

struct PrimitiveExpectation {
    std::string_view MeshAssetPath;
    Vec3 MinCorner{};
    Vec3 MaxCorner{};
    // Enclosed volume in m^3 (0 for the one-sided plane). Round shapes are polygons, so the check allows 3 %.
    f64 VolumeM3 = 0.0;
};

constexpr f64 Pi = std::numbers::pi;

constexpr std::array<PrimitiveExpectation, 7> Expectations = {{
    {.MeshAssetPath = plana::asset::BuiltinBoxMeshPath,
     .MinCorner = {-0.5f, -0.5f, -0.5f},
     .MaxCorner = {0.5f, 0.5f, 0.5f},
     .VolumeM3 = 1.0},
    {.MeshAssetPath = plana::asset::BuiltinSphereMeshPath,
     .MinCorner = {-0.5f, -0.5f, -0.5f},
     .MaxCorner = {0.5f, 0.5f, 0.5f},
     .VolumeM3 = 4.0 / 3.0 * Pi * 0.125},
    {.MeshAssetPath = plana::asset::BuiltinPlaneMeshPath,
     .MinCorner = {-0.5f, 0.0f, -0.5f},
     .MaxCorner = {0.5f, 0.0f, 0.5f},
     .VolumeM3 = 0.0},
    {.MeshAssetPath = plana::asset::BuiltinCapsuleMeshPath,
     .MinCorner = {-0.5f, -1.0f, -0.5f},
     .MaxCorner = {0.5f, 1.0f, 0.5f},
     .VolumeM3 = Pi * 0.25 * 1.0 + 4.0 / 3.0 * Pi * 0.125},
    {.MeshAssetPath = plana::asset::BuiltinCylinderMeshPath,
     .MinCorner = {-0.5f, -0.5f, -0.5f},
     .MaxCorner = {0.5f, 0.5f, 0.5f},
     .VolumeM3 = Pi * 0.25 * 1.0},
    {.MeshAssetPath = plana::asset::BuiltinConeMeshPath,
     .MinCorner = {-0.5f, -0.5f, -0.5f},
     .MaxCorner = {0.5f, 0.5f, 0.5f},
     .VolumeM3 = Pi * 0.25 * 1.0 / 3.0},
    {.MeshAssetPath = plana::asset::BuiltinRampMeshPath,
     .MinCorner = {-0.5f, -0.5f, -0.5f},
     .MaxCorner = {0.5f, 0.5f, 0.5f},
     .VolumeM3 = 0.5},
}};

}  // namespace

TEST_CASE("Built-in primitive meshes are closed, outward-wound and sized like their colliders", "[asset][primitives]") {
    REQUIRE(Expectations.size() == plana::asset::BuiltinPrimitiveMeshPaths.size());
    for (const PrimitiveExpectation& Expected : Expectations) {
        INFO(std::string(Expected.MeshAssetPath));
        REQUIRE(plana::asset::IsBuiltinPrimitiveMeshPath(Expected.MeshAssetPath));
        const plana::asset::BuiltinPrimitiveMesh Mesh = plana::asset::BuildBuiltinPrimitiveMesh(Expected.MeshAssetPath);
        REQUIRE(!Mesh.Indices.empty());
        REQUIRE(Mesh.Indices.size() % 3 == 0);

        Vec3 MinCorner{1e9f};
        Vec3 MaxCorner{-1e9f};
        for (const plana::asset::BuiltinPrimitiveVertex& Vertex : Mesh.Vertices) {
            MinCorner = glm::min(MinCorner, Vertex.Position);
            MaxCorner = glm::max(MaxCorner, Vertex.Position);
            CHECK(glm::length(Vertex.Normal) == Catch::Approx(1.0f).margin(1e-4f));
            CHECK(Vertex.Uv.x >= -1e-5f);
            // Round sides repeat the texture up to 3 times around (square texels); everything else stays in [0, 1].
            CHECK(Vertex.Uv.x <= 3.0f + 1e-5f);
            CHECK(Vertex.Uv.y >= -1e-5f);
            CHECK(Vertex.Uv.y <= 1.0f + 1e-5f);
        }
        for (int Axis = 0; Axis < 3; ++Axis) {
            CHECK(MinCorner[Axis] == Catch::Approx(Expected.MinCorner[Axis]).margin(1e-5f));
            CHECK(MaxCorner[Axis] == Catch::Approx(Expected.MaxCorner[Axis]).margin(1e-5f));
        }

        // Every triangle faces the way its vertex normals point (counter-clockwise from outside), none is
        // degenerate, and the signed volume (divergence theorem) is the solid's volume, so the surface is closed.
        f64 SignedVolumeM3 = 0.0;
        usize WrongWayTriangles = 0;
        usize DegenerateTriangles = 0;
        for (usize First = 0; First < Mesh.Indices.size(); First += 3) {
            const u32 I0 = Mesh.Indices[First];
            const u32 I1 = Mesh.Indices[First + 1];
            const u32 I2 = Mesh.Indices[First + 2];
            REQUIRE(I0 < Mesh.Vertices.size());
            REQUIRE(I1 < Mesh.Vertices.size());
            REQUIRE(I2 < Mesh.Vertices.size());
            const Vec3& P0 = Mesh.Vertices[I0].Position;
            const Vec3& P1 = Mesh.Vertices[I1].Position;
            const Vec3& P2 = Mesh.Vertices[I2].Position;
            const Vec3 FaceNormal = glm::cross(P1 - P0, P2 - P0);
            if (glm::length(FaceNormal) < 1e-7f) {
                ++DegenerateTriangles;
                continue;
            }
            const Vec3 VertexNormalSum = Mesh.Vertices[I0].Normal + Mesh.Vertices[I1].Normal + Mesh.Vertices[I2].Normal;
            if (glm::dot(FaceNormal, VertexNormalSum) <= 0.0f) {
                ++WrongWayTriangles;
            }
            SignedVolumeM3 += static_cast<f64>(glm::dot(P0, glm::cross(P1, P2))) / 6.0;
        }
        CHECK(WrongWayTriangles == 0);
        // The sphere keeps its original pole triangles so the existing goldens stay byte-identical.
        if (Expected.MeshAssetPath != plana::asset::BuiltinSphereMeshPath) {
            CHECK(DegenerateTriangles == 0);
        }
        if (Expected.VolumeM3 > 0.0) {
            CHECK(SignedVolumeM3 == Catch::Approx(Expected.VolumeM3).epsilon(0.03));
        }
    }

    CHECK_FALSE(plana::asset::IsBuiltinPrimitiveMeshPath("engine://primitives/torus"));
    CHECK(plana::asset::BuildBuiltinPrimitiveMesh("pbr_test_kit/mesh_0").Vertices.empty());
}

TEST_CASE("Ramp rises toward local +Z, the forward axis", "[asset][primitives][convention]") {
    const plana::asset::BuiltinPrimitiveMesh Ramp =
        plana::asset::BuildBuiltinPrimitiveMesh(plana::asset::BuiltinRampMeshPath);
    bool HasSlope = false;
    for (const plana::asset::BuiltinPrimitiveVertex& Vertex : Ramp.Vertices) {
        if (Vertex.Normal.y > 0.5f) {
            HasSlope = true;
            // The walkable face looks up and back (-Z): its top edge is at +Z.
            CHECK(Vertex.Normal.z < -0.5f);
            CHECK(Vertex.Position.y == Catch::Approx(Vertex.Position.z).margin(1e-5f));
        }
    }
    CHECK(HasSlope);
}

TEST_CASE("Every built-in primitive key has its own slice in the procedural geometry atlas", "[render][primitives]") {
    const plana::render::ProceduralGeometryAtlas Atlas = plana::render::BuildProceduralGeometryAtlas();
    std::set<plana::render::RenderMeshKind> SeenKinds;
    for (const std::string_view MeshAssetPath : plana::asset::BuiltinPrimitiveMeshPaths) {
        INFO(std::string(MeshAssetPath));
        const std::optional<plana::render::RenderMeshKind> Kind = plana::render::FindBuiltinMesh(MeshAssetPath);
        REQUIRE(Kind.has_value());
        // DemoCube is never a primitive key, so it doubles as the "missing" value here.
        const plana::render::RenderMeshKind MeshKind = Kind.value_or(plana::render::RenderMeshKind::DemoCube);
        CHECK(MeshKind != plana::render::RenderMeshKind::DemoCube);
        CHECK(SeenKinds.insert(MeshKind).second);

        const plana::asset::BuiltinPrimitiveMesh Mesh = plana::asset::BuildBuiltinPrimitiveMesh(MeshAssetPath);
        const plana::render::MeshSlice& Slice = Atlas.GetSlice(MeshKind);
        CHECK(Slice.IndexCount == Mesh.Indices.size());
        REQUIRE(Slice.VertexOffset >= 0);
        const auto VertexOffset = static_cast<usize>(Slice.VertexOffset);
        REQUIRE(VertexOffset + Mesh.Vertices.size() <= Atlas.Vertices.size());
        CHECK(Atlas.Vertices[VertexOffset].Position == Mesh.Vertices.front().Position);
    }
    CHECK(SeenKinds.size() + 1 == plana::render::RenderMeshKindCount);
    CHECK_FALSE(plana::render::FindBuiltinMesh("engine://primitives/torus").has_value());
}

TEST_CASE("Colliders can use built-in ramp, cone and cylinder keys as mesh shapes", "[physics][primitives]") {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    plana::world::World SimWorld;
    plana::physics::PhysicsWorld::RegisterComponents(SimWorld);
    plana::physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));
    Physics.BindWorldLifecycle(SimWorld);

    const auto AddStatic = [&SimWorld](
                               const char* Name,
                               const plana::core::WorldPosition64& Position,
                               const Vec3& Scale,
                               plana::physics::ColliderShapeKind Shape,
                               std::string_view MeshAssetPath
                           ) {
        const plana::world::EntityId Entity = SimWorld.CreateEntity(Name);
        auto& Transform = SimWorld.AddOrReplace<plana::world::TransformComponent>(Entity);
        Transform.Position = Position;
        Transform.Scale = Scale;
        auto& Collider = SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Entity);
        Collider.Shape = Shape;
        Collider.MeshAssetPath = std::string(MeshAssetPath);
        return Entity;
    };

    // A 2 m wide, 1 m tall, 4 m long ramp: slope height at local z is (z / 4 m + 0.5) m above its bottom.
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
    Physics.SyncFromWorld(SimWorld, DeltaSec);
    Physics.Step(SimWorld, DeltaSec);
    Physics.SyncToWorld(SimWorld);

    const auto CastDown = [&Physics](f64 X, f64 Z) {
        plana::physics::RaycastQuery Query{};
        Query.Origin = plana::core::WorldPosition64{X, 5.0, Z};
        Query.Direction = Vec3{0.0f, -1.0f, 0.0f};
        Query.MaxDistance = 10.0;
        return Physics.RaycastClosest(Query);
    };

    // Ramp: low near -Z, high near +Z, slope normal tilted toward -Z.
    for (const f64 LocalZ : {-1.0, 0.0, 1.0}) {
        const plana::physics::RaycastHit Hit = CastDown(RampCenter.X, RampCenter.Z + LocalZ);
        REQUIRE(Hit.Hit);
        CHECK(Hit.Entity == Ramp);
        CHECK(Hit.Position.Y == Catch::Approx(LocalZ / 4.0 + 0.5).margin(0.03));
        CHECK(Hit.Normal.z < -0.1f);
    }

    // Cone: tip near the top center, lower toward the rim.
    const plana::physics::RaycastHit ConeTip = CastDown(ConeCenter.X, ConeCenter.Z);
    REQUIRE(ConeTip.Hit);
    CHECK(ConeTip.Entity == Cone);
    CHECK(ConeTip.Position.Y == Catch::Approx(1.0).margin(0.06));
    const plana::physics::RaycastHit ConeSide = CastDown(ConeCenter.X + 0.25, ConeCenter.Z);
    REQUIRE(ConeSide.Hit);
    CHECK(ConeSide.Entity == Cone);
    CHECK(ConeSide.Position.Y == Catch::Approx(0.5).margin(0.04));

    // Cylinder as a triangle mesh: flat top at 1 m, nothing outside its 0.5 m radius.
    const plana::physics::RaycastHit CylinderTop = CastDown(CylinderCenter.X + 0.3, CylinderCenter.Z);
    REQUIRE(CylinderTop.Hit);
    CHECK(CylinderTop.Entity == Cylinder);
    CHECK(CylinderTop.Position.Y == Catch::Approx(1.0).margin(0.01));
    CHECK_FALSE(CastDown(CylinderCenter.X + 0.6, CylinderCenter.Z).Hit);

    Physics.Shutdown();
    Jobs.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}
