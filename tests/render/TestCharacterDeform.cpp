// Characters are deformed once per frame on the GPU. Each case draws a deformed column next to an ordinary mesh whose
// vertices the test deformed itself: the pictures must match.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstdlib>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

constexpr u32 RingCount = 13;
constexpr f32 ColumnHeightM = 2.0f;
constexpr const char* DeformedColumn = "engine://test/column";

struct Pose {
    core::Mat4 LowerBone{1.0f};
    core::Mat4 UpperBone{1.0f};
    f32 MorphWeight = 0.0f;
};

[[nodiscard]] Pose BentPose(f32 AngleRadians, core::Vec3 Offset = core::Vec3{0.0f}) {
    const core::Vec3 Joint{0.0f, ColumnHeightM * 0.5f, 0.0f};
    const core::Mat4 Moved = glm::translate(core::Mat4{1.0f}, Offset);
    return Pose{
        .LowerBone = Moved,
        .UpperBone = glm::translate(Moved, Joint) * glm::mat4_cast(glm::angleAxis(AngleRadians, core::Axis::Forward)) *
            glm::translate(core::Mat4{1.0f}, -Joint),
    };
}

// Four sides, each with its own vertices, so every side is lit flat.
[[nodiscard]] asset::MeshAssetData MakeColumn() {
    constexpr f32 HalfWidthM = 0.2f;
    asset::MeshAssetData Mesh{};
    for (u32 Side = 0; Side < 4u; ++Side) {
        const core::Quat Turn = glm::angleAxis(std::numbers::pi_v<f32> * 0.5f * static_cast<f32>(Side), core::Axis::Up);
        const core::Vec3 Normal = Turn * core::Axis::Forward;
        const core::Vec3 Tangent = Turn * core::Axis::Right;
        const auto FirstVertex = static_cast<u32>(Mesh.Vertices.size());
        for (u32 Ring = 0; Ring < RingCount; ++Ring) {
            const f32 Height = static_cast<f32>(Ring) / static_cast<f32>(RingCount - 1u);
            for (const f32 Across : {-HalfWidthM, HalfWidthM}) {
                const core::Vec3 Position =
                    Normal * HalfWidthM + Tangent * Across + core::Axis::Up * (Height * ColumnHeightM);
                Mesh.Vertices.push_back(
                    asset::PbrStaticVertex{
                        .Position = {Position.x, Position.y, Position.z},
                        .Normal = {Normal.x, Normal.y, Normal.z},
                        .Tangent = {Tangent.x, Tangent.y, Tangent.z, 1.0f},
                    }
                );
                const auto UpperWeight = static_cast<u16>(Height * 65535.0f);
                Mesh.SkinVertices.push_back(
                    asset::SkinnedVertexBinary{
                        .JointIndices = {0u, 1u, 0u, 0u},
                        .WeightsUnorm16 = {static_cast<u16>(65535u - UpperWeight), UpperWeight, 0u, 0u},
                    }
                );
                const core::Vec3 Bulge = Normal * (0.6f * Height * (1.0f - Height));
                Mesh.MorphDeltas.push_back(asset::MorphDeltaVertexBinary{.DeltaPosition = {Bulge.x, Bulge.y, Bulge.z}});
            }
        }
        for (u32 Ring = 0; Ring + 1u < RingCount; ++Ring) {
            const u32 Corner = FirstVertex + Ring * 2u;
            for (const u32 Offset : {0u, 2u, 1u, 1u, 2u, 3u}) {
                Mesh.Indices.push_back(Corner + Offset);
            }
        }
    }
    Mesh.MorphTargetNames = {"bulge"};
    Mesh.DefaultMorphWeights = {0.0f};
    Mesh.Header.VertexFlags = asset::MeshVertexFlags::HasSkinning | asset::MeshVertexFlags::HasMorphTargets;
    Mesh.Header.MorphTargetCount = 1;
    Mesh.Header.TotalVertexCount = static_cast<u32>(Mesh.Vertices.size());
    Mesh.Header.TotalIndexCount = static_cast<u32>(Mesh.Indices.size());
    Mesh.Header.SubmeshCount = 1;
    Mesh.Header.BoundingSphere = {0.0f, ColumnHeightM * 0.5f, 0.0f, 4.0f};
    asset::SubmeshBinaryDescription Submesh{};
    Submesh.VertexCount = Mesh.Header.TotalVertexCount;
    Submesh.BoundingSphere = Mesh.Header.BoundingSphere;
    Submesh.BoundsMin = {-0.5f, 0.0f, -0.5f};
    Submesh.BoundsMax = {0.5f, ColumnHeightM, 0.5f};
    Submesh.Lods[0].IndexCount = Mesh.Header.TotalIndexCount;
    // The coarser level keeps the first side alone.
    Submesh.Lods[1].IndexCount = Mesh.Header.TotalIndexCount / 4u;
    Submesh.Lods[1].SimplifyErrorRelative = 0.5f;
    Submesh.LodCount = 2;
    Mesh.Submeshes.push_back(Submesh);
    return Mesh;
}

