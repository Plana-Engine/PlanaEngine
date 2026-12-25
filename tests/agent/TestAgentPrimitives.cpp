#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Uuid.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

constexpr f32 RayStartM = 10.0f;

struct Ray {
    core::Vec3 Origin;
    core::Vec3 Direction;
};

struct PrimitiveYard {
    test::ScopedConsoleSilence Silence;
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    agent::AgentDispatcher Dispatcher{Commands, "test"};

    PrimitiveYard() {
        REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-agent-primitives")));
        Engine.ClearWorldScene("primitives");
    }

    world::EntityId Spawn(const core::Json& Params) {
        const core::Result<core::Json> Spawned = Dispatcher.InvokeMethod("entity_spawn", Params);
        const core::Json Entity = test::ValueOf(Spawned);
        const core::Uuid Id = test::ValueOf(core::Uuid::Parse(Entity.StringOr("uuid")));
        return Engine.GetWorld().FindEntityByUuid(Id);
    }
};

// Distance to the nearest triangle of the drawn mesh, from either side.
[[nodiscard]] std::optional<f32> HitDrawnMesh(
    const asset::BuiltinPrimitiveMesh& Mesh,
    const core::Vec3& Scale,
    const Ray& Shot
) {
    std::optional<f32> Nearest;
    for (usize First = 0; First < Mesh.Indices.size(); First += 3u) {
        const core::Vec3 A = Mesh.Vertices[Mesh.Indices[First]].Position * Scale;
        const core::Vec3 EdgeB = Mesh.Vertices[Mesh.Indices[First + 1u]].Position * Scale - A;
        const core::Vec3 EdgeC = Mesh.Vertices[Mesh.Indices[First + 2u]].Position * Scale - A;
        const core::Vec3 Cross = glm::cross(Shot.Direction, EdgeC);
        const f32 Determinant = glm::dot(EdgeB, Cross);
        if (std::abs(Determinant) < 1.0e-8f) {
            continue;
        }
        const core::Vec3 FromA = Shot.Origin - A;
        const f32 U = glm::dot(FromA, Cross) / Determinant;
        const core::Vec3 Side = glm::cross(FromA, EdgeB);
        const f32 V = glm::dot(Shot.Direction, Side) / Determinant;
        const f32 DistanceM = glm::dot(EdgeC, Side) / Determinant;
        if (U >= 0.0f && V >= 0.0f && U + V <= 1.0f && DistanceM > 0.0f) {
            Nearest = std::min(Nearest.value_or(DistanceM), DistanceM);
        }
    }
    return Nearest;
}

void CheckCollidesWhereDrawn(PrimitiveYard& Yard, std::string_view MeshAssetPath, const core::Vec3& Scale) {
    INFO(MeshAssetPath << " scale " << Scale.x << ", " << Scale.y << ", " << Scale.z);
    const world::EntityId Entity = Yard.Spawn(
        {{"primitive", MeshAssetPath}, {"components", {{"Transform", {{"scale", {Scale.x, Scale.y, Scale.z}}}}}}}
    );
    REQUIRE(Yard.Engine.GetWorld().IsAlive(Entity));
    REQUIRE(Yard.Engine.StepFrames(1) == 1u);

    const asset::BuiltinPrimitiveMesh Mesh = asset::BuildBuiltinPrimitiveMesh(MeshAssetPath);
    // Off the center, so that the rays do not run along the edges between triangles.
    const std::array<Ray, 6> Rays = {{
        {.Origin = {0.13f, RayStartM, 0.07f}, .Direction = {0.0f, -1.0f, 0.0f}},
        {.Origin = {-0.31f, RayStartM, 0.24f}, .Direction = {0.0f, -1.0f, 0.0f}},
        {.Origin = {RayStartM, -0.11f, 0.07f}, .Direction = {-1.0f, 0.0f, 0.0f}},
        {.Origin = {-RayStartM, -0.23f, -0.12f}, .Direction = {1.0f, 0.0f, 0.0f}},
        {.Origin = {0.09f, -0.17f, RayStartM}, .Direction = {0.0f, 0.0f, -1.0f}},
        {.Origin = {-0.14f, -0.08f, -RayStartM}, .Direction = {0.0f, 0.0f, 1.0f}},
    }};
    for (const Ray& Shot : Rays) {
        INFO("ray from " << Shot.Origin.x << ", " << Shot.Origin.y << ", " << Shot.Origin.z);
        const std::optional<f32> Drawn = HitDrawnMesh(Mesh, Scale, Shot);
        const physics::RaycastHit Hit = Yard.Engine.GetPhysicsWorld().RaycastClosest(
            {.Origin = core::WorldPosition64{}.Translated(Shot.Origin), .Direction = Shot.Direction}
        );
        // The plane is drawn without thickness, so only its collider has sides.
        if (MeshAssetPath == asset::BuiltinPlaneMeshPath && !Drawn.has_value()) {
            continue;
        }
        REQUIRE(Hit.Hit == Drawn.has_value());
        if (Drawn.has_value()) {
            CHECK(Hit.Entity == Entity);
            CHECK(Hit.Distance == Catch::Approx(*Drawn).margin(0.03));
        }
    }
}

}  // namespace

