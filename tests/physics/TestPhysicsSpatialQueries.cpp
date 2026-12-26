#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <optional>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestPhysicsSync.h"
#include "TestTerrain.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/asset/Terrain.h"
#include "plana/core/JobSystem.h"
#include "plana/core/PathText.h"
#include "plana/core/StringId.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/World.h"

namespace {

using plana::f32;
using plana::f64;
using plana::i32;
using plana::u32;
using plana::usize;
using plana::operator""_id;

struct PhysicsTestHarness {
    plana::test::ScopedConsoleSilence Silence;
    plana::core::JobSystem Jobs;
    plana::platform::VirtualFileSystem Vfs;
    plana::asset::AssetManager Assets;
    plana::world::World World;
    plana::physics::PhysicsWorld Physics;

    PhysicsTestHarness() {
        Jobs.Initialize(2);
        Vfs.Initialize(plana::platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()});
        REQUIRE(Assets.Initialize(Vfs, Jobs));
        plana::physics::PhysicsWorld::RegisterComponents(World);
        Physics.Initialize(Jobs, &Assets);
    }

    PhysicsTestHarness(const PhysicsTestHarness&) = delete;
    PhysicsTestHarness& operator=(const PhysicsTestHarness&) = delete;
    PhysicsTestHarness(PhysicsTestHarness&&) = delete;
    PhysicsTestHarness& operator=(PhysicsTestHarness&&) = delete;

    ~PhysicsTestHarness() {
        Physics.Shutdown();
        Assets.Shutdown();
        Vfs.Shutdown();
        Jobs.Shutdown();
    }

    void StepTicks(i32 Count = 1, f64 DeltaSec = 1.0 / 60.0) {
        for (i32 Tick = 0; Tick < Count; ++Tick) {
            plana::test::SyncPhysicsFromWorld(Physics, World, DeltaSec);
            plana::test::StepPhysics(Physics, World, DeltaSec);
            plana::test::SyncPhysicsToWorld(Physics, World);
        }
    }
};

}  // namespace

TEST_CASE(
    "Data-driven physics_layers supports custom symmetric pairs and preserves sensor collider layers",
    "[physics][layers]"
) {
    PhysicsTestHarness Harness;

    constexpr plana::core::StringId ProjectileLayer = "projectile"_id;
    constexpr plana::core::StringId EnemyHitboxLayer = "enemy_hitbox"_id;
    constexpr plana::core::StringId InteractableLayer = "interactable"_id;

    REQUIRE(Harness.World.PatchTuning(
        "physics_layers",
        plana::core::Json{
            {"layers",
             {
                 {"enemy_hitbox", {{"collides_with", plana::core::Json::MakeArray()}}},
                 {"interactable", {{"collides_with", plana::core::Json::MakeArray()}}},
                 {"projectile", {{"collides_with", {"default", "enemy_hitbox"}}}},
             }},
        }
    ));

    const plana::world::EntityId WeakPoint = Harness.World.Spawn("WeakPoint");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        WeakPoint,
        plana::world::TransformComponent{.Position = {0.0, 2.0, 0.0}}
    );
    auto& WeakCollider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(WeakPoint);
    WeakCollider.Shape = plana::physics::ColliderShapeKind::Box;
    WeakCollider.HalfExtentsM = {1.0f, 0.5f, 1.0f};
    WeakCollider.Layer = EnemyHitboxLayer;

    const plana::world::EntityId Prop = Harness.World.Spawn("FallingProp");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        Prop,
        plana::world::TransformComponent{.Position = {-0.5, 3.5, 0.0}}
    );
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(Prop).MotionKind =
        plana::physics::BodyMotionKind::Dynamic;
    auto& PropCollider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Prop);
    PropCollider.Shape = plana::physics::ColliderShapeKind::Sphere;
    PropCollider.RadiusM = 0.25f;

    const plana::world::EntityId Bullet = Harness.World.Spawn("Projectile");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        Bullet,
        plana::world::TransformComponent{.Position = {0.5, 3.5, 0.0}}
    );
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(Bullet).MotionKind =
        plana::physics::BodyMotionKind::Dynamic;
    auto& BulletCollider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Bullet);
    BulletCollider.Shape = plana::physics::ColliderShapeKind::Sphere;
    BulletCollider.RadiusM = 0.25f;
    BulletCollider.Layer = ProjectileLayer;

    const plana::world::EntityId ProjectileSensor = Harness.World.Spawn("ProjectileOnlySensor");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        ProjectileSensor,
        plana::world::TransformComponent{.Position = {0.0, 2.0, 0.0}}
    );
    auto& SensorCollider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(ProjectileSensor);
    SensorCollider.Shape = plana::physics::ColliderShapeKind::Box;
    SensorCollider.HalfExtentsM = {2.0f, 2.0f, 2.0f};
    SensorCollider.Layer = InteractableLayer;
    Harness.World.AddOrReplace<plana::physics::SensorComponent>(ProjectileSensor).DetectLayers = {ProjectileLayer};

    Harness.StepTicks(45);

    // Default prop fell straight through enemy_hitbox (box spans y = [1.5, 2.5]), while projectile rested on top of it.
    CHECK(Harness.World.Get<plana::world::TransformComponent>(Prop).Position.Y < 1.0);
    CHECK(Harness.World.Get<plana::world::TransformComponent>(Bullet).Position.Y > 2.5);

    const auto* SensorRun = Harness.World.TryGet<plana::physics::SensorRuntimeComponent>(ProjectileSensor);
    REQUIRE(SensorRun != nullptr);
    REQUIRE(SensorRun->Inside.size() == 1u);
    CHECK(Harness.World.Resolve(SensorRun->Inside[0]) == Bullet);

    const plana::gameplay::GamePhysics GamePhysicsView(Harness.Physics);
    const std::vector<plana::physics::OverlapHit> SensorHits = GamePhysicsView.OverlapSphere({
        .Center = {0.0, 2.0, 0.0},
        .Radius = 0.5f,
        .Filter = {
            .LayerMask = GamePhysicsView.LayerBit(InteractableLayer),
            .IgnoreSensors = false,
        },
    });
    REQUIRE(SensorHits.size() == 1u);
    CHECK(SensorHits[0].Entity == ProjectileSensor);
    CHECK(SensorHits[0].Layer == InteractableLayer);
    CHECK(SensorHits[0].IsSensor);
}