[[nodiscard]] asset::MeshAssetData DeformOnCpu(const Pose& Target) {
    asset::MeshAssetData Mesh = MakeColumn();
    for (usize Index = 0; Index < Mesh.Vertices.size(); ++Index) {
        asset::PbrStaticVertex& Vertex = Mesh.Vertices[Index];
        const asset::MorphDeltaVertexBinary& Delta = Mesh.MorphDeltas[Index];
        const f32 UpperWeight = static_cast<f32>(Mesh.SkinVertices[Index].WeightsUnorm16[1]) / 65535.0f;
        const core::Mat4 Bone = Target.LowerBone * (1.0f - UpperWeight) + Target.UpperBone * UpperWeight;
        const core::Vec3 Morphed = core::Vec3{Vertex.Position[0], Vertex.Position[1], Vertex.Position[2]} +
            core::Vec3{Delta.DeltaPosition[0], Delta.DeltaPosition[1], Delta.DeltaPosition[2]} * Target.MorphWeight;
        const auto Position = core::Vec3{Bone * core::Vec4{Morphed, 1.0f}};
        const core::Vec3 Normal = glm::normalize(
            glm::transpose(glm::inverse(core::Mat3{Bone})) *
            core::Vec3{Vertex.Normal[0], Vertex.Normal[1], Vertex.Normal[2]}
        );
        const core::Vec3 Tangent =
            glm::normalize(core::Mat3{Bone} * core::Vec3{Vertex.Tangent[0], Vertex.Tangent[1], Vertex.Tangent[2]});
        Vertex.Position = {Position.x, Position.y, Position.z};
        Vertex.Normal = {Normal.x, Normal.y, Normal.z};
        Vertex.Tangent = {Tangent.x, Tangent.y, Tangent.z, 1.0f};
    }
    Mesh.SkinVertices.clear();
    Mesh.MorphDeltas.clear();
    Mesh.MorphTargetNames.clear();
    Mesh.DefaultMorphWeights.clear();
    Mesh.Header.VertexFlags = asset::MeshVertexFlags::None;
    Mesh.Header.MorphTargetCount = 0;
    return Mesh;
}

struct ColumnStage {
    test::ScopedTemporaryDirectory Temporary{"plana_character_deform_test"};
    platform::VirtualFileSystem Files;
    core::JobSystem Jobs;
    asset::AssetManager Assets;
    render::Renderer TargetRenderer;
    std::vector<asset::MeshLease> Meshes;
    asset::MaterialLease Mirror;

