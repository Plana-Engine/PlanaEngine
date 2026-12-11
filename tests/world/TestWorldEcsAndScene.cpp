#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <map>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestSystem.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/physics/SurfaceType.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/InputActionMap.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/EngineTuningStore.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

TEST_CASE("Instance-owned World ECS lifecycle, generational safety, and deterministic views", "[world][ecs]") {
    plana::world::World WorldA(0x1111ULL);
    plana::world::World WorldB(0x2222ULL);

    // Instance isolation: entities in WorldA never appear in WorldB.
    std::vector<plana::world::EntityId> Handles;
    Handles.reserve(2000);
    for (plana::u32 Index = 0; Index < 2000; ++Index) {
        const auto Entity = WorldA.Spawn("Entity_" + std::to_string(Index));
        auto& Transform = WorldA.AddOrReplace<plana::world::TransformComponent>(Entity);
        Transform.Position = plana::core::WorldPosition64{static_cast<double>(Index), 1.0, -2.0};
        if ((Index % 2u) == 0u) {
            WorldA.AddOrReplace<plana::world::TagComponent>(Entity).Tag = "Even";
        }
        Handles.push_back(Entity);
    }

    REQUIRE(WorldA.GetAliveEntityCount() == 2000);
    REQUIRE(WorldB.GetAliveEntityCount() == 0);

    // Destroy odd entities and verify generational invalidation + slot recycling.
    for (plana::usize Index = 1; Index < Handles.size(); Index += 2) {
        REQUIRE(WorldA.Despawn(Handles[Index]));
        REQUIRE_FALSE(WorldA.IsAlive(Handles[Index]));
        REQUIRE(WorldA.TryGet<plana::world::TransformComponent>(Handles[Index]) == nullptr);
    }
    REQUIRE(WorldA.GetAliveEntityCount() == 1000);

    const auto Recycled = WorldA.Spawn("RecycledSlot");
    REQUIRE(Recycled.Index == Handles[1].Index);
    REQUIRE(Recycled.Generation > Handles[1].Generation);
    REQUIRE_FALSE(WorldA.IsAlive(Handles[1]));
    REQUIRE(WorldA.IsAlive(Recycled));

    // Survivors keep their components.
    const auto* Kept0 = WorldA.TryGet<plana::world::TagComponent>(Handles[0]);
    REQUIRE(Kept0 != nullptr);
    CHECK(Kept0->Tag == "Even");
    CHECK(WorldA.TryGet<plana::world::TransformComponent>(Handles[0])->Position.X == Catch::Approx(0.0));
}

TEST_CASE("Each on a const World visits the same entities and locks iteration", "[world][ecs]") {
    plana::world::World MutableWorld(0x3333ULL);
    std::vector<plana::world::EntityId> WithBoth;
    for (plana::u32 Index = 0; Index < 6; ++Index) {
        const auto Entity = MutableWorld.Spawn("Entity_" + std::to_string(Index));
        MutableWorld.AddOrReplace<plana::world::TransformComponent>(Entity).Position =
            plana::core::WorldPosition64{static_cast<double>(Index), 0.0, 0.0};
        if ((Index % 3u) != 1u) {
            MutableWorld.AddOrReplace<plana::world::TagComponent>(Entity).Tag = std::to_string(Index);
            WithBoth.push_back(Entity);
        }
    }

    std::vector<plana::world::EntityId> MutableVisits;
    MutableWorld.Each<plana::world::TransformComponent, plana::world::TagComponent>(
        [&](plana::world::EntityId Entity,
            plana::world::TransformComponent& /*Transform*/,
            plana::world::TagComponent& /*Tag*/) {
            MutableVisits.push_back(Entity);
        }
    );

    const plana::world::World& ReadOnlyWorld = MutableWorld;
    std::vector<plana::world::EntityId> ReadOnlyVisits;
    ReadOnlyWorld.Each<plana::world::TransformComponent, plana::world::TagComponent>(
        [&](plana::world::EntityId Entity,
            const plana::world::TransformComponent& Transform,
            const plana::world::TagComponent& Tag) {
            CHECK(ReadOnlyWorld.IsIterating());
            CHECK(std::to_string(static_cast<plana::i32>(Transform.Position.X)) == Tag.Tag);
            ReadOnlyVisits.push_back(Entity);
        }
    );

    CHECK_FALSE(ReadOnlyWorld.IsIterating());
    CHECK(ReadOnlyVisits == WithBoth);
    CHECK(ReadOnlyVisits == MutableVisits);

    // A component type this world never registered has no pool: nothing is visited.
    REQUIRE(ReadOnlyWorld.FindPool<plana::physics::RagdollComponent>() == nullptr);
    plana::u32 VisitsWithoutPool = 0;
    ReadOnlyWorld.Each<plana::world::TransformComponent, plana::physics::RagdollComponent>(
        [&](plana::world::EntityId /*Entity*/,
            const plana::world::TransformComponent& /*Transform*/,
            const plana::physics::RagdollComponent& /*Ragdoll*/) {
            ++VisitsWithoutPool;
        }
    );
    CHECK(VisitsWithoutPool == 0u);
}

