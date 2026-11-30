#include <catch2/catch_test_macros.hpp>
#include <filesystem>

#if !defined(PLANA_HEADLESS_ONLY)

#include "plana/inspector/InspectorApp.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"

namespace {

std::filesystem::path GetContentDir() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

}  // namespace

TEST_CASE("plana::inspector Dear ImGui docked workspace composites 3D PBR viewport cleanly", "[inspector][m3]") {
    plana::runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-inspector-test";
    Cfg.Mode = plana::runtime::RuntimeMode::Headless;
    Cfg.Graphics = plana::runtime::GraphicsMode::Enabled;
    Cfg.EnableGpuValidation = true;
    Cfg.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.InitialScenePath = "scenes/m3_pbr_showcase.scene.json";
    Cfg.Window.Width = 960;
    Cfg.Window.Height = 540;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Cfg)) {
        SUCCEED("No Vulkan 1.3 GPU/ICD available; skipping inspector composition test");
        return;
    }

    plana::inspector::InspectorSession Session;
    REQUIRE(Session.Initialize(Engine));
    REQUIRE(Engine.GetRenderer()->IsInspectorCompositionMode());

    // Step 3 frames so Docking layout settles, font texture uploads, and 3D PBR viewport renders
    REQUIRE(Engine.StepFrames(3) == 3);
    REQUIRE(Session.GetBuiltFrames() == 3);
    REQUIRE(Engine.GetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);

    // Select a StaticMesh entity and verify SelectionMaskPass + SelectionOutlinePass execute
    plana::world::EntityId MeshEntity{};
    Engine.GetWorld().EachDeterministic<plana::world::StaticMeshComponent>(
        [&](plana::world::EntityId Ent, const plana::world::StaticMeshComponent&) {
            if (!MeshEntity.IsValid()) {
                MeshEntity = Ent;
            }
        }
    );
    REQUIRE(MeshEntity.IsValid());
    Session.SelectEntity(MeshEntity);

    plana::render::ImageRgba8 InspectorCapture{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(InspectorCapture, true));
    REQUIRE(InspectorCapture.Width == 960);
    REQUIRE(InspectorCapture.Height == 540);
    REQUIRE(Engine.GetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);

    const auto GraphJson = Engine.GetRenderer()->GetLastRenderGraph().Inspect();
    bool FoundSelectionOutlinePass = false;
    for (const auto& PassEntry : GraphJson["scheduled_passes"]) {
        if (PassEntry.value("name", std::string{}) == "SelectionOutlinePass") {
            FoundSelectionOutlinePass = true;
            break;
        }
    }
    REQUIRE(FoundSelectionOutlinePass);

    // Resizing docked 3D viewport must preserve ViewportBindlessTextureIndex without validation
    // errors
    const plana::u32 InitialViewBindless = Engine.GetRenderer()->GetViewportBindlessTextureIndex();
    Engine.GetRenderer()->SetViewportSize(640, 360);
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE(Engine.GetRenderer()->GetViewportBindlessTextureIndex() == InitialViewBindless);

    // Pausing simulation via Runtime must not overwrite TuningStore SimulationSpeedScale
    Engine.GetTuning().GetEngineParamsMutable().SimulationSpeedScale = 1.25;
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(1) == 1);
    REQUIRE(Engine.GetTuning().GetEngineParams().SimulationSpeedScale == 1.25);
    Engine.SetSimulationPaused(false);

    // Verify >65,535 overlay vertices & negative scissor offsets render cleanly without wraparound
    // or Vulkan Validation errors
    Session.Shutdown();
    {
        plana::render::OverlayDrawList HeavyOverlay{};
        HeavyOverlay.DisplayWidth = 960;
        HeavyOverlay.DisplayHeight = 540;
        constexpr plana::u32 QuadCount = 17000u;  // 68,000 vertices (> 65,535 16-bit limit)
        HeavyOverlay.Vertices.resize(static_cast<plana::usize>(QuadCount) * 4ULL);
        HeavyOverlay.Indices = {0u, 1u, 2u, 0u, 2u, 3u};
        HeavyOverlay.Commands.push_back(
            plana::render::OverlayDrawCmd{
                .FirstIndex = 0u,
                .IndexCount = 6u,
                .VertexOffset = static_cast<plana::i32>((QuadCount - 1u) * 4u),
                .ScissorX = -20,
                .ScissorY = -15,
                .ScissorWidth = 80u,
                .ScissorHeight = 60u,
                .BindlessTextureIndex = plana::rhi::Device::InvalidBindlessIndex,
            }
        );
        Engine.GetRenderer()->SetOverlayDrawList(std::move(HeavyOverlay));
        REQUIRE(Engine.GetRenderer()->RenderFrame(false));
    }

    const auto Val = Engine.GetRenderer()->GetDevice().GetValidationStats();
    REQUIRE(Val.ErrorCount == 0);
    REQUIRE(Val.WarningCount == 0);

    // Verify Ctrl+S shortcut saves the active scene JSON atomically into VFS content root
    {
        const std::filesystem::path TempDir = std::filesystem::temp_directory_path() / "plana_inspector_ctrl_s_test";
        std::error_code FsErr;
        std::filesystem::remove_all(TempDir, FsErr);
        std::filesystem::create_directories(TempDir / "scenes", FsErr);

        plana::runtime::RuntimeConfig SaveCfg{};
        SaveCfg.InstanceName = "plana-inspector-save-test";
        SaveCfg.Mode = plana::runtime::RuntimeMode::Headless;
        SaveCfg.Graphics = plana::runtime::GraphicsMode::Enabled;
        SaveCfg.EnableGpuValidation = true;
        SaveCfg.ContentRootDir = TempDir.generic_string();
        SaveCfg.InitialScenePath.clear();
        SaveCfg.Window.Width = 320;
        SaveCfg.Window.Height = 240;

        plana::runtime::Runtime SaveEngine;
        REQUIRE(SaveEngine.Initialize(SaveCfg));

        plana::inspector::InspectorSession SaveSession;
        REQUIRE(SaveSession.Initialize(SaveEngine));
        SaveSession.SetScenePath("scenes/saved_via_ctrl_s.scene.json");
        REQUIRE(SaveEngine.StepFrames(1) == 1);
        REQUIRE(SaveSession.GetSavedOperationsCount() == 0ULL);

        SaveSession.InjectSaveShortcutInput();
        REQUIRE(SaveEngine.StepFrames(2) == 2);
        REQUIRE(SaveSession.GetSavedOperationsCount() == 1ULL);
        REQUIRE(std::filesystem::exists(TempDir / "scenes" / "saved_via_ctrl_s.scene.json"));

        SaveSession.Shutdown();
        SaveEngine.Shutdown();
        std::filesystem::remove_all(TempDir, FsErr);
    }

    Engine.Shutdown();
}

#else

TEST_CASE("plana::inspector excluded cleanly under PLANA_HEADLESS_ONLY=ON", "[inspector][m3]") {
    SUCCEED("PLANA_HEADLESS_ONLY=ON excludes Dear ImGui and plana::inspector as required");
}

#endif