    [[nodiscard]] bool Initialize() {
        Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()});
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Files, Jobs));
        Meshes.push_back(Assets.RegisterMemoryMesh(DeformedColumn, MakeColumn()));
        asset::MaterialAssetData MirrorData{};
        MirrorData.Description.MetallicFactor = 1.0f;
        MirrorData.Description.RoughnessFactor = 0.0f;
        Mirror = Assets.RegisterMemoryMaterial("engine://test/mirror", std::move(MirrorData));
        render::RendererConfig Config{};
        Config.Width = 320;
        Config.Height = 240;
        Config.EnableValidation = true;
        Config.EnableSwapchain = false;
        Config.EnableReadback = true;
        Config.Files = &Files;
        Config.Assets = &Assets;
        return TargetRenderer.Initialize(Config).has_value();
    }

    [[nodiscard]] static render::RenderScene MakeScene() {
        render::RenderScene Scene{};
        Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.0, 4.0};
        Scene.Camera.Forward = core::Axis::Forward;
        Scene.Camera.AspectRatio = 320.0f / 240.0f;
        Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
        Scene.PostProcess.AutoExposureEnabled = false;
        return Scene;
    }

    // A mirror wall in front of the camera, which shows what stands behind the camera.
    [[nodiscard]] static render::RenderScene MakeMirrorScene() {
        render::RenderScene Scene = MakeScene();
        Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::Taa;
        Scene.PostProcess.ScreenReflections.Quality = render::ScreenReflectionQuality::High;
        render::RenderObject Wall{};
        Wall.MeshKind = render::RenderMeshKind::Box;
        Wall.UseBindlessChecker = false;
        Wall.MaterialOverridePath = "engine://test/mirror"_id;
        Wall.WaitForAssetLoad = true;
        Wall.Scale = core::Vec3{12.0f, 8.0f, 0.1f};
        Scene.Objects.push_back(Wall);
        return Scene;
    }

    [[nodiscard]] static render::RenderObject MakeObject(std::string_view MeshPath, core::WorldPosition64 Position) {
        render::RenderObject Object{};
        Object.CookedMeshPath = core::StringId::FromText(MeshPath);
        Object.UseBindlessChecker = false;
        Object.WaitForAssetLoad = true;
        Object.WorldPosition = Position;
        return Object;
    }

    [[nodiscard]] static u32 AppendPalette(
        std::shared_ptr<const render::BonePaletteList>& Palettes,
        const Pose& Target
    ) {
        auto Longer = Palettes != nullptr ? std::make_shared<render::BonePaletteList>(*Palettes)
                                          : std::make_shared<render::BonePaletteList>();
        const auto Offset = static_cast<u32>(Longer->Matrices.size());
        Longer->Matrices.insert(Longer->Matrices.end(), {Target.LowerBone, Target.UpperBone});
        Palettes = std::move(Longer);
        return Offset;
    }

    // The previous pose is the current one unless the case is about motion.
    static void AddDeformed(render::RenderScene& Scene, core::WorldPosition64 Position, const Pose& Current) {
        AddDeformed(Scene, Position, Current, Current);
    }

    static void AddDeformed(
        render::RenderScene& Scene,
        core::WorldPosition64 Position,
        const Pose& Current,
        const Pose& Previous
    ) {
        render::RenderObject Object = MakeObject(DeformedColumn, Position);
        Object.HasSkinning = true;
        Object.BoneCount = 2;
        Object.BonePaletteOffset = AppendPalette(Scene.Poses.To, Current);
        Object.PreviousBonePaletteOffset = AppendPalette(Scene.PreviousPoses.To, Previous);
        Scene.Poses.From = Scene.Poses.To;
        Scene.PreviousPoses.From = Scene.PreviousPoses.To;
        Object.HasPreviousTransform = true;
        Object.PreviousWorldPosition = Position;
        Object.MorphChannelOffset = static_cast<u32>(Scene.MorphChannels.size());
        Object.MorphChannelCount = 1;
        Scene.MorphChannels.push_back(
            render::RenderMorphWeight{
                .TargetIndex = 0,
                .Weight = Current.MorphWeight,
                .PreviousWeight = Previous.MorphWeight
            }
        );
        Scene.Objects.push_back(Object);
    }

    void AddExpected(render::RenderScene& Scene, core::WorldPosition64 Position, const Pose& Current) {
        const std::string Path = "engine://test/expected_" + std::to_string(Meshes.size());
        Meshes.push_back(Assets.RegisterMemoryMesh(Path, DeformOnCpu(Current)));
        Scene.Objects.push_back(MakeObject(Path, Position));
    }

    void DrawFrames(const render::RenderScene& Scene, u32 FrameCount) {
        TargetRenderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
    }

    [[nodiscard]] render::ImageRgba8 Draw(const render::RenderScene& Scene, u32 FrameCount = 4) {
        DrawFrames(Scene, FrameCount);
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return Image;
    }

    void ShutdownCleanly() {
        const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
        CHECK(Validation.ErrorCount == 0u);
        CHECK(Validation.WarningCount == 0u);
        TargetRenderer.Shutdown();
    }
};

