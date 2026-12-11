#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <vector>

#include "AnimationWriteKey.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "RuntimeWriteKey.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/EngineTuningStore.h"
#include "plana/world/World.h"

TEST_CASE("Humanoid Showcase Morph Targets, AlphaBlend, Zero-Copy Modular Parts, & VVL=0", "[render][humanoid]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-render-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless render test");
    }

    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // 1. Verify HdrTransparentPbrPass executed inside RenderGraph v2 for AlphaMode::Blend visors.
    const core::Json GraphJson = TargetRenderer->GetLastRenderGraph().Inspect();
    REQUIRE(GraphJson.Contains("scheduled_passes"));
    bool FoundTransparentPass = false;
    for (const auto& PassEntry : GraphJson["scheduled_passes"].Elements()) {
        if (PassEntry.Contains("name") && PassEntry["name"] == "HdrTransparentPbrPass") {
            FoundTransparentPass = true;
            break;
        }
    }
    CHECK(FoundTransparentPass);

    // 2. Verify modular parts (one SkinnedMesh entity per part, LeaderPose -> body) share the body's single
    // palette: the VRoid face, body and hair meshes as parts of one skeleton-only body.
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId HeroEntity = WorldRef.FindEntityByName("VrmHeroine");
    const world::EntityId MannequinEntity = WorldRef.FindEntityByName("Mannequin");
    REQUIRE(HeroEntity.IsValid());
    REQUIRE(MannequinEntity.IsValid());

    const world::EntityId ModularBody = WorldRef.Spawn("ModularTestBody");
    {
        WorldRef.AddOrReplace<world::TransformComponent>(ModularBody).Position = core::WorldPosition64{0.0, 0.0, -2.5};
        WorldRef.AddOrReplace<world::MeshComponent>(ModularBody);
        auto& BodySkeleton = WorldRef.AddOrReplace<anim::SkinnedMeshComponent>(ModularBody);
        BodySkeleton.SkeletonAssetPath = "engine://models/vroid_sample_a/skeleton";
        BodySkeleton.AvatarAssetPath = "engine://models/vroid_sample_a/avatar";
        WorldRef.AddOrReplace<anim::AnimatorComponent>(ModularBody);
        WorldRef.AddOrReplace<anim::AnimationGraphPlayerComponent>(ModularBody);
    }
    const core::Uuid ModularBodyUuid = WorldRef.GetUuid(ModularBody);
    std::vector<world::EntityId> ModularParts;
    const std::vector<std::string> PartMeshes{
        "engine://models/vroid_sample_a/mesh_0",
        "engine://models/vroid_sample_a/mesh_1",
        "engine://models/vroid_sample_a/mesh_2",
    };
    for (const std::string& PartMesh : PartMeshes) {
        const world::EntityId PartEntity = WorldRef.Spawn("ModularTestPart");
        WorldRef.AddOrReplace<world::TransformComponent>(PartEntity);
        WorldRef.AddOrReplace<world::MeshComponent>(PartEntity).MeshAssetPath = PartMesh;
        auto& PartSkeleton = WorldRef.AddOrReplace<anim::SkinnedMeshComponent>(PartEntity);
        PartSkeleton.SkeletonAssetPath.clear();
        PartSkeleton.AvatarAssetPath.clear();
        WorldRef.AddOrReplace<anim::LeaderPoseComponent>(PartEntity).Leader.Id = ModularBodyUuid;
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
    WorldRef.TryGet<world::MeshComponent>(ModularParts.back())->MeshAssetPath = "engine://models/ual_mannequin/mesh_0";
    const render::RenderScene MismatchScene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(CountModularPartObjects(MismatchScene, false) == 2u);
    for (const world::EntityId PartEntity : ModularParts) {
        REQUIRE(WorldRef.Despawn(PartEntity));
    }
    REQUIRE(WorldRef.Despawn(ModularBody));

    // 4. Verify SelectionOutline on morphed+skinned VrmHeroine and Skeleton Debug Draw lines!
    TargetRenderer->SetSelectedEntityId(HeroEntity.Pack64());
    REQUIRE(Engine.GetRenderTuning().PatchFromJson(core::Json{{"draw_humanoid_skeleton", true}}));
    render::ImageRgba8 OutlineCaptured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(OutlineCaptured, true));
    CHECK(TargetRenderer->GetLastFrameStats().DebugLinesSubmitted >= 40u);
    TargetRenderer->SetSelectedEntityId(0ULL);
    REQUIRE(Engine.GetRenderTuning().PatchFromJson(core::Json{{"draw_humanoid_skeleton", false}}));

    // 5. Verify GPU Morph Target evaluation visibly changes close-up face pixels on VrmHeroine (eyes ~1.41 m)!
    const world::EntityId CameraEntity = WorldRef.FindEntityByName("ShowcaseCamera");
    REQUIRE(CameraEntity.IsValid());
    const core::WorldPosition64 HeroPosition = WorldRef.TryGet<world::TransformComponent>(HeroEntity)->Position;
    WorldRef.TryGet<world::TransformComponent>(CameraEntity)->Position =
        core::WorldPosition64{HeroPosition.X, HeroPosition.Y + 1.38, HeroPosition.Z - 0.55};
    // Look down world +Z at the face: cameras face local -Z, so turn 180 deg about +Y.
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
    INFO("Render Validation Errors=" << Value.ErrorCount << " Warnings=" << Value.WarningCount);
    REQUIRE(Value.ErrorCount == 0u);
    REQUIRE(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE(
    "Crowd Skinning + Distance Mesh/Animation LOD Benchmark (56 simultaneous humanoids)",
    "[render][humanoid][benchmark]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-crowd-lod";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.Window.Width = 1920;
    Config.Window.Height = 1080;
    Config.WorkerThreads = 4;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping 56-humanoid crowd test");
    }
    Engine.ClearWorldScene("empty");

    world::World& WorldRef = Engine.GetWorld();

    // Camera looking toward world +Z (camera turned 180 deg about +Y, since entities face local -Z) and pitched
    // 8 deg down, across a 56-character (8 cols x 7 rows) formation spanning 5m..65m.
    const world::EntityId CameraEntity = WorldRef.Spawn("CrowdCamera");
    auto& CameraTransform = WorldRef.AddOrReplace<world::TransformComponent>(CameraEntity);
    CameraTransform.Position = core::WorldPosition64{0.0, 3.2, -6.0};
    CameraTransform.Rotation =
        glm::angleAxis(glm::pi<f32>(), core::Axis::Up) * glm::angleAxis(glm::radians(8.0f), -core::Axis::Right);
    WorldRef.AddOrReplace<world::CameraComponent>(CameraEntity);

    const world::EntityId EnvironmentEntity = WorldRef.Spawn("CrowdSun");
    WorldRef.AddOrReplace<world::TransformComponent>(EnvironmentEntity);
    WorldRef.AddOrReplace<world::DirectionalLightComponent>(EnvironmentEntity);
    WorldRef.AddOrReplace<world::EnvironmentComponent>(EnvironmentEntity);

    constexpr plana::i32 Cols = 8;
    constexpr plana::i32 Rows = 7;  // 56 simultaneous animated humanoids (budget: at least 50)
    for (plana::i32 R = 0; R < Rows; ++R) {
        for (plana::i32 C = 0; C < Cols; ++C) {
            const plana::i32 Index = R * Cols + C;
            const world::EntityId Entity = WorldRef.Spawn("CrowdHumanoid_" + std::to_string(Index));
            auto& Transform = WorldRef.AddOrReplace<world::TransformComponent>(Entity);
            Transform.Position = core::WorldPosition64{
                (3.5 - static_cast<f64>(C)) * 1.65,
                0.0,
                static_cast<f64>(R) * 9.5,
            };

            WorldRef.AddOrReplace<world::MeshComponent>(Entity).MeshAssetPath = "engine://models/vroid_sample_a";
            auto& SkeletonMesh = WorldRef.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
            if ((Index % 2) == 1) {
                SkeletonMesh.SkeletonAssetPath = "engine://models/vroid_sample_a/skeleton";
                SkeletonMesh.AvatarAssetPath = "engine://models/vroid_sample_a/avatar";
            } else {
                WorldRef.TryGet<world::MeshComponent>(Entity)->MeshAssetPath = "engine://models/ual_mannequin/mesh_0";
                SkeletonMesh.SkeletonAssetPath = "engine://models/ual_mannequin/skeleton";
                SkeletonMesh.AvatarAssetPath = "engine://models/ual_mannequin/avatar";
            }

            auto& Animation = WorldRef.AddOrReplace<anim::AnimatorComponent>(Entity);
            WorldRef.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Profile = "default";
            Animation.StartTimeSec = static_cast<f32>(Index % 10) * 0.08f;
            WorldRef.AddOrReplace<anim::AnimatorRuntimeComponent>(
                anim::AnimationWrite,
                Entity,
                anim::MakeAnimatorRuntime(&Animation)
            );
            auto& Motion = WorldRef.AddOrReplace<anim::LocomotionInputRuntimeComponent>(runtime::RuntimeWrite, Entity);
            Motion.LocalMoveVelocityMps = core::Vec2{0.0f, -2.5f};  // [x, z]: forward is -Z.
            Motion.LocomotionSpeedMps = 2.5f;

            auto& Expression = WorldRef.AddOrReplace<anim::ExpressionComponent>(Entity);
            Expression.Happy = 0.65f;
            Expression.AutoBlinkEnabled = true;
        }
    }

    REQUIRE(Engine.GetEngineTuning().PatchFromJson(core::Json{{"enable_animation_lod_throttling", true}}));
    REQUIRE(Engine.GetRenderTuning().PatchFromJson(core::Json{{"force_mesh_lod", -1}}));

    // Warm up streaming + PSOs + IBL bake.
    REQUIRE(Engine.StepFrames(6) == 6ULL);
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // Measure GPU/CPU frame budget over 12 frames with automatic distance Mesh + Animation LOD.
    f64 TotalGpuMs = 0.0;
    u32 LodTriangles = 0u;
    for (plana::i32 Frame = 0; Frame < 12; ++Frame) {
        REQUIRE(Engine.StepFrame());
        TotalGpuMs += TargetRenderer->GetLastFrameStats().GpuFrameTimeMs;
        LodTriangles = TargetRenderer->GetLastFrameStats().TrianglesSubmitted;
    }
    const f64 AverageGpuMs = TotalGpuMs / 12.0;
    INFO("56-Humanoid 1080p Crowd AverageGpuMs=" << AverageGpuMs << " LodTriangles=" << LodTriangles);
    CHECK(TargetRenderer->GetLastFrameStats().InstancesSubmitted >= 56u);

    // Force all 56 humanoids to LOD0 and verify automatic distance LOD reduced triangle count!
    REQUIRE(Engine.GetRenderTuning().PatchFromJson(core::Json{{"force_mesh_lod", 0}}));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    const u32 ForcedLod0Triangles = TargetRenderer->GetLastFrameStats().TrianglesSubmitted;
    CHECK(LodTriangles < ForcedLod0Triangles);

#if defined(NDEBUG)
    if (!TargetRenderer->GetDevice().GetProperties().IsSoftwareRasterizer) {
        // Budget: 50+ simultaneous humanoid skinning + LOD maintains 60 FPS (< 16.67 ms) on hardware GPUs.
        CHECK(AverageGpuMs < 16.67);
    }
#endif

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    REQUIRE(Value.ErrorCount == 0u);
    REQUIRE(Value.WarningCount == 0u);

    Engine.Shutdown();
}