TEST_CASE(
    "Overlap and SweepAll queries filter, deduplicate, and sort entities deterministically",
    "[physics][queries]"
) {
    PhysicsTestHarness Harness;
    const plana::gameplay::GamePhysics GamePhysicsView(Harness.Physics);

    const auto SpawnSphere = [&](const char* Name,
                                 const plana::core::WorldPosition64& Position,
                                 plana::physics::BodyMotionKind Motion,
                                 plana::core::StringId Layer = plana::physics::DefaultPhysicsLayer) {
        const plana::world::EntityId Entity = Harness.World.Spawn(Name);
        Harness.World.AddOrReplace<plana::world::TransformComponent>(
            Entity,
            plana::world::TransformComponent{.Position = Position}
        );
        if (Motion != plana::physics::BodyMotionKind::Static) {
            auto& Body = Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(Entity);
            Body.MotionKind = Motion;
            Body.GravityFactor = 0.0f;
        }
        auto& Collider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Entity);
        Collider.Shape = plana::physics::ColliderShapeKind::Sphere;
        Collider.RadiusM = 0.4f;
        Collider.Layer = Layer;
        return Entity;
    };

    const plana::world::EntityId TargetC =
        SpawnSphere("TargetC", {0.0, 1.0, -6.0}, plana::physics::BodyMotionKind::Kinematic);
    const plana::world::EntityId TargetA =
        SpawnSphere("TargetA", {0.0, 1.0, -2.0}, plana::physics::BodyMotionKind::Static);
    const plana::world::EntityId TargetB =
        SpawnSphere("TargetB", {0.0, 1.0, -4.0}, plana::physics::BodyMotionKind::Dynamic);
    const plana::world::EntityId Ignored1 =
        SpawnSphere("Ignored1", {0.5, 1.0, -2.0}, plana::physics::BodyMotionKind::Static);
    const plana::world::EntityId Ignored2 =
        SpawnSphere("Ignored2", {-0.5, 1.0, -3.0}, plana::physics::BodyMotionKind::Static);
    const plana::world::EntityId Ignored3 =
        SpawnSphere("Ignored3", {0.5, 1.0, -4.0}, plana::physics::BodyMotionKind::Static);
    const plana::world::EntityId HitboxOnly = SpawnSphere(
        "HitboxOnly",
        {0.0, 1.0, -3.0},
        plana::physics::BodyMotionKind::Kinematic,
        plana::physics::HitboxPhysicsLayer
    );

    // Triangle-mesh collider on multiple overlapping triangles to verify per-entity deduplication.
    const plana::world::EntityId MeshWall = Harness.World.Spawn("MeshWall");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        MeshWall,
        plana::world::TransformComponent{.Position = {0.0, 1.0, -8.0}}
    );
    auto& MeshCollider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(MeshWall);
    MeshCollider.Shape = plana::physics::ColliderShapeKind::StaticTriangleMesh;
    MeshCollider.MeshAssetPath = plana::core::MeshPath{"engine://primitives/box"};

    Harness.StepTicks(1);

    const std::array IgnoredEntities{Ignored1, Ignored2, Ignored3};
    const u32 DefaultOnlyMask = GamePhysicsView.LayerBit(plana::physics::DefaultPhysicsLayer);

    const std::vector<plana::physics::OverlapHit> SphereHits = GamePhysicsView.OverlapSphere({
        .Center = {0.0, 1.0, -5.0},
        .Radius = 4.0f,
        .Filter = {
            .LayerMask = DefaultOnlyMask,
            .IgnoreEntities = IgnoredEntities,
        },
    });
    REQUIRE(SphereHits.size() == 4u);
    CHECK(SphereHits[0].Entity == TargetC);
    CHECK(SphereHits[1].Entity == TargetA);
    CHECK(SphereHits[2].Entity == TargetB);
    CHECK(SphereHits[3].Entity == MeshWall);

    const std::vector<plana::physics::OverlapHit> NonDynamicBoxHits = GamePhysicsView.OverlapBox({
        .Center = {0.0, 1.0, -5.0},
        .HalfExtents = {2.0f, 2.0f, 4.0f},
        .Filter = {
            .LayerMask = DefaultOnlyMask,
            .MotionMask = plana::physics::StaticAndKinematicMotionMask,
            .IgnoreEntities = IgnoredEntities,
        },
    });
    REQUIRE(NonDynamicBoxHits.size() == 3u);
    CHECK(NonDynamicBoxHits[0].Entity == TargetC);
    CHECK(NonDynamicBoxHits[1].Entity == TargetA);
    CHECK(NonDynamicBoxHits[2].Entity == MeshWall);

    const std::vector<plana::physics::OverlapHit> CapsuleHitboxHits = GamePhysicsView.OverlapCapsule({
        .Center = {0.0, 1.0, -3.0},
        .HalfHeight = 1.0f,
        .Radius = 0.5f,
        .Filter = {.LayerMask = GamePhysicsView.LayerBit(plana::physics::HitboxPhysicsLayer)},
    });
    REQUIRE(CapsuleHitboxHits.size() == 1u);
    CHECK(CapsuleHitboxHits[0].Entity == HitboxOnly);
    CHECK(CapsuleHitboxHits[0].Layer == plana::physics::HitboxPhysicsLayer);

    const std::vector<plana::physics::SweepHit> SweepHits = GamePhysicsView.SweepSphereAll({
        .Start = {0.0, 1.0, 0.0},
        .End = {0.0, 1.0, -10.0},
        .Radius = 0.35f,
        .Filter = {
            .LayerMask =
                GamePhysicsView.LayerMask({plana::physics::DefaultPhysicsLayer, plana::physics::HitboxPhysicsLayer}),
            .IgnoreEntities = IgnoredEntities,
        },
    });
    REQUIRE(SweepHits.size() == 5u);
    CHECK(SweepHits[0].Entity == TargetA);
    CHECK(SweepHits[1].Entity == HitboxOnly);
    CHECK(SweepHits[2].Entity == TargetB);
    CHECK(SweepHits[3].Entity == TargetC);
    CHECK(SweepHits[4].Entity == MeshWall);
    for (usize Index = 1; Index < SweepHits.size(); ++Index) {
        CHECK(SweepHits[Index - 1].Fraction <= SweepHits[Index].Fraction);
    }

    const std::vector<plana::physics::SweepHit> CapsuleSweepHits = GamePhysicsView.SweepCapsuleAll({
        .Start = {0.0, 1.0, 0.0},
        .End = {0.0, 1.0, -5.0},
        .HalfHeight = 0.5f,
        .Radius = 0.3f,
        .Filter = {
            .LayerMask = DefaultOnlyMask,
            .IgnoreEntities = IgnoredEntities,
        },
    });
    REQUIRE(CapsuleSweepHits.size() == 2u);
    CHECK(CapsuleSweepHits[0].Entity == TargetA);
    CHECK(CapsuleSweepHits[1].Entity == TargetB);
}