TEST_CASE("entity_spawn primitive collides where it is drawn", "[agent][primitives]") {
    for (const std::string_view MeshAssetPath : asset::BuiltinPrimitiveMeshPaths) {
        PrimitiveYard Yard;
        CheckCollidesWhereDrawn(Yard, MeshAssetPath, core::Vec3{1.0f});
    }
}

TEST_CASE("A scaled primitive still collides where it is drawn", "[agent][primitives]") {
    for (const std::string_view MeshAssetPath : asset::BuiltinPrimitiveMeshPaths) {
        PrimitiveYard Yard;
        CheckCollidesWhereDrawn(Yard, MeshAssetPath, core::Vec3{2.0f});
    }
    for (const std::string_view MeshAssetPath :
         {asset::BuiltinBoxMeshPath,
          asset::BuiltinPlaneMeshPath,
          asset::BuiltinConeMeshPath,
          asset::BuiltinRampMeshPath}) {
        PrimitiveYard Yard;
        CheckCollidesWhereDrawn(Yard, MeshAssetPath, core::Vec3{3.0f, 1.5f, 2.0f});
    }
    PrimitiveYard Yard;
    CheckCollidesWhereDrawn(Yard, asset::BuiltinCylinderMeshPath, core::Vec3{2.0f, 4.0f, 2.0f});
}

TEST_CASE("entity_spawn primitive takes the caller's component fields", "[agent][primitives]") {
    PrimitiveYard Yard;
    const world::World& World = Yard.Engine.GetWorld();

    SECTION("a field of its Collider changes and the shape stays") {
        const world::EntityId Entity = Yard.Spawn(
            {{"primitive", asset::BuiltinConeMeshPath}, {"components", {{"Collider", {{"surface", "Metal"}}}}}}
        );
        const auto& Collider = World.Get<physics::ColliderComponent>(Entity);
        CHECK(Collider.Surface == physics::SurfaceType::Metal);
        CHECK(Collider.Shape == physics::ColliderShapeKind::ConvexHull);
        CHECK(Collider.MeshAssetPath.GetPath() == asset::BuiltinConeMeshPath);
    }
    SECTION("an entity with a parent gets the mesh only, because a Collider needs an entity without one") {
        const world::EntityId Parent = Yard.Spawn({{"components", {{"Transform", core::Json::MakeObject()}}}});
        const world::EntityId Part = Yard.Spawn(
            {{"primitive", asset::BuiltinSphereMeshPath},
             {"components",
              {{"Transform", core::Json::MakeObject()}, {"ChildOf", {{"parent", World.GetUuid(Parent).ToString()}}}}}}
        );
        CHECK(World.Get<world::MeshComponent>(Part).MeshAssetPath.GetPath() == asset::BuiltinSphereMeshPath);
        CHECK_FALSE(World.Has<physics::ColliderComponent>(Part));
    }
    SECTION("an unknown primitive is refused with the ones that exist") {
        const core::Result<core::Json> Refused =
            Yard.Dispatcher.InvokeMethod("entity_spawn", {{"primitive", "engine://primitives/torus"}});
        REQUIRE_FALSE(Refused);
        CHECK(Refused.error().Message.contains(asset::BuiltinCapsuleMeshPath));
    }
}
