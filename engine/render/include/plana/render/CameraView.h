#pragma once

#include <string>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

enum class RenderMeshKind : u8 {
    DemoCube = 0,
    Box = 1,
    Sphere = 2,
    Plane = 3,
};

enum class ToneMapOperator : u8 {
    Aces = 0,
    Agx = 1,
    Neutral = 2,
};

enum class AntiAliasingMode : u8 {
    None = 0,
    Fxaa = 1,
    Taa = 2,
};

enum class RenderShadingOverride : u8 {
    FromMaterial = 0,
    LitPbr = 1,
    Unlit = 2,
    Toon = 3,
};

struct RenderEnvironmentSettings {
    core::Vec3 SkyZenithColor{0.10f, 0.27f, 0.68f};
    core::Vec3 SkyHorizonColor{0.58f, 0.74f, 0.94f};
    core::Vec3 GroundColor{0.14f, 0.13f, 0.12f};
    core::Vec3 SunColor{1.0f, 0.96f, 0.90f};
    f32 SunIntensity = 3.2f;
    f32 IblIntensity = 1.0f;
    f32 ShadowMaxDistance = 85.0f;
    f32 ShadowNormalBias = 0.025f;
    u32 ShadowCascadeCount = 4;
    u32 ShadowMapResolution = 1024;
};

struct RenderPostProcessSettings {
    ToneMapOperator ToneMapper = ToneMapOperator::Aces;
    AntiAliasingMode AntiAliasing = AntiAliasingMode::Fxaa;
    bool AutoExposureEnabled = true;
    f32 ManualExposureEv = 0.0f;
    f32 AdaptationSpeed = 3.0f;
    bool ForceInstantExposure = false;
    bool GpuCullingEnabled = true;
    u32 DebugViewMode = 0;
};

// Camera state anchored in 64-bit world space (WorldPos64).
// View matrix is always constructed around camera-relative (0, 0, 0) in float32 to eliminate
// large-world floating-point jitter across open-world coordinates.
struct CameraData {
    core::WorldPos64 WorldOrigin{0.0, 1.6, 3.6};
    core::Vec3 Forward = glm::normalize(core::Vec3{0.0f, -0.40f, -1.0f});
    core::Vec3 Up{0.0f, 1.0f, 0.0f};
    f32 FovYRadians = glm::radians(55.0f);
    f32 AspectRatio = 16.0f / 9.0f;
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;

    [[nodiscard]] core::Mat4 ComputeCameraRelativeView() const noexcept {
        const core::Vec3 SafeForward = glm::normalize(Forward);
        return glm::lookAtRH(core::Vec3{0.0f, 0.0f, 0.0f}, SafeForward, Up);
    }

    [[nodiscard]] core::Mat4 ComputeProjection() const noexcept {
        const f32 SafeAspect = (AspectRatio > 0.0001f) ? AspectRatio : 1.0f;
        return glm::perspectiveRH_ZO(FovYRadians, SafeAspect, NearPlane, FarPlane);
    }

    [[nodiscard]] core::Mat4 ComputeCameraRelativeViewProj() const noexcept {
        return ComputeProjection() * ComputeCameraRelativeView();
    }
};

struct RenderMorphWeight {
    std::string TargetName;
    i32 TargetIndex = -1;
    f32 Weight = 0.0f;
    f32 PrevWeight = 0.0f;
};