// A pixel on an edge may fall on either side of it, so a few may differ.
[[nodiscard]] double DifferentShare(const render::ImageRgba8& Left, const render::ImageRgba8& Right) {
    REQUIRE(Left.Pixels.size() == Right.Pixels.size());
    usize Different = 0;
    for (usize Pixel = 0; Pixel < Left.Pixels.size(); Pixel += 4u) {
        for (usize Channel = Pixel; Channel < Pixel + 3u; ++Channel) {
            if (std::abs(static_cast<i32>(Left.Pixels[Channel]) - static_cast<i32>(Right.Pixels[Channel])) > 3) {
                ++Different;
                break;
            }
        }
    }
    return static_cast<double>(Different) / (static_cast<double>(Left.Pixels.size()) / 4.0);
}

constexpr double EdgePixelShare = 0.001;
constexpr double VisibleShare = 0.005;

}  // namespace

TEST_CASE("Characters that share a mesh are each drawn in their own pose", "[render][skinning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping character deform test");
    }
    const core::WorldPosition64 Left{-0.9, 0.0, 0.0};
    const core::WorldPosition64 Right{0.9, 0.0, 0.0};
    const Pose Bent = BentPose(0.9f);
    const Pose Bulging{.MorphWeight = 1.0f};

    render::RenderScene Deformed = ColumnStage::MakeScene();
    ColumnStage::AddDeformed(Deformed, Left, Bent);
    ColumnStage::AddDeformed(Deformed, Right, Bulging);
    render::RenderScene Expected = ColumnStage::MakeScene();
    Stage.AddExpected(Expected, Left, Bent);
    Stage.AddExpected(Expected, Right, Bulging);
    render::RenderScene Straight = ColumnStage::MakeScene();
    Stage.AddExpected(Straight, Left, Pose{});
    Stage.AddExpected(Straight, Right, Pose{});

    const render::ImageRgba8 DeformedImage = Stage.Draw(Deformed);
    const render::ImageRgba8 ExpectedImage = Stage.Draw(Expected);
    test::SaveTestImage("character_deform", DeformedImage);
    test::SaveTestImage("character_deform_expected", ExpectedImage);
    CHECK(DifferentShare(DeformedImage, ExpectedImage) <= EdgePixelShare);
    CHECK(DifferentShare(DeformedImage, Stage.Draw(Straight)) > VisibleShare);
    Stage.ShutdownCleanly();
}

TEST_CASE("Frames between two ticks draw the pose between them", "[render][skinning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping pose blend test");
    }
    const core::WorldPosition64 Center{0.0, 0.0, 0.0};
    const Pose Before = BentPose(-0.3f);
    const Pose After = BentPose(0.9f);
    render::RenderScene Between = ColumnStage::MakeScene();
    ColumnStage::AddDeformed(Between, Center, After);
    Between.Poses.From.reset();
    const u32 Offset = ColumnStage::AppendPalette(Between.Poses.From, Before);
    REQUIRE(Offset == Between.Objects.back().BonePaletteOffset);
    // The second frame finds the bones of both ticks on the GPU.
    for (const f32 Alpha : {0.25f, 0.75f}) {
        CAPTURE(Alpha);
        Between.Poses.Alpha = Alpha;
        render::RenderScene Expected = ColumnStage::MakeScene();
        const Pose Blended{
            .LowerBone = Before.LowerBone + (After.LowerBone - Before.LowerBone) * Alpha,
            .UpperBone = Before.UpperBone + (After.UpperBone - Before.UpperBone) * Alpha,
        };
        Stage.AddExpected(Expected, Center, Blended);
        render::RenderScene Latest = ColumnStage::MakeScene();
        Stage.AddExpected(Latest, Center, After);
        const render::ImageRgba8 BetweenImage = Stage.Draw(Between);
        CHECK(DifferentShare(BetweenImage, Stage.Draw(Expected)) <= EdgePixelShare);
        CHECK(DifferentShare(BetweenImage, Stage.Draw(Latest)) > VisibleShare);
    }
    Stage.ShutdownCleanly();
}