TEST_CASE("Declarative .scene.json diff-friendly round-trip and Runtime Live Hot-Reload", "[world][scene][hotreload]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::filesystem::path TemporaryContent = plana::test::MakeUniqueTemporaryPath("plana_hotreload_test");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::create_directories(TemporaryContent / "scenes", Ec);
    std::filesystem::create_directories(TemporaryContent / "config", Ec);

    // Build a world with parent-child hierarchy at large 250 km world coordinates.
    plana::world::World SourceWorld(0xBEEFULL);
    SourceWorld.SetSceneName("lwc_hierarchy_test");

    const auto Parent = SourceWorld.Spawn("ConvoyLead");
    auto& ParentTransform = SourceWorld.AddOrReplace<plana::world::TransformComponent>(Parent);
    ParentTransform.Position = plana::core::WorldPosition64{250000.0, 120.0, -180000.0};
    SourceWorld.AddOrReplace<plana::world::MeshComponent>(Parent).MeshAssetPath = "engine://primitives/box";
    SourceWorld.AddOrReplace<plana::world::MaterialOverrideComponent>(Parent).TintColor =
        plana::core::Vec4{0.9f, 0.2f, 0.2f, 1.0f};

    const auto Child = SourceWorld.Spawn("RoofBeacon");
    auto& ChildTransform = SourceWorld.AddOrReplace<plana::world::TransformComponent>(Child);
    SourceWorld.AddOrReplace<plana::world::ChildOfComponent>(Child).Parent = SourceWorld.MakeRef(Parent);
    ChildTransform.Position = plana::core::WorldPosition64{0.0, 2.5, 0.0};  // Relative to the parent.
    SourceWorld.SyncTransforms();
    const auto* ChildGlobal = SourceWorld.TryGet<plana::world::GlobalTransformComponent>(Child);
    REQUIRE(ChildGlobal != nullptr);
    REQUIRE(ChildGlobal->Position.X == Catch::Approx(250000.0));
    REQUIRE(ChildGlobal->Position.Y == Catch::Approx(122.5));
    REQUIRE(ChildGlobal->Position.Z == Catch::Approx(-180000.0));

    // Save -> Load -> Save produces byte-identical diff-friendly JSON.
    const plana::core::Json FirstSave = plana::world::SceneSerializer::ToJson(SourceWorld);
    plana::world::World ReloadedWorld(0xBEEFULL);
    REQUIRE(plana::world::SceneSerializer::FromJson(ReloadedWorld, FirstSave));
    const plana::core::Json SecondSave = plana::world::SceneSerializer::ToJson(ReloadedWorld);
    REQUIRE(plana::core::ToCanonicalJsonText(FirstSave) == plana::core::ToCanonicalJsonText(SecondSave));

    // Boot Runtime with initial .scene.json and .tuning.json and verify zero-restart Hot-Reload.
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = TemporaryContent.generic_string();
    Config.EnableHotReload = true;
    REQUIRE(EngineRuntime.Initialize(Config));

    REQUIRE(EngineRuntime.GetVfs().WriteTextAtomic(
        "engine://scenes/live.scene.json",
        plana::core::ToCanonicalJsonText(plana::world::SceneSerializer::ToJson(SourceWorld))
    ));
    REQUIRE(EngineRuntime.SaveTuning("engine://config/live_tuning.json"));

    REQUIRE(EngineRuntime.LoadScene("engine://scenes/live.scene.json"));
    REQUIRE(EngineRuntime.LoadTuning("engine://config/live_tuning.json"));
    // The two scene entities and the Player of slot 0, which joined when the scene loaded.
    REQUIRE(EngineRuntime.GetWorld().GetAliveEntityCount() == 3);

    // Edit scene JSON on disk (update ConvoyLead tint color + add a third entity) and tuning JSON.
    plana::core::Json EditedScene = FirstSave;
    for (plana::core::Json& EntityJson : EditedScene["entities"].Elements()) {
        if (EntityJson["name"] == "ConvoyLead") {
            EntityJson["components"]["MaterialOverride"]["tint_color"] = {0.1, 0.9, 0.3, 1.0};
        }
    }
    EditedScene["entities"].PushBack({
        {"uuid", "018f3a10-0000-4000-8000-000000009999"},
        {"name", "HotAddedSphere"},
        {"components",
         {
             {"Tag", {{"tag", "Dynamic"}}},
             {"MaterialOverride",
              {{"material_asset_path", "engine://materials/checker"},
               {"tint_color", {0.2, 0.6, 1.0, 1.0}},
               {"uv_scale", {1.0, 1.0}}}},
             {"Mesh", {{"mesh_asset_path", "engine://primitives/sphere"}}},
             {"Transform",
              {{"position", {250004.0, 121.0, -180000.0}},
               {"rotation", {1.0, 0.0, 0.0, 0.0}},
               {"scale", {1.0, 1.0, 1.0}}}},
         }},
    });
    REQUIRE(EngineRuntime.GetVfs()
                .WriteTextAtomic("engine://scenes/live.scene.json", plana::core::ToCanonicalJsonText(EditedScene)));
    REQUIRE(EngineRuntime.GetVfs().WriteTextAtomic(
        "engine://config/live_tuning.json",
        R"({"schema_version":1,"engine":{"camera_move_speed":18.0,"camera_sprint_multiplier":3.5}})"
    ));

    // Step 1 frame -> hot-reload automatically applies at SystemStage::Input without restart!
    REQUIRE(EngineRuntime.StepFrame());
    REQUIRE(EngineRuntime.GetStats().HotReloadEventsApplied == 2);
    REQUIRE(EngineRuntime.GetWorld().GetAliveEntityCount() == 4);
    REQUIRE(EngineRuntime.GetWorld().FindEntityByName("HotAddedSphere").IsValid());
    CHECK(
        EngineRuntime.GetWorld()
            .TryGet<plana::world::TagComponent>(EngineRuntime.GetWorld().FindEntityByName("HotAddedSphere"))
            ->Tag == "Dynamic"
    );
    REQUIRE(EngineRuntime.GetEngineTuning().GetParams().CameraSprintMultiplier == Catch::Approx(3.5));

    // Extract RenderScene at 250 km world coordinates -> camera-relative positions remain small!
    const auto CameraEntity = EngineRuntime.GetWorld().Spawn("FarCamera");
    auto& CameraTransform = EngineRuntime.GetWorld().AddOrReplace<plana::world::TransformComponent>(CameraEntity);
    CameraTransform.Position = plana::core::WorldPosition64{250000.0, 123.0, -179992.0};
    CameraTransform.SetLookAt(plana::core::WorldPosition64{250000.0, 120.0, -180000.0});
    EngineRuntime.GetWorld().AddOrReplace<plana::world::CameraComponent>(CameraEntity);

    const plana::render::RenderScene Extracted = EngineRuntime.BuildWorldRenderScene();
    REQUIRE(Extracted.Objects.size() == 2);
    // Built-in primitives: the procedural atlas draws them, the checker key picks the default checker material,
    // and an empty material is the default solid one.
    for (const plana::render::RenderObject& Object : Extracted.Objects) {
        REQUIRE(Object.CookedMeshPath.empty());
        REQUIRE(Object.MaterialOverridePath.empty());
        const bool IsSphere = (Object.MeshKind == plana::render::RenderMeshKind::Sphere);
        REQUIRE((IsSphere || Object.MeshKind == plana::render::RenderMeshKind::Box));
        REQUIRE(Object.UseBindlessChecker == IsSphere);
    }
    const plana::core::Mat4 RelativeModel =
        Extracted.Objects[0].BuildCameraRelativeModelMatrix(Extracted.Camera.WorldOrigin);
    REQUIRE(std::abs(RelativeModel[3][0]) < 10.0f);
    REQUIRE(std::abs(RelativeModel[3][1]) < 10.0f);
    REQUIRE(std::abs(RelativeModel[3][2]) < 20.0f);

    EngineRuntime.Shutdown();
    std::filesystem::remove_all(TemporaryContent, Ec);
}

TEST_CASE("Engine axis convention: every entity faces -Z, right is +X, up is +Y", "[world][convention]") {
    using plana::core::Vec3;
    const auto Near = [](const Vec3& A, const Vec3& B) {
        return glm::length(A - B) < 1e-4f;
    };

    // Identity rotation: forward -Z, right +X, up +Y (right-handed, Y-up, meters). Cameras follow the same rule.
    plana::world::TransformComponent Transform{};
    CHECK(Near(Transform.GetForward(), Vec3{0.0f, 0.0f, -1.0f}));
    CHECK(Near(Transform.GetRight(), Vec3{1.0f, 0.0f, 0.0f}));
    CHECK(Near(Transform.GetUp(), Vec3{0.0f, 1.0f, 0.0f}));
    CHECK(Near(Transform.GetForward(), plana::core::Axis::Forward));
    CHECK(Near(Transform.GetRight(), plana::core::Axis::Right));
    CHECK(Near(glm::cross(Transform.GetForward(), Transform.GetUp()), Transform.GetRight()));

    // A +90 deg yaw about +Y (the character controller's heading convention) turns left: forward to -X.
    Transform.Rotation = glm::angleAxis(glm::half_pi<float>(), Vec3{0.0f, 1.0f, 0.0f});
    CHECK(Near(Transform.GetForward(), Vec3{-1.0f, 0.0f, 0.0f}));
    CHECK(Near(Transform.GetRight(), Vec3{0.0f, 0.0f, -1.0f}));
    CHECK(Near(Transform.GetForward(), plana::core::YawForward(glm::half_pi<float>())));

    // SetLookAt points local -Z at the target and keeps the basis right-handed with +Y up.
    Transform.Position = plana::core::WorldPosition64{1.0, 2.0, 3.0};
    Transform.SetLookAt(plana::core::WorldPosition64{1.0, 2.0, -7.0});
    CHECK(Near(Transform.GetForward(), Vec3{0.0f, 0.0f, -1.0f}));
    CHECK(Near(Transform.GetRight(), Vec3{1.0f, 0.0f, 0.0f}));
    CHECK(Near(Transform.GetUp(), Vec3{0.0f, 1.0f, 0.0f}));
    CHECK(std::abs(Transform.Rotation.w) == Catch::Approx(1.0f).margin(1e-5f));
    Transform.SetLookAt(plana::core::WorldPosition64{1.0, 2.0, 13.0});
    CHECK(Near(Transform.GetForward(), Vec3{0.0f, 0.0f, 1.0f}));
    CHECK(Near(Transform.GetRight(), Vec3{-1.0f, 0.0f, 0.0f}));
    Transform.SetLookAt(plana::core::WorldPosition64{4.0, 6.0, 3.0});
    CHECK(Near(Transform.GetForward(), glm::normalize(Vec3{3.0f, 4.0f, 0.0f})));
    CHECK(Near(glm::cross(Transform.GetForward(), Transform.GetUp()), Transform.GetRight()));
    CHECK(Transform.GetUp().y > 0.0f);

    // Only the current scene format loads; older files (and files without a version) point at the migration script.
    plana::world::World SceneWorld;
    for (const char* OldHeader :
         {R"("schema_version": 1, )", R"("schema_version": 2, )", R"("schema_version": 4, )", ""}) {
        const plana::core::Json OldScene = plana::test::ParseJsonText(
            std::string("{") + OldHeader +
            R"("entities": [{"uuid": "00000000-0000-4000-8000-00000000c002", "name": "Crate", "components": {}}]})"
        );
        const plana::core::Result<void> Refused = plana::world::SceneSerializer::FromJson(SceneWorld, OldScene);
        REQUIRE_FALSE(Refused);
        CHECK(Refused.error().Message.find("migrate_scenes.py") != std::string::npos);
    }

    // Cameras face -Z: a camera rotated half a turn about +Y looks down world +Z.
    const plana::core::Json CurrentCamera = plana::test::ParseJsonText(R"({"schema_version": 5, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000c003", "name": "NewCamera",
         "components": {"Camera": {}, "Transform": {"rotation": [0.0, 0.0, 1.0, 0.0]}}}]})");
    REQUIRE(plana::world::SceneSerializer::FromJson(SceneWorld, CurrentCamera));
    const auto* CameraTransform =
        SceneWorld.TryGet<plana::world::TransformComponent>(SceneWorld.FindEntityByName("NewCamera"));
    REQUIRE(CameraTransform != nullptr);
    CHECK(Near(CameraTransform->GetForward(), Vec3{0.0f, 0.0f, 1.0f}));
    CHECK(
        plana::world::SceneSerializer::ToJson(SceneWorld).Find("schema_version")->AsI32() ==
        plana::world::SceneSerializer::CurrentSchemaVersion
    );
}

