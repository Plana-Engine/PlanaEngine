#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestGpu.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/core/Log.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/rhi/RhiTypes.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] runtime::RuntimeConfig MakeShowcaseConfig(std::string_view SceneName, u32 Width, u32 Height) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m6-character-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = std::string(PLANA_TEST_SCENE_DIR "/") + std::string(SceneName) + ".scene.json";
    Config.Window.Width = Width;
    Config.Window.Height = Height;
    return Config;
}

[[nodiscard]] bool GraphHasPass(const render::Renderer& TargetRenderer, std::string_view PassName) {
    const nlohmann::json GraphJson = TargetRenderer.GetLastRenderGraph().Inspect();
    if (!GraphJson.contains("scheduled_passes")) {
        return false;
    }
    for (const auto& PassEntry : GraphJson["scheduled_passes"]) {
        if (PassEntry.contains("name") && PassEntry["name"].get<std::string>() == PassName) {
            return true;
        }
    }
    return false;
}

}  // namespace

TEST_CASE("M6 Exit Gate: close-up character schedules every Toon / post pass with VVL=0", "[render][toon][m6]") {
    // Lighting / shading pixels are guarded by the look-dev goldens (TestLookDevScenes.cpp); this checks the passes.
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeShowcaseConfig("m6_character_closeup", 320, 240))) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless M6 pass test");
    }
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // 1. Every M6 character / post pass is scheduled by RenderGraph v2.
    CHECK(GraphHasPass(*TargetRenderer, "DepthStencilPrepass"));
    CHECK(GraphHasPass(*TargetRenderer, "CharacterOutlinePass"));
    CHECK(GraphHasPass(*TargetRenderer, "ToonSeeThroughPass"));
    CHECK(GraphHasPass(*TargetRenderer, "BloomPrefilterPass"));
    CHECK(GraphHasPass(*TargetRenderer, "BloomUpsamplePass_0"));
    CHECK(GraphHasPass(*TargetRenderer, "BokehDepthOfFieldPass"));
    // The character_closeup profile turns screen-space AO on.
    CHECK(GraphHasPass(*TargetRenderer, "ScreenOcclusionPass"));
    CHECK(GraphHasPass(*TargetRenderer, "ScreenOcclusionDenoisePass"));

    const render::RenderFrameStats& Stats = TargetRenderer->GetLastFrameStats();
    CHECK(Stats.ToonInstances > 0u);
    CHECK(Stats.OutlineInstances > 0u);
    CHECK(Stats.HairStencilInstances > 0u);
    CHECK(Stats.SeeThroughDraws > 0u);
    CHECK(Stats.BloomMipsRendered >= 2u);
    CHECK(Stats.DepthPrepassRendered);
    CHECK(Stats.ScreenOcclusionRendered);
    CHECK(Stats.DepthOfFieldRendered);
    CHECK(Stats.ColorGradingApplied);

    const nlohmann::json RendererInspect = TargetRenderer->Inspect();
    REQUIRE(RendererInspect.contains("toon"));
    CHECK(RendererInspect["toon"]["prepass_target_valid"].get<bool>());
    CHECK(RendererInspect["toon"]["color_lut_size"].get<u32>() == 0u);  // character profiles grade without a LUT

    // 2. Vulkan Validation Layers: zero errors / warnings (stencil prepass, feedback-free reads).
    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "Toon visualization modes show raw Toon terms without exposure or post effects",
    "[render][toon][visualization]"
) {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeShowcaseConfig("m6_character_closeup", 320, 240))) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Toon visualization mode test");
    }
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // Share of pixels whose color passes Pick.
    const auto PixelShare = [](const render::ImageRgba8& Image, const auto& Pick) {
        usize Hits = 0;
        const usize Count = usize{Image.Width} * Image.Height;
        for (usize Index = 0; Index < Count; ++Index) {
            const int R = Image.Pixels[Index * 4u + 0u];
            const int G = Image.Pixels[Index * 4u + 1u];
            const int B = Image.Pixels[Index * 4u + 2u];
            if (Pick(R, G, B)) {
                ++Hits;
            }
        }
        return static_cast<double>(Hits) / static_cast<double>(Count);
    };

    std::string PatchError;
    for (const std::string_view View : {"ToonRamp", "ToonShadow", "ToonFaceSdf", "PartRole"}) {
        INFO("visualization_mode " << View);
        REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"visualization_mode", View}}, PatchError));
        REQUIRE(Engine.StepFrames(3) == 3ULL);

        // The close-up profile enables DoF, bloom and color grading; data views drop all three.
        CHECK_FALSE(GraphHasPass(*TargetRenderer, "BokehDepthOfFieldPass"));
        CHECK_FALSE(GraphHasPass(*TargetRenderer, "BloomPrefilterPass"));
        CHECK_FALSE(TargetRenderer->GetLastFrameStats().ColorGradingApplied);

        if (View == "PartRole") {
            render::ImageRgba8 Captured{};
            REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
            REQUIRE(Captured.IsValid());
            // Hair is purple (0.6, 0.3, 1.0): blue strongest, red clearly above green.
            const auto IsPurple = [](int R, int G, int B) {
                return B > R + 15 && R > G + 30;
            };
            const double Purple = PixelShare(Captured, IsPurple);
            INFO("purple (Hair) pixel share " << Purple);
            CHECK(Purple > 0.01);

            // A live material.patch reaches the next frame: the framed heroine's Hair materials turn Cloth
            // (green), so the purple share collapses; resetting brings it back.
            std::vector<std::string> HairPaths;
            for (int Slot = 0; Slot < 64; ++Slot) {
                const std::string Path = "vroid_sample_a/mat_" + std::to_string(Slot);
                nlohmann::json Inspected;
                std::string InspectError;
                if (!Engine.InspectMaterials(Path, Inspected, InspectError)) {
                    break;
                }
                if (Inspected["materials"][0]["values"]["role"] == "Hair") {
                    HairPaths.push_back(Path);
                }
            }
            REQUIRE_FALSE(HairPaths.empty());
            nlohmann::json PatchResult;
            for (const std::string& Path : HairPaths) {
                REQUIRE(Engine.PatchMaterial(Path, {{"role", "Cloth"}}, PatchResult, PatchError));
            }
            REQUIRE(Engine.StepFrames(3) == 3ULL);
            REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
            const double PurpleAfter = PixelShare(Captured, IsPurple);
            INFO("purple share with the hair patched to Cloth " << PurpleAfter);
            CHECK(PurpleAfter < Purple * 0.5);

            CHECK(Engine.ResetMaterialOverrides({}) == static_cast<u32>(HairPaths.size()));
            REQUIRE(Engine.StepFrames(3) == 3ULL);
            REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
            CHECK(PixelShare(Captured, IsPurple) > Purple * 0.9);
        }
    }

    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"visualization_mode", "Lit"}}, PatchError));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(GraphHasPass(*TargetRenderer, "BokehDepthOfFieldPass"));
    CHECK(GraphHasPass(*TargetRenderer, "BloomPrefilterPass"));

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "M6 Toon look profiles drive RenderScene extraction, disable cleanly, and hot-patch through the tuning registry",
    "[render][toon][tuning][m6]"
) {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeShowcaseConfig("m6_character_closeup", 320, 240))) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless M6 tuning test");
    }
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    // 1. Shipped config profiles were loaded and selected by EnvironmentComponent.
    CHECK(Engine.GetTuningRegistry().HasDomain("toon"));
    CHECK(Engine.GetTuningRegistry().HasDomain("postprocess"));
    CHECK(Engine.GetToonLook().HasProfile("closeup"));
    CHECK(Engine.GetToonLook().HasProfile("daylight"));
    CHECK(Engine.GetPostProcessLook().HasProfile("character_closeup"));

    render::RenderScene Scene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(Scene.PostProcess.DepthOfField.Enabled);
    CHECK(Scene.PostProcess.Bloom.Enabled);
    CHECK(Scene.PostProcess.ColorGrading.Enabled);
    // Character profiles grade with tints + saturation only: a LUT and extra contrast pushed sunlit toon skin
    // past white under the Neutral tone mapper.
    CHECK(Scene.PostProcess.ColorGrading.LutSize == 0u);
    CHECK(Scene.PostProcess.ColorGrading.Contrast == Catch::Approx(1.0f));
    CHECK(Scene.PostProcess.ColorGrading.Saturation == Catch::Approx(1.06f));
    CHECK(Scene.Toon.Shading.OutlineWidthPixels == Catch::Approx(2.0f));

    // 2. Humanoid head bone feeds the Toon face frame of every skinned part.
    bool FoundFaceFrame = false;
    for (const render::RenderObject& Object : Scene.Objects) {
        if (Object.HasSkinning && Object.HasFaceFrame) {
            FoundFaceFrame = true;
            CHECK(glm::length(Object.FaceForward) == Catch::Approx(1.0f).margin(0.05f));
            CHECK(Object.FaceForward.z > 0.5f);  // Heroine faces +Z in the showcase.
            CHECK(Object.FaceCenterWorld.Y > 1.0);
        }
    }
    CHECK(FoundFaceFrame);

    // 3. Zero-restart tuning.patch through the registry: outline + rim + see-through off.
    nlohmann::json PatchResult;
    std::string PatchError;
    const nlohmann::json ToonPatch{
        {"profiles",
         {{"closeup",
           {{"shading_outline_enabled", false},
            {"shading_see_through_enabled", false},
            {"shading_rim_strength", 0.0}}}}},
    };
    REQUIRE(Engine.GetTuningRegistry().PatchDomain("toon", ToonPatch, PatchResult, PatchError));
    const nlohmann::json PostPatch{
        {"profiles", {{"character_closeup", {{"dof_enabled", false}, {"bloom_enabled", false}}}}},
    };
    REQUIRE(Engine.GetTuningRegistry().PatchDomain("postprocess", PostPatch, PatchResult, PatchError));
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    CHECK_FALSE(GraphHasPass(*TargetRenderer, "CharacterOutlinePass"));
    CHECK_FALSE(GraphHasPass(*TargetRenderer, "ToonSeeThroughPass"));
    CHECK_FALSE(GraphHasPass(*TargetRenderer, "BokehDepthOfFieldPass"));
    CHECK_FALSE(GraphHasPass(*TargetRenderer, "BloomPrefilterPass"));
    CHECK(TargetRenderer->GetLastFrameStats().OutlineInstances == 0u);

    // 4. Invalid patches are rejected atomically.
    const u64 RevisionBefore = Engine.GetToonLook().GetRevision();
    const nlohmann::json BadPatch{{"profiles", {{"closeup", {{"shading_outline_width_pixels", -4.0}}}}}};
    CHECK_FALSE(Engine.GetTuningRegistry().PatchDomain("toon", BadPatch, PatchResult, PatchError));
    CHECK(Engine.GetToonLook().GetRevision() == RevisionBefore);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "M6 camera lens: TrackTarget focus follows the humanoid face with a smoothed focus pull",
    "[runtime][camera][focus][m6]"
) {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config = MakeShowcaseConfig("m6_character_closeup", 64, 64);
    Config.Graphics = runtime::GraphicsMode::Disabled;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId CameraEntity = WorldRef.FindEntityByName("ShowcaseCamera");
    const world::EntityId HeroEntity = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(CameraEntity.IsValid());
    REQUIRE(HeroEntity.IsValid());
    auto* Camera = WorldRef.TryGet<world::CameraComponent>(CameraEntity);
    auto* CameraTransform = WorldRef.TryGet<world::TransformComponent>(CameraEntity);
    REQUIRE(Camera != nullptr);
    REQUIRE(CameraTransform != nullptr);

    // 1. The shipped close-up scene tracks the heroine: focus sits on her face, not at a fixed value.
    REQUIRE(Camera->FocusMode == world::CameraFocusMode::TrackTarget);
    const f32 Focus0 = Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM;
    CHECK(Focus0 > 0.55f);
    CHECK(Focus0 < 0.95f);
    CHECK(Camera->CurrentFocusDistanceM == Catch::Approx(Focus0));

    // 2. Default is an instant snap (free cameras must never lag): move 0.25 m back and forth.
    CHECK(Camera->FocusSmoothingSpeed == Catch::Approx(0.0f));
    const core::Vec3 Nudge = -glm::normalize(CameraTransform->GetForward()) * 0.25f;
    CameraTransform->Position.X += static_cast<f64>(Nudge.x);
    CameraTransform->Position.Y += static_cast<f64>(Nudge.y);
    CameraTransform->Position.Z += static_cast<f64>(Nudge.z);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(
        Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM ==
        Catch::Approx(Focus0 + 0.25f).margin(0.01f)
    );
    CameraTransform->Position.X -= static_cast<f64>(Nudge.x);
    CameraTransform->Position.Y -= static_cast<f64>(Nudge.y);
    CameraTransform->Position.Z -= static_cast<f64>(Nudge.z);
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    // Optional rack focus: pull the camera 1 m straight back, the focus eases, then settles.
    Camera->FocusSmoothingSpeed = 8.0f;
    const core::Vec3 Back = -glm::normalize(CameraTransform->GetForward());
    CameraTransform->Position.X += static_cast<f64>(Back.x);
    CameraTransform->Position.Y += static_cast<f64>(Back.y);
    CameraTransform->Position.Z += static_cast<f64>(Back.z);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const f32 FocusMid = Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM;
    CHECK(FocusMid > Focus0 + 0.01f);
    CHECK(FocusMid < Focus0 + 0.90f);
    REQUIRE(Engine.StepFrames(120) == 120ULL);
    const f32 FocusSettled =
        Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM;
    CHECK(FocusSettled == Catch::Approx(Focus0 + 1.0f).margin(0.03f));

    // 3. Lens values come from the camera component.
    Camera->ApertureFStop = 4.0f;
    Camera->SensorHeightMm = 36.0f;
    const render::RenderScene LensScene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(LensScene.PostProcess.DepthOfField.ApertureFStop == Catch::Approx(4.0f));
    CHECK(LensScene.PostProcess.DepthOfField.SensorHeightMm == Catch::Approx(36.0f));

    // 4. A missing target falls back to the manual distance; Manual mode snaps without smoothing.
    Camera->FocusTargetUuid = core::Uuid::FromName("m6-missing-focus-target");
    Camera->FocusDistanceM = 3.0f;
    Camera->FocusSmoothingSpeed = 0.0f;
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(
        Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM ==
        Catch::Approx(3.0f)
    );
    Camera->FocusMode = world::CameraFocusMode::Manual;
    Camera->FocusDistanceM = 1.25f;
    CHECK(
        Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM ==
        Catch::Approx(1.25f)
    );

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("material.get / material.patch / material.reset override cooked looks live", "[runtime][toon][material]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config = MakeShowcaseConfig("m6_character_closeup", 64, 64);
    Config.Graphics = runtime::GraphicsMode::Disabled;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    std::string Error;

    // 1. A model name lists the materials its meshes use, in the cook.json vocabulary.
    nlohmann::json Listed;
    REQUIRE(Engine.InspectMaterials("toon_test_kit", Listed, Error));
    REQUIRE(Listed["materials"].size() >= 7u);
    nlohmann::json Cloth;
    for (const nlohmann::json& Entry : Listed["materials"]) {
        if (Entry["path"] == "toon_test_kit/mat_5") {
            Cloth = Entry;
        }
    }
    REQUIRE(Cloth.is_object());
    CHECK(Cloth["source_name"] == "Kit_Tops_CLOTH");
    CHECK(Cloth["overridden"] == false);
    CHECK(Cloth["values"]["role"] == "Cloth");
    CHECK(Cloth["values"]["shading_model"] == "Toon");

    // 2. A patch keeps unnamed fields, reports only the changed ones as a ready cook.json rule, and reaches the
    //    render scene.
    nlohmann::json Patched;
    REQUIRE(Engine.PatchMaterial(
        "toon_test_kit/mat_5",
        {{"role", "Hair"}, {"toon_params", nlohmann::json::array({0.5})}},
        Patched,
        Error
    ));
    CHECK(Patched["values"]["role"] == "Hair");
    CHECK(Patched["values"]["toon_params"] == nlohmann::json{0.5, 1.0, 1.0, 1.0});
    CHECK(
        Patched["cook_json_rule"] ==
        nlohmann::json{{"name", "Kit_Tops_CLOTH"}, {"role", "Hair"}, {"toon_params", {0.5, 1.0, 1.0, 1.0}}}
    );
    const render::RenderScene Scene = Engine.BuildWorldRenderScene();
    REQUIRE(Scene.MaterialOverrides != nullptr);
    const auto Found = Scene.MaterialOverrides->find("toon_test_kit/mat_5");
    REQUIRE(Found != Scene.MaterialOverrides->end());
    CHECK(Found->second.PartRole == asset::MaterialPartRole::Hair);

    // A second patch builds on the first.
    REQUIRE(Engine.PatchMaterial("toon_test_kit/mat_5", {{"outline", false}}, Patched, Error));
    CHECK(Patched["values"]["role"] == "Hair");
    CHECK(Patched["values"]["outline"] == false);

    // 3. Bad input changes nothing.
    CHECK_FALSE(
        Engine.PatchMaterial("toon_test_kit/mat_5", {{"base_color", nlohmann::json::array({1.0})}}, Patched, Error)
    );
    CHECK_FALSE(Engine.PatchMaterial("toon_test_kit/mat_5", {{"role", "Tail"}}, Patched, Error));
    CHECK_FALSE(Engine.PatchMaterial("toon_test_kit/mat_5", {{"toon_params", {1, 2, 3, 4, 5}}}, Patched, Error));
    CHECK_FALSE(Engine.PatchMaterial("toon_test_kit/no_such_mat", {{"role", "Hair"}}, Patched, Error));
    REQUIRE(Engine.InspectMaterials("toon_test_kit/mat_5", Listed, Error));
    CHECK(Listed["materials"][0]["overridden"] == true);
    CHECK(Listed["materials"][0]["values"]["role"] == "Hair");
    CHECK(Listed["materials"][0]["values"]["outline"] == false);
    CHECK(Listed["materials"][0]["cooked"]["role"] == "Cloth");

    // 4. Reset drops the override; a scene extracted before keeps its own snapshot.
    CHECK(Engine.ResetMaterialOverrides("toon_test_kit/mat_5") == 1u);
    CHECK(Engine.ResetMaterialOverrides({}) == 0u);
    CHECK(Engine.BuildWorldRenderScene().MaterialOverrides == nullptr);
    CHECK(Scene.MaterialOverrides->contains("toon_test_kit/mat_5"));

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("M6 cooked Toon materials carry part roles, LUT textures, and outline normals", "[asset][cooker][toon][m6]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config = MakeShowcaseConfig("m6_character_closeup", 64, 64);
    Config.Graphics = runtime::GraphicsMode::Disabled;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    asset::AssetManager& Assets = Engine.GetAssetManager();

    const auto LoadMaterial = [&Assets](std::string_view Path) {
        return Assets.GetMaterial(Assets.LoadMaterialSync(Path));
    };

    // toon_test_kit material order matches scripts/build_m6_toon_kit.py MATERIALS.
    const asset::MaterialAssetPtr Face = LoadMaterial("toon_test_kit/mat_0");
    REQUIRE(Face != nullptr);
    CHECK(Face->Description.ShadingModel == asset::ShadingModelId::Toon);
    CHECK(Face->Description.PartRole == asset::MaterialPartRole::Face);
    CHECK_FALSE(Face->FaceSdfTexturePath.empty());

    const asset::MaterialAssetPtr Hair = LoadMaterial("toon_test_kit/mat_2");
    REQUIRE(Hair != nullptr);
    CHECK(Hair->Description.PartRole == asset::MaterialPartRole::Hair);

    const asset::MaterialAssetPtr Eye = LoadMaterial("toon_test_kit/mat_3");
    REQUIRE(Eye != nullptr);
    CHECK(Eye->Description.PartRole == asset::MaterialPartRole::Eye);
    CHECK((Eye->Description.ToonFlags & asset::MaterialToonFlags::EyeParallax) != 0u);

    const asset::MaterialAssetPtr Brow = LoadMaterial("toon_test_kit/mat_4");
    REQUIRE(Brow != nullptr);
    CHECK(Brow->Description.PartRole == asset::MaterialPartRole::Brow);
    CHECK(Brow->Description.AlphaMode == asset::MaterialAlphaMode::Blend);

    const asset::MaterialAssetPtr Cloth = LoadMaterial("toon_test_kit/mat_5");
    REQUIRE(Cloth != nullptr);
    CHECK(Cloth->Description.PartRole == asset::MaterialPartRole::Cloth);
    CHECK_FALSE(Cloth->RampTexturePath.empty());
    CHECK(Cloth->Description.OutlineColor[3] == Catch::Approx(1.0f));

    const asset::MaterialAssetPtr Metal = LoadMaterial("toon_test_kit/mat_6");
    REQUIRE(Metal != nullptr);
    CHECK(Metal->Description.PartRole == asset::MaterialPartRole::Metal);
    CHECK_FALSE(Metal->MatCapTexturePath.empty());
    CHECK(Metal->Description.ToonParams[0] == Catch::Approx(0.6f));

    // Toon meshes carry the smoothed outline normal stream (hair additionally keeps COLOR_0).
    const asset::MeshAssetPtr HairMesh = Assets.GetMesh(Assets.LoadMeshSync("toon_test_kit/mesh_2"));
    REQUIRE(HairMesh != nullptr);
    CHECK((HairMesh->Header.VertexFlags & asset::MeshVertexFlags::HasOutlineNormal) != 0u);
    CHECK((HairMesh->Header.VertexFlags & asset::MeshVertexFlags::HasColor0) != 0u);
    CHECK(HairMesh->ExtraVertices.size() == HairMesh->Vertices.size());

    // VRoid sample: MToon materials get roles inferred from VRoid material names + MToon shade color.
    u32 VroidHair = 0;
    u32 VroidFace = 0;
    u32 VroidEye = 0;
    u32 VroidBrow = 0;
    u32 VroidShadeColor = 0;
    for (u32 MaterialIndex = 0; MaterialIndex < 17u; ++MaterialIndex) {
        const asset::MaterialAssetPtr Material = LoadMaterial("vroid_sample_a/mat_" + std::to_string(MaterialIndex));
        REQUIRE(Material != nullptr);
        CHECK(Material->Description.ShadingModel == asset::ShadingModelId::Toon);
        VroidHair += (Material->Description.PartRole == asset::MaterialPartRole::Hair) ? 1u : 0u;
        VroidFace += (Material->Description.PartRole == asset::MaterialPartRole::Face) ? 1u : 0u;
        VroidEye += (Material->Description.PartRole == asset::MaterialPartRole::Eye) ? 1u : 0u;
        VroidBrow += (Material->Description.PartRole == asset::MaterialPartRole::Brow) ? 1u : 0u;
        VroidShadeColor +=
            ((Material->Description.ToonFlags & asset::MaterialToonFlags::HasShadeColor) != 0u) ? 1u : 0u;
    }
    CHECK(VroidHair == 4u);
    CHECK(VroidFace == 1u);
    CHECK(VroidEye == 4u);
    CHECK(VroidBrow == 3u);
    CHECK(VroidShadeColor > 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("M6 cooker part-role inference, octahedral encoding, and welded outline normals", "[cooker][toon][m6]") {
    using asset::MaterialPartRole;
    CHECK(cooker::InferMaterialPartRole("F00_000_00_Face_00_SKIN") == MaterialPartRole::Face);
    CHECK(cooker::InferMaterialPartRole("F00_000_00_Body_00_SKIN") == MaterialPartRole::Skin);
    CHECK(cooker::InferMaterialPartRole("F00_000_00_FaceMouth_00_FACE") == MaterialPartRole::Skin);
    CHECK(cooker::InferMaterialPartRole("F00_000_00_FaceBrow_00_FACE") == MaterialPartRole::Brow);
    CHECK(cooker::InferMaterialPartRole("F00_000_00_FaceEyelash_00_FACE") == MaterialPartRole::Brow);
    CHECK(cooker::InferMaterialPartRole("F00_000_00_EyeIris_00_EYE") == MaterialPartRole::Eye);
    CHECK(cooker::InferMaterialPartRole("F00_000_00_EyeHighlight_00_EYE") == MaterialPartRole::Eye);
    CHECK(cooker::InferMaterialPartRole("F00_000_Hair_00_HAIR_03") == MaterialPartRole::Hair);
    CHECK(cooker::InferMaterialPartRole("F00_006_01_Tops_01_CLOTH") == MaterialPartRole::Cloth);
    CHECK(cooker::InferMaterialPartRole("belt_buckle_metal") == MaterialPartRole::Metal);
    CHECK(cooker::InferMaterialPartRole("Concrete") == MaterialPartRole::None);

    // Octahedral round trip stays within unorm16 quantization error for all hemispheres.
    for (const core::Vec3& Direction :
         {core::Vec3{0.0f, 1.0f, 0.0f},
          core::Vec3{0.0f, 0.0f, -1.0f},
          core::Vec3{-0.3f, -0.8f, 0.52f},
          core::Vec3{0.6f, 0.5f, -0.62f}}) {
        const core::Vec3 Unit = glm::normalize(Direction);
        const core::Vec3 Decoded = cooker::DecodeOctahedralNormal(cooker::EncodeOctahedralNormal(Unit));
        CHECK(glm::dot(Unit, Decoded) > 0.9999f);
    }

    // Two quads meeting at a hard 90 degree edge with split (duplicated) edge vertices: the welded
    // smoothed normal on the shared edge is the bisector, while face normals stay untouched.
    cooker::RawMeshCookInput Mesh{};
    const auto AddVertex = [&Mesh](const core::Vec3& Position, const core::Vec3& Normal) {
        asset::PbrStaticVertex Vertex{};
        Vertex.Position = {Position.x, Position.y, Position.z};
        Vertex.Normal = {Normal.x, Normal.y, Normal.z};
        Mesh.Vertices.push_back(Vertex);
    };
    // Top quad (+Y) : y = 0 plane, x in [0, 1], z in [0, 1]
    AddVertex({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    AddVertex({1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    AddVertex({1.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f});
    AddVertex({0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f});
    // Front quad (+Z) : z = 1 plane, sharing the edge (0,0,1)-(1,0,1)
    AddVertex({0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f});
    AddVertex({1.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f});
    AddVertex({1.0f, -1.0f, 1.0f}, {0.0f, 0.0f, 1.0f});
    AddVertex({0.0f, -1.0f, 1.0f}, {0.0f, 0.0f, 1.0f});
    Mesh.Indices = {0, 2, 1, 0, 3, 2, 4, 6, 5, 4, 7, 6};
    Mesh.Submeshes.push_back(cooker::RawSubmeshInput{.FirstIndex = 0, .IndexCount = 12, .MaterialSlot = 0});

    cooker::ComputeSmoothedOutlineNormals(Mesh);
    CHECK((Mesh.VertexFlags & asset::MeshVertexFlags::HasOutlineNormal) != 0u);
    CHECK((Mesh.VertexFlags & asset::MeshVertexFlags::HasExtraStream) != 0u);
    REQUIRE(Mesh.ExtraVertices.size() == Mesh.Vertices.size());

    const core::Vec3 Bisector = glm::normalize(core::Vec3{0.0f, 1.0f, 1.0f});
    for (const usize EdgeVertex : {usize{2}, usize{3}, usize{4}, usize{5}}) {
        const core::Vec3 Smoothed = cooker::DecodeOctahedralNormal(Mesh.ExtraVertices[EdgeVertex].CustomFlags);
        CHECK(glm::dot(Smoothed, Bisector) > 0.999f);
    }
    const core::Vec3 TopCorner = cooker::DecodeOctahedralNormal(Mesh.ExtraVertices[0].CustomFlags);
    CHECK(TopCorner.y > 0.999f);
    CHECK(Mesh.Vertices[2].Normal[1] == Catch::Approx(1.0f));  // Shading normals are not modified.
}

TEST_CASE("M6 look tuning stores validate, patch atomically, and parse .cube 3D LUTs", "[runtime][tuning][toon][m6]") {
    runtime::ToonLookStore Toon;
    std::string Error;
    const u64 Revision0 = Toon.GetRevision();
    REQUIRE(Toon.PatchFromJson(
        nlohmann::json{{"shading_rim_strength", 0.9}, {"shading_outline_dark_tint", {0.1, 0.2, 0.3}}},
        Error
    ));
    CHECK(Toon.GetRevision() > Revision0);
    CHECK(Toon.GetProfile("").Shading.RimStrength == Catch::Approx(0.9f));
    REQUIRE(Toon.PatchFromJson(
        nlohmann::json{{"shading_indirect_max_saturation", 0.3}, {"shading_indirect_max_value_ratio", 1.5}},
        Error
    ));
    CHECK(Toon.GetProfile("").Shading.IndirectMaxSaturation == Catch::Approx(0.3f));
    CHECK(Toon.GetProfile("").Shading.IndirectMaxValueRatio == Catch::Approx(1.5f));
    CHECK(Toon.GetProfile("missing_profile").Shading.RimStrength == Catch::Approx(0.9f));

    // Rejected patch leaves the store untouched (range validation + unknown keys).
    const u64 Revision1 = Toon.GetRevision();
    CHECK_FALSE(Toon.PatchFromJson(nlohmann::json{{"ramp_skin_shadow_threshold", 1.5}}, Error));
    CHECK_FALSE(Toon.PatchFromJson(nlohmann::json{{"shading_indirect_max_saturation", 1.5}}, Error));
    CHECK_FALSE(Toon.PatchFromJson(nlohmann::json{{"shading_self_shadow_skip_m", -0.1}}, Error));
    CHECK_FALSE(Toon.PatchFromJson(nlohmann::json{{"shading_light_max", 0.0}}, Error));
    CHECK_FALSE(Toon.PatchFromJson(nlohmann::json{{"shading_rim_light_facing", 1.5}}, Error));
    CHECK_FALSE(Toon.PatchFromJson(
        nlohmann::json{{"shading_indirect_min_value_ratio", 1.5}, {"shading_indirect_max_value_ratio", 1.0}},
        Error
    ));
    CHECK_FALSE(Toon.PatchFromJson(nlohmann::json{{"profiles", {{"x", {{"NotAField", 1}}}}}}, Error));
    CHECK_FALSE(Toon.PatchFromJson(nlohmann::json{{"schema_version", 1}, {"bogus_key", 1}}, Error));
    CHECK(Toon.GetRevision() == Revision1);
    CHECK_FALSE(Toon.HasProfile("x"));

    // Ramp rows map onto the 8 part-role atlas rows.
    const render::RenderToonSettings Settings = Toon.GetProfile("").ToRenderSettings(Toon.GetRevision());
    CHECK(Settings.RampRevision == Toon.GetRevision());
    CHECK(
        Settings.RampRows[static_cast<usize>(asset::MaterialPartRole::Face)].ShadowTint.x ==
        Catch::Approx(Toon.GetProfile("").RampSkin.ShadowTint.x)
    );
    CHECK(
        Settings.RampRows[static_cast<usize>(asset::MaterialPartRole::Hair)].ShadowThreshold ==
        Catch::Approx(Toon.GetProfile("").RampHair.ShadowThreshold)
    );

    // JSON round trip preserves every profile.
    runtime::ToonLookStore Reloaded;
    REQUIRE(Reloaded.LoadFromJson(Toon.ToJson(), Error));
    CHECK(Reloaded.ToJson() == Toon.ToJson());

    runtime::PostProcessLookStore Post;
    REQUIRE(Post.PatchFromJson(
        nlohmann::json{
            {"profiles",
             {{"cine",
               {{"exposure_compensation_ev", 0.75},
                {"dof_enabled", true},
                {"dof_max_coc_radius_pixels", 10.0},
                {"bloom_mip_count", 4},
                {"ao_enabled", true},
                {"ao_radius_m", 0.5}}}}}
        },
        Error
    ));
    CHECK(Post.GetProfile("cine").DofEnabled);
    CHECK_FALSE(Post.GetProfile("default").DofEnabled);
    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"bloom_mip_count", 9}}, Error));
    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"mid_highlight_pivot", 0.1}}, Error));
    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"ao_slice_count", 0}}, Error));
    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"ao_radius_m", 0.0}}, Error));
    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"exposure_compensation_ev", 9.0}}, Error));

    render::RenderPostProcessSettings Applied{};
    Applied.ExposureCompensationEv = 0.5f;  // The engine-wide value; the profile adds to it.
    Post.GetProfile("cine").ApplyTo(Applied);
    CHECK(Applied.ExposureCompensationEv == Catch::Approx(1.25f));
    CHECK(Applied.DepthOfField.Enabled);
    CHECK(Applied.DepthOfField.MaxCocRadiusPixels == Catch::Approx(10.0f));
    // Lens state is owned by world::CameraComponent, so focus keys are rejected as unknown fields.
    CHECK_FALSE(Post.PatchFromJson(nlohmann::json{{"DofFocusDistanceM", 1.0}}, Error));
    CHECK(Applied.Bloom.MipCount == 4u);
    CHECK(Applied.AmbientOcclusion.Enabled);
    CHECK(Applied.AmbientOcclusion.RadiusM == Catch::Approx(0.5f));

    // .cube parsing: 2x2x2 LUT with comments, a title, and a custom domain.
    const std::string Cube =
        "# test\nTITLE \"t\"\nLUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 2 2 2\n"
        "0 0 0\n2 0 0\n0 2 0\n2 2 0\n0 0 2\n2 0 2\n0 2 2\n2 2 2\n";
    u32 LutSize = 0;
    std::vector<u8> Strip;
    REQUIRE(runtime::ParseCubeLutToStrip(Cube, LutSize, Strip, Error));
    CHECK(LutSize == 2u);
    REQUIRE(Strip.size() == usize{32});
    // Strip layout: X = B * Size + R, Y = G. Texel (R=1, G=0, B=1) lives at x = 3, y = 0.
    CHECK(Strip[3u * 4u + 0u] == 255u);
    CHECK(Strip[3u * 4u + 1u] == 0u);
    CHECK(Strip[3u * 4u + 2u] == 255u);
    // Texel (R=0, G=1, B=0) lives at x = 0, y = 1 (row stride = Size * Size = 4 texels).
    CHECK(Strip[4u * 4u + 0u] == 0u);
    CHECK(Strip[4u * 4u + 1u] == 255u);
    CHECK(Strip[4u * 4u + 2u] == 0u);

    CHECK_FALSE(runtime::ParseCubeLutToStrip("LUT_3D_SIZE 2\n0 0 0\n", LutSize, Strip, Error));
    CHECK_FALSE(runtime::ParseCubeLutToStrip("LUT_1D_SIZE 4\n0 0 0\n", LutSize, Strip, Error));
    CHECK_FALSE(runtime::ParseCubeLutToStrip("LUT_3D_SIZE 2\n0 0 zero\n", LutSize, Strip, Error));
    CHECK_FALSE(runtime::ParseCubeLutToStrip("0 0 0\n", LutSize, Strip, Error));
}