TEST_CASE("A deformed character moves on the screen from its previous pose", "[render][skinning][taa]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping character motion test");
    }
    const core::WorldPosition64 Center{0.0, 0.0, 0.0};
    const auto MakeScene = [] {
        render::RenderScene Scene = ColumnStage::MakeScene();
        Scene.PostProcess.VisualizationMode = static_cast<u32>(render::VisualizationMode::MotionVectors);
        return Scene;
    };
    render::RenderScene Moving = MakeScene();
    ColumnStage::AddDeformed(Moving, Center, Pose{}, BentPose(0.0f, core::Vec3{0.1f, 0.0f, 0.0f}));
    render::RenderScene Expected = MakeScene();
    Stage.AddExpected(Expected, Center, Pose{});
    Expected.Objects.back().HasPreviousTransform = true;
    Expected.Objects.back().PreviousWorldPosition = core::WorldPosition64{0.1, 0.0, 0.0};
    render::RenderScene Still = MakeScene();
    ColumnStage::AddDeformed(Still, Center, Pose{});

    const render::ImageRgba8 MovingImage = Stage.Draw(Moving);
    CHECK(DifferentShare(MovingImage, Stage.Draw(Expected)) <= EdgePixelShare);
    CHECK(DifferentShare(MovingImage, Stage.Draw(Still)) > VisibleShare);
    Stage.ShutdownCleanly();
}

TEST_CASE("Characters keep their poses when many more appear", "[render][skinning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping character growth test");
    }
    const auto PositionOf = [](u32 Index) {
        const u32 Column = Index % 10u;
        const u32 Row = Index / 10u;
        return core::WorldPosition64{static_cast<f64>(Column) * 0.6 - 2.7, 0.0, static_cast<f64>(Row) * -2.0};
    };
    const auto PoseOf = [](u32 Index) {
        return BentPose(static_cast<f32>(Index % 5u) * 0.2f);
    };
    render::RenderScene One = ColumnStage::MakeScene();
    ColumnStage::AddDeformed(One, PositionOf(0), PoseOf(0));
    render::RenderScene Many = ColumnStage::MakeScene();
    render::RenderScene Expected = ColumnStage::MakeScene();
    for (u32 Index = 0; Index < 60u; ++Index) {
        ColumnStage::AddDeformed(Many, PositionOf(Index), PoseOf(Index));
        Stage.AddExpected(Expected, PositionOf(Index), PoseOf(Index));
    }
    const render::ImageRgba8 OneImage = Stage.Draw(One);
    const render::ImageRgba8 ManyImage = Stage.Draw(Many);
    CHECK(DifferentShare(ManyImage, Stage.Draw(Expected)) <= EdgePixelShare);
    CHECK(DifferentShare(ManyImage, OneImage) > VisibleShare);
    Stage.ShutdownCleanly();
}

TEST_CASE("A mirror shows a character behind the camera in its present pose", "[render][skinning][reflections]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping character reflection test");
    }
    if (!Stage.TargetRenderer.GetDevice().GetProperties().SupportsRayQuery) {
        Stage.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so reflections show only what is on the screen");
    }
    const core::WorldPosition64 BehindCamera{0.0, 0.0, 5.0};
    const Pose Standing = BentPose(0.0f, core::Vec3{-1.5f, 0.0f, 0.0f});
    const Pose Fallen = BentPose(1.5f, core::Vec3{1.0f, 0.0f, 0.0f});
    render::RenderScene Both = ColumnStage::MakeMirrorScene();
    ColumnStage::AddDeformed(Both, BehindCamera, Standing);
    ColumnStage::AddDeformed(Both, BehindCamera, Fallen);
    // The fallen one takes over the vertices, and so the ray structure, of the standing one.
    render::RenderScene OnlyFallen = ColumnStage::MakeMirrorScene();
    ColumnStage::AddDeformed(OnlyFallen, BehindCamera, Fallen);
    render::RenderScene ExpectedBoth = ColumnStage::MakeMirrorScene();
    Stage.AddExpected(ExpectedBoth, BehindCamera, Standing);
    Stage.AddExpected(ExpectedBoth, BehindCamera, Fallen);
    render::RenderScene ExpectedFallen = ColumnStage::MakeMirrorScene();
    Stage.AddExpected(ExpectedFallen, BehindCamera, Fallen);

    constexpr u32 SettleFrames = 64;
    const render::ImageRgba8 BothImage = Stage.Draw(Both, SettleFrames);
    const render::ImageRgba8 FallenImage = Stage.Draw(OnlyFallen, SettleFrames);
    const render::ImageRgba8 EmptyImage = Stage.Draw(ColumnStage::MakeMirrorScene(), SettleFrames);
    const render::ImageRgba8 ExpectedBothImage = Stage.Draw(ExpectedBoth, SettleFrames);
    const render::ImageRgba8 ExpectedFallenImage = Stage.Draw(ExpectedFallen, SettleFrames);
    test::SaveTestImage("character_deform_mirror_both", BothImage);
    test::SaveTestImage("character_deform_mirror_fallen", FallenImage);
    test::SaveTestImage("character_deform_mirror_fallen_expected", ExpectedFallenImage);
    CHECK(DifferentShare(BothImage, ExpectedBothImage) <= EdgePixelShare);
    CHECK(DifferentShare(FallenImage, ExpectedFallenImage) <= EdgePixelShare);
    CHECK(DifferentShare(FallenImage, EmptyImage) > VisibleShare);
    CHECK(DifferentShare(BothImage, FallenImage) > VisibleShare);
    Stage.ShutdownCleanly();
}

