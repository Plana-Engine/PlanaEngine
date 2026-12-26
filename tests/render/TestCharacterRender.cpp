#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "plana/agent/MaterialOverrides.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/RenderSettings.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/rhi/RhiTypes.h"
#include "plana/runtime/MaterialOverrides.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeShowcaseConfig(std::string_view SceneName, u32 Width, u32 Height) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-character-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Required;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/" + std::string(SceneName) + ".scene.json";
    Config.GameContentRootDirectory = test::GetTestGameContentDirectory().string();
    Config.Window.Width = Width;
    Config.Window.Height = Height;
    return Config;
}

}  // namespace

TEST_CASE("Close-up character schedules every Toon / post pass with VVL=0", "[render][toon]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeShowcaseConfig("character_closeup", 320, 240))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless pass test");
    }
    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    CHECK(plana::test::GraphHasPass(*TargetRenderer, "DepthStencilPrepass"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "SceneDepthCopyPass"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "ToonHairDepthPass"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "ToonFaceDepthPass"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "CharacterOutlinePass"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "ToonSeeThroughPass"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "BloomPrefilterPass"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "BloomUpsamplePass_0"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "BokehDepthOfFieldPass"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "ScreenOcclusionPass"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "ScreenOcclusionDenoisePass"));

    const render::RenderFrameStats& Stats = TargetRenderer->GetLastFrameStats();
    CHECK(Stats.ToonInstances > 0u);
    CHECK(Stats.OutlineInstances > 0u);
    CHECK(Stats.HairStencilInstances > 0u);
    CHECK(Stats.SeeThroughDraws > 0u);
    CHECK(Stats.BloomMipsRendered >= 2u);
    CHECK(Stats.DepthPrepassRendered);
    CHECK(Stats.HairDepthRendered);
    CHECK(Stats.ScreenOcclusionRendered);
    CHECK(Stats.DepthOfFieldRendered);
    CHECK(Stats.ColorGradingApplied);

    const core::Json RendererInspect = TargetRenderer->Inspect();
    REQUIRE(RendererInspect.Contains("toon"));
    CHECK(RendererInspect["toon"]["prepass_target_valid"] == true);
    CHECK(RendererInspect["toon"]["hair_depth_target_valid"] == true);
    CHECK(RendererInspect["toon"]["color_lut_size"] == 0u);  // character profiles grade without a LUT

    // 2. Vulkan Validation Layers: zero errors / warnings (stencil prepass, feedback-free reads).
    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE(
    "Toon visualization modes show raw Toon terms without exposure or post effects",
    "[render][toon][visualization]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeShowcaseConfig("character_closeup", 320, 240))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Toon visualization mode test");
    }
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    const auto PixelShare = [](const render::ImageRgba8& Image, const auto& Pick) {
        usize Hits = 0;
        const usize Count = usize{Image.Width} * Image.Height;
        for (usize Index = 0; Index < Count; ++Index) {
            const i32 R = Image.Pixels[Index * 4u + 0u];
            const i32 G = Image.Pixels[Index * 4u + 1u];
            const i32 B = Image.Pixels[Index * 4u + 2u];
            if (Pick(R, G, B)) {
                ++Hits;
            }
        }
        return static_cast<double>(Hits) / static_cast<double>(Count);
    };

    for (const std::string_view View : {"ToonRamp", "ToonShadow", "ToonFaceSdf", "PartRole"}) {
        INFO("visualization_mode " << View);
        REQUIRE(Engine.PatchTuning("render", core::Json{{"visualization_mode", View}}));
        REQUIRE(Engine.StepFrames(3) == 3ULL);

        CHECK_FALSE(plana::test::GraphHasPass(*TargetRenderer, "BokehDepthOfFieldPass"));
        CHECK_FALSE(plana::test::GraphHasPass(*TargetRenderer, "BloomPrefilterPass"));
        CHECK_FALSE(TargetRenderer->GetLastFrameStats().ColorGradingApplied);

        if (View == "PartRole") {
            render::ImageRgba8 Captured{};
            REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
            REQUIRE(Captured.IsValid());
            const auto IsPurple = [](i32 R, i32 G, i32 B) {
                return B > R + 15 && R > G + 30;
            };
            const double Purple = PixelShare(Captured, IsPurple);
            INFO("purple (Hair) pixel share " << Purple);
            CHECK(Purple > 0.01);

            std::vector<std::string> HairPaths;
            for (i32 Slot = 0; Slot < 64; ++Slot) {
                const std::string Path =
                    "engine://models/vroid_sample_a/vroid_sample_a.vrm/mat_" + std::to_string(Slot);
                const core::Result<core::Json> Inspected = agent::InspectMaterials(Engine, Path);
                if (!Inspected) {
                    break;
                }
                if ((*Inspected)["materials"][0]["values"]["role"] == "Hair") {
                    HairPaths.push_back(Path);
                }
            }
            REQUIRE_FALSE(HairPaths.empty());
            for (const std::string& Path : HairPaths) {
                REQUIRE(agent::PatchMaterial(Engine, Path, {{"role", "Cloth"}}).has_value());
            }
            REQUIRE(Engine.StepFrames(3) == 3ULL);
            REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
            const double PurpleAfter = PixelShare(Captured, IsPurple);
            INFO("purple share with the hair patched to Cloth " << PurpleAfter);
            CHECK(PurpleAfter < Purple * 0.5);

            CHECK(runtime::ResetMaterialOverrides(Engine, {}) == static_cast<u32>(HairPaths.size()));
            REQUIRE(Engine.StepFrames(3) == 3ULL);
            REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
            CHECK(PixelShare(Captured, IsPurple) > Purple * 0.9);
        }
    }

    REQUIRE(Engine.PatchTuning("render", core::Json{{"visualization_mode", "Lit"}}));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "BokehDepthOfFieldPass"));
    CHECK(plana::test::GraphHasPass(*TargetRenderer, "BloomPrefilterPass"));

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE(
    "Toon look profiles drive RenderScene extraction, disable cleanly, and hot-patch through the tuning registry",
    "[render][toon][tuning]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeShowcaseConfig("character_closeup", 320, 240))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless tuning test");
    }
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    CHECK(Engine.GetWorld().FindTuning("toon") == nullptr);
    CHECK(Engine.GetWorld().FindTuning("post_process") == nullptr);
    const world::EntityId Sky = Engine.GetWorld().FindEntityByName("SunAndIblSky");
    REQUIRE(Sky.IsValid());
    REQUIRE(Engine.GetWorld().Has<render_extract::ToonComponent>(Sky));

    render::RenderScene Scene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(Scene.PostProcess.DepthOfField.Enabled);
    CHECK(Scene.PostProcess.Bloom.Enabled);
    CHECK(Scene.PostProcess.ColorGrading.Enabled);
    CHECK(Scene.PostProcess.ColorGrading.LutSize == 0u);
    CHECK(Scene.PostProcess.ColorGrading.Contrast == Catch::Approx(1.0f));
    CHECK(Scene.PostProcess.ColorGrading.Saturation == Catch::Approx(1.06f));
    CHECK(Scene.Toon.Shading.OutlineWidthPixels == Catch::Approx(2.0f));

    bool FoundFaceFrame = false;
    for (const render::RenderObject& Object : Scene.Objects) {
        if (Object.HasSkinning && Object.HasFaceFrame) {
            FoundFaceFrame = true;
            CHECK(glm::length(Object.FaceForward) == Catch::Approx(1.0f).margin(0.05f));
            CHECK(Object.FaceForward.z < -0.5f);  // Heroine faces -Z (core::Axis::Forward) in the showcase.
            CHECK(Object.FaceCenterWorld.Y > 1.0);
        }
    }
    CHECK(FoundFaceFrame);

    const world::EntityId Heroine = Engine.GetWorld().FindEntityByName("VrmHeroine");
    REQUIRE(Heroine.IsValid());
    REQUIRE(Engine.GetWorld().ApplyEntityComponentsJson(
        Heroine,
        core::Json{{"Transform", {{"scale", {1.5, 1.5, 1.5}}}}},
        core::FieldFilter::All
    ));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    struct FaceSample {
        bool Found = false;
        f32 RadiusM = 0.0f;
        core::WorldPosition64 Center{};
    };
    const auto FindFace = [&Engine]() {
        FaceSample Sample;
        const render::RenderScene Built = Engine.BuildWorldRenderScene({.WaitForAssets = true});
        for (const render::RenderObject& Object : Built.Objects) {
            if (Object.HasSkinning && Object.HasFaceFrame) {
                Sample = {.Found = true, .RadiusM = Object.FaceRadius, .Center = Object.FaceCenterWorld};
                break;
            }
        }
        return Sample;
    };
    const auto* const LookBefore = Engine.GetWorld().TryGet<render_extract::ToonComponent>(Sky);
    REQUIRE(LookBefore != nullptr);
    const f32 FaceHeightM = LookBefore->Shading.FaceCenterHeightM;
    const FaceSample FaceLow = FindFace();
    REQUIRE(FaceLow.Found);
    CHECK(FaceLow.RadiusM == Catch::Approx(LookBefore->Shading.FaceRadiusM * 1.5f));
    REQUIRE(Engine.GetWorld().ApplyEntityComponentsJson(
        Sky,
        core::Json{{"Toon", {{"shading_face_center_height_m", FaceHeightM + 0.2f}}}},
        core::FieldFilter::All
    ));
    const FaceSample FaceHigh = FindFace();
    REQUIRE(FaceHigh.Found);
    const core::Vec3 Lift{
        static_cast<f32>(FaceHigh.Center.X - FaceLow.Center.X),
        static_cast<f32>(FaceHigh.Center.Y - FaceLow.Center.Y),
        static_cast<f32>(FaceHigh.Center.Z - FaceLow.Center.Z),
    };
    CHECK(glm::length(Lift) == Catch::Approx(0.2f * 1.5f).margin(0.002f));

    const core::Json ToonPatch{
        {"shading_outline_enabled", false},
        {"shading_see_through_enabled", false},
        {"shading_rim_strength", 0.0},
    };
    REQUIRE(Engine.GetWorld().ApplyEntityComponentsJson(Sky, core::Json{{"Toon", ToonPatch}}, core::FieldFilter::All));
    const world::EntityId ShowcaseCamera = Engine.GetWorld().FindEntityByName("ShowcaseCamera");
    REQUIRE(ShowcaseCamera.IsValid());
    REQUIRE(Engine.GetWorld().ApplyEntityComponentsJson(
        ShowcaseCamera,
        core::Json{{"PostProcess", {{"bloom_enabled", false}}}},
        core::FieldFilter::All
    ));
    Engine.GetWorld().Remove<world::DepthOfFieldComponent>(ShowcaseCamera);
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    CHECK_FALSE(plana::test::GraphHasPass(*TargetRenderer, "CharacterOutlinePass"));
    CHECK_FALSE(plana::test::GraphHasPass(*TargetRenderer, "ToonSeeThroughPass"));
    CHECK_FALSE(plana::test::GraphHasPass(*TargetRenderer, "BokehDepthOfFieldPass"));
    CHECK_FALSE(plana::test::GraphHasPass(*TargetRenderer, "BloomPrefilterPass"));
    CHECK(TargetRenderer->GetLastFrameStats().OutlineInstances == 0u);

    const core::Json BadPatch{{"shading_outline_width_pixels", -4.0}, {"shading_rim_strength", 0.7}};
    CHECK_FALSE(
        Engine.GetWorld().ApplyEntityComponentsJson(Sky, core::Json{{"Toon", BadPatch}}, core::FieldFilter::All)
    );
    const auto* const SkyToon = Engine.GetWorld().TryGet<render_extract::ToonComponent>(Sky);
    REQUIRE(SkyToon != nullptr);
    CHECK(SkyToon->Shading.RimStrength == Catch::Approx(0.0f));

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE(
    "Camera lens: a focus target is followed at the humanoid face with a smoothed focus pull",
    "[render][runtime][camera][focus]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config = MakeShowcaseConfig("character_closeup", 64, 64);
    Config.Graphics = runtime::GraphicsMode::Off;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId CameraEntity = WorldRef.FindEntityByName("ShowcaseCamera");
    const world::EntityId HeroEntity = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(CameraEntity.IsValid());
    REQUIRE(HeroEntity.IsValid());
    auto* Lens = WorldRef.TryGet<world::DepthOfFieldComponent>(CameraEntity);
    auto* CameraTransform = WorldRef.TryGet<world::TransformComponent>(CameraEntity);
    REQUIRE(Lens != nullptr);
    REQUIRE(CameraTransform != nullptr);

    REQUIRE(Lens->FocusTarget.IsSet());
    const f32 Focus0 = Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM;
    CHECK(Focus0 > 0.55f);
    CHECK(Focus0 < 0.95f);
    const auto* Focus = WorldRef.TryGet<world::DepthOfFieldRuntimeComponent>(CameraEntity);
    REQUIRE(Focus != nullptr);
    CHECK(Focus->FocusDistanceM == Catch::Approx(Focus0));

    CHECK(Lens->FocusSmoothingPerSec == Catch::Approx(0.0f));
    const core::Vec3 Nudge = -glm::normalize(CameraTransform->GetForward()) * 0.25f;
    const auto MoveCamera = [&](const core::Vec3& Offset) {
        auto Camera = WorldRef.Get<world::TransformComponent>(CameraEntity);
        Camera.Position = Camera.Position.Translated(Offset);
        WorldRef.Set(CameraEntity, Camera);
    };
    MoveCamera(Nudge);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(
        Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM ==
        Catch::Approx(Focus0 + 0.25f).margin(0.01f)
    );
    MoveCamera(-Nudge);
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    Lens->FocusSmoothingPerSec = 8.0f;
    MoveCamera(-glm::normalize(WorldRef.Get<world::TransformComponent>(CameraEntity).GetForward()));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const f32 FocusMid = Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM;
    CHECK(FocusMid > Focus0 + 0.01f);
    CHECK(FocusMid < Focus0 + 0.90f);
    REQUIRE(Engine.StepFrames(120) == 120ULL);
    const f32 FocusSettled =
        Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM;
    CHECK(FocusSettled == Catch::Approx(Focus0 + 1.0f).margin(0.03f));

    Lens->ApertureFStop = 4.0f;
    Lens->SensorHeightMm = 36.0f;
    const render::RenderScene LensScene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(LensScene.PostProcess.DepthOfField.ApertureFStop == Catch::Approx(4.0f));
    CHECK(LensScene.PostProcess.DepthOfField.SensorHeightMm == Catch::Approx(36.0f));

    Lens->FocusTarget.Id = core::Uuid::FromName("missing-focus-target");
    Lens->FocusDistanceM = 3.0f;
    Lens->FocusSmoothingPerSec = 0.0f;
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(
        Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM ==
        Catch::Approx(3.0f)
    );
    Lens->FocusTarget.Reset();
    Lens->FocusDistanceM = 1.25f;
    CHECK(
        Engine.BuildWorldRenderScene({.WaitForAssets = true}).PostProcess.DepthOfField.FocusDistanceM ==
        Catch::Approx(1.25f)
    );

    Engine.Shutdown();
}