TEST_CASE("GamePhysics answers every query the same as the physics world it reads", "[physics][queries]") {
    PhysicsTestHarness Harness;
    const plana::gameplay::GamePhysics GamePhysicsView(Harness.Physics);

    const plana::world::EntityId Wall = Harness.World.Spawn("Wall");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        Wall,
        plana::world::TransformComponent{.Position = {0.0, 1.0, -3.0}}
    );
    auto& WallCollider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Wall);
    WallCollider.Shape = plana::physics::ColliderShapeKind::Sphere;
    WallCollider.RadiusM = 0.5f;

    const plana::world::EntityId Ball = Harness.World.Spawn("Ball");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        Ball,
        plana::world::TransformComponent{.Position = {5.0, 1.0, 0.0}}
    );
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(Ball).MotionKind =
        plana::physics::BodyMotionKind::Dynamic;
    auto& BallCollider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Ball);
    BallCollider.Shape = plana::physics::ColliderShapeKind::Sphere;
    BallCollider.RadiusM = 0.25f;

    Harness.StepTicks(1);

    const std::array<plana::core::StringId, 2> Layers{
        plana::physics::DefaultPhysicsLayer,
        plana::physics::HitboxPhysicsLayer,
    };
    CHECK(
        GamePhysicsView.LayerMask(std::span<const plana::core::StringId>(Layers)) ==
        Harness.Physics.LayerMask(std::span<const plana::core::StringId>(Layers))
    );

    const plana::physics::RaycastQuery Ray{.Origin = {0.0, 1.0, 0.0}, .Direction = {0.0f, 0.0f, -1.0f}};
    const std::vector<plana::physics::RaycastHit> RayHits = GamePhysicsView.RaycastAll(Ray);
    REQUIRE(RayHits.size() == 1u);
    CHECK(RayHits[0].Entity == Wall);

    const plana::physics::SweepHit SphereHit = GamePhysicsView.SweepSphereClosest({
        .Start = {0.0, 1.0, 0.0},
        .End = {0.0, 1.0, -6.0},
    });
    REQUIRE(SphereHit.Hit);
    CHECK(SphereHit.Entity == Wall);

    const plana::physics::SweepHit CapsuleHit = GamePhysicsView.SweepCapsuleClosest({
        .Start = {0.0, 1.0, 0.0},
        .End = {0.0, 1.0, -6.0},
    });
    REQUIRE(CapsuleHit.Hit);
    CHECK(CapsuleHit.Entity == Wall);

    CHECK_FALSE(GamePhysicsView.IsBodyActive(Wall));
    CHECK(GamePhysicsView.IsBodyActive(Ball) == Harness.Physics.IsBodyActive(Ball));
}