TEST_CASE("A character that changes its level of detail builds no ray mesh of the others again", "[render][skinning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping character ray mesh test");
    }
    if (!Stage.TargetRenderer.GetDevice().GetProperties().SupportsRayQuery) {
        Stage.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so no ray mesh is built");
    }
    render::RenderScene Scene = ColumnStage::MakeMirrorScene();
    for (const f64 X : {-1.0, 0.0, 1.0}) {
        ColumnStage::AddDeformed(Scene, core::WorldPosition64{X, 0.0, 0.0}, Pose{});
    }
    const auto CountBuilt = [&Stage](const render::RenderScene& Drawn) {
        Stage.DrawFrames(Drawn, 1);
        return Stage.TargetRenderer.GetLastFrameStats().RayMeshesBuilt;
    };
    Stage.DrawFrames(Scene, 4);
    CHECK(CountBuilt(Scene) == 0u);
    Scene.Objects[1].ForcedLodLevel = 1;
    CHECK(CountBuilt(Scene) == 1u);
    CHECK(CountBuilt(Scene) == 0u);
    Stage.ShutdownCleanly();
}

TEST_CASE("A character that disappears makes no other build its ray mesh again", "[render][skinning][reflections]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping character ray mesh test");
    }
    if (!Stage.TargetRenderer.GetDevice().GetProperties().SupportsRayQuery) {
        Stage.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so no ray mesh is built");
    }
    const auto DrawAndCountBuilt = [&Stage](const render::RenderScene& Scene) {
        Stage.DrawFrames(Scene, 1);
        return Stage.TargetRenderer.GetLastFrameStats().RayMeshesBuilt;
    };
    const auto PositionOf = [](u32 Index) {
        return core::WorldPosition64{static_cast<f64>(Index) - 1.5, 0.0, 5.0};
    };
    const auto PoseOf = [](u32 Index) {
        return BentPose(static_cast<f32>(Index) * 0.4f);
    };
    render::RenderScene Four = ColumnStage::MakeMirrorScene();
    render::RenderScene WithoutFirst = ColumnStage::MakeMirrorScene();
    render::RenderScene Expected = ColumnStage::MakeMirrorScene();
    for (u32 Index = 0; Index < 4u; ++Index) {
        ColumnStage::AddDeformed(Four, PositionOf(Index), PoseOf(Index));
        if (Index > 0u) {
            ColumnStage::AddDeformed(WithoutFirst, PositionOf(Index), PoseOf(Index));
            Stage.AddExpected(Expected, PositionOf(Index), PoseOf(Index));
            WithoutFirst.Objects.back().ForcedLodLevel = static_cast<i32>(Index % 2u);
            Expected.Objects.back().ForcedLodLevel = static_cast<i32>(Index % 2u);
        }
        Four.Objects.back().ForcedLodLevel = static_cast<i32>(Index % 2u);
    }
    constexpr u32 FirstBuildFrames = 4;
    Stage.DrawFrames(Four, FirstBuildFrames);
    CHECK(DrawAndCountBuilt(Four) == 0u);
    CHECK(DrawAndCountBuilt(WithoutFirst) == 0u);
    CHECK(DrawAndCountBuilt(Four) == 0u);
    constexpr u32 SettleFrames = 64;
    const render::ImageRgba8 Image = Stage.Draw(WithoutFirst, SettleFrames);
    CHECK(DifferentShare(Image, Stage.Draw(Expected, SettleFrames)) <= EdgePixelShare);
    Stage.ShutdownCleanly();
}

