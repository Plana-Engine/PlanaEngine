#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <vector>

#if !defined(PLANA_HEADLESS_ONLY)

#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/devtools/DevToolsApp.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"

namespace {

std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

}  // namespace

TEST_CASE("plana::devtools Dear ImGui docked workspace composites 3D PBR viewport cleanly", "[devtools][m3]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/m3_pbr_showcase.scene.json";
    Config.Window.Width = 960;
    Config.Window.Height = 540;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools composition test");
    }

    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine));
    REQUIRE(Engine.GetRenderer()->IsViewportCompositionMode());

    // Step 3 frames so Docking layout settles, font texture uploads, and 3D PBR viewport renders
    REQUIRE(Engine.StepFrames(3) == 3);
    REQUIRE(Session.GetBuiltFrames() == 3);
    REQUIRE(Engine.GetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);

    // Select a StaticMesh entity and verify SelectionMaskPass + SelectionOutlinePass execute
    plana::world::EntityId MeshEntity{};
    Engine.GetWorld().EachDeterministic<plana::world::StaticMeshComponent>(
        [&](plana::world::EntityId Entity, const plana::world::StaticMeshComponent&) {
            if (!MeshEntity.IsValid()) {
                MeshEntity = Entity;
            }
        }
    );
    REQUIRE(MeshEntity.IsValid());
    Session.SelectEntity(MeshEntity);

    plana::render::ImageRgba8 DevToolsCapture{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(DevToolsCapture, true));
    REQUIRE(DevToolsCapture.Width == 960);
    REQUIRE(DevToolsCapture.Height == 540);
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
            plana::render::OverlayDrawCommand{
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

    const auto Value = Engine.GetRenderer()->GetDevice().GetValidationStats();
    REQUIRE(Value.ErrorCount == 0);
    REQUIRE(Value.WarningCount == 0);

    // Verify Ctrl+S shortcut saves the active scene JSON atomically into VFS content root
    {
        const std::filesystem::path TemporaryDirectory =
            plana::test::MakeUniqueTemporaryPath("plana_devtools_ctrl_s_test");
        std::error_code FsError;
        std::filesystem::remove_all(TemporaryDirectory, FsError);
        std::filesystem::create_directories(TemporaryDirectory / "scenes", FsError);

        plana::runtime::RuntimeConfig SaveConfig{};
        SaveConfig.InstanceName = "plana-devtools-save-test";
        SaveConfig.Mode = plana::runtime::RuntimeMode::Headless;
        SaveConfig.Graphics = plana::runtime::GraphicsMode::Enabled;
        SaveConfig.EnableGpuValidation = true;
        SaveConfig.ContentRootDirectory = TemporaryDirectory.generic_string();
        SaveConfig.InitialScenePath.clear();
        SaveConfig.Window.Width = 320;
        SaveConfig.Window.Height = 240;

        plana::runtime::Runtime SaveEngine;
        REQUIRE(SaveEngine.Initialize(SaveConfig));

        plana::devtools::DevToolsSession SaveSession;
        REQUIRE(SaveSession.Initialize(SaveEngine));
        SaveSession.SetScenePath("engine://scenes/saved_via_ctrl_s.scene.json");
        REQUIRE(SaveEngine.StepFrames(1) == 1);
        REQUIRE(SaveSession.GetSavedOperationsCount() == 0ULL);

        SaveSession.InjectSaveShortcutInput();
        REQUIRE(SaveEngine.StepFrames(2) == 2);
        REQUIRE(SaveSession.GetSavedOperationsCount() == 1ULL);
        REQUIRE(std::filesystem::exists(TemporaryDirectory / "scenes" / "saved_via_ctrl_s.scene.json"));

        SaveSession.Shutdown();
        SaveEngine.Shutdown();
        std::filesystem::remove_all(TemporaryDirectory, FsError);
    }

    Engine.Shutdown();
}