TEST_CASE("StaticTriangleMesh collider loads geometry from AssetManager mesh assets", "[physics][asset]") {
    PhysicsTestHarness Harness;

    plana::asset::MeshAssetData Quad{};
    Quad.Vertices = {
        plana::asset::PbrStaticVertex{.Position = {-1.0f, -1.0f, 0.0f}},
        plana::asset::PbrStaticVertex{.Position = {1.0f, -1.0f, 0.0f}},
        plana::asset::PbrStaticVertex{.Position = {1.0f, 1.0f, 0.0f}},
        plana::asset::PbrStaticVertex{.Position = {-1.0f, 1.0f, 0.0f}},
    };
    Quad.Indices = {0u, 1u, 2u, 0u, 2u, 3u};
    Quad.Submeshes = {{.VertexCount = 4u, .Lods = {{{.IndexCount = 6u}}}}};
    const plana::asset::MeshLease QuadLease =
        Harness.Assets.RegisterMemoryMesh("engine://test/physics_collider_quad", std::move(Quad));
    REQUIRE(QuadLease.HoldsSlot());

    const plana::world::EntityId Wall = Harness.World.Spawn("AssetMeshWall");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        Wall,
        plana::world::TransformComponent{.Position = {0.0, 1.0, -4.0}}
    );
    auto& Collider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Wall);
    Collider.Shape = plana::physics::ColliderShapeKind::StaticTriangleMesh;
    Collider.MeshAssetPath = plana::core::MeshPath{"engine://test/physics_collider_quad"};

    Harness.StepTicks(1);

    const plana::physics::RaycastHit Hit = Harness.Physics.RaycastClosest({
        .Origin = {0.0, 1.0, 0.0},
        .Direction = {0.0f, 0.0f, -1.0f},
        .MaxDistance = 10.0f,
    });
    REQUIRE(Hit.Hit);
    CHECK(Hit.Entity == Wall);
    CHECK(Hit.Distance == Catch::Approx(4.0f).margin(0.05f));

    const plana::physics::RaycastQuery FromBehind{
        .Origin = {0.3, 1.0, -8.0},
        .Direction = {0.0f, 0.0f, 1.0f},
        .MaxDistance = 10.0f,
    };
    CHECK(Harness.Physics.RaycastClosest(FromBehind).Entity == Wall);
    const std::vector<plana::physics::RaycastHit> AllFromBehind = Harness.Physics.RaycastAll(FromBehind);
    REQUIRE(AllFromBehind.size() == 1u);
    CHECK(AllFromBehind[0].Entity == Wall);
}

TEST_CASE("A triangle mesh collider has the finest level of every submesh", "[physics][asset]") {
    PhysicsTestHarness Harness;

    plana::asset::MeshAssetData PitAndPlate{};
    const auto AddVertex = [&](plana::f32 X, plana::f32 Y, plana::f32 Z) {
        PitAndPlate.Vertices.push_back(plana::asset::PbrStaticVertex{.Position = {X, Y, Z}});
    };
    AddVertex(-1.0f, 0.0f, -1.0f);
    AddVertex(-1.0f, 0.0f, 1.0f);
    AddVertex(1.0f, 0.0f, 1.0f);
    AddVertex(1.0f, 0.0f, -1.0f);
    AddVertex(0.0f, -1.0f, 0.0f);
    AddVertex(4.0f, 0.0f, -1.0f);
    AddVertex(4.0f, 0.0f, 1.0f);
    AddVertex(6.0f, 0.0f, 1.0f);
    AddVertex(6.0f, 0.0f, -1.0f);
    // The pit, its coarse level that is flat, and the plate, which counts its vertices from its own first one.
    PitAndPlate.Indices = {0u, 1u, 4u, 1u, 2u, 4u, 2u, 3u, 4u, 3u, 0u, 4u,
                           0u, 1u, 2u, 0u, 2u, 3u, 0u, 1u, 2u, 0u, 2u, 3u};
    PitAndPlate.Submeshes = {
        {
            .VertexCount = 5u,
            .LodCount = 2u,
            .Lods = {{{.FirstIndex = 0u, .IndexCount = 12u}, {.FirstIndex = 12u, .IndexCount = 6u}}},
        },
        {.BaseVertex = 5u, .VertexCount = 4u, .Lods = {{{.FirstIndex = 18u, .IndexCount = 6u}}}},
    };
    const plana::asset::MeshLease Lease =
        Harness.Assets.RegisterMemoryMesh("engine://test/pit_and_plate", std::move(PitAndPlate));
    REQUIRE(Lease.HoldsSlot());

    const plana::world::EntityId Ground = Harness.World.Spawn("Ground");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(Ground);
    auto& Collider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Ground);
    Collider.Shape = plana::physics::ColliderShapeKind::StaticTriangleMesh;
    Collider.MeshAssetPath = plana::core::MeshPath{"engine://test/pit_and_plate"};
    Harness.StepTicks(1);

    const auto DropAt = [&](plana::f64 X) {
        return Harness.Physics.RaycastClosest({
            .Origin = {X, 5.0, 0.1},
            .Direction = -plana::core::Axis::Up,
            .MaxDistance = 10.0,
        });
    };
    const plana::physics::RaycastHit Pit = DropAt(0.0);
    REQUIRE(Pit.Hit);
    CHECK(Pit.Position.Y == Catch::Approx(-0.9).margin(0.01));
    const plana::physics::RaycastHit Plate = DropAt(5.0);
    REQUIRE(Plate.Hit);
    CHECK(Plate.Position.Y == Catch::Approx(0.0).margin(0.01));
}