TEST_CASE("A mirror keeps showing a character when a new mesh moves only the index buffer", "[render][reflections]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping character reflection test");
    }
    if (!Stage.TargetRenderer.GetDevice().GetProperties().SupportsRayQuery) {
        Stage.TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so reflections show only what is on the screen");
    }
    const core::WorldPosition64 BehindCamera{0.0, 0.0, 5.0};
    render::RenderScene Scene = ColumnStage::MakeMirrorScene();
    ColumnStage::AddDeformed(Scene, BehindCamera, BentPose(0.3f));
    Stage.TargetRenderer.SetRenderScene(Scene);
    REQUIRE(Stage.TargetRenderer.RenderFrame(true));

    render::GpuAssetCache& Cache = Stage.TargetRenderer.GetGpuAssetCache();
    const u32 VertexCapacity = Cache.GetVertexCapacity();
    const rhi::BufferHandle IndexBuffer = Cache.GetIndexBuffer().GetHandle();
    asset::MeshAssetData ManyIndices = DeformOnCpu(Pose{});
    ManyIndices.Indices.resize(1'100'000u, 0u);
    ManyIndices.Header.TotalIndexCount = static_cast<u32>(ManyIndices.Indices.size());
    Stage.Meshes.push_back(Stage.Assets.RegisterMemoryMesh("engine://test/many_indices", std::move(ManyIndices)));
    Scene.Objects.push_back(
        ColumnStage::MakeObject("engine://test/many_indices", core::WorldPosition64{3.0, 0.0, 9.0})
    );
    Stage.TargetRenderer.SetRenderScene(Scene);
    for (u32 Frame = 0; Frame < 4u; ++Frame) {
        REQUIRE(Stage.TargetRenderer.RenderFrame(true));
    }
    REQUIRE(Cache.GetVertexCapacity() == VertexCapacity);
    REQUIRE(Cache.GetIndexBuffer().GetHandle() != IndexBuffer);
    Stage.ShutdownCleanly();
}

TEST_CASE("Characters are deformed only when they or their shadows can be seen", "[render][skinning][shadow]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping hidden character test");
    }
    const core::WorldPosition64 InView{1.2, 0.0, 0.0};
    const core::WorldPosition64 BehindCamera{0.0, 0.0, 11.0};
    const auto MakeSunnyScene = [](const core::Vec3& ToSun) {
        render::RenderScene Scene = ColumnStage::MakeScene();
        Scene.DirectionToSun = glm::normalize(ToSun);
        Scene.Environment.SunIntensity = 3.0f;
        render::RenderObject Floor{};
        Floor.MeshKind = render::RenderMeshKind::Box;
        Floor.UseBindlessChecker = false;
        Floor.WorldPosition = core::WorldPosition64{0.0, -0.5, 0.0};
        Floor.Scale = core::Vec3{40.0f, 1.0f, 40.0f};
        Scene.Objects.push_back(Floor);
        return Scene;
    };
    const auto CountDeformedVertices = [&Stage](const render::RenderScene& Scene) {
        Stage.DrawFrames(Scene, 1);
        return Stage.TargetRenderer.GetLastFrameStats().DeformedVertices;
    };
    constexpr u32 ColumnVertices = RingCount * 2u * 4u;
    const core::Vec3 SunAhead{0.0f, 0.15f, -1.0f};
    const core::Vec3 SunBehind{0.0f, 0.15f, 1.0f};
    const Pose Bent = BentPose(0.9f);

    render::RenderScene ShadowLeadsAway = MakeSunnyScene(SunAhead);
    ColumnStage::AddDeformed(ShadowLeadsAway, InView, Pose{});
    ColumnStage::AddDeformed(ShadowLeadsAway, BehindCamera, Bent);
    CHECK(CountDeformedVertices(ShadowLeadsAway) == ColumnVertices);
    ShadowLeadsAway.PostProcess.GpuCullingEnabled = false;
    CHECK(CountDeformedVertices(ShadowLeadsAway) == ColumnVertices * 2u);

    // The camera turns to a character that was not up to date.
    ShadowLeadsAway.PostProcess.GpuCullingEnabled = true;
    ShadowLeadsAway.Camera.Forward = -core::Axis::Forward;
    render::RenderScene ExpectedTurned = MakeSunnyScene(SunAhead);
    ExpectedTurned.Camera.Forward = -core::Axis::Forward;
    Stage.AddExpected(ExpectedTurned, InView, Pose{});
    Stage.AddExpected(ExpectedTurned, BehindCamera, Bent);
    CHECK(DifferentShare(Stage.Draw(ShadowLeadsAway, 1), Stage.Draw(ExpectedTurned)) <= EdgePixelShare);

    render::RenderScene ShadowInView = MakeSunnyScene(SunBehind);
    ColumnStage::AddDeformed(ShadowInView, BehindCamera, Bent);
    render::RenderScene ExpectedShadow = MakeSunnyScene(SunBehind);
    Stage.AddExpected(ExpectedShadow, BehindCamera, Bent);
    const render::ImageRgba8 ShadowImage = Stage.Draw(ShadowInView);
    test::SaveTestImage("character_deform_shadow", ShadowImage);
    CHECK(DifferentShare(ShadowImage, Stage.Draw(ExpectedShadow)) <= EdgePixelShare);
    CHECK(DifferentShare(ShadowImage, Stage.Draw(MakeSunnyScene(SunBehind))) > VisibleShare);
    Stage.ShutdownCleanly();
}