TEST_CASE("Child Transform is relative to the parent in position, rotation and scale", "[world][ecs]") {
    using namespace plana;

    world::World TestWorld;
    const world::EntityId Parent = TestWorld.Spawn("Parent");
    world::TransformComponent ParentTransform{};
    ParentTransform.Position = plana::core::WorldPosition64{10.0, 0.0, 0.0};
    ParentTransform.Rotation = glm::angleAxis(glm::half_pi<f32>(), plana::core::Vec3{0.0f, 1.0f, 0.0f});
    ParentTransform.Scale = plana::core::Vec3{2.0f, 2.0f, 2.0f};
    TestWorld.AddOrReplace<world::TransformComponent>(Parent, ParentTransform);

    // GlobalTransform comes with Transform and holds the values it was added with until the next sync.
    const auto* ParentGlobal = TestWorld.TryGet<world::GlobalTransformComponent>(Parent);
    REQUIRE(ParentGlobal != nullptr);
    CHECK(ParentGlobal->Position.X == Catch::Approx(10.0));

    const world::EntityId Child = TestWorld.Spawn("Child");
    auto& ChildTransform = TestWorld.AddOrReplace<world::TransformComponent>(Child);
    TestWorld.AddOrReplace<world::ChildOfComponent>(Child).Parent = TestWorld.MakeRef(Parent);
    ChildTransform.Position = plana::core::WorldPosition64{0.0, 0.0, 1.0};
    ChildTransform.Scale = plana::core::Vec3{0.5f, 1.0f, 3.0f};
    TestWorld.SyncTransforms();

    // Offset +Z scaled by 2 and turned 90 degrees about +Y lands on +X; the parent's forward (-Z) turned left faces -X.
    const auto* ChildGlobal = TestWorld.TryGet<world::GlobalTransformComponent>(Child);
    REQUIRE(ChildGlobal != nullptr);
    CHECK(ChildGlobal->Position.X == Catch::Approx(12.0).margin(1e-5));
    CHECK(ChildGlobal->Position.Z == Catch::Approx(0.0).margin(1e-5));
    CHECK(ChildGlobal->Scale.x == Catch::Approx(1.0f));
    CHECK(ChildGlobal->Scale.z == Catch::Approx(6.0f));
    CHECK(glm::dot(ChildGlobal->GetForward(), plana::core::Vec3{-1.0f, 0.0f, 0.0f}) == Catch::Approx(1.0f));

    // Scenes save only Transform; GlobalTransform is runtime state.
    const plana::core::Json Saved = world::SceneSerializer::ToJson(TestWorld);
    for (const plana::core::Json& Entry : (Saved["entities"]).Elements()) {
        CHECK_FALSE(Entry["components"].Contains("GlobalTransform"));
    }

    // Removing Transform removes GlobalTransform with it.
    REQUIRE(TestWorld.Remove<world::TransformComponent>(Child));
    CHECK_FALSE(TestWorld.Has<world::GlobalTransformComponent>(Child));
}

TEST_CASE("A root-only component refuses a parent at scene load", "[world][ecs]") {
    using namespace plana;

    world::World TestWorld;
    physics::PhysicsWorld::RegisterComponents(TestWorld);
    const plana::core::Json Scene = plana::test::ParseJsonText(R"({"schema_version": 5, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000e001", "name": "Cart", "components": {"Transform": {}}},
        {"uuid": "00000000-0000-4000-8000-00000000e002", "name": "Crate", "components": {
            "Transform": {},
            "ChildOf": {"parent": "00000000-0000-4000-8000-00000000e001"},
            "RigidBody": {}}}]})");
    const plana::core::Result<void> Refused = world::SceneSerializer::FromJson(TestWorld, Scene);
    REQUIRE_FALSE(Refused);
    CHECK(Refused.error().Message.find("RigidBody") != std::string::npos);

    // A v3 scene with a parent must go through the migrator (its child positions were world values).
    const plana::core::Json OldScene = plana::test::ParseJsonText(R"({"schema_version": 3, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000e001", "name": "Cart", "components": {"Transform": {}}},
        {"uuid": "00000000-0000-4000-8000-00000000e002", "name": "Flag", "components": {
            "Transform": {"parent_uuid": "00000000-0000-4000-8000-00000000e001", "local_offset": [0, 1, 0]}}}]})");
    const plana::core::Result<void> RefusedOld = world::SceneSerializer::FromJson(TestWorld, OldScene);
    REQUIRE_FALSE(RefusedOld);
    CHECK(RefusedOld.error().Message.find("migrate_scenes.py") != std::string::npos);
}

TEST_CASE("World ApplyCommands handles cascading destroys and deep hierarchy SyncTransforms", "[world][ecs]") {
    plana::world::World TestWorld;
    const auto Root = TestWorld.Spawn("Root");
    const auto Child1 = TestWorld.Spawn("Child1");
    const auto Child2 = TestWorld.Spawn("Child2");
    const auto Child3 = TestWorld.Spawn("Child3");

    auto& T0 = TestWorld.AddOrReplace<plana::world::TransformComponent>(Root);
    T0.Position = plana::core::WorldPosition64{10.0, 0.0, 0.0};

    auto& T1 = TestWorld.AddOrReplace<plana::world::TransformComponent>(Child1);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(Child1).Parent = TestWorld.MakeRef(Root);
    T1.Position = plana::core::WorldPosition64{1.0, 0.0, 0.0};

    auto& T2 = TestWorld.AddOrReplace<plana::world::TransformComponent>(Child2);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(Child2).Parent = TestWorld.MakeRef(Child1);
    T2.Position = plana::core::WorldPosition64{2.0, 0.0, 0.0};

    auto& T3 = TestWorld.AddOrReplace<plana::world::TransformComponent>(Child3);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(Child3).Parent = TestWorld.MakeRef(Child2);
    T3.Position = plana::core::WorldPosition64{4.0, 0.0, 0.0};

    // Single SyncTransforms call must resolve depth-3 chain cleanly
    TestWorld.SyncTransforms();
    REQUIRE(TestWorld.TryGet<plana::world::GlobalTransformComponent>(Child3)->Position.X == Catch::Approx(17.0));
    // Transform keeps the parent-relative value; only GlobalTransform is the world pose.
    REQUIRE(TestWorld.TryGet<plana::world::TransformComponent>(Child3)->Position.X == Catch::Approx(4.0));

    // Despawning the root despawns the whole chain.
    TestWorld.GetCommands().Despawn(Root);
    TestWorld.ApplyCommands();
    REQUIRE(TestWorld.GetAliveEntityCount() == 0);
}

TEST_CASE("Destroying an entity also destroys its children and their descendants", "[world][ecs]") {
    plana::world::World TestWorld;
    const auto Root = TestWorld.Spawn("Root");
    const auto Child = TestWorld.Spawn("Child");
    const auto Grandchild = TestWorld.Spawn("Grandchild");
    const auto Sibling = TestWorld.Spawn("Sibling");
    const auto OtherRoot = TestWorld.Spawn("OtherRoot");
    const auto OtherChild = TestWorld.Spawn("OtherChild");

    (void)TestWorld.AddOrReplace<plana::world::TransformComponent>(Root);
    (void)TestWorld.AddOrReplace<plana::world::TransformComponent>(Child);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(Child).Parent = TestWorld.MakeRef(Root);
    (void)TestWorld.AddOrReplace<plana::world::TransformComponent>(Grandchild);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(Grandchild).Parent = TestWorld.MakeRef(Child);
    (void)TestWorld.AddOrReplace<plana::world::TransformComponent>(Sibling);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(Sibling).Parent = TestWorld.MakeRef(Root);
    (void)TestWorld.AddOrReplace<plana::world::TransformComponent>(OtherRoot);
    (void)TestWorld.AddOrReplace<plana::world::TransformComponent>(OtherChild);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(OtherChild).Parent = TestWorld.MakeRef(OtherRoot);

    const std::vector<plana::world::EntityId> Subtree = TestWorld.CollectWithDescendants(Root);
    REQUIRE(Subtree == std::vector<plana::world::EntityId>{Root, Child, Sibling, Grandchild});

    SECTION("Despawn") {
        REQUIRE(TestWorld.Despawn(Child));
        REQUIRE_FALSE(TestWorld.IsAlive(Child));
        REQUIRE_FALSE(TestWorld.IsAlive(Grandchild));
        REQUIRE(TestWorld.IsAlive(Root));
        REQUIRE(TestWorld.IsAlive(Sibling));

        REQUIRE(TestWorld.Despawn(Root));
        REQUIRE_FALSE(TestWorld.IsAlive(Sibling));
        REQUIRE_FALSE(TestWorld.Despawn(Root));

        // Unrelated hierarchies stay.
        CHECK(TestWorld.IsAlive(OtherRoot));
        CHECK(TestWorld.IsAlive(OtherChild));
        CHECK(TestWorld.GetAliveEntityCount() == 2u);
    }
    SECTION("Commands.Despawn") {
        TestWorld.GetCommands().Despawn(Root);
        TestWorld.GetCommands().Despawn(Grandchild);  // already in Root's subtree: destroyed once
        TestWorld.ApplyCommands();
        for (const plana::world::EntityId Entity : Subtree) {
            REQUIRE_FALSE(TestWorld.IsAlive(Entity));
        }

        // Unrelated hierarchies stay.
        CHECK(TestWorld.IsAlive(OtherRoot));
        CHECK(TestWorld.IsAlive(OtherChild));
        CHECK(TestWorld.GetAliveEntityCount() == 2u);
    }
}