TEST_CASE("A terrain collides where it is sampled, after an edit as well", "[physics][terrain]") {
    PhysicsTestHarness Harness;
    plana::asset::TerrainAssetData Terrain = plana::test::MakeHills();
    plana::asset::TerrainLease Lease = Harness.Assets.RegisterMemoryTerrain("game://test/hills.terrain.json", Terrain);
    const plana::world::EntityId Ground = Harness.World.Spawn("Ground");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        Ground,
        plana::world::TransformComponent{.Position = {100.0, 5.0, 0.0}}
    );
    auto& Collider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Ground);
    Collider.Shape = plana::physics::ColliderShapeKind::Terrain;
    Collider.TerrainAssetPath = plana::core::TerrainPath{"game://test/hills.terrain.json"};

    const auto HitBelow = [&](plana::core::Vec2 PositionXzM) {
        return Harness.Physics.RaycastClosest({
            .Origin = {100.0 + PositionXzM.x, 55.0, PositionXzM.y},
            .Direction = {0.0f, -1.0f, 0.0f},
            .MaxDistance = 100.0f,
        });
    };
    const auto CheckSurface = [&] {
        for (const plana::core::Vec2 Place :
             {plana::core::Vec2{0.3f, 0.8f}, {0.8f, 0.3f}, {-31.6f, 63.4f}, {17.25f, -41.5f}, {-8.1f, 12.9f}}) {
            const std::optional<plana::asset::TerrainSample> Expected = plana::asset::SampleTerrain(Terrain, Place);
            REQUIRE(Expected);
            const plana::physics::RaycastHit Hit = HitBelow(Place);
            REQUIRE(Hit.Hit);
            CHECK(50.0f - Hit.Distance == Catch::Approx(Expected->HeightM).margin(0.002));
        }
    };
    Harness.StepTicks(1);
    CheckSurface();
    CHECK_FALSE(HitBelow({40.0f, 0.0f}).Hit);

    std::ranges::reverse(Terrain.Heights);
    Lease = Harness.Assets.RegisterMemoryTerrain("game://test/hills.terrain.json", Terrain);
    Harness.StepTicks(1);
    CheckSurface();
}

namespace {

plana::world::EntityId SpawnBox(
    PhysicsTestHarness& Harness,
    const char* Name,
    const plana::core::WorldPosition64& Position
) {
    const plana::world::EntityId Box = Harness.World.Spawn(Name);
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        Box,
        plana::world::TransformComponent{.Position = Position}
    );
    Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Box);
    return Box;
}

}  // namespace

TEST_CASE("A new shape or gravity wakes a sleeping body, a new friction does not", "[physics]") {
    PhysicsTestHarness Harness;
    const auto Entity = Harness.World.Spawn();
    Harness.World.AddOrReplace<plana::world::TransformComponent>(Entity);
    auto& Collider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Entity);
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(Entity).GravityFactor = 0.0f;
    Harness.StepTicks(120);
    REQUIRE_FALSE(Harness.Physics.IsBodyActive(Entity));

    Collider.OverrideFriction = 0.23f;
    Collider.OverrideRestitution = 0.48f;
    Harness.StepTicks();
    CHECK_FALSE(Harness.Physics.IsBodyActive(Entity));

    Collider.HalfExtentsM.y = 1.0f;
    Harness.StepTicks();
    CHECK(Harness.Physics.IsBodyActive(Entity));

    Harness.StepTicks(120);
    REQUIRE_FALSE(Harness.Physics.IsBodyActive(Entity));
    Harness.World.Get<plana::physics::RigidBodyComponent>(Entity).GravityFactor = 1.0f;
    Harness.StepTicks(30);
    CHECK(Harness.World.Get<plana::world::TransformComponent>(Entity).Position.Y < -0.5);
}

TEST_CASE("A sleeping body falls once an axis that held it is set free", "[physics]") {
    PhysicsTestHarness Harness;
    const plana::world::EntityId Box = Harness.World.Spawn("Box");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(Box);
    Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Box);
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(Box);
    Harness.World.AddOrReplace<plana::physics::LockedAxesComponent>(Box).LockTranslationY = true;
    Harness.StepTicks(120);
    REQUIRE_FALSE(Harness.Physics.IsBodyActive(Box));

    Harness.World.Get<plana::physics::LockedAxesComponent>(Box).LockTranslationY = false;
    Harness.StepTicks(30);
    CHECK(Harness.World.Get<plana::world::TransformComponent>(Box).Position.Y < -0.5);
}

TEST_CASE("A sleeping body falls once the body under it is teleported away", "[physics]") {
    PhysicsTestHarness Harness;
    SpawnBox(Harness, "Floor", {0.0, 0.0, 0.0});
    const plana::world::EntityId Lower = SpawnBox(Harness, "Lower", {0.0, 1.0, 0.0});
    const plana::world::EntityId Upper = SpawnBox(Harness, "Upper", {0.0, 2.0, 0.0});
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(Lower);
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(Upper);
    Harness.StepTicks(180);
    REQUIRE(Harness.Physics.GetActiveBodyCount() == 0u);

    Harness.World.SendRequest(
        plana::physics::TeleportRequest{.Target = Harness.World.MakeRef(Lower), .Position = {10.0, 1.0, 0.0}}
    );
    Harness.StepTicks(60);
    CHECK(Harness.World.Get<plana::world::TransformComponent>(Upper).Position.Y == Catch::Approx(1.0).margin(0.05));
}

