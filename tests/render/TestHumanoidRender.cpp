#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <vector>

#include "AnimationWriteKey.h"
#include "GameplayWriteKey.h"
#include "TestAnimationGraphs.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/PathText.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderGraph.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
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
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.GameContentRootDirectory = test::GetTestGameContentDirectory().string();
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless render test");
    }

    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);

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

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId HeroEntity = WorldRef.FindEntityByName("VrmHeroine");
    const world::EntityId MannequinEntity = WorldRef.FindEntityByName("Mannequin");
    REQUIRE(HeroEntity.IsValid());
    REQUIRE(MannequinEntity.IsValid());

    const world::EntityId ModularBody = WorldRef.Spawn("ModularTestBody");
    {
        WorldRef.AddOrReplace<world::TransformComponent>(
            ModularBody,
            world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.0, -2.5}}
        );
        WorldRef.AddOrReplace<world::MeshComponent>(ModularBody);
        auto& BodySkeleton = WorldRef.AddOrReplace<anim::SkinnedMeshComponent>(ModularBody);
        BodySkeleton.SkeletonAssetPath =
            core::SkeletonPath("engine://models/vroid_sample_a/vroid_sample_a.vrm/skeleton");
        BodySkeleton.AvatarAssetPath = core::AvatarPath("engine://models/vroid_sample_a/vroid_sample_a.vrm/avatar");
        WorldRef.AddOrReplace<anim::AnimatorComponent>(ModularBody);
        WorldRef.AddOrReplace<anim::AnimationGraphPlayerComponent>(ModularBody).Graph =
            core::AnimationGraphPath(test::BlendSpaceGraph);
    }
    const core::Uuid ModularBodyUuid = WorldRef.GetUuid(ModularBody);
    std::vector<world::EntityId> ModularParts;
    const std::vector<std::string> PartMeshes{
        "engine://models/vroid_sample_a/vroid_sample_a.vrm/mesh_0",
        "engine://models/vroid_sample_a/vroid_sample_a.vrm/mesh_1",
        "engine://models/vroid_sample_a/vroid_sample_a.vrm/mesh_2",
    };
    for (const std::string& PartMesh : PartMeshes) {
        const world::EntityId PartEntity = WorldRef.Spawn("ModularTestPart");
        WorldRef.AddOrReplace<world::TransformComponent>(PartEntity);
        WorldRef.AddOrReplace<world::MeshComponent>(PartEntity).MeshAssetPath =
            core::MeshPath(core::PathText{PartMesh});
        auto& PartSkeleton = WorldRef.AddOrReplace<anim::SkinnedMeshComponent>(PartEntity);
        PartSkeleton.SkeletonAssetPath = {};
        PartSkeleton.AvatarAssetPath = {};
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
                CHECK(Object.BonePaletteOffset == FirstBoneOffset);
            }
            ++Count;
        }
        return Count;
    };
    const render::RenderScene ExtractedScene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(CountModularPartObjects(ExtractedScene, true) == 3u);
    CHECK_FALSE(ExtractedScene.MorphChannels.empty());

    WorldRef.Get<world::MeshComponent>(ModularParts.back()).MeshAssetPath =
        core::MeshPath("engine://models/ual_mannequin/ual_mannequin.glb/mesh_0");
    const render::RenderScene MismatchScene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(CountModularPartObjects(MismatchScene, false) == 2u);
    for (const world::EntityId PartEntity : ModularParts) {
        REQUIRE(WorldRef.IsAlive(PartEntity));
        WorldRef.Despawn(PartEntity);
    }
    REQUIRE(WorldRef.IsAlive(ModularBody));
    WorldRef.Despawn(ModularBody);

    TargetRenderer->SetSelectedEntityIds({HeroEntity.Pack64()});
    REQUIRE(Engine.PatchTuning("debug_draw", core::Json{{"humanoid_skeleton", true}}));
    render::ImageRgba8 OutlineCaptured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(OutlineCaptured, true));
    CHECK(TargetRenderer->GetLastFrameStats().DebugLinesSubmitted >= 40u);
    TargetRenderer->SetSelectedEntityIds({});
    REQUIRE(Engine.PatchTuning("debug_draw", core::Json{{"humanoid_skeleton", false}}));

    const world::EntityId CameraEntity = WorldRef.FindEntityByName("ShowcaseCamera");
    REQUIRE(CameraEntity.IsValid());
    const core::WorldPosition64 HeroPosition = WorldRef.Get<world::TransformComponent>(HeroEntity).Position;
    {
        auto Edited = WorldRef.Get<world::TransformComponent>(CameraEntity);
        Edited.Position = core::WorldPosition64{HeroPosition.X, HeroPosition.Y + 1.38, HeroPosition.Z - 0.55};
        WorldRef.Set(CameraEntity, Edited);
    }
    {
        auto Edited = WorldRef.Get<world::TransformComponent>(CameraEntity);
        Edited.Rotation = core::Quat{0.0f, 0.0f, 1.0f, 0.0f};
        WorldRef.Set(CameraEntity, Edited);
    }
    WorldRef.Get<anim::LookAtIkComponent>(HeroEntity).Weight = 0.0f;
    WorldRef.Get<anim::AnimatorComponent>(HeroEntity).Playing = false;

    auto* HeroExpression = WorldRef.TryGet<anim::ExpressionComponent>(HeroEntity);
    REQUIRE(HeroExpression != nullptr);
    HeroExpression->HappyWeight = 0.0f;
    HeroExpression->AngryWeight = 0.0f;
    HeroExpression->AaWeight = 0.0f;
    HeroExpression->BlinkWeight = 0.0f;
    HeroExpression->RelaxedWeight = 0.0f;
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    render::ImageRgba8 NeutralFace{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(NeutralFace, true));

    HeroExpression->HappyWeight = 1.0f;
    HeroExpression->AaWeight = 1.0f;
    HeroExpression->BlinkWeight = 1.0f;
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