TEST_CASE(
    "Cooked Toon materials carry part roles, LUT textures, and outline normals",
    "[render][asset][cooker][toon]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config = MakeShowcaseConfig("character_closeup", 64, 64);
    Config.Graphics = runtime::GraphicsMode::Off;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    asset::AssetManager& Assets = Engine.GetAssetManager();

    const auto LoadMaterial = [&Assets](std::string_view Path) {
        const asset::MaterialLease Lease = Assets.LoadMaterialSync(Path);
        return Assets.GetMaterial(Lease.Get());
    };

    const asset::MaterialAssetPtr Face = LoadMaterial("engine://models/toon_test_kit/toon_test_kit.gltf/mat_0");
    REQUIRE(Face != nullptr);
    CHECK(Face->Description.ShadingModel == asset::ShadingModelId::Toon);
    CHECK(Face->Description.PartRole == asset::MaterialPartRole::Face);
    CHECK((Face->Description.ToonFlags & asset::MaterialToonFlags::FaceFeatureMap) != 0u);
    CHECK_FALSE(Face->TexturePaths[asset::MaterialTextureSlot::FaceSdf].empty());

    const asset::MaterialAssetPtr Hair = LoadMaterial("engine://models/toon_test_kit/toon_test_kit.gltf/mat_2");
    REQUIRE(Hair != nullptr);
    CHECK(Hair->Description.PartRole == asset::MaterialPartRole::Hair);

    const asset::MaterialAssetPtr Eye = LoadMaterial("engine://models/toon_test_kit/toon_test_kit.gltf/mat_3");
    REQUIRE(Eye != nullptr);
    CHECK(Eye->Description.PartRole == asset::MaterialPartRole::Eye);
    CHECK((Eye->Description.ToonFlags & asset::MaterialToonFlags::EyeParallax) != 0u);

    const asset::MaterialAssetPtr Brow = LoadMaterial("engine://models/toon_test_kit/toon_test_kit.gltf/mat_4");
    REQUIRE(Brow != nullptr);
    CHECK(Brow->Description.PartRole == asset::MaterialPartRole::Brow);
    CHECK(Brow->Description.AlphaMode == asset::MaterialAlphaMode::Blend);

    const asset::MaterialAssetPtr Cloth = LoadMaterial("engine://models/toon_test_kit/toon_test_kit.gltf/mat_5");
    REQUIRE(Cloth != nullptr);
    CHECK(Cloth->Description.PartRole == asset::MaterialPartRole::Cloth);
    CHECK((Cloth->Description.ToonFlags & asset::MaterialToonFlags::FabricSheen) != 0u);
    CHECK_FALSE(Cloth->TexturePaths[asset::MaterialTextureSlot::Ramp].empty());
    CHECK_FALSE(Cloth->TexturePaths[asset::MaterialTextureSlot::ToonControl].empty());
    CHECK(Cloth->Description.OutlineColor[3] == Catch::Approx(1.0f));

    const asset::MaterialAssetPtr Metal = LoadMaterial("engine://models/toon_test_kit/toon_test_kit.gltf/mat_6");
    REQUIRE(Metal != nullptr);
    CHECK(Metal->Description.PartRole == asset::MaterialPartRole::Metal);
    CHECK_FALSE(Metal->TexturePaths[asset::MaterialTextureSlot::MatCap].empty());
    CHECK(Metal->Description.ToonParams[0] == Catch::Approx(0.6f));

    const asset::MeshLease HairMeshLease =
        Assets.LoadMeshSync("engine://models/toon_test_kit/toon_test_kit.gltf/mesh_2");
    const asset::MeshAssetPtr HairMesh = Assets.GetMesh(HairMeshLease.Get());
    REQUIRE(HairMesh != nullptr);
    CHECK((HairMesh->Header.VertexFlags & asset::MeshVertexFlags::HasOutlineNormal) != 0u);
    CHECK((HairMesh->Header.VertexFlags & asset::MeshVertexFlags::HasColor0) != 0u);
    CHECK(HairMesh->ExtraVertices.size() == HairMesh->Vertices.size());

    u32 VroidHair = 0;
    u32 VroidFace = 0;
    u32 VroidEye = 0;
    u32 VroidBrow = 0;
    u32 VroidShadeColor = 0;
    for (u32 MaterialIndex = 0; MaterialIndex < 17u; ++MaterialIndex) {
        const asset::MaterialAssetPtr Material =
            LoadMaterial("engine://models/vroid_sample_a/vroid_sample_a.vrm/mat_" + std::to_string(MaterialIndex));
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
}

TEST_CASE("Cooker part-role inference, octahedral encoding, and welded outline normals", "[render][cooker][toon]") {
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

    for (const core::Vec3& Direction :
         {core::Vec3{0.0f, 1.0f, 0.0f},
          core::Vec3{0.0f, 0.0f, -1.0f},
          core::Vec3{-0.3f, -0.8f, 0.52f},
          core::Vec3{0.6f, 0.5f, -0.62f}}) {
        const core::Vec3 Unit = glm::normalize(Direction);
        const core::Vec3 Decoded = cooker::DecodeOctahedralNormal(cooker::EncodeOctahedralNormal(Unit));
        CHECK(glm::dot(Unit, Decoded) > 0.9999f);
    }

    cooker::RawMeshCookInput Mesh{};
    const auto AddVertex = [&Mesh](const core::Vec3& Position, const core::Vec3& Normal) {
        asset::PbrStaticVertex Vertex{};
        Vertex.Position = {Position.x, Position.y, Position.z};
        Vertex.Normal = {Normal.x, Normal.y, Normal.z};
        Mesh.Vertices.push_back(Vertex);
    };
    AddVertex({0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    AddVertex({1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    AddVertex({1.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f});
    AddVertex({0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f});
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
        const core::Vec3 Smoothed =
            cooker::DecodeOctahedralNormal(Mesh.ExtraVertices[EdgeVertex].OutlineNormalOctahedral);
        CHECK(glm::dot(Smoothed, Bisector) > 0.999f);
    }
    const core::Vec3 TopCorner = cooker::DecodeOctahedralNormal(Mesh.ExtraVertices[0].OutlineNormalOctahedral);
    CHECK(TopCorner.y > 0.999f);
    CHECK(Mesh.Vertices[2].Normal[1] == Catch::Approx(1.0f));  // Shading normals are not modified.
}

TEST_CASE("Look components refuse out-of-range values, and .cube 3D LUTs parse", "[render][runtime][tuning][toon]") {
    const core::TypeDescriptor& ToonDescriptor = render_extract::ToonComponent::DescribeType();
    render_extract::ToonComponent Toon{};
    REQUIRE(ToonDescriptor.PatchFromJson(
        &Toon,
        core::Json{{"shading_rim_strength", 0.9}, {"shading_outline_dark_tint", {0.1, 0.2, 0.3}}},
        core::FieldFilter::All
    ));
    CHECK(Toon.Shading.RimStrength == Catch::Approx(0.9f));
    REQUIRE(ToonDescriptor.PatchFromJson(
        &Toon,
        core::Json{
            {"shading_indirect_max_saturation", 0.3},
            {"shading_indirect_max_value_ratio", 1.5},
            {"ramp_cloth_shadow_threshold_ratio", 0.42},
            {"ramp_metal_shadow_softness_ratio", 0.02},
            {"shading_shadow_cool_blend", 0.65},
            {"shading_hair_spherical_blend", 0.8},
            {"shading_see_through_max_depth_m", 0.22},
            {"shading_local_light_value_preserve_blend", 0.9},
        },
        core::FieldFilter::All
    ));
    CHECK(Toon.Shading.IndirectMaxSaturation == Catch::Approx(0.3f));
    CHECK(Toon.Shading.IndirectMaxValueRatio == Catch::Approx(1.5f));
    CHECK(Toon.RampCloth.ShadowThresholdRatio == Catch::Approx(0.42f));
    CHECK(Toon.RampMetal.ShadowSoftnessRatio == Catch::Approx(0.02f));
    CHECK(Toon.Shading.ShadowCoolBlend == Catch::Approx(0.65f));

    const render_extract::ToonComponent Before = Toon;
    for (const core::Json& Bad : {
             core::Json{{"ramp_skin_shadow_threshold_ratio", 1.5}},
             core::Json{{"ramp_cloth_shadow_threshold_ratio", -0.1}},
             core::Json{{"shading_indirect_max_saturation", 1.5}},
             core::Json{{"shading_light_max_ratio", 0.0}},
             core::Json{{"shading_rim_light_facing_blend", 1.5}},
             core::Json{{"shading_rim_fresnel_exponent", 0.1}},
             core::Json{{"shading_shadow_cool_blend", 1.2}},
             core::Json{{"shading_see_through_max_depth_m", 0.0}},
             core::Json{{"shading_see_through_vertical_angle_deg", 2.0}},
             core::Json{{"shading_outline_flatten_view_z_blend", 1.5}},
             core::Json{{"shading_indirect_min_value_ratio", 1.5}},
             core::Json{{"shading_indirect_max_value_ratio", 0.9}},
             core::Json{{"shading_outline_fade_length_m", 0.0}},
             core::Json{{"NotAField", 1}},
         }) {
        render_extract::ToonComponent Candidate = Toon;
        CHECK_FALSE(ToonDescriptor.PatchFromJson(&Candidate, Bad, core::FieldFilter::All));
    }
    CHECK(Toon.Shading.RimStrength == Catch::Approx(Before.Shading.RimStrength));

    const render::RenderToonSettings Settings = Toon.ToRenderSettings();
    CHECK(
        Settings.RampRows[static_cast<usize>(asset::MaterialPartRole::Face)].ShadowTint.x ==
        Catch::Approx(Toon.RampSkin.ShadowTint.x)
    );
    CHECK(
        Settings.RampRows[static_cast<usize>(asset::MaterialPartRole::Hair)].ShadowThresholdRatio ==
        Catch::Approx(Toon.RampHair.ShadowThresholdRatio)
    );
    CHECK(
        Settings.RampRows[static_cast<usize>(asset::MaterialPartRole::Cloth)].ShadowThresholdRatio ==
        Catch::Approx(Toon.RampCloth.ShadowThresholdRatio)
    );
    CHECK(
        Settings.RampRows[static_cast<usize>(asset::MaterialPartRole::Metal)].ShadowSoftnessRatio ==
        Catch::Approx(Toon.RampMetal.ShadowSoftnessRatio)
    );
    CHECK(Settings.Shading.OutlineFadeLengthM == Catch::Approx(Toon.Shading.OutlineFadeLengthM));

    const core::TypeDescriptor& PostDescriptor = render_extract::PostProcessComponent::DescribeType();
    render_extract::PostProcessComponent Post{};
    REQUIRE(PostDescriptor.PatchFromJson(
        &Post,
        core::Json{
            {"exposure_compensation_ev", 0.75},
            {"dof_max_coc_radius_pixels", 10.0},
            {"bloom_mip_count", 4},
            {"ao_enabled", true},
            {"ao_radius_m", 0.5},
        },
        core::FieldFilter::All
    ));
    for (const core::Json& BadPatch : {
             core::Json{{"dof_enabled", true}},
             core::Json{{"bloom_mip_count", 9}},
             core::Json{{"ao_slice_count", 0}},
             core::Json{{"ao_radius_m", 0.0}},
             core::Json{{"exposure_compensation_ev", 9.0}},
             core::Json{{"color_grading_mid_highlight_pivot", 0.4}},
             core::Json{{"color_grading_shadow_mid_pivot", 0.5}},
         }) {
        render_extract::PostProcessComponent Bad = Post;
        CHECK_FALSE(PostDescriptor.PatchFromJson(&Bad, BadPatch, core::FieldFilter::All));
    }

    render::RenderPostProcessSettings Applied{};
    Applied.ExposureCompensationEv = 0.5f;  // The component is the one source: its value replaces this one.
    Post.ApplyTo(Applied);
    CHECK(Applied.ExposureCompensationEv == Catch::Approx(0.75f));
    CHECK_FALSE(Applied.DepthOfField.Enabled);
    CHECK(Applied.DepthOfField.MaxCocRadiusPixels == Catch::Approx(10.0f));
    CHECK_FALSE(PostDescriptor.PatchFromJson(&Post, core::Json{{"DofFocusDistanceM", 1.0}}, core::FieldFilter::All));
    CHECK(Applied.Bloom.MipCount == 4u);
    CHECK(Applied.AmbientOcclusion.Enabled);
    CHECK(Applied.AmbientOcclusion.RadiusM == Catch::Approx(0.5f));

    const std::string Cube =
        "# test\nTITLE \"t\"\nLUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n"
        "0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n";
    const core::Result<render_extract::CubeLutStrip> Parsed = render_extract::ParseCubeLutToStrip(Cube);
    REQUIRE(Parsed);
    CHECK(Parsed->Size == 2u);
    const std::vector<u8>& Strip = Parsed->StripRgba8;
    REQUIRE(Strip.size() == usize{32});
    CHECK(Strip[3u * 4u + 0u] == 255u);
    CHECK(Strip[3u * 4u + 1u] == 0u);
    CHECK(Strip[3u * 4u + 2u] == 255u);
    CHECK(Strip[4u * 4u + 0u] == 0u);
    CHECK(Strip[4u * 4u + 1u] == 255u);
    CHECK(Strip[4u * 4u + 2u] == 0u);

    const auto RefusalFor = [](std::string_view Text) {
        const core::Result<render_extract::CubeLutStrip> Refused = render_extract::ParseCubeLutToStrip(Text);
        CHECK_FALSE(Refused.has_value());
        return Refused.has_value() ? std::string() : Refused.error().Message;
    };
    CHECK(RefusalFor("LUT_3D_SIZE 2\n0 0 0\n").find("rows, expected 8") != std::string::npos);
    CHECK(RefusalFor("LUT_1D_SIZE 4\n0 0 0\n").find("1D") != std::string::npos);
    CHECK(RefusalFor("LUT_3D_SIZE 2\n0 0 zero\n").find("data row") != std::string::npos);
    CHECK(RefusalFor("LUT_3D_SIZE 2\nDOMAIN_MAX 2 2 2\n").find("from 0 to 1") != std::string::npos);
    CHECK(RefusalFor("0 0 0\n").find("missing LUT_3D_SIZE") != std::string::npos);
    CHECK(RefusalFor("LUT_3D_SIZE 65\n").find("LUT_3D_SIZE must be") != std::string::npos);
    CHECK(RefusalFor("LUT_3D_SIZE 2\nDOMAIN_MIN 0 0\n").find("DOMAIN_MIN") != std::string::npos);
    const std::string FlatDomain = "LUT_3D_SIZE 2\nDOMAIN_MAX 0 0 0\n" + std::string("0 0 0\n") +
        "0 0 0\n0 0 0\n0 0 0\n" + "0 0 0\n0 0 0\n0 0 0\n0 0 0\n";
    CHECK(RefusalFor(FlatDomain).find("from 0 to 1") != std::string::npos);
}

TEST_CASE(
    "The LUT cache loads a .cube file and drops the strip when the file is missing or broken",
    "[render][runtime]"
) {
    const test::ScopedTemporaryDirectory Folder("lut_cache");
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()});
    REQUIRE(Vfs.WriteTextAtomic(
        "engine://looks/identity.cube",
        "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n"
    ));
    REQUIRE(Vfs.WriteTextAtomic("engine://looks/broken.cube", "LUT_3D_SIZE 2\n0 0 0\n"));

    render_extract::PostProcessComponent Params;
    Params.ColorGrading.Enabled = true;
    Params.LutPath = core::ColorLutPath("engine://looks/identity.cube");
    render_extract::RenderLookLutCache Cache;
    render::RenderColorGradingSettings Grading;
    Cache.Resolve(Vfs, Params, 1, Grading);
    CHECK(Grading.LutSize == 2u);
    CHECK(Grading.LutRevision == 1u);
    REQUIRE(Grading.LutStripRgba8 != nullptr);

    Params.LutPath = core::ColorLutPath("engine://looks/broken.cube");
    Cache.Resolve(Vfs, Params, 2, Grading);
    CHECK(Grading.LutSize == 0u);
    CHECK(Grading.LutStripRgba8 == nullptr);
    CHECK(Cache.Inspect()["last_error"].AsString()->find("rows, expected 8") != std::string::npos);

    Params.LutPath = core::ColorLutPath("engine://looks/missing.cube");
    Cache.Resolve(Vfs, Params, 3, Grading);
    CHECK(Grading.LutStripRgba8 == nullptr);
    CHECK(
        *Cache.Inspect()["last_error"].AsString() == "color grading LUT: 'engine://looks/missing.cube': file not found"
    );
}

TEST_CASE("RHI exposes the combined depth/stencil format and stencil pipeline state", "[render][rhi][stencil]") {
    CHECK(rhi::IsDepthFormat(rhi::Format::D32FloatS8Uint));
    CHECK(rhi::HasStencilAspect(rhi::Format::D32FloatS8Uint));
    CHECK_FALSE(rhi::HasStencilAspect(rhi::Format::D32Float));
    CHECK(plana::core::EnumName(rhi::Format::D32FloatS8Uint) == "D32FloatS8Uint");

    const rhi::GraphicsPipelineDescription Default{};
    CHECK_FALSE(Default.Stencil.Enable);
    CHECK(Default.Stencil.ReadMask == 0xFFu);

    rhi::Device Device;
    rhi::DeviceConfig Config{};
    Config.ApplicationName = "plana-stencil-test";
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
    "Hair-only bangs shadow rejects non-hair occluders and leaves secondary core shade intact",
    "[render][toon]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeShowcaseConfig("character_closeup", 160, 120))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping hair-only bangs shadow test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "None"}}));
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId CameraEntity = WorldRef.FindEntityByName("ShowcaseCamera");
    const world::EntityId SkyEntity = WorldRef.FindEntityByName("SunAndIblSky");
    REQUIRE(CameraEntity.IsValid());
    REQUIRE(SkyEntity.IsValid());
    WorldRef.Remove<world::DepthOfFieldComponent>(CameraEntity);
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        CameraEntity,
        core::Json{{"Transform", {{"position", {-0.42, 1.44, -0.38}}, {"rotation", {0.0, -180.0, 0.0}}}}},
        core::FieldFilter::All
    ));
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        SkyEntity,
        core::Json{
            {"Toon", {{"shading_hair_shadow_offset_pixels", 12.0}, {"shading_hair_shadow_strength", 0.85}}},
            {"Transform", {{"rotation", {-45.0, -145.0, 0.0}}}},
        },
        core::FieldFilter::All
    ));

    REQUIRE(Engine.PatchTuning("render", core::Json{{"visualization_mode", "ToonShadow"}}));
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    render::ImageRgba8 WithHairShadow{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(WithHairShadow, true));

    const auto CountBangsPixels = [](const render::ImageRgba8& Image) {
        u32 Hits = 0;
        for (u32 Py = 15; Py < Image.Height - 15; ++Py) {
            for (u32 Px = 25; Px < Image.Width - 25; ++Px) {
                const usize Offset = (static_cast<usize>(Py) * Image.Width + Px) * 4u;
                const i32 Red = Image.Pixels[Offset + 0u];
                const i32 Green = Image.Pixels[Offset + 1u];
                if (Red > 200 && (Red - Green) > 40) {
                    ++Hits;
                }
            }
        }
        return Hits;
    };
    const u32 HairBangsPixels = CountBangsPixels(WithHairShadow);
    INFO("bangs shadow pixels from Hair mesh: " << HairBangsPixels);
    CHECK(HairBangsPixels >= 8u);

    // Turning the bust's bangs material into Cloth keeps the exact same geometry in PrepassDepth while VrmHeroine's
    // hair keeps ToonHairDepthPass active, verifying that non-hair geometry casts zero bangs shadow onto the face.
    REQUIRE(
        agent::PatchMaterial(Engine, "engine://models/toon_test_kit/toon_test_kit.gltf/mat_2", {{"role", "Cloth"}})
            .has_value()
    );
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(Engine.TryGetRenderer()->GetLastFrameStats().HairDepthRendered);
    render::ImageRgba8 WithClothOccluder{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(WithClothOccluder, true));
    CHECK(CountBangsPixels(WithClothOccluder) == 0u);

    REQUIRE(runtime::ResetMaterialOverrides(Engine, "engine://models/toon_test_kit/toon_test_kit.gltf/mat_2") == 1u);
    REQUIRE(Engine.PatchTuning("render", core::Json{{"visualization_mode", "ToonRamp"}}));
    render::ImageRgba8 RampWithBangs{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(RampWithBangs, true));

    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        SkyEntity,
        core::Json{{"Toon", {{"shading_hair_shadow_enabled", false}}}},
        core::FieldFilter::All
    ));
    render::ImageRgba8 RampWithoutBangs{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(RampWithoutBangs, true));

    u32 ShiftedPrimaryPixels = 0;
    i32 MaxSecondaryDelta = 0;
    for (u32 Py = 15; Py < RampWithBangs.Height - 15; ++Py) {
        for (u32 Px = 25; Px < RampWithBangs.Width - 25; ++Px) {
            const usize Offset = (static_cast<usize>(Py) * RampWithBangs.Width + Px) * 4u;
            const i32 PrimaryOn = RampWithBangs.Pixels[Offset + 0u];
            const i32 SecondaryOn = RampWithBangs.Pixels[Offset + 2u];
            const i32 PrimaryOff = RampWithoutBangs.Pixels[Offset + 0u];
            const i32 SecondaryOff = RampWithoutBangs.Pixels[Offset + 2u];
            if (PrimaryOff - PrimaryOn > 30) {
                ++ShiftedPrimaryPixels;
                MaxSecondaryDelta = std::max(MaxSecondaryDelta, std::abs(SecondaryOff - SecondaryOn));
            }
        }
    }
    CHECK(ShiftedPrimaryPixels >= 8u);
    CHECK(MaxSecondaryDelta <= 1);

    const rhi::ValidationStats Validation = Engine.TryGetRenderer()->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    Engine.Shutdown();
}