namespace {

struct CustomQuestMarkerComponent {
    plana::i32 QuestStage = 1;
    plana::f32 TriggerRadius = 5.0f;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Description =
            plana::core::TypeBuilder<CustomQuestMarkerComponent>("QuestMarker")
                .Field("QuestStage", &CustomQuestMarkerComponent::QuestStage)
                .Field("TriggerRadius", &CustomQuestMarkerComponent::TriggerRadius)
                .Build();
        return Description;
    }
};

}  // namespace

TEST_CASE("World generational Clear, transactional component patches, and custom SceneSerializer", "[world][scene]") {
    plana::world::World WorldA(0x999ULL);
    WorldA.RegisterComponent<CustomQuestMarkerComponent>();

    const plana::world::EntityId FirstHandle = WorldA.Spawn("Hero");
    REQUIRE(WorldA.IsAlive(FirstHandle));
    REQUIRE(FirstHandle.Index == 0u);
    REQUIRE(FirstHandle.Generation == 1u);

    // 1. World::Clear() must bump slot generations so stale EntityId handles never alias new ones!
    WorldA.Clear();
    REQUIRE_FALSE(WorldA.IsAlive(FirstHandle));

    const plana::world::EntityId Reallocated = WorldA.Spawn("HeroAfterClear");
    REQUIRE(Reallocated.Index == 0u);
    REQUIRE(Reallocated.Generation == 2u);
    REQUIRE_FALSE(WorldA.IsAlive(FirstHandle));
    REQUIRE(WorldA.IsAlive(Reallocated));

    // 2. Vertical SetLookAt (+Y / -Y parallel to WorldUp) must produce finite unit quaternions.
    auto& Transform = WorldA.AddOrReplace<plana::world::TransformComponent>(Reallocated);
    Transform.Position = plana::core::WorldPosition64{0.0, 0.0, 0.0};
    Transform.SetLookAt(plana::core::WorldPosition64{0.0, 10.0, 0.0});
    REQUIRE(std::isfinite(Transform.Rotation.w));
    REQUIRE(Transform.GetForward().y == Catch::Approx(1.0f).margin(1e-4f));
    Transform.SetLookAt(plana::core::WorldPosition64{0.0, -10.0, 0.0});
    REQUIRE(std::isfinite(Transform.Rotation.w));
    REQUIRE(Transform.GetForward().y == Catch::Approx(-1.0f).margin(1e-4f));

    // 3. ApplyEntityComponentsJson & RemoveEntityComponentsByName must roll back atomically!
    auto& Marker = WorldA.AddOrReplace<CustomQuestMarkerComponent>(Reallocated);
    Marker.QuestStage = 3;
    Marker.TriggerRadius = 12.5f;

    const plana::core::Json InvalidMultiComponentPatch = {
        {"QuestMarker", {{"quest_stage", 99}}},
        {"NonExistentComponent", {{"foo", 1}}},
    };
    const plana::core::Result<void> Patched = WorldA.ApplyEntityComponentsJson(Reallocated, InvalidMultiComponentPatch);
    REQUIRE_FALSE(Patched);
    CHECK(Patched.error().Code == plana::core::ErrorCode::NotFound);
    REQUIRE(WorldA.TryGet<CustomQuestMarkerComponent>(Reallocated)->QuestStage == 3);

    const plana::core::Result<void> Removed =
        WorldA.RemoveEntityComponentsByName(Reallocated, {"QuestMarker", "UnknownComponent"});
    REQUIRE_FALSE(Removed);
    CHECK(Removed.error().Code == plana::core::ErrorCode::NotFound);
    REQUIRE(WorldA.Has<CustomQuestMarkerComponent>(Reallocated));

    // 4. SceneSerializer supports custom registered components, rejects duplicate UUIDs, and
    //    reverts deleted fields during HotReloadFromJson!
    const plana::core::Json SavedScene = plana::world::SceneSerializer::ToJson(WorldA);
    plana::world::World WorldB(0x999ULL);
    WorldB.RegisterComponent<CustomQuestMarkerComponent>();
    REQUIRE(plana::world::SceneSerializer::FromJson(WorldB, SavedScene));
    const auto LoadedHero = WorldB.FindEntityByName("HeroAfterClear");
    REQUIRE(LoadedHero.IsValid());
    REQUIRE(WorldB.TryGet<CustomQuestMarkerComponent>(LoadedHero)->TriggerRadius == Catch::Approx(12.5f));

    // Hot-reload deleting 'trigger_radius' from disk JSON must revert it to default (5.0f) while
    // preserving untouched live Position edits!
    WorldB.TryGet<plana::world::TransformComponent>(LoadedHero)->Position =
        plana::core::WorldPosition64{42.0, 7.0, -3.0};
    plana::core::Json EditedScene = SavedScene;
    REQUIRE(EditedScene["entities"][0]["components"]["QuestMarker"].Erase("trigger_radius"));
    EditedScene["entities"][0]["components"]["QuestMarker"]["quest_stage"] = 7;
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(WorldB, EditedScene, &SavedScene));
    REQUIRE(WorldB.TryGet<CustomQuestMarkerComponent>(LoadedHero)->QuestStage == 7);
    REQUIRE(WorldB.TryGet<CustomQuestMarkerComponent>(LoadedHero)->TriggerRadius == Catch::Approx(5.0f));
    REQUIRE(WorldB.TryGet<plana::world::TransformComponent>(LoadedHero)->Position.X == Catch::Approx(42.0));

    // Duplicate explicit UUIDs in a scene file must be rejected cleanly without wiping WorldB.
    plana::core::Json DuplicateUuidScene = SavedScene;
    DuplicateUuidScene["entities"].PushBack(SavedScene["entities"][0]);
    REQUIRE_FALSE(plana::world::SceneSerializer::FromJson(WorldB, DuplicateUuidScene));
    REQUIRE(WorldB.GetAliveEntityCount() == 1);
}

namespace {

struct NonCopyableInvalidComponent {
    std::unique_ptr<plana::i32> Handle;
    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType();
};

struct UnreflectedInvalidComponent {
    plana::i32 Value = 0;
};

static_assert(plana::world::ReflectableComponent<CustomQuestMarkerComponent>);
static_assert(plana::world::ReflectableComponent<plana::world::TransformComponent>);
static_assert(!plana::world::ReflectableComponent<NonCopyableInvalidComponent>);
static_assert(!plana::world::ReflectableComponent<UnreflectedInvalidComponent>);
static_assert(!plana::world::ReflectableComponent<CustomQuestMarkerComponent*>);
static_assert(!plana::world::ReflectableComponent<const CustomQuestMarkerComponent>);
// The Tag component is authoring only: a game system's GameWorld refuses it in Reads<> and Writes<>.
static_assert(plana::world::AuthoringOnlyComponent<plana::world::TagComponent>);
static_assert(!plana::world::AuthoringOnlyComponent<plana::world::NameComponent>);

}  // namespace

