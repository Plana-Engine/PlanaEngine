#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "TestGpu.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

}  // namespace

TEST_CASE(
    "M5 Humanoid Showcase Morph Targets, AlphaBlend, Zero-Copy Modular Parts, & VVL=0",
    "[render][humanoid][m5]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m5-render-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/m5_humanoid_showcase.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless M5 render test");
    }

    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // 1. Verify HdrTransparentPbrPass executed inside RenderGraph v2 for AlphaMode::Blend visors.
    const nlohmann::json GraphJson = TargetRenderer->GetLastRenderGraph().Inspect();
    REQUIRE(GraphJson.contains("scheduled_passes"));
    bool FoundTransparentPass = false;
    for (const auto& PassEntry : GraphJson["scheduled_passes"]) {
        if (PassEntry.contains("name") && PassEntry["name"] == "HdrTransparentPbrPass") {
            FoundTransparentPass = true;
            break;
        }
    }
    CHECK(FoundTransparentPass);

    // 2. Verify modular parts (one SkeletalMesh entity per part, MasterPose -> body) share the body's single
    // palette: the VRoid face, body and hair meshes as parts of one skeleton-only body.
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId HeroEntity = WorldRef.FindEntityByName("VrmHeroine");
    const world::EntityId MannequinEntity = WorldRef.FindEntityByName("Mannequin");
    REQUIRE(HeroEntity.IsValid());
    REQUIRE(MannequinEntity.IsValid());

    const world::EntityId ModularBody = WorldRef.CreateEntity("ModularTestBody");
    {
        WorldRef.AddOrReplace<world::TransformComponent>(ModularBody).Position = core::WorldPosition64{0.0, 0.0, -2.5};
        auto& BodySkeleton = WorldRef.AddOrReplace<anim::SkeletalMeshComponent>(ModularBody);
        BodySkeleton.MeshAssetPath.clear();
        BodySkeleton.SkeletonAssetPath = "vroid_sample_a/skeleton";
        BodySkeleton.AvatarAssetPath = "vroid_sample_a/avatar";
        auto& BodyAnimation = WorldRef.AddOrReplace<anim::AnimatorComponent>(ModularBody);
        BodyAnimation.Mode = anim::AnimationPlaybackMode::AnimationGraph;
    }
    const core::Uuid ModularBodyUuid = WorldRef.GetUuid(ModularBody);
    std::vector<world::EntityId> ModularParts;
    const std::vector<std::string> PartMeshes{
        "vroid_sample_a/mesh_0",
        "vroid_sample_a/mesh_1",
        "vroid_sample_a/mesh_2",
    };
    for (const std::string& PartMesh : PartMeshes) {
        const world::EntityId PartEntity = WorldRef.CreateEntity("ModularTestPart");
        WorldRef.AddOrReplace<world::TransformComponent>(PartEntity);
        auto& PartSkeleton = WorldRef.AddOrReplace<anim::SkeletalMeshComponent>(PartEntity);
        PartSkeleton.MeshAssetPath = PartMesh;
        PartSkeleton.SkeletonAssetPath.clear();
        PartSkeleton.AvatarAssetPath.clear();
        PartSkeleton.MasterPose.Id = ModularBodyUuid;
        ModularParts.push_back(PartEntity);
    }
    REQUIRE(Engine.StepFrames(2) == 2ULL);

    const auto CountModularPartObjects = [&](const render::RenderScene& Scene, bool CheckSharedPalette) -> u32 {
        u32 Count = 0u;
        u32 FirstBoneOffset = 0xFFFFFFFFu;
        for (const render::RenderObject& Object : Scene.Objects) {
            if (!Object.HasSkinning ||
                std::ranges::find(ModularParts, world::EntityId::Unpack64(Object.EntityId)) == ModularParts.end()) {
                continue;
            }
            if (FirstBoneOffset == 0xFFFFFFFFu) {
                FirstBoneOffset = Object.BonePaletteOffset;
            } else if (CheckSharedPalette) {
                // Every part points to the exact same BonePaletteOffset (zero bone copy!).
                CHECK(Object.BonePaletteOffset == FirstBoneOffset);
            }
            ++Count;
        }
        return Count;
    };
    const render::RenderScene ExtractedScene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(CountModularPartObjects(ExtractedScene, true) == 3u);
    CHECK_FALSE(ExtractedScene.MorphChannels.empty());

    // Incompatible cross-rig part mesh (mannequin part on the VRoid skeleton) must be rejected cleanly!
    WorldRef.TryGet<anim::SkeletalMeshComponent>(ModularParts.back())->MeshAssetPath = "ual_mannequin/mesh_0";
    const render::RenderScene MismatchScene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(CountModularPartObjects(MismatchScene, false) == 2u);
    for (const world::EntityId PartEntity : ModularParts) {
        REQUIRE(WorldRef.DestroyEntity(PartEntity));
    }
    REQUIRE(WorldRef.DestroyEntity(ModularBody));

    // 4. Verify SelectionOutline on morphed+skinned VrmHeroine and Skeleton Debug Draw lines!
    TargetRenderer->SetSelectedEntityId(HeroEntity.Pack64());
    std::string PatchError;
    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"draw_humanoid_skeleton", true}}, PatchError));
    render::ImageRgba8 OutlineCaptured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(OutlineCaptured, true));
    CHECK(TargetRenderer->GetLastFrameStats().DebugLinesSubmitted >= 40u);
    TargetRenderer->SetSelectedEntityId(0ULL);
    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"draw_humanoid_skeleton", false}}, PatchError));

    // 5. Verify GPU Morph Target evaluation visibly changes close-up face pixels on VrmHeroine (eyes ~1.41 m)!
    const world::EntityId CameraEntity = WorldRef.FindEntityByName("ShowcaseCamera");
    REQUIRE(CameraEntity.IsValid());
    const core::WorldPosition64 HeroPosition = WorldRef.TryGet<world::TransformComponent>(HeroEntity)->Position;
    WorldRef.TryGet<world::TransformComponent>(CameraEntity)->Position =
        core::WorldPosition64{HeroPosition.X, HeroPosition.Y + 1.38, HeroPosition.Z + 0.55};
    // Look down world -Z at the face: cameras face local +Z, so turn 180 deg about +Y.
    WorldRef.TryGet<world::TransformComponent>(CameraEntity)->Rotation = core::Quat{0.0f, 0.0f, 1.0f, 0.0f};
    WorldRef.TryGet<anim::LookAtIkComponent>(HeroEntity)->Enabled = false;
    WorldRef.TryGet<anim::AnimatorComponent>(HeroEntity)->Playing = false;

    auto* HeroExpression = WorldRef.TryGet<anim::ExpressionComponent>(HeroEntity);
    REQUIRE(HeroExpression != nullptr);
    HeroExpression->Happy = 0.0f;
    HeroExpression->Angry = 0.0f;
    HeroExpression->Aa = 0.0f;
    HeroExpression->Blink = 0.0f;
    HeroExpression->Relaxed = 0.0f;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::ImageRgba8 NeutralFace{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(NeutralFace, true));

    HeroExpression->Happy = 1.0f;
    HeroExpression->Aa = 1.0f;
    HeroExpression->Blink = 1.0f;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::ImageRgba8 MorphedFace{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(MorphedFace, true));

    u32 ChangedBytes = 0u;
    REQUIRE(NeutralFace.Pixels.size() == MorphedFace.Pixels.size());
    for (usize Index = 0; Index < NeutralFace.Pixels.size(); ++Index) {
        if (NeutralFace.Pixels[Index] != MorphedFace.Pixels[Index]) {
            ++ChangedBytes;
        }
    }
    CHECK(ChangedBytes > 25u);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    INFO("M5 Render Validation Errors=" << Value.ErrorCount << " Warnings=" << Value.WarningCount);
    REQUIRE(Value.ErrorCount == 0u);
    REQUIRE(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "M5 Crowd Skinning + Distance Mesh/Animation LOD Benchmark (56 simultaneous humanoids)",
    "[render][humanoid][benchmark][m5]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m5-crowd-lod";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.Window.Width = 1920;
    Config.Window.Height = 1080;
    Config.WorkerThreads = 4;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping M5 56-humanoid crowd test");
    }
    Engine.ClearWorldScene("empty");

    world::World& WorldRef = Engine.GetWorld();

    // Camera looking toward world -Z (camera turned 180 deg about +Y, since entities face local +Z) and pitched
    // 8 deg down, across a 56-character (8 cols x 7 rows) formation spanning 5m..65m.
    const world::EntityId CameraEntity = WorldRef.CreateEntity("CrowdCamera");
    auto& CameraTransform = WorldRef.AddOrReplace<world::TransformComponent>(CameraEntity);
    CameraTransform.Position = core::WorldPosition64{0.0, 3.2, 6.0};
    CameraTransform.Rotation = glm::angleAxis(glm::pi<f32>(), core::Vec3{0.0f, 1.0f, 0.0f}) *
        glm::angleAxis(glm::radians(8.0f), core::Vec3{1.0f, 0.0f, 0.0f});
    WorldRef.AddOrReplace<world::CameraComponent>(CameraEntity).Primary = true;

    const world::EntityId EnvironmentEntity = WorldRef.CreateEntity("CrowdSun");
    WorldRef.AddOrReplace<world::DirectionalLightComponent>(EnvironmentEntity);
    WorldRef.AddOrReplace<world::EnvironmentComponent>(EnvironmentEntity);

    constexpr int Cols = 8;
    constexpr int Rows = 7;  // 56 simultaneous animated humanoids (>= 50 M5 exit gate!)
    for (int R = 0; R < Rows; ++R) {
        for (int C = 0; C < Cols; ++C) {
            const int Index = R * Cols + C;
            const world::EntityId Entity = WorldRef.CreateEntity("CrowdHumanoid_" + std::to_string(Index));
            auto& Transform = WorldRef.AddOrReplace<world::TransformComponent>(Entity);
            Transform.Position = core::WorldPosition64{
                (static_cast<f64>(C) - 3.5) * 1.65,
                0.0,
                -static_cast<f64>(R) * 9.5,
            };

            auto& SkeletonMesh = WorldRef.AddOrReplace<anim::SkeletalMeshComponent>(Entity);
            if ((Index % 2) == 1) {
                SkeletonMesh.MeshAssetPath = "vroid_sample_a";
                SkeletonMesh.SkeletonAssetPath = "vroid_sample_a/skeleton";
                SkeletonMesh.AvatarAssetPath = "vroid_sample_a/avatar";
            } else {
                SkeletonMesh.MeshAssetPath = "ual_mannequin/mesh_0";
                SkeletonMesh.SkeletonAssetPath = "ual_mannequin/skeleton";
                SkeletonMesh.AvatarAssetPath = "ual_mannequin/avatar";
            }

            auto& Animation = WorldRef.AddOrReplace<anim::AnimatorComponent>(Entity);
            Animation.Mode = anim::AnimationPlaybackMode::AnimationGraph;
            Animation.AnimationGraphProfile = "default";
            Animation.LocalMoveVelocity = core::Vec2{0.0f, 2.5f};
            Animation.LocomotionSpeedMps = 2.5f;
            Animation.CurrentTimeSec = static_cast<f32>(Index % 10) * 0.08f;

            auto& Expression = WorldRef.AddOrReplace<anim::ExpressionComponent>(Entity);
            Expression.Happy = 0.65f;
            Expression.AutoBlinkEnabled = true;
        }
    }

    std::string PatchError;
    REQUIRE(Engine.GetTuning().PatchFromJson(
        nlohmann::json{{"enable_animation_lod_throttling", true}, {"force_mesh_lod", -1}},
        PatchError
    ));

    // Warm up streaming + PSOs + IBL bake.
    REQUIRE(Engine.StepFrames(6) == 6ULL);
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // Measure GPU/CPU frame budget over 12 frames with automatic distance Mesh + Animation LOD.
    f64 TotalGpuMs = 0.0;
    u32 LodTriangles = 0u;
    for (int Frame = 0; Frame < 12; ++Frame) {
        REQUIRE(Engine.StepFrame());
        TotalGpuMs += TargetRenderer->GetLastFrameStats().GpuFrameTimeMs;
        LodTriangles = TargetRenderer->GetLastFrameStats().TrianglesSubmitted;
    }
    const f64 AverageGpuMs = TotalGpuMs / 12.0;
    INFO("56-Humanoid 1080p Crowd AverageGpuMs=" << AverageGpuMs << " LodTriangles=" << LodTriangles);
    CHECK(TargetRenderer->GetLastFrameStats().InstancesSubmitted >= 56u);

    // Force all 56 humanoids to LOD0 and verify automatic distance LOD reduced triangle count!
    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"force_mesh_lod", 0}}, PatchError));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    const u32 ForcedLod0Triangles = TargetRenderer->GetLastFrameStats().TrianglesSubmitted;
    CHECK(LodTriangles < ForcedLod0Triangles);

#if defined(NDEBUG)
    if (!TargetRenderer->GetDevice().GetProperties().IsSoftwareRasterizer) {
        // M5 Exit Criterion: 50+ simultaneous humanoid skinning + LOD maintains 60 FPS (< 16.67 ms) on hardware GPUs.
        CHECK(AverageGpuMs < 16.67);
    }
#endif

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    REQUIRE(Value.ErrorCount == 0u);
    REQUIRE(Value.WarningCount == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
