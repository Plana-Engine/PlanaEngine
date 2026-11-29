#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

TEST_CASE("Instance-owned World ECS lifecycle, generational safety, and deterministic views",
          "[world][ecs]") {
    plana::world::World WorldA(0x1111ULL);
    plana::world::World WorldB(0x2222ULL);

    // Instance isolation: entities in WorldA never appear in WorldB.
    std::vector<plana::world::EntityId> Handles;
    Handles.reserve(2000);
    for (plana::u32 Idx = 0; Idx < 2000; ++Idx) {
        const auto Ent = WorldA.CreateEntity("Entity_" + std::to_string(Idx));
        auto& Trans = WorldA.AddOrReplace<plana::world::TransformComponent>(Ent);
        Trans.Position = plana::core::WorldPos64{static_cast<double>(Idx), 1.0, -2.0};
        if ((Idx % 2u) == 0u) {
            auto& Motion = WorldA.AddOrReplace<plana::world::KinematicMotionComponent>(Ent);
            Motion.LinearVelocity = plana::core::Vec3{1.0f, 0.0f, 0.0f};
        }
        Handles.push_back(Ent);
    }

    REQUIRE(WorldA.GetAliveEntityCount() == 2000);
    REQUIRE(WorldB.GetAliveEntityCount() == 0);

    // Destroy odd entities and verify generational invalidation + slot recycling.
    for (plana::usize Idx = 1; Idx < Handles.size(); Idx += 2) {
        REQUIRE(WorldA.DestroyEntity(Handles[Idx]));
        REQUIRE_FALSE(WorldA.IsAlive(Handles[Idx]));
        REQUIRE(WorldA.TryGet<plana::world::TransformComponent>(Handles[Idx]) == nullptr);
    }
    REQUIRE(WorldA.GetAliveEntityCount() == 1000);

    const auto Recycled = WorldA.CreateEntity("RecycledSlot");
    REQUIRE(Recycled.Index == Handles[1].Index);
    REQUIRE(Recycled.Generation > Handles[1].Generation);
    REQUIRE_FALSE(WorldA.IsAlive(Handles[1]));
    REQUIRE(WorldA.IsAlive(Recycled));

    // Step deterministic kinematic motion and verify positions.
    WorldA.StepSimulation(0.5, 1.0);
    const auto* Moved0 = WorldA.TryGet<plana::world::TransformComponent>(Handles[0]);
    REQUIRE(Moved0 != nullptr);
    REQUIRE(Moved0->Position.X == Catch::Approx(0.5));
}