// CI machines may lack the Korean system font, so this names a font that every Windows install has.
TEST_CASE("plana::devtools starts with a glyph font merged into the default UI font", "[devtools][font]") {
    const std::filesystem::path FontPath = "C:/Windows/Fonts/arial.ttf";
    if (!std::filesystem::is_regular_file(FontPath)) {
        SKIP("arial.ttf not found");
    }
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-font-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/m3_pbr_showcase.scene.json";
    Config.Window.Width = 640;
    Config.Window.Height = 360;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools font test");
    }

    plana::devtools::DevToolsConfig SessionConfig{};
    SessionConfig.GlyphFontPath = FontPath.string();
    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine, SessionConfig));
    REQUIRE(Engine.StepFrames(2) == 2);
    REQUIRE(Engine.GetRenderer()->GetLastFrameStats().OverlayDrawCalls > 0u);
}

TEST_CASE("plana::devtools Load Scene menu lists scenes and loads the chosen one", "[devtools][m3]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools-load-scene-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath.clear();
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools Load Scene test");
    }
    Engine.ClearWorldScene("empty");

    plana::devtools::DevToolsSession Session;
    REQUIRE(Session.Initialize(Engine));
    REQUIRE(Session.GetScenePath() == "engine://scenes/untitled.scene.json");
    REQUIRE(Engine.StepFrames(1) == 1);

    // Committed scenes come first (sorted), then gitignored local-only scenes under engine://local/scenes/ (sorted).
    const std::vector<std::string> Scenes = Session.ListLoadableScenes();
    const auto IsLocal = [](const std::string& Path) {
        return Path.starts_with("engine://local/scenes/");
    };
    const auto LocalBegin = std::ranges::find_if(Scenes, IsLocal);
    REQUIRE(std::is_sorted(Scenes.begin(), LocalBegin));
    REQUIRE(std::is_sorted(LocalBegin, Scenes.end()));
    REQUIRE(std::all_of(Scenes.begin(), LocalBegin, [](const std::string& Path) {
        return Path.starts_with("engine://scenes/");
    }));
    REQUIRE(std::all_of(LocalBegin, Scenes.end(), IsLocal));
    const std::string Chosen = "engine://scenes/m3_pbr_showcase.scene.json";
    REQUIRE(std::ranges::find(Scenes, Chosen) != Scenes.end());
    REQUIRE(std::ranges::find(Scenes, "engine://scenes/default_sandbox.scene.json") != Scenes.end());
    if (std::filesystem::exists(
            GetContentDirectory() / "local" / "scenes" / "zzz_belle" / "zzz_belle_full.scene.json"
        )) {
        REQUIRE(std::ranges::find(Scenes, "engine://local/scenes/zzz_belle/zzz_belle_full.scene.json") != Scenes.end());
    }

    std::string Error;
    REQUIRE(Session.LoadScene(Chosen, Error));
    REQUIRE(Session.GetScenePath() == Chosen);
    REQUIRE(!Session.GetSelectedEntity().IsValid());
    REQUIRE(Engine.StepFrames(1) == 1);
    plana::usize MeshCount = 0;
    Engine.GetWorld().EachDeterministic<plana::world::StaticMeshComponent>(
        [&](plana::world::EntityId, const plana::world::StaticMeshComponent&) {
            ++MeshCount;
        }
    );
    REQUIRE(MeshCount > 0u);

    // A failed load keeps the current scene and save path
    REQUIRE(!Session.LoadScene("engine://scenes/does_not_exist.scene.json", Error));
    REQUIRE(!Error.empty());
    REQUIRE(Session.GetScenePath() == Chosen);
    REQUIRE(!Session.LoadScene("", Error));

    Session.Shutdown();
    Engine.Shutdown();
}

#else

TEST_CASE("plana::devtools excluded cleanly under PLANA_HEADLESS_ONLY=ON", "[devtools][m3]") {
    SUCCEED("PLANA_HEADLESS_ONLY=ON excludes Dear ImGui and plana::devtools as required");
}

#endif