TEST_CASE("Crowd skinning picks distance mesh/animation LOD (56 simultaneous humanoids)", "[render][humanoid]") {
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

    const world::EntityId CameraEntity = WorldRef.Spawn("CrowdCamera");
    world::TransformComponent CameraTransform{};
    CameraTransform.Position = core::WorldPosition64{0.0, 3.2, -6.0};
    CameraTransform.Rotation =
        glm::angleAxis(glm::pi<f32>(), core::Axis::Up) * glm::angleAxis(glm::radians(8.0f), -core::Axis::Right);
    WorldRef.AddOrReplace<world::TransformComponent>(CameraEntity, CameraTransform);
    WorldRef.AddOrReplace<world::CameraComponent>(CameraEntity);

    const world::EntityId EnvironmentEntity = WorldRef.Spawn("CrowdSun");
    WorldRef.AddOrReplace<world::TransformComponent>(EnvironmentEntity);
    WorldRef.AddOrReplace<world::DirectionalLightComponent>(EnvironmentEntity);
    WorldRef.AddOrReplace<world::EnvironmentComponent>(EnvironmentEntity);

    constexpr plana::i32 Cols = 8;
    constexpr plana::i32 Rows = 7;  // 56 simultaneous animated humanoids
    for (plana::i32 R = 0; R < Rows; ++R) {
        for (plana::i32 C = 0; C < Cols; ++C) {
            const plana::i32 Index = R * Cols + C;
            const world::EntityId Entity = WorldRef.Spawn("CrowdHumanoid_" + std::to_string(Index));
            WorldRef.AddOrReplace<world::TransformComponent>(
                Entity,
                world::TransformComponent{
                    .Position = core::WorldPosition64{
                        (3.5 - static_cast<f64>(C)) * 1.65,
                        0.0,
                        static_cast<f64>(R) * 9.5,
                    }
                }
            );

            WorldRef.AddOrReplace<world::MeshComponent>(Entity).MeshAssetPath =
                core::MeshPath("engine://models/vroid_sample_a/vroid_sample_a.vrm");
            auto& SkeletonMesh = WorldRef.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
            if ((Index % 2) == 1) {
                SkeletonMesh.SkeletonAssetPath =
                    core::SkeletonPath("engine://models/vroid_sample_a/vroid_sample_a.vrm/skeleton");
                SkeletonMesh.AvatarAssetPath =
                    core::AvatarPath("engine://models/vroid_sample_a/vroid_sample_a.vrm/avatar");
            } else {
                WorldRef.Get<world::MeshComponent>(Entity).MeshAssetPath =
                    core::MeshPath("engine://models/ual_mannequin/ual_mannequin.glb/mesh_0");
                SkeletonMesh.SkeletonAssetPath =
                    core::SkeletonPath("engine://models/ual_mannequin/ual_mannequin.glb/skeleton");
                SkeletonMesh.AvatarAssetPath =
                    core::AvatarPath("engine://models/ual_mannequin/ual_mannequin.glb/avatar");
            }

            auto& Animation = WorldRef.AddOrReplace<anim::AnimatorComponent>(Entity);
            WorldRef.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
                core::AnimationGraphPath(test::BlendSpaceGraph);
            Animation.StartTimeSec = static_cast<f32>(Index % 10) * 0.08f;
            WorldRef.AddOrReplace<anim::AnimatorRuntimeComponent>(
                anim::AnimationWrite,
                Entity,
                anim::MakeAnimatorRuntime(&Animation)
            );
            auto& Motion =
                WorldRef.AddOrReplace<anim::LocomotionInputRuntimeComponent>(gameplay::GameplayWrite, Entity);
            Motion.LocalMoveVelocityXzMps = core::Vec2{0.0f, -2.5f};  // [x, z]: forward is -Z.
            Motion.LocomotionSpeedMps = 2.5f;

            auto& Expression = WorldRef.AddOrReplace<anim::ExpressionComponent>(Entity);
            Expression.HappyWeight = 0.65f;
            Expression.AutoBlinkEnabled = true;
        }
    }

    REQUIRE(Engine.PatchTuning("animation", core::Json{{"enable_lod_throttling", true}}));
    REQUIRE(Engine.PatchTuning("render", core::Json{{"force_mesh_lod", -1}}));

    REQUIRE(Engine.StepFrames(6) == 6ULL);
    render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    REQUIRE(Engine.StepFrames(12) == 12ULL);
    const u32 LodTriangles = TargetRenderer->GetLastFrameStats().TrianglesSubmitted;
    INFO("56-Humanoid crowd LodTriangles=" << LodTriangles);
    CHECK(TargetRenderer->GetLastFrameStats().InstancesSubmitted >= 56u);

    REQUIRE(Engine.PatchTuning("render", core::Json{{"force_mesh_lod", 0}}));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    const u32 ForcedLod0Triangles = TargetRenderer->GetLastFrameStats().TrianglesSubmitted;
    CHECK(LodTriangles < ForcedLod0Triangles);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    REQUIRE(Value.ErrorCount == 0u);
    REQUIRE(Value.WarningCount == 0u);

    Engine.Shutdown();
}