TEST_CASE("M6 RHI exposes the combined depth/stencil format and stencil pipeline state", "[rhi][stencil][m6]") {
    CHECK(rhi::IsDepthFormat(rhi::Format::D32FloatS8Uint));
    CHECK(rhi::HasStencilAspect(rhi::Format::D32FloatS8Uint));
    CHECK_FALSE(rhi::HasStencilAspect(rhi::Format::D32Float));
    CHECK(std::string_view(rhi::FormatToString(rhi::Format::D32FloatS8Uint)) == "D32FloatS8Uint");

    const rhi::GraphicsPipelineDescription Default{};
    CHECK_FALSE(Default.Stencil.Enable);
    CHECK(Default.Stencil.ReadMask == 0xFFu);

    rhi::Device Device;
    rhi::DeviceConfig Config{};
    Config.ApplicationName = "plana-m6-stencil-test";
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    if (!Device.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping stencil target creation");
    }
    const rhi::TextureHandle Target = Device.CreateTexture(
        rhi::TextureDescription{
            .Width = 64,
            .Height = 64,
            .PixelFormat = rhi::Format::D32FloatS8Uint,
            .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "StencilTestTarget",
        }
    );
    REQUIRE(Target.IsValid());
    CHECK(Device.GetTextureDescription(Target).PixelFormat == rhi::Format::D32FloatS8Uint);
    Device.DestroyTexture(Target);
    const rhi::ValidationStats Value = Device.GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);
    Device.Shutdown();
}

