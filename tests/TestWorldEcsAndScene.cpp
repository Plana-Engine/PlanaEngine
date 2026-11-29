#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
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
