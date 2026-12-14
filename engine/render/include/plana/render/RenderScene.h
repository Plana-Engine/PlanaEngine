#pragma once

// The immutable per-frame snapshot (RenderScene) the runtime hands the renderer, and the objects, lights and
// debug lines inside it.

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/EngineRates.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/CameraData.h"
#include "plana/render/RenderSettings.h"

namespace plana::render {

// The built-in primitives (asset::BuiltinPrimitiveMeshPaths), drawn from the procedural geometry atlas.
enum class RenderMeshKind : u8 {
    Box = 0,
    Sphere = 1,
    Plane = 2,
    Capsule = 3,
    Cylinder = 4,
    Cone = 5,
    Ramp = 6,
};

inline constexpr usize RenderMeshKindCount = 7;

enum class RenderShadingModelOverride : u8 {
    FromMaterial = 0,
    LitPbr = 1,
    Unlit = 2,
    Toon = 3,
};

struct RenderMorphWeight {
    std::string TargetName;
    i32 TargetIndex = -1;
    f32 Weight = 0.0f;
    f32 PreviousWeight = 0.0f;
};

struct RenderObject {
    u64 EntityId = 0;
    // Drawn when CookedMeshPath is empty.
    RenderMeshKind MeshKind = RenderMeshKind::Box;
    std::string CookedMeshPath;
    std::string MaterialOverridePath;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    core::WorldPosition64 PreviousWorldPosition{0.0, 0.0, 0.0};
    core::Quat PreviousRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 PreviousScale{1.0f, 1.0f, 1.0f};
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    bool UseBindlessChecker = true;
    bool CastShadows = true;
    bool WaitForAssetLoad = false;
    bool HasPreviousTransform = false;
    bool HasLocalMatrix = false;
    bool HasSkinning = false;
    u32 BonePaletteOffset = 0;
    u32 PreviousBonePaletteOffset = 0;
    u32 BoneCount = 0;
    u32 MorphChannelOffset = 0;
    u32 MorphChannelCount = 0;
    f32 BoundsRadiusOverride = 0.0f;
    f32 LodBias = 1.0f;
    i32 ForcedLodLevel = -1;
    core::Mat4 LocalMatrix{1.0f};
    RenderShadingModelOverride ShadingOverride = RenderShadingModelOverride::FromMaterial;

    // Optional head / face frame (ToonFace SDF shadows, spherical normal correction, eye & brow
    // see-through). Derived from the object transform when HasFaceFrame == false.
    bool HasFaceFrame = false;
    core::WorldPosition64 FaceCenterWorld{0.0, 0.0, 0.0};
    core::Vec3 FaceForward = core::Axis::Forward;
    core::Vec3 FaceRight = core::Axis::Right;
    f32 FaceRadius = 0.13f;

    // Subtracts CameraOrigin in float64 BEFORE converting translation to float32.
    [[nodiscard]] core::Mat4 BuildCameraRelativeModelMatrix(const core::WorldPosition64& CameraOrigin) const noexcept {
        const core::Vec3 CameraRelativePosition = WorldPosition.ToCameraRelative(CameraOrigin);
        const core::Mat4 Translation = glm::translate(core::Mat4{1.0f}, CameraRelativePosition);
        const core::Mat4 RotationMatrix = glm::mat4_cast(Rotation);
        const core::Mat4 ScaleMatrix = glm::scale(core::Mat4{1.0f}, Scale);
        const core::Mat4 EntityMatrix = Translation * RotationMatrix * ScaleMatrix;
        return HasLocalMatrix ? (EntityMatrix * LocalMatrix) : EntityMatrix;
    }