TEST_CASE(
    "ECS contract guardrails: CloneRegisteredComponentsTo PoolsByType, FieldFlags, "
    "auto-ApplyCommands, and EntityRef camera targets",
    "[world][ecs][agent][guardrails]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // 1. CloneRegisteredComponentsTo must populate PoolsByType so typed C++ TryGet/AddOrReplace
    //    never split from JSON FindPoolByName pools.
    {
        plana::world::World SourceWorld(0x1234ULL);
        SourceWorld.RegisterComponent<CustomQuestMarkerComponent>();

        plana::world::World ClonedWorld(0x5678ULL);
        SourceWorld.CloneRegisteredComponentsTo(ClonedWorld);

        const auto Entity = ClonedWorld.Spawn("ClonedQuestEntity");
        REQUIRE(ClonedWorld.ApplyEntityComponentsJson(
            Entity,
            {{"QuestMarker", {{"quest_stage", 5}, {"trigger_radius", 9.25f}}}}
        ));

        const auto* TypedPtr = ClonedWorld.TryGet<CustomQuestMarkerComponent>(Entity);
        REQUIRE(TypedPtr != nullptr);
        CHECK(TypedPtr->QuestStage == 5);
        CHECK(TypedPtr->TriggerRadius == Catch::Approx(9.25f));

        const plana::usize PoolCountBefore = ClonedWorld.GetRegisteredComponents().size();
        const auto Entity2 = ClonedWorld.Spawn("SecondQuestEntity");
        ClonedWorld.AddOrReplace<CustomQuestMarkerComponent>(Entity2).QuestStage = 11;
        CHECK(ClonedWorld.GetRegisteredComponents().size() == PoolCountBefore);
        CHECK(ClonedWorld.FindPool<CustomQuestMarkerComponent>()->Size() == 2u);

        // Verify nested Each tracks IterationLockDepth cleanly.
        REQUIRE_FALSE(ClonedWorld.IsIterating());
        plana::u32 VisitedPairs = 0;
        ClonedWorld.Each<CustomQuestMarkerComponent>([&](plana::world::EntityId OuterEntity,
                                                         CustomQuestMarkerComponent& OuterComponent) {
            CHECK(ClonedWorld.IsIterating());
            OuterComponent.QuestStage += 1;
            ClonedWorld.Each<CustomQuestMarkerComponent>([&](plana::world::EntityId InnerEntity,
                                                             const CustomQuestMarkerComponent&) {
                CHECK(ClonedWorld.IsIterating());
                if (OuterEntity != InnerEntity) {
                    ++VisitedPairs;
                }
            });
            CHECK(ClonedWorld.IsIterating());
        });
        REQUIRE_FALSE(ClonedWorld.IsIterating());
        CHECK(VisitedPairs == 2u);
    }

    // 2. Live world_query exposes Inspectable telemetry & readOnly schema metadata, while
    //    entity_patch and SceneSerializer reject read-only/transient field writes atomically.
    {
        plana::runtime::Runtime Engine;
        plana::runtime::RuntimeConfig Config{};
        Config.Mode = plana::runtime::RuntimeMode::Headless;
        Config.Graphics = plana::runtime::GraphicsMode::Disabled;
        REQUIRE(Engine.Initialize(Config));

        plana::agent::AgentDispatcher Dispatcher(Engine);

        const plana::core::Json SpawnResponse = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "entity_spawn"},
            {"params",
             {
                 {"name", "GuardrailTestActor"},
                 {"components",
                  {
                      {"Transform", {{"position", {0.0, 1.0, 0.0}}}},
                      {"CharacterController", {{"enabled", true}}},
                      {"CharacterMoveInput", {{"crouch", true}}},
                  }},
             }},
        });
        REQUIRE(SpawnResponse.Contains("result"));
        // Physics adds the runtime components (what it computes) on the next tick.
        REQUIRE(Engine.StepFrame());

        const plana::core::Json QueryResponse = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 2},
            {"method", "world_query"},
            {"params", {{"name", "GuardrailTestActor"}, {"include_schemas", true}}},
        });
        REQUIRE(QueryResponse.Contains("result"));
        REQUIRE(QueryResponse["result"]["entities"].Size() == 1u);

        const plana::core::Json& ActorComponents = QueryResponse["result"]["entities"][0]["components"];
        CHECK(ActorComponents["CharacterControllerRuntime"].Contains("state"));
        CHECK(ActorComponents["CharacterControllerRuntime"].Contains("is_grounded"));
        CHECK(ActorComponents["CharacterMoveInput"].Contains("crouch"));

        const plana::core::Json& Schemas = QueryResponse["result"]["component_schemas"];
        CHECK(Schemas["CharacterControllerRuntime"]["properties"]["is_grounded"]["readOnly"] == true);
        CHECK(Schemas["CharacterMoveInput"]["properties"]["crouch"]["readOnly"] == false);
        CHECK(Schemas["CharacterController"]["properties"]["enabled"]["readOnly"] == false);

        // Attempting to patch read-only telemetry via entity_patch must fail transactionally!
        const plana::core::Json BadTelemetryPatch = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 3},
            {"method", "entity_patch"},
            {"params",
             {
                 {"name", "GuardrailTestActor"},
                 {"components",
                  {
                      {"CharacterController", {{"tuning_profile", "third_person"}}},
                      {"CharacterControllerRuntime", {{"is_grounded", false}}},
                  }},
             }},
        });
        REQUIRE(BadTelemetryPatch.Contains("error"));
        const auto ActorEntity = Engine.GetWorld().FindEntityByName("GuardrailTestActor");
        REQUIRE(ActorEntity.IsValid());
        CHECK(
            Engine.GetWorld().TryGet<plana::physics::CharacterControllerComponent>(ActorEntity)->TuningProfile ==
            plana::world::DefaultTuningProfile
        );

        // Saved .scene.json must omit transient command/telemetry fields, and FromJson must
        // reject transient fields injected into scene files.
        const plana::core::Json SceneJson = plana::world::SceneSerializer::ToJson(Engine.GetWorld());
        const plana::core::Json& SavedCharacterJson = SceneJson["entities"][0]["components"]["CharacterController"];
        CHECK_FALSE(SavedCharacterJson.Contains("is_grounded"));
        CHECK_FALSE(SavedCharacterJson.Contains("sprint_held"));

        plana::core::Json TamperedScene = SceneJson;
        TamperedScene["entities"][0]["components"]["CharacterController"]["is_grounded"] = true;
        REQUIRE_FALSE(plana::world::SceneSerializer::FromJson(Engine.GetWorld(), TamperedScene));

        // 3. Commands.Despawn inside a PrePhysics system must auto-flush before Physics!
        const auto EphemeralEntity = Engine.GetWorld().Spawn("QueuedInTestSystem");
        REQUIRE(Engine.GetWorld().IsAlive(EphemeralEntity));
        bool WasFlushedByPhysicsStage = false;
        const plana::test::ScopedTestSystem PrePhysicsHook(
            Engine,
            {
                .Name = "test.queue_despawn",
                .Stage = plana::world::SystemStage::PrePhysics,
                .Run = [&](plana::world::SystemContext&) {
                    if (Engine.GetWorld().IsAlive(EphemeralEntity)) {
                        Engine.GetWorld().GetCommands().Despawn(EphemeralEntity);
                    }
                },
            }
        );
        const plana::test::ScopedTestSystem PhysicsHook(
            Engine,
            {
                .Name = "test.check_flushed",
                .Stage = plana::world::SystemStage::Physics,
                .Run = [&](plana::world::SystemContext&) {
                    WasFlushedByPhysicsStage = !Engine.GetWorld().IsAlive(EphemeralEntity);
                },
            }
        );
        REQUIRE(Engine.StepFrame());
        CHECK(WasFlushedByPhysicsStage);
        CHECK_FALSE(Engine.GetWorld().IsAlive(EphemeralEntity));

        // 4. ThirdPersonCamera follows its EntityRef target even when another entity has the same name.
        const auto TargetA = Engine.GetWorld().Spawn("TwinTarget");
        const auto TargetB = Engine.GetWorld().Spawn("TwinTarget");
        Engine.GetWorld().AddOrReplace<plana::world::TransformComponent>(TargetA).Position =
            plana::core::WorldPosition64{-50.0, 0.0, 0.0};
        Engine.GetWorld().AddOrReplace<plana::world::TransformComponent>(TargetB).Position =
            plana::core::WorldPosition64{50.0, 0.0, 0.0};

        const auto CameraEntity = Engine.GetWorld().Spawn("RigCamera");
        Engine.GetWorld().AddOrReplace<plana::world::TransformComponent>(CameraEntity);
        Engine.GetWorld().AddOrReplace<plana::world::CameraComponent>(CameraEntity);
        auto& Rig = Engine.GetWorld().AddOrReplace<plana::gameplay::ThirdPersonCameraComponent>(CameraEntity);
        Rig.Target = Engine.GetWorld().MakeRef(TargetB);

        REQUIRE(Engine.StepFrame());
        CHECK(Engine.GetWorld().Resolve(std::as_const(Rig).Target) == TargetB);
        CHECK(Engine.GetWorld().TryGet<plana::world::TransformComponent>(CameraEntity)->Position.X > 40.0);

        Engine.Shutdown();
    }
}