TEST_CASE("Declarative .scene.json diff-friendly round-trip and Runtime Live Hot-Reload",
          "[world][scene][hotreload]") {
    const bool PrevConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    const std::filesystem::path TempContent =
        std::filesystem::temp_directory_path() / "plana_m2_hotreload_test";
    std::error_code Ec;
    std::filesystem::remove_all(TempContent, Ec);
    std::filesystem::create_directories(TempContent / "scenes", Ec);
    std::filesystem::create_directories(TempContent / "config", Ec);

    // Build a world with parent-child hierarchy at large 250 km world coordinates.
    plana::world::World SourceWorld(0xBEEFULL);
    SourceWorld.SetSceneName("lwc_hierarchy_test");

    const auto Parent = SourceWorld.CreateEntity("ConvoyLead");
    const auto ParentUuid = SourceWorld.GetUuid(Parent);
    auto& ParentTrans = SourceWorld.AddOrReplace<plana::world::TransformComponent>(Parent);
    ParentTrans.Position = plana::core::WorldPos64{250000.0, 120.0, -180000.0};
    auto& ParentMesh = SourceWorld.AddOrReplace<plana::world::ProceduralMeshComponent>(Parent);
    ParentMesh.Shape = plana::world::PrimitiveShape::Box;
    ParentMesh.TintColor = plana::core::Vec4{0.9f, 0.2f, 0.2f, 1.0f};

    const auto Child = SourceWorld.CreateEntity("RoofBeacon");
    auto& ChildTrans = SourceWorld.AddOrReplace<plana::world::TransformComponent>(Child);
    ChildTrans.ParentUuid = ParentUuid;
    ChildTrans.LocalOffset = plana::core::Vec3{0.0f, 2.5f, 0.0f};
    SourceWorld.SyncTransforms();
    REQUIRE(ChildTrans.Position.X == Catch::Approx(250000.0));
    REQUIRE(ChildTrans.Position.Y == Catch::Approx(122.5));
    REQUIRE(ChildTrans.Position.Z == Catch::Approx(-180000.0));

    // Save -> Load -> Save produces byte-identical diff-friendly JSON.
    const nlohmann::json FirstSave = plana::world::SceneSerializer::SaveToJson(SourceWorld);
    plana::world::World ReloadedWorld(0xBEEFULL);
    std::string Error;
    REQUIRE(plana::world::SceneSerializer::LoadFromJson(ReloadedWorld, FirstSave, Error));
    const nlohmann::json SecondSave = plana::world::SceneSerializer::SaveToJson(ReloadedWorld);
    REQUIRE(FirstSave.dump(2) == SecondSave.dump(2));

    // Boot Runtime with initial .scene.json and .tuning.json and verify zero-restart Hot-Reload.
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Cfg{};
    Cfg.Mode = plana::runtime::RuntimeMode::Headless;
    Cfg.Graphics = plana::runtime::GraphicsMode::Disabled;
    Cfg.ContentRootDir = TempContent.generic_string();
    Cfg.EnableHotReload = true;
    REQUIRE(EngineRuntime.Initialize(Cfg));

    REQUIRE(plana::world::SceneSerializer::SaveSceneFile(SourceWorld, EngineRuntime.GetVfs(),
                                                         "scenes/live.scene.json", Error));
    REQUIRE(EngineRuntime.SaveTuning("config/live_tuning.json", Error));

    REQUIRE(EngineRuntime.LoadScene("scenes/live.scene.json", Error));
    REQUIRE(EngineRuntime.LoadTuning("config/live_tuning.json", Error));
    REQUIRE(EngineRuntime.GetWorld().GetAliveEntityCount() == 2);

    // Edit scene JSON on disk (update ConvoyLead tint color + add a third entity) and tuning JSON.
    nlohmann::json EditedScene = FirstSave;
    for (nlohmann::json& EntJson : EditedScene["entities"]) {
        if (EntJson["name"] == "ConvoyLead") {
            EntJson["components"]["ProceduralMesh"]["tint_color"] = {0.1, 0.9, 0.3, 1.0};
        }
    }
    EditedScene["entities"].push_back({
        {"uuid", "018f3a10-0000-4000-8000-000000009999"},
        {"name", "HotAddedSphere"},
        {"tag", "Dynamic"},
        {"components",
         {
             {"ProceduralMesh",
              {{"shape", "Sphere"},
               {"tint_color", {0.2, 0.6, 1.0, 1.0}},
               {"use_checker_texture", true},
               {"uv_scale", {1.0, 1.0}},
               {"visible", true},
               {"wireframe_debug", false}}},
             {"Transform",
              {{"position", {250004.0, 121.0, -180000.0}},
               {"rotation", {1.0, 0.0, 0.0, 0.0}},
               {"scale", {1.0, 1.0, 1.0}}}},
         }},
    });
    REQUIRE(EngineRuntime.GetVfs().WriteTextAtomic("scenes/live.scene.json", EditedScene.dump(2)));
    REQUIRE(EngineRuntime.GetVfs().WriteTextAtomic(
        "config/live_tuning.json",
        R"({"schema_version":1,"engine":{"simulation_speed_scale":3.5,"camera_move_speed":18.0},"custom":{"weather":"rain"}})"));

    // Step 1 frame -> hot-reload automatically applies at FrameStage::Input without restart!
    REQUIRE(EngineRuntime.StepFrame());
    REQUIRE(EngineRuntime.GetStats().HotReloadEventsApplied == 2);
    REQUIRE(EngineRuntime.GetWorld().GetAliveEntityCount() == 3);
    REQUIRE(EngineRuntime.GetWorld().FindEntityByName("HotAddedSphere").IsValid());
    REQUIRE(EngineRuntime.GetTuning().GetEngineParams().SimulationSpeedScale == Catch::Approx(3.5));
    REQUIRE(EngineRuntime.GetTuning().GetCustomParams()["weather"] == "rain");

    // Extract RenderScene at 250 km world coordinates -> camera-relative positions remain small!
    const auto CamEnt = EngineRuntime.GetWorld().CreateEntity("FarCam");
    auto& CamTrans =
        EngineRuntime.GetWorld().AddOrReplace<plana::world::TransformComponent>(CamEnt);
    CamTrans.Position = plana::core::WorldPos64{250000.0, 123.0, -179992.0};
    CamTrans.SetLookAt(plana::core::WorldPos64{250000.0, 120.0, -180000.0});
    EngineRuntime.GetWorld().AddOrReplace<plana::world::CameraComponent>(CamEnt);

    const plana::render::RenderScene Extracted = EngineRuntime.BuildWorldRenderScene(false);
    REQUIRE(Extracted.Objects.size() == 2);
    const plana::core::Mat4 RelModel =
        Extracted.Objects[0].BuildCameraRelativeModelMatrix(Extracted.Camera.WorldOrigin);
    REQUIRE(std::abs(RelModel[3][0]) < 10.0f);
    REQUIRE(std::abs(RelModel[3][1]) < 10.0f);
    REQUIRE(std::abs(RelModel[3][2]) < 20.0f);

    EngineRuntime.Shutdown();
    std::filesystem::remove_all(TempContent, Ec);
    plana::core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("World FlushCommands handles cascading destroys and deep hierarchy SyncTransforms",
          "[world][ecs]") {
    plana::world::World TestWorld;
    const auto Root = TestWorld.CreateEntity("Root");
    const auto Child1 = TestWorld.CreateEntity("Child1");
    const auto Child2 = TestWorld.CreateEntity("Child2");
    const auto Child3 = TestWorld.CreateEntity("Child3");

    auto& T0 = TestWorld.AddOrReplace<plana::world::TransformComponent>(Root);
    T0.Position = plana::core::WorldPos64{10.0, 0.0, 0.0};

    auto& T1 = TestWorld.AddOrReplace<plana::world::TransformComponent>(Child1);
    T1.ParentUuid = TestWorld.GetUuid(Root);
    T1.LocalOffset = plana::core::Vec3{1.0f, 0.0f, 0.0f};

    auto& T2 = TestWorld.AddOrReplace<plana::world::TransformComponent>(Child2);
    T2.ParentUuid = TestWorld.GetUuid(Child1);
    T2.LocalOffset = plana::core::Vec3{2.0f, 0.0f, 0.0f};

    auto& T3 = TestWorld.AddOrReplace<plana::world::TransformComponent>(Child3);
    T3.ParentUuid = TestWorld.GetUuid(Child2);
    T3.LocalOffset = plana::core::Vec3{4.0f, 0.0f, 0.0f};

    // Single SyncTransforms call must resolve depth-3 chain cleanly
    TestWorld.SyncTransforms();
    REQUIRE(TestWorld.TryGet<plana::world::TransformComponent>(Child3)->Position.X ==
            Catch::Approx(17.0));

    // Cascading QueueDestroyEntity inside OnEntityDestroyed must not invalidate PendingDestroys
    TestWorld.AddOnEntityDestroyed([&](plana::world::EntityId Destroyed, const plana::core::Uuid&) {
        if (Destroyed == Root) {
            TestWorld.QueueDestroyEntity(Child1);
            TestWorld.QueueDestroyEntity(Child2);
            TestWorld.QueueDestroyEntity(Child3);
        }
    });
    TestWorld.QueueDestroyEntity(Root);
    TestWorld.FlushCommands();
    REQUIRE(TestWorld.GetAliveEntityCount() == 0);
}

namespace {

struct CustomQuestMarkerComponent {
    plana::i32 QuestStage = 1;
    plana::f32 TriggerRadius = 5.0f;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Desc =
            plana::core::TypeBuilder<CustomQuestMarkerComponent>("QuestMarker")
                .Field("quest_stage", "QuestStage", &CustomQuestMarkerComponent::QuestStage)
                .Field("trigger_radius", "TriggerRadius",
                       &CustomQuestMarkerComponent::TriggerRadius)
                .Build();
        return Desc;
    }
};

}  // namespace