TEST_CASE("Queries pass through an entity from the moment it is despawned", "[physics][queries]") {
    PhysicsTestHarness Harness;
    const auto SpawnAt = [&](const char* Name, f64 X) {
        const plana::world::EntityId Entity = Harness.World.Spawn(Name);
        Harness.World.AddOrReplace<plana::world::TransformComponent>(
            Entity,
            plana::world::TransformComponent{.Position = {X, 0.0, 0.0}}
        );
        return Entity;
    };
    const plana::world::EntityId Front = SpawnAt("Front", 0.0);
    SECTION("a collider") {
        Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Front);
    }
    SECTION("a character") {
        Harness.World.AddOrReplace<plana::physics::CharacterControllerComponent>(Front);
    }
    const plana::world::EntityId Behind = SpawnAt("Behind", 5.0);
    Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Behind);
    Harness.StepTicks();

    constexpr plana::core::WorldPosition64 Start{-5.0, 0.3, 0.0};
    constexpr plana::core::WorldPosition64 End{10.0, 0.3, 0.0};
    const auto Ray = [&] {
        return Harness.Physics.RaycastClosest(
            {.Origin = Start, .Direction = plana::core::Axis::Right, .MaxDistance = 15.0}
        );
    };
    REQUIRE(Ray().Entity == Front);

    Harness.World.GetCommands().Despawn(Front);
    Harness.World.ApplyCommands();

    CHECK(Ray().Entity == Behind);
    const auto RayHits =
        Harness.Physics.RaycastAll({.Origin = Start, .Direction = plana::core::Axis::Right, .MaxDistance = 15.0});
    REQUIRE(RayHits.size() == 1u);
    CHECK(RayHits.front().Entity == Behind);
    CHECK(Harness.Physics.SweepSphereClosest({.Start = Start, .End = End, .Radius = 0.1f}).Entity == Behind);
    CHECK(Harness.Physics.SweepSphereAll({.Start = Start, .End = End, .Radius = 0.1f}).size() == 1u);
    CHECK(Harness.Physics.OverlapSphere({.Center = {0.0, 0.3, 0.0}, .Radius = 1.0f}).empty());

    const usize TrianglesBeforeSync = Harness.Physics.CollectNavigationGeometry().Triangles.size();
    Harness.StepTicks();
    CHECK(Harness.Physics.CollectNavigationGeometry().Triangles.size() == TrianglesBeforeSync);
}

TEST_CASE("A sleeping body falls once what it rests on is removed or moved away", "[physics]") {
    PhysicsTestHarness Harness;
    const plana::world::EntityId RemovedFloor = SpawnBox(Harness, "RemovedFloor", {0.0, 0.0, 0.0});
    const plana::world::EntityId MovedFloor = SpawnBox(Harness, "MovedFloor", {10.0, 0.0, 0.0});
    const plana::world::EntityId OnRemoved = SpawnBox(Harness, "OnRemoved", {0.0, 1.0, 0.0});
    const plana::world::EntityId OnMoved = SpawnBox(Harness, "OnMoved", {10.0, 1.0, 0.0});
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(OnRemoved);
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(OnMoved);
    Harness.StepTicks(120);
    REQUIRE(Harness.Physics.GetActiveBodyCount() == 0u);

    REQUIRE(Harness.World.IsAlive(RemovedFloor));
    Harness.World.Despawn(RemovedFloor);
    auto Moved = Harness.World.Get<plana::world::TransformComponent>(MovedFloor);
    Moved.Position.X = 20.0;
    Harness.World.Set(MovedFloor, Moved);
    Harness.StepTicks(30);

    CHECK(Harness.World.Get<plana::world::TransformComponent>(OnRemoved).Position.Y < 0.5);
    CHECK(Harness.World.Get<plana::world::TransformComponent>(OnMoved).Position.Y < 0.5);
}

TEST_CASE("A static collider follows a turn of a third of a degree", "[physics]") {
    PhysicsTestHarness Harness;
    const plana::world::EntityId Floor = Harness.World.Spawn("Floor");
    auto Transform = Harness.World.AddOrReplace<plana::world::TransformComponent>(Floor);
    auto& Collider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Floor);
    Collider.HalfExtentsM = {20.0f, 0.5f, 20.0f};
    const auto HeightNearEdge = [&] {
        Harness.StepTicks();
        const plana::physics::RaycastHit Hit = Harness.Physics.RaycastClosest({
            .Origin = {19.0, 5.0, 0.0},
            .Direction = -plana::core::Axis::Up,
            .MaxDistance = 20.0,
        });
        REQUIRE(Hit.Hit);
        return Hit.Position.Y;
    };
    REQUIRE(HeightNearEdge() == Catch::Approx(0.5).margin(1e-3));

    constexpr plana::f32 TurnRad = 0.3f * std::numbers::pi_v<plana::f32> / 180.0f;
    const plana::core::Quat SmallTurn = glm::angleAxis(TurnRad, plana::core::Vec3{0.0f, 0.0f, 1.0f});
    const plana::f64 TurnedHeight = 0.5 + (19.0 * std::tan(static_cast<plana::f64>(TurnRad)));
    Transform.Rotation = SmallTurn;
    Harness.World.Set(Floor, Transform);
    CHECK(HeightNearEdge() == Catch::Approx(TurnedHeight).margin(1e-3));

    Transform.Rotation = plana::core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    Harness.World.Set(Floor, Transform);
    Collider.LocalRotation = SmallTurn;
    CHECK(HeightNearEdge() == Catch::Approx(TurnedHeight).margin(1e-3));
}