TEST_CASE(
    "Eye see-through gates by hair depth gap and vertical pitch, and multi-light preserves peak value",
    "[render][toon]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeShowcaseConfig("character_closeup", 160, 120))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping eye see-through and multi-light test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "None"}, {"visualization_mode", "Unlit"}}));
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId CameraEntity = WorldRef.FindEntityByName("ShowcaseCamera");
    const world::EntityId SkyEntity = WorldRef.FindEntityByName("SunAndIblSky");
    const world::EntityId BustEntity = WorldRef.FindEntityByName("ToonTestKitBust");
    REQUIRE(CameraEntity.IsValid());
    REQUIRE(SkyEntity.IsValid());
    REQUIRE(BustEntity.IsValid());
    WorldRef.Remove<world::DepthOfFieldComponent>(CameraEntity);
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        CameraEntity,
        core::Json{{"Transform", {{"position", {-0.42, 1.434, -0.34}}, {"rotation", {0.0, -180.0, 0.0}}}}},
        core::FieldFilter::All
    ));

    // Place a Hair occluder sheet 2.5 cm in front of the bust's eyes so see-through transmission is isolated.
    const world::EntityId HairSheet = WorldRef.Spawn("FrontHairOccluder");
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        HairSheet,
        core::Json{
            {"MaterialOverride", {{"material_asset_path", "engine://models/toon_test_kit/toon_test_kit.gltf/mat_2"}}},
            {"Mesh", {{"cast_shadows", false}, {"mesh_asset_path", "engine://primitives/box"}}},
            {"Transform", {{"position", {-0.42, 1.434, -0.128}}, {"scale", {0.14, 0.05, 0.004}}}},
        },
        core::FieldFilter::All
    ));
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        SkyEntity,
        core::Json{
            {"Toon",
             {
                 {"shading_see_through_enabled", true},
                 {"shading_see_through_horizontal_angle_deg", 70.0},
                 {"shading_see_through_max_depth_m", 0.18},
                 {"shading_see_through_brow_opacity", 0.85},
                 {"shading_see_through_eye_opacity", 0.85},
                 {"shading_see_through_vertical_angle_deg", 40.0},
             }},
        },
        core::FieldFilter::All
    ));

    const auto CaptureEyeRegionBlue = [&Engine]() {
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Captured{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
        double PeakBlueExcess = 0.0;
        for (u32 Py = 40; Py < 80; ++Py) {
            for (u32 Px = 35; Px < 125; ++Px) {
                const usize Offset = (static_cast<usize>(Py) * Captured.Width + Px) * 4u;
                const double Excess = static_cast<double>(Captured.Pixels[Offset + 2u]) -
                    static_cast<double>(Captured.Pixels[Offset + 0u]);
                PeakBlueExcess = std::max(PeakBlueExcess, Excess);
            }
        }
        return PeakBlueExcess;
    };

    const double FrontExcess = CaptureEyeRegionBlue();
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        SkyEntity,
        core::Json{{"Toon", {{"shading_see_through_enabled", false}}}},
        core::FieldFilter::All
    ));
    const double HairOnlyExcess = CaptureEyeRegionBlue();
    INFO("front see-through blue-red excess " << FrontExcess << " vs hair-only " << HairOnlyExcess);
    CHECK(FrontExcess > HairOnlyExcess + 18.0);

    // Face skin between the hair and the eyes hides them, as it hides the sides of an eyeball inside the head.
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        SkyEntity,
        core::Json{{"Toon", {{"shading_see_through_enabled", true}}}},
        core::FieldFilter::All
    ));
    const world::EntityId FaceSheet = WorldRef.Spawn("FaceSkinCover");
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        FaceSheet,
        core::Json{
            {"MaterialOverride", {{"material_asset_path", "engine://models/toon_test_kit/toon_test_kit.gltf/mat_0"}}},
            {"Mesh", {{"cast_shadows", false}, {"mesh_asset_path", "engine://primitives/box"}}},
            {"Transform", {{"position", {-0.42, 1.434, -0.120}}, {"scale", {0.14, 0.05, 0.004}}}},
        },
        core::FieldFilter::All
    ));
    const double SkinCoveredExcess = CaptureEyeRegionBlue();
    CHECK(SkinCoveredExcess == Catch::Approx(HairOnlyExcess).margin(2.5));
    WorldRef.Despawn(FaceSheet);

    // Distant hair (0.20 m ahead of the eyes > 0.08 m max depth) must not bleed the eyes through.
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        HairSheet,
        core::Json{{"Transform", {{"position", {-0.42, 1.434, -0.26}}, {"scale", {0.14, 0.05, 0.004}}}}},
        core::FieldFilter::All
    ));
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        SkyEntity,
        core::Json{{"Toon", {{"shading_see_through_enabled", true}, {"shading_see_through_max_depth_m", 0.08}}}},
        core::FieldFilter::All
    ));
    const double DistantHairExcess = CaptureEyeRegionBlue();
    CHECK(DistantHairExcess == Catch::Approx(HairOnlyExcess).margin(2.5));

    // Restore near hair and tilt bust pitch 50 deg (> 40 deg vertical limit): vertical fade hides the eyes.
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        HairSheet,
        core::Json{{"Transform", {{"position", {-0.42, 1.434, -0.128}}, {"scale", {0.14, 0.05, 0.004}}}}},
        core::FieldFilter::All
    ));
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        SkyEntity,
        core::Json{{"Toon", {{"shading_see_through_max_depth_m", 0.18}}}},
        core::FieldFilter::All
    ));
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        BustEntity,
        core::Json{{"Transform", {{"rotation", {50.0, 0.0, 0.0}}}}},
        core::FieldFilter::All
    ));
    const double SteepPitchExcess = CaptureEyeRegionBlue();
    CHECK(SteepPitchExcess == Catch::Approx(HairOnlyExcess).margin(2.5));

    // Hue-preserving local light accumulation: two overlapping white local lights on a Toon sphere clamp peak value.
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}, {"visualization_mode", "Lit"}}));
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        SkyEntity,
        core::Json{
            {"DirectionalLight", {{"illuminance_lux", 0.0}}},
            {"Environment", {{"sky_luminance_nits", 0.0}}},
            {"Toon", {{"shading_light_max_ratio", 10.0}, {"shading_local_light_value_preserve_blend", 0.0}}},
        },
        core::FieldFilter::All
    ));
    const world::EntityId TargetSphere = WorldRef.Spawn("LocalLightToonSphere");
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        TargetSphere,
        core::Json{
            {"MaterialOverride", {{"material_asset_path", "engine://models/toon_test_kit/toon_test_kit.gltf/mat_1"}}},
            {"Mesh", {{"mesh_asset_path", "engine://primitives/sphere"}}},
            {"Transform", {{"position", {-0.42, 3.0, 0.0}}, {"scale", {0.25, 0.25, 0.25}}}},
        },
        core::FieldFilter::All
    ));
    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        CameraEntity,
        core::Json{
            {"Exposure", {{"ev100", 6.0}}},
            {"PostProcess", {{"bloom_enabled", false}, {"exposure_compensation_ev", 0.0}}},
            {"Transform", {{"position", {-0.42, 3.0, -0.75}}, {"rotation", {0.0, -180.0, 0.0}}}},
        },
        core::FieldFilter::All
    ));
    for (const char* LightName : {"StageLightA", "StageLightB"}) {
        const world::EntityId Light = WorldRef.Spawn(LightName);
        REQUIRE(WorldRef.ApplyEntityComponentsJson(
            Light,
            core::Json{
                {"PointLight", {{"color", {1.0, 0.85, 0.75}}, {"intensity_lm", 220.0}, {"range_m", 3.0}}},
                {"Transform", {{"position", {-0.42, 3.0, -0.55}}}},
            },
            core::FieldFilter::All
        ));
    }
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    render::ImageRgba8 AdditiveLocal{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(AdditiveLocal, true));
    const double AdditiveCenter = test::MeanLuma(AdditiveLocal, 72, 52, 88, 68);

    REQUIRE(WorldRef.ApplyEntityComponentsJson(
        SkyEntity,
        core::Json{{"Toon", {{"shading_local_light_value_preserve_blend", 1.0}}}},
        core::FieldFilter::All
    ));
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    render::ImageRgba8 ValuePreservedLocal{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(ValuePreservedLocal, true));
    const double PreservedCenter = test::MeanLuma(ValuePreservedLocal, 72, 52, 88, 68);
    INFO("two overlapping local lights center luma: additive=" << AdditiveCenter << " preserved=" << PreservedCenter);
    CHECK(PreservedCenter > 0.05);
    CHECK(PreservedCenter < AdditiveCenter * 0.88);

    const rhi::ValidationStats Validation = Engine.TryGetRenderer()->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
    Engine.Shutdown();
}