TEST_CASE("World generational Clear, transactional component patches, and custom SceneSerializer",
          "[world][scene]") {
    plana::world::World WorldA(0x999ULL);
    WorldA.RegisterComponent<CustomQuestMarkerComponent>();

    const plana::world::EntityId FirstHandle = WorldA.CreateEntity("Hero");
    REQUIRE(WorldA.IsAlive(FirstHandle));
    REQUIRE(FirstHandle.Index == 0u);
    REQUIRE(FirstHandle.Generation == 1u);

    // 1. World::Clear() must bump slot generations so stale EntityId handles never alias new ones!
    WorldA.Clear();
    REQUIRE_FALSE(WorldA.IsAlive(FirstHandle));

    const plana::world::EntityId Reallocated = WorldA.CreateEntity("HeroAfterClear");
    REQUIRE(Reallocated.Index == 0u);
    REQUIRE(Reallocated.Generation == 2u);
    REQUIRE_FALSE(WorldA.IsAlive(FirstHandle));
    REQUIRE(WorldA.IsAlive(Reallocated));

    // 2. Vertical SetLookAt (+Y / -Y parallel to WorldUp) must produce finite unit quaternions.
    auto& Trans = WorldA.AddOrReplace<plana::world::TransformComponent>(Reallocated);
    Trans.Position = plana::core::WorldPos64{0.0, 0.0, 0.0};
    Trans.SetLookAt(plana::core::WorldPos64{0.0, 10.0, 0.0});
    REQUIRE(std::isfinite(Trans.Rotation.w));
    REQUIRE(Trans.GetForward().y == Catch::Approx(1.0f).margin(1e-4f));
    Trans.SetLookAt(plana::core::WorldPos64{0.0, -10.0, 0.0});
    REQUIRE(std::isfinite(Trans.Rotation.w));
    REQUIRE(Trans.GetForward().y == Catch::Approx(-1.0f).margin(1e-4f));

    // 3. ApplyEntityComponentsJson & RemoveEntityComponentsByName must roll back atomically!
    auto& Marker = WorldA.AddOrReplace<CustomQuestMarkerComponent>(Reallocated);
    Marker.QuestStage = 3;
    Marker.TriggerRadius = 12.5f;

    std::string Err;
    const nlohmann::json InvalidMultiCompPatch = {
        {"QuestMarker", {{"quest_stage", 99}}},
        {"NonExistentComponent", {{"foo", 1}}},
    };
    REQUIRE_FALSE(WorldA.ApplyEntityComponentsJson(Reallocated, InvalidMultiCompPatch, Err));
    REQUIRE(WorldA.TryGet<CustomQuestMarkerComponent>(Reallocated)->QuestStage == 3);

    REQUIRE_FALSE(
        WorldA.RemoveEntityComponentsByName(Reallocated, {"QuestMarker", "UnknownComp"}, Err));
    REQUIRE(WorldA.Has<CustomQuestMarkerComponent>(Reallocated));

    // 4. SceneSerializer supports custom registered components, rejects duplicate UUIDs, and
    //    reverts deleted fields during HotReloadFromJson!
    const nlohmann::json SavedScene = plana::world::SceneSerializer::SaveToJson(WorldA);
    plana::world::World WorldB(0x999ULL);
    WorldB.RegisterComponent<CustomQuestMarkerComponent>();
    REQUIRE(plana::world::SceneSerializer::LoadFromJson(WorldB, SavedScene, Err));
    const auto LoadedHero = WorldB.FindEntityByName("HeroAfterClear");
    REQUIRE(LoadedHero.IsValid());
    REQUIRE(WorldB.TryGet<CustomQuestMarkerComponent>(LoadedHero)->TriggerRadius ==
            Catch::Approx(12.5f));

    // Hot-reload deleting 'trigger_radius' from disk JSON must revert it to default (5.0f) while
    // preserving untouched live Position edits!
    WorldB.TryGet<plana::world::TransformComponent>(LoadedHero)->Position =
        plana::core::WorldPos64{42.0, 7.0, -3.0};
    nlohmann::json EditedScene = SavedScene;
    EditedScene["entities"][0]["components"]["QuestMarker"].erase("trigger_radius");
    EditedScene["entities"][0]["components"]["QuestMarker"]["quest_stage"] = 7;
    REQUIRE(
        plana::world::SceneSerializer::HotReloadFromJson(WorldB, EditedScene, Err, &SavedScene));
    REQUIRE(WorldB.TryGet<CustomQuestMarkerComponent>(LoadedHero)->QuestStage == 7);
    REQUIRE(WorldB.TryGet<CustomQuestMarkerComponent>(LoadedHero)->TriggerRadius ==
            Catch::Approx(5.0f));
    REQUIRE(WorldB.TryGet<plana::world::TransformComponent>(LoadedHero)->Position.X ==
            Catch::Approx(42.0));

    // Duplicate explicit UUIDs in a scene file must be rejected cleanly without wiping WorldB.
    nlohmann::json DupUuidScene = SavedScene;
    DupUuidScene["entities"].push_back(SavedScene["entities"][0]);
    REQUIRE_FALSE(plana::world::SceneSerializer::LoadFromJson(WorldB, DupUuidScene, Err));
    REQUIRE(WorldB.GetAliveEntityCount() == 1);
}