    [[nodiscard]] core::Mat4 BuildPreviousCameraRelativeModelMatrix(
        const core::WorldPosition64& PreviousCameraOrigin
    ) const noexcept {
        if (!HasPreviousTransform) {
            return BuildCameraRelativeModelMatrix(PreviousCameraOrigin);
        }
        const core::Vec3 CameraRelativePosition = PreviousWorldPosition.ToCameraRelative(PreviousCameraOrigin);
        const core::Mat4 Translation = glm::translate(core::Mat4{1.0f}, CameraRelativePosition);
        const core::Mat4 RotationMatrix = glm::mat4_cast(PreviousRotation);
        const core::Mat4 ScaleMatrix = glm::scale(core::Mat4{1.0f}, PreviousScale);
        const core::Mat4 EntityMatrix = Translation * RotationMatrix * ScaleMatrix;
        return HasLocalMatrix ? (EntityMatrix * LocalMatrix) : EntityMatrix;
    }
};

struct DebugLineSegment {
    core::Vec3 CameraRelativeStart{0.0f, 0.0f, 0.0f};
    core::Vec3 CameraRelativeEnd{0.0f, 0.0f, 0.0f};
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
    bool DepthTest = true;
};

enum class RenderLocalLightType : u8 {
    Point = 0,
    Spot = 1,
};

// Point / spot light extracted from PointLightComponent / SpotLightComponent (enabled lights only).
struct RenderLocalLight {
    RenderLocalLightType Type = RenderLocalLightType::Point;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    // Unit world-space direction the spot light shines toward (entity local -Z, core::Axis::Forward).
    core::Vec3 Direction = core::Axis::Forward;
    // Unit world-space right of the spot light (entity local +X): the cookie's +U axis.
    core::Vec3 Right = core::Axis::Right;
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 Intensity = 1.0f;
    f32 RangeM = 8.0f;
    f32 InnerConeRadians = 0.0f;
    f32 OuterConeRadians = 0.0f;
    bool CastShadows = false;
    f32 VolumetricScale = 1.0f;
    bool ToonKeyLight = false;
    // Cooked texture key of the spot light's cookie; empty = none.
    std::string CookieTexturePath;
    // Cooked key of the spot light's IES profile lookup texture; empty = none.
    std::string IesProfilePath;
    u64 EntityId = 0;
};

// Projected decal extracted from DecalComponent (enabled, with a box of non-zero size). The box is centered on
// WorldPosition with HalfExtentsM along Right, Up and Forward; the base color texture is projected along Forward with
// its top toward Up.
struct RenderDecal {
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    // Unit world-space axes of the box (entity local +X, +Y and -Z).
    core::Vec3 Right = core::Axis::Right;
    core::Vec3 Up = core::Axis::Up;
    core::Vec3 Forward = core::Axis::Forward;
    core::Vec3 HalfExtentsM{0.5f, 0.5f, 0.25f};
    // Cooked texture key; empty = the decal covers its whole box with Color.
    std::string BaseColorTexturePath;
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 Opacity = 1.0f;
    f32 Roughness = 0.5f;
    f32 RoughnessBlend = 0.0f;
    // Cosines of the angle between a surface's normal and the way back toward the decal where it starts and ends
    // fading.
    f32 CosFadeStart = 0.5f;
    f32 CosFadeEnd = 0.17f;
    i32 SortOrder = 0;
    u64 EntityId = 0;
};

// Most keys of a particle size curve or color gradient (particles::ParticleCurveMaxKeys).
inline constexpr usize RenderParticleCurveMaxKeys = 8;

// One emitter of one particle effect instance (particles::ParticleSimulation) with its look and the particles it starts
// this frame. The renderer keeps MaxParticles particles per Key on the GPU, simulates them by
// RenderScene::ParticleDeltaSec, sorts them back to front and draws them as sprites between the transparent surfaces
// (by SortPriority, then the distance of Origin): textured (flipbook) or soft round, turned by their angle or
// stretched along their motion, or as one ribbon through the emitter's particles. With DepthCollision they bounce
// off the opaque surfaces in the scene depth buffer. An emitter missing from the scene loses its particles. Lit
// particles take the sun (cascade shadow), the sky and the clustered local lights (atlas shadows) on their color; the
// color times EmissiveScale (pre-exposed) adds light either way.
struct RenderParticleEmitter {
    u64 Key = 0;
    u32 MaxParticles = 256;
    // Particles started this frame at Origin (more than MaxParticles keeps the last MaxParticles).
    u32 SpawnCount = 0;
    u32 SpawnSeed = 0;
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    // Unit direction of the emission cone.
    core::Vec3 Axis = core::Axis::Forward;
    f32 ConeHalfAngleRadians = 0.0f;
    f32 SpawnSphereRadiusM = 0.0f;
    core::Vec2 SpeedMps{0.0f, 0.0f};
    core::Vec2 LifetimeSec{1.0f, 1.0f};
    core::Vec2 SizeM{0.1f, 0.1f};
    // Linear RGBA drawn between these at spawn.
    core::Vec4 ColorMin{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 ColorMax{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec3 AccelerationMps2{0.0f, 0.0f, 0.0f};
    f32 DragPerSec = 0.0f;
    // Over-life multipliers: (life fraction, size scale) and life fractions with RGBA; no keys = 1.
    u32 SizeKeyCount = 0;
    std::array<core::Vec2, RenderParticleCurveMaxKeys> SizeKeys{};
    u32 ColorKeyCount = 0;
    std::array<f32, RenderParticleCurveMaxKeys> ColorKeyLifeFractions{};
    std::array<core::Vec4, RenderParticleCurveMaxKeys> ColorKeys{};
    // Bounces particles off the scene depth buffer (particles::ParticleDepthCollision) when enabled.
    bool DepthCollision = false;
    f32 CollisionBounce = 0.0f;
    f32 CollisionFriction = 0.0f;
    f32 CollisionLifetimeLoss = 0.0f;
    f32 CollisionSurfaceThicknessM = 0.0f;
    // Sprite angle at spawn and turn rate, drawn between min and max.
    core::Vec2 RotationRadians{0.0f, 0.0f};
    core::Vec2 RotationSpeedRadiansPerSec{0.0f, 0.0f};
    f32 EmissiveScale = 0.0f;
    bool Lit = false;
    // Adds light instead of covering what is behind it.
    bool Additive = false;
    // Cooked texture key; empty = a soft round dot. A flipbook is a Columns x Rows grid of frames.
    std::string TexturePath;
    u32 FlipbookColumns = 1;
    u32 FlipbookRows = 1;
    // 0 = the frames play once over the particle's lifetime.
    f32 FlipbookFramesPerSec = 0.0f;
    bool FlipbookRandomStartFrame = false;
    // > 0: stretched along the motion by speed x this many seconds.
    f32 VelocityStretchSec = 0.0f;
    // The particles, in spawn order, are the points of one camera-facing strip (width = size) instead of sprites.
    // The particles one frame starts are spread along the emitter's path since its last spawning frame, so a fast
    // emitter leaves a smooth trail. No flipbook, rotation or stretch.
    bool Ribbon = false;
    // Higher draws over lower, whatever the distance; transparent surfaces are 0.
    i32 SortPriority = 0;
    // Non-empty: each particle is an opaque instance of this mesh (a built-in primitive or a cooked mesh key, not a
    // model) drawn with the scene's meshes: scaled by its size, tinted by its color (alpha ignored), turned about a
    // random axis of its own by its angle. Its alpha-blended submeshes are left out; blending, lighting, emitted light,
    // texture and sort priority do not apply.
    std::string MeshPath;
    // Replaces the mesh's own materials when set.
    std::string MaterialPath;
};

// Axis-aligned box reflection / light probe extracted from world::ReflectionProbeComponent (enabled probes only).
// The renderer captures the scene from WorldPosition into cube maps and, inside the box, uses them in place of the
// sky IBL for ambient light and reflections.
struct RenderReflectionProbe {
    u64 EntityId = 0;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Vec3 HalfExtentsM{5.0f, 3.0f, 5.0f};
    f32 BlendDistanceM = 1.0f;
    f32 IntensityScale = 1.0f;
    // ReflectionProbeComponent::RecaptureSerial: a new value forces a new capture (lighting changed in a way the
    // renderer cannot see).
    u32 RecaptureSerial = 0;
};

// Realtime probe GI volume extracted from world::GiVolumeComponent (enabled volumes with a positive size only).
struct RenderGiVolume {
    u64 EntityId = 0;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Vec3 HalfExtentsM{5.0f, 2.0f, 5.0f};
    f32 ProbeSpacingM = 1.0f;
};

// Live material look overrides keyed by material logical path (`<model>/mat_<n>`): the whole effective
// MaterialBinaryDescription that replaces the cooked one while drawing. Texture references stay the cooked ones.
using MaterialOverrideMap = std::map<std::string, asset::MaterialBinaryDescription, std::less<>>;

// Immutable per-frame snapshot extracted during SystemStage::Extract.
struct RenderScene {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f32 DeltaSec = static_cast<f32>(core::DefaultFixedTickSec);
    CameraData Camera{};
    // Changes whenever the view jumps instead of moving (a camera cut, a teleport, or another camera becoming
    // active). On a change the renderer drops TAA / fog / auto-exposure history, uses the current camera as the
    // previous one for motion vectors, and restarts its jitter sequences, so the frame after a cut matches a run
    // that started at the new view.
    u64 CameraCutKey = 0;
    core::Vec3 SunDirection = glm::normalize(core::Vec3{0.55f, 0.80f, 0.65f});
    RenderEnvironmentSettings Environment{};
    RenderPostProcessSettings PostProcess{};
    RenderToonSettings Toon{};
    std::vector<RenderObject> Objects;
    std::vector<RenderLocalLight> LocalLights;
    RenderLocalLightSettings LocalLightSettings{};
    RenderVolumetricSettings Volumetrics{};
    std::vector<RenderDecal> Decals;
    RenderDecalSettings DecalSettings{};
    std::vector<RenderReflectionProbe> ReflectionProbes;
    std::vector<RenderGiVolume> GiVolumes;
    std::vector<core::Mat4> BoneMatrices;
    std::vector<core::Mat4> PreviousBoneMatrices;
    std::vector<RenderMorphWeight> MorphChannels;
    std::vector<DebugLineSegment> DebugLines;
    // Particle emitters and the game time they advance this frame (0 while paused). The renderer simulates a
    // ParticleFrameSerial once: a scene built again for the same frame (a capture) draws without moving them.
    std::vector<RenderParticleEmitter> ParticleEmitters;
    f32 ParticleDeltaSec = 0.0f;
    u64 ParticleFrameSerial = 0;
    // Live material look overrides (agent material_patch); null when there are none.
    std::shared_ptr<const MaterialOverrideMap> MaterialOverrides;
};

}  // namespace plana::render