struct RenderObject {
    u64 EntityId = 0;
    RenderMeshKind MeshKind = RenderMeshKind::DemoCube;
    std::string CookedMeshPath;
    std::string MaterialOverridePath;
    core::WorldPos64 WorldPosition{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    core::WorldPos64 PrevWorldPosition{0.0, 0.0, 0.0};
    core::Quat PrevRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 PrevScale{1.0f, 1.0f, 1.0f};
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    bool UseBindlessChecker = true;
    bool CastShadows = true;
    bool WaitForAssetLoad = false;
    bool HasPrevTransform = false;
    bool HasLocalMatrix = false;
    bool HasSkinning = false;
    u32 BonePaletteOffset = 0;
    u32 PrevBonePaletteOffset = 0;
    u32 BoneCount = 0;
    u32 MorphChannelOffset = 0;
    u32 MorphChannelCount = 0;
    f32 BoundsRadiusOverride = 0.0f;
    f32 LodBias = 1.0f;
    i32 ForcedLodLevel = -1;
    core::Mat4 LocalMatrix{1.0f};
    RenderShadingOverride ShadingOverride = RenderShadingOverride::FromMaterial;

    // Subtracts CameraOrigin in float64 BEFORE converting translation to float32.
    [[nodiscard]] core::Mat4 BuildCameraRelativeModelMatrix(const core::WorldPos64& CameraOrigin) const noexcept {
        const core::Vec3 CameraRelativePos = WorldPosition.ToCameraRelative(CameraOrigin);
        const core::Mat4 Trans = glm::translate(core::Mat4{1.0f}, CameraRelativePos);
        const core::Mat4 Rot = glm::mat4_cast(Rotation);
        const core::Mat4 Scl = glm::scale(core::Mat4{1.0f}, Scale);
        const core::Mat4 EntityMat = Trans * Rot * Scl;
        return HasLocalMatrix ? (EntityMat * LocalMatrix) : EntityMat;
    }

    [[nodiscard]] core::Mat4 BuildPrevCameraRelativeModelMatrix(
        const core::WorldPos64& PrevCameraOrigin
    ) const noexcept {
        if (!HasPrevTransform) {
            return BuildCameraRelativeModelMatrix(PrevCameraOrigin);
        }
        const core::Vec3 CameraRelativePos = PrevWorldPosition.ToCameraRelative(PrevCameraOrigin);
        const core::Mat4 Trans = glm::translate(core::Mat4{1.0f}, CameraRelativePos);
        const core::Mat4 Rot = glm::mat4_cast(PrevRotation);
        const core::Mat4 Scl = glm::scale(core::Mat4{1.0f}, PrevScale);
        const core::Mat4 EntityMat = Trans * Rot * Scl;
        return HasLocalMatrix ? (EntityMat * LocalMatrix) : EntityMat;
    }

    [[nodiscard]] core::Mat3 BuildNormalMatrix() const noexcept {
        const core::Mat4 Linear4 = HasLocalMatrix
            ? (glm::mat4_cast(Rotation) * glm::scale(core::Mat4{1.0f}, Scale) * LocalMatrix)
            : (glm::mat4_cast(Rotation) * glm::scale(core::Mat4{1.0f}, Scale));
        const core::Mat3 Upper3 = glm::mat3(Linear4);
        return core::Mat3{
            glm::cross(Upper3[1], Upper3[2]),
            glm::cross(Upper3[2], Upper3[0]),
            glm::cross(Upper3[0], Upper3[1]),
        };
    }
};

struct DebugLineSegment {
    core::Vec3 CameraRelativeStart{0.0f, 0.0f, 0.0f};
    core::Vec3 CameraRelativeEnd{0.0f, 0.0f, 0.0f};
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
    bool DepthTest = true;
};

// Immutable per-frame snapshot extracted during FrameStage::RenderSync.
struct RenderScene {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f32 DeltaSeconds = 1.0f / 60.0f;
    bool UsePbrPipeline = false;
    CameraData Camera{};
    core::Vec3 SunDirection = glm::normalize(core::Vec3{0.55f, 0.80f, 0.65f});
    RenderEnvironmentSettings Environment{};
    RenderPostProcessSettings PostProcess{};
    std::vector<RenderObject> Objects;
    std::vector<core::Mat4> BoneMatrices;
    std::vector<core::Mat4> PrevBoneMatrices;
    std::vector<RenderMorphWeight> MorphChannels;
    std::vector<DebugLineSegment> DebugLines;
};

}  // namespace plana::render