TEST_CASE("Meta-contract audit across all registered engine ECS components", "[world][ecs][reflection][guardrails]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));

    const plana::world::World& RuntimeWorld = Engine.GetWorld();
    const auto Registered = RuntimeWorld.GetRegisteredComponents();
    REQUIRE(Registered.size() >= 18u);

    plana::world::World StagingWorld(0xA0D17ULL);
    RuntimeWorld.CloneRegisteredComponentsTo(StagingWorld);
    REQUIRE(StagingWorld.GetRegisteredComponents().size() == Registered.size());

    const auto ProbeEntity = StagingWorld.Spawn("MetaAuditEntity");
    std::unordered_set<std::string> ComponentNames;

    for (const plana::core::TypeDescriptor* Description : Registered) {
        REQUIRE(Description != nullptr);
        INFO("Auditing ECS component: " << Description->Name);
        CHECK_FALSE(Description->Name.empty());
        CHECK(Description->SizeBytes > 0u);
        CHECK(static_cast<bool>(Description->RunTransactional));
        CHECK(ComponentNames.insert(Description->Name).second);
        // Only an opt-in feature with nothing to set is a component without fields: being there turns it on
        // (ARCHITECTURE 3.3 "컴포넌트 분리 기준"), or marks the entity (a PlayerStart, one the running game made).
        if (Description->Name != "FreeFlyCamera" && Description->Name != "CharacterExternalControl" &&
            Description->Name != "PlayerStart" && Description->Name != "RuntimeSpawned") {
            CHECK_FALSE(Description->Fields.empty());
        }

        std::unordered_set<std::string> JsonKeys;
        std::unordered_set<std::string> CppNames;
        std::vector<std::string> FeatureToggles;

        for (const plana::core::FieldDescriptor& Field : Description->Fields) {
            INFO("Field: " << Description->Name << "." << Field.JsonKey);
            CHECK_FALSE(Field.JsonKey.empty());
            CHECK_FALSE(Field.CppName.empty());
            CHECK(JsonKeys.insert(Field.JsonKey).second);
            CHECK(CppNames.insert(Field.CppName).second);
            CHECK(static_cast<bool>(Field.ReadJson));
            CHECK(static_cast<bool>(Field.WriteJson));

            if (Field.Kind == plana::core::FieldKind::Enum) {
                CHECK_FALSE(Field.EnumOptions.empty());
            }
            if (Field.Kind == plana::core::FieldKind::Bool && Field.CppName.starts_with("Enable") &&
                Field.CppName != "Enabled") {
                FeatureToggles.push_back(Field.CppName);
            }

            // Every reflected component field must be Inspectable (no invisible ghost fields).
            CHECK(plana::core::HasFieldFlag(Field.Flags, plana::core::FieldFlags::Inspectable));

            // Every Serializable scene field must also be LiveTunable for consistent authoring.
            if (plana::core::HasFieldFlag(Field.Flags, plana::core::FieldFlags::Serializable)) {
                CHECK(plana::core::HasFieldFlag(Field.Flags, plana::core::FieldFlags::LiveTunable));
            }

            // Cross-entity links are one world::EntityRef field (saved as the Uuid), never a name to look up or a
            // separate *_entity_uuid / *_entity_name pair (AGENTS.md rule `ecs-state-placement`).
            if (plana::core::HasFieldFlag(Field.Flags, plana::core::FieldFlags::Serializable)) {
                CHECK_FALSE(Field.JsonKey.ends_with("_entity_name"));
                CHECK_FALSE(Field.JsonKey.ends_with("_entity_uuid"));
            }
        }

        // One feature per component (docs/ARCHITECTURE.md component split rule): features that can be on
        // together are separate components toggled by being attached (plus one `Enabled` pause flag), never
        // several `Enable<Feature>` switches in one component. A single `Enable<Option>` behavior option is fine.
        {
            INFO(
                "Component " << Description->Name
                             << " has several Enable* feature switches; split each feature into its "
                             << "own component (docs/ARCHITECTURE.md component split rule)"
            );
            CHECK(FeatureToggles.size() <= 1u);
        }

        // Verify cloned pool round-trip under Serializable and LiveTunable contexts.
        plana::world::IComponentPool* ClonedPool = StagingWorld.FindPoolByName(Description->Name);
        REQUIRE(ClonedPool != nullptr);
        REQUIRE(ClonedPool->EmplaceDefault(ProbeEntity) != nullptr);

        plana::core::Json DefaultSerialized;
        REQUIRE(ClonedPool->SerializeEntityJson(ProbeEntity, DefaultSerialized, plana::core::FieldFlags::Serializable));
        CHECK(ClonedPool->ValidatePatchJson(ProbeEntity, DefaultSerialized, plana::core::FieldFlags::Serializable));
        CHECK(ClonedPool->ValidatePatchJson(ProbeEntity, DefaultSerialized, plana::core::FieldFlags::LiveTunable));
    }

    // Full-world ToJson -> FromJson round-trip with every registered component attached. A prefab
    // instance root holds only Transform, ChildOf and Prefab, so the probe drops Prefab, and of two components that
    // conflict (TypeBuilder::ConflictsWith) it drops the one named as the conflict; it keeps the rest.
    plana::world::IComponentPool* PrefabPool = StagingWorld.FindPoolByName("Prefab");
    REQUIRE(PrefabPool != nullptr);
    REQUIRE(PrefabPool->Remove(ProbeEntity));
    for (const plana::core::TypeDescriptor* Description : Registered) {
        for (const std::string& Conflicting : Description->ConflictingComponents) {
            plana::world::IComponentPool* ConflictingPool = StagingWorld.FindPoolByName(Conflicting);
            REQUIRE(ConflictingPool != nullptr);
            if (ConflictingPool->Contains(ProbeEntity)) {
                REQUIRE(ConflictingPool->Remove(ProbeEntity));
            }
        }
    }
    const plana::core::Json FullScene = plana::world::SceneSerializer::ToJson(StagingWorld);
    plana::world::World ReloadedWorld(0xA0D17ULL);
    RuntimeWorld.CloneRegisteredComponentsTo(ReloadedWorld);
    REQUIRE(plana::world::SceneSerializer::FromJson(ReloadedWorld, FullScene));
    CHECK(
        plana::core::ToCanonicalJsonText(plana::world::SceneSerializer::ToJson(ReloadedWorld)) ==
        plana::core::ToCanonicalJsonText(FullScene)
    );

    Engine.Shutdown();
}

namespace {

// AGENTS.md rule `tuning-single-source`: the code defines only the default profile (default-constructed
// parameters); a tuning file's default profile must hold the same values, so a value never differs between the
// two. Other profiles live only in the file.
void CheckSameTuningValues(const plana::core::Json& CodeValues, const plana::core::Json& FileValues) {
    for (const auto& [Key, CodeValue] : CodeValues.Members()) {
        const plana::core::Json& FileValue = FileValues[Key];
        if (CodeValue.IsObject() && FileValue.IsObject()) {
            CheckSameTuningValues(CodeValue, FileValue);
            continue;
        }
        INFO(
            "Tuning field '" << Key << "' differs between the C++ default ("
                             << plana::core::ToCompactJsonText(CodeValue) << ") and the file ("
                             << plana::core::ToCompactJsonText(FileValue)
                             << "). Change the struct default and the file together (AGENTS.md rule "
                                "`tuning-single-source`)."
        );
        CHECK(FileValue == CodeValue);
    }
}

template <typename StoreType>
void CheckProfiledTuningFile(const plana::platform::VirtualFileSystem& Vfs, const std::string& LogicalPath) {
    StoreType FileStore;
    const plana::core::Result<void> Loaded = FileStore.LoadFromFile(Vfs, LogicalPath);
    INFO((Loaded ? std::string() : Loaded.error().Message));
    CHECK(Loaded);
    const StoreType CodeStore;
    const plana::core::Json CodeJson = CodeStore.ToJson();
    const plana::core::Json FileJson = FileStore.ToJson();
    CHECK(FileStore.GetDefaultProfileName() == CodeStore.GetDefaultProfileName());
    const std::string DefaultName{CodeStore.GetDefaultProfileName().GetText()};
    REQUIRE(FileJson["profiles"].Contains(DefaultName));
    CheckSameTuningValues(CodeJson["profiles"][DefaultName], FileJson["profiles"][DefaultName]);
}

}  // namespace

