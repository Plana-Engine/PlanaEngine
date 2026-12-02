#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "TestGpu.h"
#include "plana/anim/AnimComponents.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path GetGoldenDir() {
#if defined(PLANA_TEST_GOLDEN_DIR)
    return {PLANA_TEST_GOLDEN_DIR};
#else
    return std::filesystem::current_path() / "tests" / "golden";
#endif
}

[[nodiscard]] std::filesystem::path GetContentDir() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

}  // namespace

TEST_CASE(
    "M5 Humanoid Showcase Golden Diff, Morph Targets, AlphaBlend, Zero-Copy Modular Parts, & VVL=0",
    "[render][humanoid][golden][m5]"
) {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m5-golden-test";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Enabled;
    Cfg.EnableGpuValidation = true;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.InitialScenePath = "engine://scenes/m5_humanoid_showcase.scene.json";
    Cfg.Window.Width = 320;
    Cfg.Window.Height = 240;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Cfg)) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless M5 golden test");
    }

    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* Ren = Engine.GetRenderer();
    REQUIRE(Ren != nullptr);

    // 1. Verify HdrTransparentPbrPass executed inside RenderGraph v2 for AlphaMode::Blend visors.
    const nlohmann::json GraphJson = Ren->GetLastRenderGraph().Inspect();
    REQUIRE(GraphJson.contains("scheduled_passes"));
    bool FoundTransparentPass = false;
    for (const auto& PassEntry : GraphJson["scheduled_passes"]) {
        if (PassEntry.contains("name") && PassEntry["name"] == "HdrTransparentPbrPass") {
            FoundTransparentPass = true;
            break;
        }
    }
    CHECK(FoundTransparentPass);

    // 2. Compare 320x240 capture against committed M5 Humanoid Showcase Golden PNG.
    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    REQUIRE(Captured.Width == 320u);
    REQUIRE(Captured.Height == 240u);

    const std::filesystem::path GoldenPath = GetGoldenDir() / "m5_humanoid_showcase_320x240.png";
    REQUIRE(std::filesystem::exists(GoldenPath));

    render::ImageRgba8 Expected{};
    REQUIRE(render::LoadPng(GoldenPath.string(), Expected));

    render::GoldenDiffThresholds Thresholds{};
    Thresholds.MaxRmse = 0.02;
    // Software rasterizers (Lavapipe on Linux CI) shade edges and shadow texels slightly differently from the
    // hardware GPUs the golden image was captured on: overall color still matches (RMSE), structure less so.
    Thresholds.MinSsim = Ren->GetDevice().GetProperties().IsSoftwareRasterizer ? 0.94 : 0.985;
    const render::ImageDiffResult Diff = render::CompareGoldenImage(Captured, Expected, Thresholds);
    INFO("M5 Humanoid Showcase Golden RMSE=" << Diff.Rmse << " SSIM=" << Diff.Ssim);
    REQUIRE(Diff.Passed);

    // 3. Verify modular outfit parts (one SkeletalMesh entity per part, MasterPoseEntityUuid -> body) share the
    // body's single 55-bone palette!
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId HeroEnt = WorldRef.FindEntityByName("VrmHeroine");
    const world::EntityId MpfbEnt = WorldRef.FindEntityByName("Mpfb2Human");
    REQUIRE(HeroEnt.IsValid());
    REQUIRE(MpfbEnt.IsValid());

    const world::EntityId ModularBody = WorldRef.CreateEntity("ModularTestBody");
    {
        WorldRef.AddOrReplace<world::TransformComponent>(ModularBody).Position = core::WorldPos64{0.0, 0.0, -2.5};
        auto& BodySkel = WorldRef.AddOrReplace<anim::SkeletalMeshComponent>(ModularBody);
        BodySkel.MeshAssetPath.clear();
        BodySkel.SkeletonAssetPath = "mpfb2_human/skeleton";
        BodySkel.AvatarAssetPath = "mpfb2_human/avatar";
        auto& BodyAnim = WorldRef.AddOrReplace<anim::AnimatorComponent>(ModularBody);
        BodyAnim.Mode = anim::AnimPlaybackMode::AnimGraph;
    }
    const core::Uuid ModularBodyUuid = WorldRef.GetUuid(ModularBody);
    std::vector<world::EntityId> ModularParts;
    const std::vector<std::string> PartMeshes{
        "mpfb2_human/mesh_0",
        "mpfb2_human/mesh_4",
        "mpfb2_human/mesh_5",
        "mpfb2_human/mesh_2",
        "mpfb2_human/mesh_3",
        "mpfb2_human/mesh_6",
    };
    for (const std::string& PartMesh : PartMeshes) {
        const world::EntityId PartEnt = WorldRef.CreateEntity("ModularTestPart");
        WorldRef.AddOrReplace<world::TransformComponent>(PartEnt);
        auto& PartSkel = WorldRef.AddOrReplace<anim::SkeletalMeshComponent>(PartEnt);
        PartSkel.MeshAssetPath = PartMesh;
        PartSkel.SkeletonAssetPath.clear();
        PartSkel.AvatarAssetPath.clear();
        PartSkel.MasterPoseEntityUuid = ModularBodyUuid;
        ModularParts.push_back(PartEnt);
    }
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    const auto CountModularPartObjects = [&](const render::RenderScene& Scene, bool CheckSharedPalette) -> u32 {
        u32 Count = 0u;
        u32 FirstBoneOffset = 0xFFFFFFFFu;
        for (const render::RenderObject& Obj : Scene.Objects) {
            if (!Obj.HasSkinning ||
                std::ranges::find(ModularParts, world::EntityId::Unpack64(Obj.EntityId)) == ModularParts.end()) {
                continue;
            }
            if (FirstBoneOffset == 0xFFFFFFFFu) {
                FirstBoneOffset = Obj.BonePaletteOffset;
            } else if (CheckSharedPalette) {
                // Every part points to the exact same BonePaletteOffset (zero bone copy!).
                CHECK(Obj.BonePaletteOffset == FirstBoneOffset);
            }
            ++Count;
        }
        return Count;
    };
    const render::RenderScene ExtractedScene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(CountModularPartObjects(ExtractedScene, true) == 6u);
    CHECK_FALSE(ExtractedScene.MorphChannels.empty());

    // Incompatible cross-rig part mesh (VRoid part on MPFB2 skeleton) must be rejected cleanly!
    WorldRef.TryGet<anim::SkeletalMeshComponent>(ModularParts.back())->MeshAssetPath = "vroid_sample_a/mesh_0";
    const render::RenderScene MismatchScene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(CountModularPartObjects(MismatchScene, false) == 5u);
    for (const world::EntityId PartEnt : ModularParts) {
        REQUIRE(WorldRef.DestroyEntity(PartEnt));
    }
    REQUIRE(WorldRef.DestroyEntity(ModularBody));

    // 4. Verify SelectionOutline on morphed+skinned VrmHeroine and Skeleton Debug Draw lines!
    Ren->SetSelectedEntityId(HeroEnt.Pack64());
    std::string PatchErr;
    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"draw_humanoid_skeleton", true}}, PatchErr));
    render::ImageRgba8 OutlineCaptured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(OutlineCaptured, true));
    CHECK(Ren->GetLastFrameStats().DebugLinesSubmitted >= 40u);
    Ren->SetSelectedEntityId(0ULL);
    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"draw_humanoid_skeleton", false}}, PatchErr));

    // 5. Verify GPU Morph Target evaluation visibly changes close-up face pixels on Mpfb2Human!
    const world::EntityId CamEnt = WorldRef.FindEntityByName("ShowcaseCamera");
    REQUIRE(CamEnt.IsValid());
    WorldRef.TryGet<world::TransformComponent>(CamEnt)->Position = core::WorldPos64{0.80, 1.82, 0.72};
    // Look down world -Z at the face: cameras face local +Z, so turn 180 deg about +Y.
    WorldRef.TryGet<world::TransformComponent>(CamEnt)->Rotation = core::Quat{0.0f, 0.0f, 1.0f, 0.0f};
    WorldRef.TryGet<anim::LookAtIkComponent>(MpfbEnt)->Enabled = false;
    WorldRef.TryGet<anim::AnimatorComponent>(MpfbEnt)->Playing = false;

    auto* MpfbExpr = WorldRef.TryGet<anim::ExpressionComponent>(MpfbEnt);
    REQUIRE(MpfbExpr != nullptr);
    MpfbExpr->Happy = 0.0f;
    MpfbExpr->Angry = 0.0f;
    MpfbExpr->Aa = 0.0f;
    MpfbExpr->Blink = 0.0f;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::ImageRgba8 NeutralFace{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(NeutralFace, true));

    MpfbExpr->Happy = 1.0f;
    MpfbExpr->Aa = 1.0f;
    MpfbExpr->Blink = 1.0f;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::ImageRgba8 MorphedFace{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(MorphedFace, true));

    u32 ChangedBytes = 0u;
    REQUIRE(NeutralFace.Pixels.size() == MorphedFace.Pixels.size());
    for (usize Idx = 0; Idx < NeutralFace.Pixels.size(); ++Idx) {
        if (NeutralFace.Pixels[Idx] != MorphedFace.Pixels[Idx]) {
            ++ChangedBytes;
        }
    }
    CHECK(ChangedBytes > 25u);

    const rhi::ValidationStats Val = Ren->GetDevice().GetValidationStats();
    INFO("M5 Render Validation Errors=" << Val.ErrorCount << " Warnings=" << Val.WarningCount);
    REQUIRE(Val.ErrorCount == 0u);
    REQUIRE(Val.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE(
    "M5 Crowd Skinning + Distance Mesh/Anim LOD Benchmark (56 simultaneous humanoids)",
    "[render][humanoid][benchmark][m5]"
) {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m5-crowd-lod";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Enabled;
    Cfg.EnableGpuValidation = true;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.Window.Width = 1920;
    Cfg.Window.Height = 1080;
    Cfg.WorkerThreads = 4;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Cfg)) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M5 56-humanoid crowd test");
    }
    Engine.ClearWorldScene("empty");

    world::World& WorldRef = Engine.GetWorld();

    // Camera looking toward world -Z (camera turned 180 deg about +Y, since entities face local +Z) and pitched
    // 8 deg down, across a 56-character (8 cols x 7 rows) formation spanning 5m..65m.
    const world::EntityId CamEnt = WorldRef.CreateEntity("CrowdCamera");
    auto& CamTrans = WorldRef.AddOrReplace<world::TransformComponent>(CamEnt);
    CamTrans.Position = core::WorldPos64{0.0, 3.2, 6.0};
    CamTrans.Rotation = glm::angleAxis(glm::pi<f32>(), core::Vec3{0.0f, 1.0f, 0.0f}) *
        glm::angleAxis(glm::radians(8.0f), core::Vec3{1.0f, 0.0f, 0.0f});
    WorldRef.AddOrReplace<world::CameraComponent>(CamEnt).Primary = true;

    const world::EntityId EnvEnt = WorldRef.CreateEntity("CrowdSun");
    WorldRef.AddOrReplace<world::DirectionalLightComponent>(EnvEnt);
    WorldRef.AddOrReplace<world::EnvironmentComponent>(EnvEnt);

    constexpr int Cols = 8;
    constexpr int Rows = 7;  // 56 simultaneous animated humanoids (>= 50 M5 exit gate!)
    for (int R = 0; R < Rows; ++R) {
        for (int C = 0; C < Cols; ++C) {
            const int Index = R * Cols + C;
            const world::EntityId Ent = WorldRef.CreateEntity("CrowdHumanoid_" + std::to_string(Index));
            auto& Trans = WorldRef.AddOrReplace<world::TransformComponent>(Ent);
            Trans.Position = core::WorldPos64{
                (static_cast<f64>(C) - 3.5) * 1.65,
                0.0,
                -static_cast<f64>(R) * 9.5,
            };

            auto& SkelMesh = WorldRef.AddOrReplace<anim::SkeletalMeshComponent>(Ent);
            if ((Index % 2) == 1) {
                SkelMesh.MeshAssetPath = "vroid_sample_a";
                SkelMesh.SkeletonAssetPath = "vroid_sample_a/skeleton";
                SkelMesh.AvatarAssetPath = "vroid_sample_a/avatar";
            } else {
                SkelMesh.MeshAssetPath = "mpfb2_human";
                SkelMesh.SkeletonAssetPath = "mpfb2_human/skeleton";
                SkelMesh.AvatarAssetPath = "mpfb2_human/avatar";
            }

            auto& Anim = WorldRef.AddOrReplace<anim::AnimatorComponent>(Ent);
            Anim.Mode = anim::AnimPlaybackMode::AnimGraph;
            Anim.AnimGraphProfile = "default";
            Anim.LocalMoveVelocity = core::Vec2{0.0f, 2.5f};
            Anim.LocomotionSpeedMps = 2.5f;
            Anim.CurrentTimeSeconds = static_cast<f32>(Index % 10) * 0.08f;

            auto& Expr = WorldRef.AddOrReplace<anim::ExpressionComponent>(Ent);
            Expr.Happy = 0.65f;
            Expr.AutoBlinkEnabled = true;
        }
    }

    std::string PatchErr;
    REQUIRE(Engine.GetTuning()
                .PatchFromJson(nlohmann::json{{"enable_anim_lod_throttling", true}, {"force_mesh_lod", -1}}, PatchErr));

    // Warm up streaming + PSOs + IBL bake.
    REQUIRE(Engine.StepFrames(6) == 6ULL);
    render::Renderer* Ren = Engine.GetRenderer();
    REQUIRE(Ren != nullptr);

    // Measure GPU/CPU frame budget over 12 frames with automatic distance Mesh + Anim LOD.
    f64 TotalGpuMs = 0.0;
    u32 LodTriangles = 0u;
    for (int Frame = 0; Frame < 12; ++Frame) {
        REQUIRE(Engine.StepFrame());
        TotalGpuMs += Ren->GetLastFrameStats().GpuFrameTimeMs;
        LodTriangles = Ren->GetLastFrameStats().TrianglesSubmitted;
    }
    const f64 AvgGpuMs = TotalGpuMs / 12.0;
    INFO("56-Humanoid 1080p Crowd AvgGpuMs=" << AvgGpuMs << " LodTriangles=" << LodTriangles);
    CHECK(Ren->GetLastFrameStats().InstancesSubmitted >= 56u);

    // Force all 56 humanoids to LOD0 and verify automatic distance LOD reduced triangle count!
    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"force_mesh_lod", 0}}, PatchErr));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    const u32 ForcedLod0Triangles = Ren->GetLastFrameStats().TrianglesSubmitted;
    CHECK(LodTriangles < ForcedLod0Triangles);

#if defined(NDEBUG)
    if (!Ren->GetDevice().GetProperties().IsSoftwareRasterizer) {
        // M5 Exit Criterion: 50+ simultaneous humanoid skinning + LOD maintains 60 FPS (< 16.67 ms) on hardware GPUs.
        CHECK(AvgGpuMs < 16.67);
    }
#endif

    const rhi::ValidationStats Val = Ren->GetDevice().GetValidationStats();
    REQUIRE(Val.ErrorCount == 0u);
    REQUIRE(Val.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}