TEST_CASE(
    "M6 Exit Gate: 1080p character close-up with DoF + Bloom + grading holds the 60 FPS GPU budget",
    "[render][toon][perf][m6]"
) {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config = MakeShowcaseConfig("m6_character_closeup", 1920, 1080);
    Config.EnableGpuValidation = false;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless M6 perf test");
    }
    REQUIRE(Engine.StepFrames(8) == 8ULL);  // Warm up streaming, PSOs, IBL bake, LUT uploads.

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    f64 TotalGpuMs = 0.0;
    for (int Frame = 0; Frame < 16; ++Frame) {
        REQUIRE(Engine.StepFrame());
        TotalGpuMs += TargetRenderer->GetLastFrameStats().GpuFrameTimeMs;
    }
    const f64 AverageGpuMs = TotalGpuMs / 16.0;
    INFO("M6 1080p close-up AverageGpuMs=" << AverageGpuMs);
    CHECK(TargetRenderer->GetLastFrameStats().DepthOfFieldRendered);
    CHECK(TargetRenderer->GetLastFrameStats().BloomMipsRendered >= 4u);

    const rhi::DeviceProperties& Props = TargetRenderer->GetDevice().GetProperties();
#if defined(NDEBUG)
    if (!Props.IsSoftwareRasterizer) {
        // M6 Exit Criterion: 1080p 60 FPS (< 16.67 ms GPU frame time) on hardware GPUs.
        CHECK(AverageGpuMs < 16.67);
    }
#else
    (void)Props;
#endif

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