TEST_CASE(
    "Static audit of all declarative scene and config JSON files (engine and game content roots)",
    "[world][scene][tuning][guardrails]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

#if defined(PLANA_TEST_CONTENT_DIR)
    const std::filesystem::path ContentRoot{PLANA_TEST_CONTENT_DIR};
#else
    const std::filesystem::path ContentRoot = std::filesystem::current_path() / "content";
#endif
    REQUIRE(std::filesystem::exists(ContentRoot));

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = ContentRoot.generic_string();
    Config.EnableHotReload = false;
    REQUIRE(Engine.Initialize(Config));

    const plana::platform::VirtualFileSystem& Vfs = Engine.GetVfs();

    // Content roots to audit: the engine's root content/ (engine://) and every game project's own
    // games/<name>/content/ (read through physical paths, since only one game:// root is mounted at a time).
    // A game's scenes may hold that game's own components, so they are checked with its module's components too.
    plana::games::third_person_sample::ThirdPersonSampleModule ThirdPersonModule;
    plana::games::first_person_sample::FirstPersonSampleModule FirstPersonModule;
    const std::map<std::string, plana::gameplay::IGameModule*, std::less<>> GameModules{
        {std::string(ThirdPersonModule.GetName()), &ThirdPersonModule},
        {std::string(FirstPersonModule.GetName()), &FirstPersonModule},
    };
    struct ContentRootToAudit {
        std::filesystem::path Root;
        std::string Prefix;
        plana::gameplay::IGameModule* Module = nullptr;
    };
    std::vector<ContentRootToAudit> Roots{{.Root = ContentRoot, .Prefix = "engine://"}};
    for (const auto& Game : std::filesystem::directory_iterator(ContentRoot.parent_path() / "games")) {
        if (std::filesystem::is_directory(Game.path() / "content")) {
            const auto Found = GameModules.find(Game.path().filename().generic_string());
            INFO("game project without a module in this audit: " << Game.path().filename().generic_string());
            REQUIRE(Found != GameModules.end());
            Roots.push_back({
                .Root = Game.path() / "content",
                .Prefix = (Game.path() / "content").generic_string() + "/",
                .Module = Found->second,
            });
        }
    }
    // Test-only scenes (tests/scenes/, loaded by physical path) are engine scenes: no game module.
    const std::filesystem::path TestsRoot = std::filesystem::path(PLANA_TEST_SCENE_DIR).parent_path();
    Roots.push_back({.Root = TestsRoot, .Prefix = TestsRoot.generic_string() + "/"});

    // 1. Validate every .scene.json under <root>/scenes/ against registered component schemas.
    plana::u32 CheckedScenes = 0;
    for (const auto& [Root, Prefix, Module] : Roots) {
        if (!std::filesystem::is_directory(Root / "scenes")) {
            continue;
        }
        for (const auto& Entry : std::filesystem::directory_iterator(Root / "scenes")) {
            if (!Entry.is_regular_file()) {
                continue;
            }
            const std::string FileName = Entry.path().filename().generic_string();
            if (!FileName.ends_with(".scene.json")) {
                continue;
            }
            std::string LogicalPath = Prefix;
            LogicalPath += "scenes/";
            LogicalPath += FileName;
            INFO("Validating scene file: " << LogicalPath);

            // A game scene places that game's prefabs (game://prefabs/...), so its content folder is mounted as
            // game:// for the load.
            plana::platform::VirtualFileSystem GameVfs;
            if (Module != nullptr) {
                REQUIRE(GameVfs.Initialize({
                    .CustomContentRoot = ContentRoot.generic_string(),
                    .GameContentRoot = Root.generic_string(),
                }));
            }
            const plana::platform::VirtualFileSystem& SceneVfs = Module != nullptr ? GameVfs : Vfs;
            plana::world::World Staging(0x5CE4EULL);
            Staging.GetPrefabs().SetFileSystem(&SceneVfs);
            Engine.GetWorld().CloneRegisteredComponentsTo(Staging);
            if (Module != nullptr) {
                plana::gameplay::GameComponentRegistrar Registrar(Staging);
                Module->OnRegisterComponents(Registrar);
            }
            const plana::core::Result<void> Loaded =
                plana::world::SceneSerializer::LoadSceneFile(Staging, SceneVfs, LogicalPath);
            INFO((Loaded ? std::string() : Loaded.error().Message));
            CHECK(Loaded);
            ++CheckedScenes;
        }
    }
    CHECK(CheckedScenes >= 4u);

    // 2. Validate every declarative .json under <root>/config/ against its typed store loader.
    plana::u32 CheckedConfigs = 0;
    for ([[maybe_unused]] const auto& [Root, Prefix, Module] : Roots) {
        if (!std::filesystem::is_directory(Root / "config")) {
            continue;
        }
        for (const auto& Entry : std::filesystem::directory_iterator(Root / "config")) {
            if (!Entry.is_regular_file() || Entry.path().extension() != ".json") {
                continue;
            }
            const std::string FileName = Entry.path().filename().generic_string();
            std::string LogicalPath = Prefix;
            LogicalPath += "config/";
            LogicalPath += FileName;
            INFO("Validating config file: " << LogicalPath);

            std::string RawText;
            REQUIRE(Vfs.ReadText(LogicalPath, RawText));
            const std::optional<plana::core::Json> MaybeParsed = plana::core::Json::Parse(RawText);
            REQUIRE(MaybeParsed.has_value());
            const plana::core::Json Parsed = MaybeParsed.value_or(plana::core::Json());
            REQUIRE(Parsed.IsObject());

            if (FileName == "engine.json") {
                plana::world::EngineTuningStore Store;
                CHECK(Store.LoadFromFile(Vfs, LogicalPath));
                CheckSameTuningValues(plana::world::EngineTuningStore{}.ToJson()["engine"], Store.ToJson()["engine"]);
            } else if (FileName == "render.json") {
                plana::runtime::RenderTuningStore Store;
                CHECK(Store.LoadFromFile(Vfs, LogicalPath));
                CheckSameTuningValues(plana::runtime::RenderTuningStore{}.ToJson()["render"], Store.ToJson()["render"]);
            } else if (FileName == "character.json") {
                CheckProfiledTuningFile<plana::physics::CharacterTuningStore>(Vfs, LogicalPath);
            } else if (FileName == "camera.json") {
                CheckProfiledTuningFile<plana::gameplay::CameraTuningStore>(Vfs, LogicalPath);
            } else if (FileName == "first_person_camera.json") {
                CheckProfiledTuningFile<plana::gameplay::FirstPersonCameraTuningStore>(Vfs, LogicalPath);
            } else if (FileName == "toon.json") {
                CheckProfiledTuningFile<plana::runtime::ToonTuningStore>(Vfs, LogicalPath);
            } else if (FileName == "post_process.json") {
                CheckProfiledTuningFile<plana::runtime::PostProcessTuningStore>(Vfs, LogicalPath);
            } else if (FileName == "render_quality.json") {
                CheckProfiledTuningFile<plana::runtime::RenderQualityTuningStore>(Vfs, LogicalPath);
            } else if (FileName == "environment.json") {
                CheckProfiledTuningFile<plana::runtime::EnvironmentTuningStore>(Vfs, LogicalPath);
            } else if (FileName == "surface_materials.json") {
                plana::physics::SurfaceMaterialTable Store;
                CHECK(Store.LoadFromFile(Vfs, LogicalPath));
                CheckSameTuningValues(plana::physics::SurfaceMaterialTable{}.ToJson(), Store.ToJson());
            } else if (FileName == "input_actions.json") {
                plana::platform::InputActionMap Store;
                CHECK(Store.LoadFromFile(Vfs, LogicalPath));
                CheckSameTuningValues(plana::platform::InputActionMap{}.ToJson(), Store.ToJson());
            } else if (FileName == "ragdoll.json") {
                CheckProfiledTuningFile<plana::physics::RagdollTuningStore>(Vfs, LogicalPath);
            } else if (FileName == "spring_bone.json") {
                plana::anim::SpringBoneTuningStore Store;
                CHECK(Store.LoadFromFile(Vfs, LogicalPath));
                plana::core::Json CodeValues = plana::anim::SpringBoneTuningStore{}.Inspect();
                plana::core::Json FileValues = Store.Inspect();
                REQUIRE(CodeValues.Erase("revision"));
                REQUIRE(FileValues.Erase("revision"));
                CheckSameTuningValues(CodeValues, FileValues);
            } else if (FileName == "animation_graph.json") {
                plana::anim::AnimationGraphStore Store;
                CHECK(Store.LoadFromFile(Vfs, LogicalPath));
            } else {
                FAIL("No loader checks config file " << LogicalPath << "; add it to this audit.");
            }
            ++CheckedConfigs;
        }
    }
    CHECK(CheckedConfigs >= 8u);

    Engine.Shutdown();
}

TEST_CASE("Every render quality tier sets every budget", "[runtime][render][tuning][guardrails]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

#if defined(PLANA_TEST_CONTENT_DIR)
    const std::filesystem::path ContentRoot{PLANA_TEST_CONTENT_DIR};
#else
    const std::filesystem::path ContentRoot = std::filesystem::current_path() / "content";
#endif
    plana::platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize({.CustomContentRoot = ContentRoot.generic_string()}));
    std::string RawText;
    REQUIRE(Vfs.ReadText("engine://config/render_quality.json", RawText));
    const plana::core::Json File = plana::core::Json::Parse(RawText).value_or(plana::core::Json());
    const plana::core::Json& Profiles = File["profiles"];
    REQUIRE(Profiles.IsObject());

    // High is the code's defaults; every other tier lists every field, so a new budget field cannot silently take
    // High's value on Low.
    const plana::runtime::RenderQualityTuningStore CodeStore;
    const std::string CodeTier{CodeStore.GetDefaultProfileName().GetText()};
    for (const plana::runtime::RenderQuality Tier : plana::core::EnumValues<plana::runtime::RenderQuality>) {
        const std::string TierName{plana::core::EnumName(Tier)};
        INFO("render_quality tier " << TierName);
        REQUIRE(Profiles.Contains(TierName));
        if (TierName == CodeTier) {
            continue;
        }
        for (const plana::core::FieldDescriptor& Field :
             plana::runtime::RenderQualityTuningParams::DescribeType().Fields) {
            INFO("field " << Field.JsonKey);
            CHECK(Profiles[TierName].Contains(Field.JsonKey));
        }
    }
    CHECK(Profiles.Size() == plana::core::EnumValues<plana::runtime::RenderQuality>.size());
}