TEST_CASE("A small character's ragdoll is drawn as far as its limbs reach", "[render][skinning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping ragdoll bounds test");
    }
    const auto IsDrawn = [&Stage](f32 ReachM) {
        render::RenderScene Scene = ColumnStage::MakeScene();
        Scene.Environment.SunIntensity = 0.0f;
        ColumnStage::AddDeformed(Scene, Scene.Camera.WorldOrigin.Translated(core::Vec3{0.0f, 0.0f, 5.0f}), Pose{});
        Scene.Objects.back().Scale = core::Vec3{0.5f};
        Scene.Objects.back().BoundsRadiusOverride = ReachM;
        Stage.DrawFrames(Scene, 1);
        return Stage.TargetRenderer.GetLastFrameStats().DeformedVertices > 0u;
    };
    CHECK_FALSE(IsDrawn(2.0f));
    CHECK(IsDrawn(4.0f));
    Stage.ShutdownCleanly();
}

TEST_CASE("An object that was behind the camera a frame ago is not sharpened", "[render][taa]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const auto DrawArriving = [](f32 SharpenStrength) {
        ColumnStage Stage;
        if (!Stage.Initialize()) {
            PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping arriving object test");
        }
        render::RenderScene Scene = ColumnStage::MakeScene();
        Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::Taa;
        Scene.PostProcess.Advanced.TaaMotionSharpenStrength = SharpenStrength;
        Stage.DrawFrames(Scene, 2);
        Stage.AddExpected(Scene, core::WorldPosition64{0.0, 0.0, 0.0}, Pose{});
        Scene.Objects.back().HasPreviousTransform = true;
        Scene.Objects.back().PreviousWorldPosition = Scene.Camera.WorldOrigin.Translated(core::Vec3{0.0f, 0.0f, 5.0f});
        const render::ImageRgba8 Image = Stage.Draw(Scene, 1);
        Stage.ShutdownCleanly();
        return Image;
    };
    // Drawn before the check: a test cannot skip inside one.
    const render::ImageRgba8 Sharpened = DrawArriving(1.0f);
    const render::ImageRgba8 Plain = DrawArriving(0.0f);
    CHECK(DifferentShare(Sharpened, Plain) == 0.0);
}

TEST_CASE("A character is deformed by the vertices of the level of detail it is drawn in", "[render][skinning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ColumnStage Stage;
    if (!Stage.Initialize()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping character detail test");
    }
    const core::WorldPosition64 Center{0.0, 0.0, 0.0};
    const Pose Bent = BentPose(0.9f);
    render::RenderScene Coarse = ColumnStage::MakeScene();
    ColumnStage::AddDeformed(Coarse, Center, Bent);
    Coarse.Objects.back().ForcedLodLevel = 1;
    render::RenderScene Expected = ColumnStage::MakeScene();
    Stage.AddExpected(Expected, Center, Bent);
    Expected.Objects.back().ForcedLodLevel = 1;
    const render::ImageRgba8 CoarseImage = Stage.Draw(Coarse);
    CHECK(Stage.TargetRenderer.GetLastFrameStats().DeformedVertices == RingCount * 2u);
    CHECK(DifferentShare(CoarseImage, Stage.Draw(Expected)) <= EdgePixelShare);
    Stage.ShutdownCleanly();
}
