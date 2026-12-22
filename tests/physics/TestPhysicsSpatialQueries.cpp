#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestPhysicsSync.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/StringId.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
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
        REQUIRE(
            Vfs.Initialize(plana::platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()})
        );
        REQUIRE(Assets.Initialize(Vfs, Jobs));
        plana::physics::PhysicsWorld::RegisterComponents(World);
        REQUIRE(Physics.Initialize(Jobs, &Assets));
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

    // Static weakpoint on enemy_hitbox: does not block dynamic default props, but collides with projectile bodies.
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

    // Sensor keeps its own Collider.Layer ("interactable") instead of being overwritten, and can filter DetectLayers.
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

    // Sensor only reported the projectile, ignoring the default prop and the static weakpoint.
    const auto* SensorRun = Harness.World.TryGet<plana::physics::SensorRuntimeComponent>(ProjectileSensor);
    REQUIRE(SensorRun != nullptr);
    REQUIRE(SensorRun->Inside.size() == 1u);
    CHECK(Harness.World.Resolve(SensorRun->Inside[0]) == Bullet);

    // Querying "interactable" with IgnoreSensors = false finds the sensor with its preserved layer.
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

    // OverlapSphere excludes all 3 ignored entities and HitboxOnly, deduplicates MeshWall, and sorts by EntityId.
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

    // MotionMask filtering: StaticAndKinematicMotionMask excludes dynamic TargetB while keeping static/kinematic
    // bodies.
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

    // OverlapCapsule targeting only HitboxPhysicsLayer finds HitboxOnly alone.
    const std::vector<plana::physics::OverlapHit> CapsuleHitboxHits = GamePhysicsView.OverlapCapsule({
        .Center = {0.0, 1.0, -3.0},
        .HalfHeight = 1.0f,
        .Radius = 0.5f,
        .Filter = {.LayerMask = GamePhysicsView.LayerBit(plana::physics::HitboxPhysicsLayer)},
    });
    REQUIRE(CapsuleHitboxHits.size() == 1u);
    CHECK(CapsuleHitboxHits[0].Entity == HitboxOnly);
    CHECK(CapsuleHitboxHits[0].Layer == plana::physics::HitboxPhysicsLayer);

    // SweepSphereAll returns unique entities ordered by travel Fraction from z = 0 to z = -10.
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
    const plana::asset::MeshLease QuadLease =
        Harness.Assets.RegisterMemoryMesh("engine://test/physics_collider_quad", std::move(Quad));
    REQUIRE(QuadLease.IsValid());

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

TEST_CASE("Only a shape change wakes a sleeping body when editing its collider", "[physics]") {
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
}