TEST_CASE("A body with every axis locked stays put and moves again once one is free", "[physics]") {
    PhysicsTestHarness Harness;
    const plana::world::EntityId Box = Harness.World.Spawn("Box");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(Box);
    Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Box);
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(Box);
    auto& Axes = Harness.World.AddOrReplace<plana::physics::LockedAxesComponent>(Box);
    Axes = {
        .LockTranslationX = true,
        .LockTranslationY = true,
        .LockTranslationZ = true,
        .LockRotationX = true,
        .LockRotationY = true,
        .LockRotationZ = true,
    };
    Harness.StepTicks(30);
    CHECK(Harness.World.Get<plana::world::TransformComponent>(Box).Position.Y == 0.0);

    Axes.LockTranslationY = false;
    Harness.StepTicks(30);
    CHECK(Harness.World.Get<plana::world::TransformComponent>(Box).Position.Y < -0.5);
}

TEST_CASE("A body whose collider mesh cannot load falls asleep on its substitute box", "[physics][asset]") {
    PhysicsTestHarness Harness;
    const plana::world::EntityId Box = Harness.World.Spawn("Box");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(Box);
    auto& Collider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Box);
    Collider.Shape = plana::physics::ColliderShapeKind::ConvexHull;
    Collider.MeshAssetPath = plana::core::MeshPath{"engine://test/no_such_mesh"};
    Harness.World.AddOrReplace<plana::physics::RigidBodyComponent>(Box).GravityFactor = 0.0f;
    Harness.StepTicks(120);
    CHECK_FALSE(Harness.Physics.IsBodyActive(Box));

    plana::asset::MeshAssetData Wide{};
    for (const plana::f32 X : {-3.0f, 3.0f}) {
        for (const plana::f32 Y : {-0.5f, 0.5f}) {
            for (const plana::f32 Z : {-0.5f, 0.5f}) {
                Wide.Vertices.push_back(plana::asset::PbrStaticVertex{.Position = {X, Y, Z}});
            }
        }
    }
    Wide.Indices = {0u, 1u, 2u};
    const plana::asset::MeshLease WideLease =
        Harness.Assets.RegisterMemoryMesh("engine://test/no_such_mesh", std::move(Wide));
    Harness.StepTicks();
    CHECK(Harness.Physics
              .RaycastClosest({.Origin = {2.5, 5.0, 0.0}, .Direction = -plana::core::Axis::Up, .MaxDistance = 10.0})
              .Hit);
}

TEST_CASE("A convex hull reaches every corner of a mesh with many vertices", "[physics][asset]") {
    PhysicsTestHarness Harness;
    plana::asset::MeshAssetData Dense{};
    for (plana::i32 Index = 0; Index < 1000; ++Index) {
        const plana::f32 AngleRad = static_cast<plana::f32>(Index) * 0.1f;
        Dense.Vertices.push_back(
            plana::asset::PbrStaticVertex{.Position = {0.5f * std::cos(AngleRad), 0.5f * std::sin(AngleRad), 0.5f}}
        );
    }
    Dense.Vertices.push_back(plana::asset::PbrStaticVertex{.Position = {0.0f, 0.0f, -0.5f}});
    Dense.Vertices.push_back(plana::asset::PbrStaticVertex{.Position = {0.0f, 4.0f, 0.0f}});
    Dense.Indices = {0u, 1u, 2u};
    const plana::asset::MeshLease DenseLease =
        Harness.Assets.RegisterMemoryMesh("engine://test/dense_spike", std::move(Dense));
    REQUIRE(DenseLease.HoldsSlot());
    const plana::world::EntityId Spike = Harness.World.Spawn("Spike");
    Harness.World.AddOrReplace<plana::world::TransformComponent>(Spike);
    auto& Collider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Spike);
    Collider.Shape = plana::physics::ColliderShapeKind::ConvexHull;
    Collider.MeshAssetPath = plana::core::MeshPath{"engine://test/dense_spike"};
    Harness.StepTicks();

    const plana::physics::RaycastHit Tip = Harness.Physics.RaycastClosest({
        .Origin = {0.0, 10.0, 0.0},
        .Direction = -plana::core::Axis::Up,
        .MaxDistance = 20.0,
    });
    REQUIRE(Tip.Hit);
    CHECK(Tip.Position.Y == Catch::Approx(4.0).margin(0.1));
}

TEST_CASE("A character is stopped by a layer that lists characters and walks through one that does not", "[physics]") {
    PhysicsTestHarness Harness;
    REQUIRE(Harness.World.PatchTuning(
        "physics_layers",
        plana::core::Json{
            {"layers",
             {
                 {"blocks_characters", {{"collides_with", {"character"}}}},
                 {"ignores_characters", {{"collides_with", {"default"}}}},
             }},
        }
    ));
    const auto SpawnBox = [&](const plana::core::WorldPosition64& Position, const plana::core::Vec3& HalfExtentsM) {
        const plana::world::EntityId Box = Harness.World.Spawn();
        Harness.World.AddOrReplace<plana::world::TransformComponent>(
            Box,
            plana::world::TransformComponent{.Position = Position}
        );
        Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Box).HalfExtentsM = HalfExtentsM;
        return Box;
    };
    SpawnBox({0.0, -0.5, 0.0}, {20.0f, 0.5f, 20.0f});
    const auto SpawnWalkerAndWall = [&](f64 X, plana::core::StringId WallLayer) {
        const plana::world::EntityId Wall = SpawnBox({X, 1.0, -2.0}, {1.0f, 1.0f, 0.25f});
        Harness.World.Get<plana::physics::ColliderComponent>(Wall).Layer = WallLayer;
        const plana::world::EntityId Walker = Harness.World.Spawn();
        Harness.World.AddOrReplace<plana::world::TransformComponent>(
            Walker,
            plana::world::TransformComponent{.Position = {X, 0.0, 0.0}}
        );
        Harness.World.AddOrReplace<plana::physics::CharacterControllerComponent>(Walker);
        auto& Input = Harness.World.AddOrReplace<plana::physics::CharacterMoveInputComponent>(Walker);
        Input.MoveInput = {0.0f, 1.0f};
        Input.MoveSpeedMps = 4.0f;
        return Walker;
    };
    const plana::world::EntityId Stopped = SpawnWalkerAndWall(-5.0, "blocks_characters"_id);
    const plana::world::EntityId PassedThrough = SpawnWalkerAndWall(5.0, "ignores_characters"_id);
    Harness.StepTicks(120);

    CHECK(Harness.World.Get<plana::world::TransformComponent>(Stopped).Position.Z > -2.0);
    CHECK(Harness.World.Get<plana::world::TransformComponent>(PassedThrough).Position.Z < -3.0);
}