TEST_CASE("A Uuid already in use is refused, never merged into the existing entity", "[world][ecs]") {
    using namespace plana;

    world::World TestWorld;
    const plana::core::Uuid CrateId = plana::core::Uuid::FromSeed(91u, 1u);
    const world::EntityId Crate = TestWorld.SpawnWithUuid("Crate", CrateId);
    REQUIRE(Crate.IsValid());

    // Same Uuid again: invalid result, and the existing entity keeps its name (it used to be renamed and returned).
    CHECK_FALSE(TestWorld.SpawnWithUuid("Imposter", CrateId).IsValid());
    CHECK_FALSE(TestWorld.SpawnWithUuid("Zero", plana::core::Uuid{}).IsValid());
    CHECK(TestWorld.GetAliveEntityCount() == 1u);
    REQUIRE(TestWorld.TryGet<world::NameComponent>(Crate) != nullptr);
    CHECK(TestWorld.TryGet<world::NameComponent>(Crate)->Name == "Crate");

    // Once the entity is gone the Uuid can be used again (scene reload, undo).
    REQUIRE(TestWorld.Despawn(Crate));
    CHECK(TestWorld.SpawnWithUuid("Crate", CrateId).IsValid());
}

TEST_CASE("Seeded entity Uuids repeat per seed, differ per namespace, and edit Uuids are random", "[world][ecs]") {
    using namespace plana;

    constexpr u64 Seed = 0x5EEDu;
    world::World First(Seed);
    world::World Second(Seed);
    const plana::core::Uuid FirstA = First.GetUuid(First.Spawn());
    const plana::core::Uuid FirstB = First.GetUuid(First.Spawn());
    CHECK(First.GetUuidCounter() == 2u);

    // Namespace 0 is the plain seeded sequence: same seed, same Uuids (replays rely on this).
    CHECK(FirstA == plana::core::Uuid::FromSeed(Seed, 1u));
    CHECK(Second.GetUuid(Second.Spawn()) == FirstA);

    // A client's own spawns (namespace = peer number) never collide with the server's sequence.
    world::World Client(Seed);
    Client.SetUuidNamespace(2u);
    const plana::core::Uuid ClientA = Client.GetUuid(Client.Spawn());
    CHECK(ClientA != FirstA);
    CHECK(ClientA != FirstB);

    // Clear() starts the sequence again.
    First.Clear();
    CHECK(First.GetUuidCounter() == 0u);
    CHECK(First.GetUuid(First.Spawn()) == FirstA);

    // Edit-made Uuids come from the OS: valid version 4 and different every call.
    const plana::core::Uuid RandomA = plana::core::Uuid::NewRandom();
    const plana::core::Uuid RandomB = plana::core::Uuid::NewRandom();
    CHECK(RandomA.IsValid());
    CHECK(RandomA != RandomB);
    CHECK(((RandomA.High >> 12u) & 0xFu) == 4u);
    CHECK((RandomA.Low >> 62u) == 2u);
}

TEST_CASE("EntityRef saves only the Uuid and re-resolves a stale EntityId cache", "[world][ecs]") {
    using namespace plana;

    world::World TestWorld;
    gameplay::CameraRigEngine::RegisterComponents(TestWorld);

    const plana::core::Uuid PlayerId = plana::core::Uuid::FromSeed(77u, 1u);
    const world::EntityId Player = TestWorld.SpawnWithUuid("Player", PlayerId);
    const world::EntityId Camera = TestWorld.Spawn("Camera");

    world::EntityRef Ref = TestWorld.MakeRef(Player);
    CHECK(Ref.Id == PlayerId);
    CHECK(Ref.Entity == Player);
    CHECK(TestWorld.Resolve(Ref) == Player);
    CHECK_FALSE(TestWorld.Resolve(world::EntityRef{}).IsValid());

    // The linked entity goes away: the cache must not hand out the dead handle.
    REQUIRE(TestWorld.Despawn(Player));
    CHECK_FALSE(TestWorld.Resolve(std::as_const(Ref)).IsValid());

    // The same Uuid comes back in a new slot (scene reload): the non-const Resolve refreshes the cache.
    const world::EntityId Reloaded = TestWorld.SpawnWithUuid("Player", PlayerId);
    CHECK(TestWorld.Resolve(Ref) == Reloaded);
    CHECK(Ref.Entity == Reloaded);

    // Scenes and agents see only the Uuid; writing a different Uuid drops the cache.
    auto& Rig = TestWorld.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera);
    Rig.Target = Ref;
    const plana::core::Json Saved = TestWorld.SerializeEntity(Camera);
    REQUIRE(Saved["components"]["ThirdPersonCamera"]["target"] == PlayerId.ToString());

    const plana::core::Uuid OtherId = plana::core::Uuid::FromSeed(77u, 2u);
    REQUIRE(TestWorld.ApplyEntityComponentsJson(
        Camera,
        plana::core::Json{{"ThirdPersonCamera", {{"target", OtherId.ToString()}}}}
    ));
    const auto* Patched = TestWorld.TryGet<gameplay::ThirdPersonCameraComponent>(Camera);
    REQUIRE(Patched != nullptr);
    CHECK(Patched->Target.Id == OtherId);
    CHECK_FALSE(Patched->Target.Entity.IsValid());

    // The old name / uuid keys are gone.
    CHECK_FALSE(TestWorld.ApplyEntityComponentsJson(
        Camera,
        plana::core::Json{{"ThirdPersonCamera", {{"target_entity_name", "Player"}}}}
    ));
}

TEST_CASE("Required components: edits that leave one missing are refused, listing every missing one", "[world][ecs]") {
    using namespace plana;

    world::World TestWorld;
    const core::Json LensOnly = test::ParseJsonText(R"({"Projection": {}, "Exposure": {}})");
    const std::string Missing = TestWorld.FindComponentRuleErrors(world::EntityId{}, LensOnly);
    CHECK(Missing.find("Projection needs Camera") != std::string::npos);
    CHECK(Missing.find("Exposure needs Camera") != std::string::npos);

    const core::Json FullCamera =
        test::ParseJsonText(R"({"Camera": {}, "Transform": {}, "Projection": {}, "Exposure": {}})");
    CHECK(TestWorld.FindComponentRuleErrors(world::EntityId{}, FullCamera).empty());

    // Removing a component another one needs is refused too.
    const world::EntityId Camera = TestWorld.Spawn("Camera");
    TestWorld.AddOrReplace<world::TransformComponent>(Camera);
    TestWorld.AddOrReplace<world::CameraComponent>(Camera);
    CHECK(TestWorld.FindComponentRuleErrors(Camera).empty());
    const std::vector<std::string> RemoveTransform{"Transform"};
    CHECK(
        TestWorld.FindComponentRuleErrors(Camera, {}, RemoveTransform).find("Camera needs Transform") !=
        std::string::npos
    );
    const std::vector<std::string> RemoveBoth{"Transform", "Camera"};
    CHECK(TestWorld.FindComponentRuleErrors(Camera, {}, RemoveBoth).empty());

    // C++ code that puts an entity together directly is caught by the per-tick recheck, once per change.
    CHECK(TestWorld.RecheckComponentRules().empty());
    const world::EntityId Lens = TestWorld.Spawn("Lens");
    TestWorld.AddOrReplace<world::ProjectionComponent>(Lens);
    CHECK(TestWorld.RecheckComponentRules().find("Projection needs Camera") != std::string::npos);
    CHECK(TestWorld.RecheckComponentRules().empty());

    // A scene with such an entity does not load, and the world keeps what it had.
    world::World SceneWorld;
    const core::Json LensScene = test::ParseJsonText(R"({"schema_version": 5, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000c010", "name": "Lens",
         "components": {"Transform": {}, "Projection": {}}}]})");
    const plana::core::Result<void> Refused = world::SceneSerializer::FromJson(SceneWorld, LensScene);
    REQUIRE_FALSE(Refused);
    CHECK(Refused.error().Message.find("Projection needs Camera") != std::string::npos);
    CHECK_FALSE(SceneWorld.FindEntityByName("Lens").IsValid());
}