TEST_CASE("Sphere collider lines are three circles of 32 sides at its radius", "[physics][primitives]") {
    PhysicsTestHarness Harness;
    const plana::world::EntityId Entity = Harness.World.Spawn("Ball");
    const plana::core::WorldPosition64 Center{4.0, 1.0, -2.0};
    Harness.World.AddOrReplace<plana::world::TransformComponent>(
        Entity,
        plana::world::TransformComponent{.Position = Center, .Scale = {2.0f, 2.0f, 2.0f}}
    );
    auto& Collider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Entity);
    Collider.Shape = plana::physics::ColliderShapeKind::Sphere;
    Collider.RadiusM = 0.5f;
    Harness.StepTicks();
    Harness.Physics.EmitDebugDraw(
        plana::physics::PhysicsDebugDrawWorld(Harness.World),
        Harness.World.GetDebugDraw(),
        Center,
        {.DrawColliders = true}
    );

    const auto Lines = Harness.World.GetDebugDraw().GetLines();
    CHECK(Lines.size() == usize{3} * 32u);
    CHECK(std::ranges::all_of(Lines, [&](const plana::world::DebugLineCommand& Line) {
        return std::abs(Line.Start.DistanceSquaredTo(Center) - 1.0) < 1.0e-4 &&
            std::abs(Line.End.DistanceSquaredTo(Center) - 1.0) < 1.0e-4;
    }));
}

TEST_CASE("Collider lines run between the corners of the shape that collides", "[physics][primitives]") {
    struct DrawnCollider {
        std::string_view MeshAssetPath;
        plana::physics::ColliderShapeKind Shape;
        usize LineCount;
    };
    constexpr std::array<DrawnCollider, 3> Colliders = {{
        {.MeshAssetPath = plana::asset::BuiltinRampMeshPath,
         .Shape = plana::physics::ColliderShapeKind::ConvexHull,
         .LineCount = 9},
        {.MeshAssetPath = plana::asset::BuiltinConeMeshPath,
         .Shape = plana::physics::ColliderShapeKind::ConvexHull,
         .LineCount = 64},
        {.MeshAssetPath = plana::asset::BuiltinCylinderMeshPath,
         .Shape = plana::physics::ColliderShapeKind::Cylinder,
         .LineCount = 72},
    }};
    for (const DrawnCollider& Drawn : Colliders) {
        INFO(Drawn.MeshAssetPath);
        PhysicsTestHarness Harness;
        const plana::world::EntityId Entity = Harness.World.Spawn("Shape");
        const plana::world::TransformComponent Placed{
            .Position = {4.0, 1.0, -2.0},
            .Rotation = glm::angleAxis(0.7f, plana::core::Axis::Up),
            .Scale = {2.0f, 3.0f, 2.0f},
        };
        Harness.World.AddOrReplace<plana::world::TransformComponent>(Entity, Placed);
        auto& Collider = Harness.World.AddOrReplace<plana::physics::ColliderComponent>(Entity);
        Collider.Shape = Drawn.Shape;
        Collider.LocalOffsetM = {0.25f, 0.5f, 0.0f};
        if (Drawn.Shape == plana::physics::ColliderShapeKind::ConvexHull) {
            Collider.MeshAssetPath = plana::core::MeshPath{plana::core::PathText{Drawn.MeshAssetPath}};
        }
        Harness.StepTicks();
        Harness.Physics.EmitDebugDraw(
            plana::physics::PhysicsDebugDrawWorld(Harness.World),
            Harness.World.GetDebugDraw(),
            Placed.Position,
            {.DrawColliders = true}
        );

        const plana::asset::BuiltinPrimitiveMesh Mesh = plana::asset::BuildBuiltinPrimitiveMesh(Drawn.MeshAssetPath);
        const auto IsCorner = [&](const plana::core::WorldPosition64& Point) {
            return std::ranges::any_of(Mesh.Vertices, [&](const plana::asset::BuiltinPrimitiveVertex& Vertex) {
                const plana::core::WorldPosition64 Corner =
                    Placed.TransformPoint(Vertex.Position + Collider.LocalOffsetM);
                return Corner.DistanceSquaredTo(Point) < 1.0e-6;
            });
        };
        const auto Lines = Harness.World.GetDebugDraw().GetLines();
        CHECK(Lines.size() == Drawn.LineCount);
        CHECK(std::ranges::all_of(Lines, [&](const plana::world::DebugLineCommand& Line) {
            return IsCorner(Line.Start) && IsCorner(Line.End);
        }));
    }
}
