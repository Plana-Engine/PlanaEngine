#pragma once

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/SeaShoreMap.h"
#include "plana/asset/WaterFlowMap.h"
#include "plana/core/EngineRates.h"
#include "plana/core/Math.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/render/CameraData.h"
#include "plana/render/RenderSettings.h"

namespace plana::render {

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

struct RenderEyeLook {
    f32 PupilScale = 1.0f;
    f32 Catchlight = 1.0f;
    f32 Tremble = 0.0f;

    bool operator==(const RenderEyeLook&) const = default;
};

// One of the many places where an object's mesh stands, in the space of the object.
struct RenderMeshCopy {
    core::Vec3 Position{0.0f, 0.0f, 0.0f};
    f32 Scale = 1.0f;
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    // The copy shrinks away toward this distance from the camera.
    f32 VisibleDistanceM = 0.0f;
};

// Copies that are drawn, and left out, together. The ones that are seen from furthest away come first.
struct RenderMeshCopyGroup {
    u32 First = 0;
    u32 Count = 0;
    core::Vec3 Center{0.0f, 0.0f, 0.0f};
    f32 RadiusM = 0.0f;  // around the places, without the mesh
    f32 MaxScale = 1.0f;
};

struct RenderMeshCopies {
    std::vector<RenderMeshCopy> Copies;
    std::vector<RenderMeshCopyGroup> Groups;
};

struct RenderObject {
    u64 EntityId = 0;
    RenderMeshKind MeshKind = RenderMeshKind::Box;
    core::StringId CookedMeshPath;
    core::StringId MaterialOverridePath;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    core::WorldPosition64 PreviousWorldPosition{0.0, 0.0, 0.0};
    core::Quat PreviousRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 PreviousScale{1.0f, 1.0f, 1.0f};
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 ShaderParams{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    // What the materials' nits are multiplied by.
    core::Vec3 EmissionScale{1.0f, 1.0f, 1.0f};
    // Index in RenderScene::LocalLights of the light that shines from this mesh.
    std::optional<u32> SourceOfLight;
    bool UseBindlessChecker = true;
    bool CastShadows = true;
    bool WaitForAssets = false;
    bool HasPreviousTransform = false;
    bool HasLocalMatrix = false;
    bool HasSkinning = false;
    u32 BonePaletteOffset = 0;
    // None when the last frame did not draw this pose.
    std::optional<u32> PreviousBonePaletteOffset;
    u32 BoneCount = 0;
    u32 MorphChannelOffset = 0;
    u32 MorphChannelCount = 0;
    f32 BoundsRadiusOverride = 0.0f;
    f32 LodBias = 1.0f;
    i32 ForcedLodLevel = -1;
    core::Mat4 LocalMatrix{1.0f};
    RenderShadingModelOverride ShadingOverride = RenderShadingModelOverride::FromMaterial;

    // Index in RenderScene::MeshCopies of the places the mesh is drawn at instead of once.
    std::optional<u32> MeshCopiesIndex;

    // Objects with the same value are parts of one character; none means the object stands alone.
    std::optional<u64> CharacterEntityId;

    // The water of RenderScene::Sea, drawn on a grid around the camera instead of a mesh.
    bool IsSea = false;

    bool HasFaceFrame = false;
    core::WorldPosition64 FaceCenterWorld{0.0, 0.0, 0.0};
    core::Vec3 FaceForward = core::Axis::Forward;
    core::Vec3 FaceRight = core::Axis::Right;
    f32 FaceRadius = 0.13f;
    RenderEyeLook EyeLook;

    [[nodiscard]] core::Mat4 BuildCameraRelativeModelMatrix(const core::WorldPosition64& CameraOrigin) const noexcept {
        const core::Vec3 CameraRelativePosition = WorldPosition.ToCameraRelative(CameraOrigin);
        const core::Mat4 EntityMatrix = core::ComposeTransform(CameraRelativePosition, Rotation, Scale);
        return HasLocalMatrix ? (EntityMatrix * LocalMatrix) : EntityMatrix;
    }

    [[nodiscard]] core::Mat4 BuildPreviousCameraRelativeModelMatrix(
        const core::WorldPosition64& PreviousCameraOrigin
    ) const noexcept {
        if (!HasPreviousTransform) {
            return BuildCameraRelativeModelMatrix(PreviousCameraOrigin);
        }
        const core::Vec3 CameraRelativePosition = PreviousWorldPosition.ToCameraRelative(PreviousCameraOrigin);
        const core::Mat4 EntityMatrix = core::ComposeTransform(CameraRelativePosition, PreviousRotation, PreviousScale);
        return HasLocalMatrix ? (EntityMatrix * LocalMatrix) : EntityMatrix;
    }

    [[nodiscard]] bool operator==(const RenderObject&) const = default;
};

struct BonePaletteSlice {
    u64 PoseKey = 0;
    u64 Revision = 0;  // slices with the same revision hold the same matrices
    u32 Offset = 0;
    u32 Count = 0;

    bool operator==(const BonePaletteSlice&) const = default;
};

struct BonePaletteList {
    std::vector<BonePaletteSlice> Slices;  // sorted by PoseKey
    std::vector<core::Mat4> Matrices;

    // Null when the pose is not in the list.
    [[nodiscard]] const BonePaletteSlice* Find(u64 PoseKey) const noexcept;
};

// The poses of a frame between two ticks. Both lists have the same slices apart from the revisions, and are the same
// list when nothing moved. The GPU blends them, so frames between the same ticks share the lists.
struct RenderPoses {
    std::shared_ptr<const BonePaletteList> From;
    std::shared_ptr<const BonePaletteList> To;  // null when no pose is drawn
    f32 Alpha = 1.0f;

    [[nodiscard]] u32 GetMatrixCount() const noexcept {
        return To != nullptr ? static_cast<u32>(To->Matrices.size()) : 0u;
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
    Rect = 2,
};

struct RenderLocalLight {
    RenderLocalLightType Type = RenderLocalLightType::Point;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Vec3 Direction = core::Axis::Forward;
    core::Vec3 Right = core::Axis::Right;
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    // Candelas, or nits for a rectangle, times the camera exposure.
    f32 Intensity = 1.0f;
    core::Vec2 RectHalfSizeM{0.0f, 0.0f};
    bool RectTwoSided = false;
    f32 RangeM = 8.0f;
    f32 InnerConeRadians = 0.0f;
    f32 OuterConeRadians = 0.0f;
    bool CastShadows = false;
    f32 VolumetricScale = 1.0f;
    bool ToonKeyLight = false;
    std::string CookieTexturePath;
    std::string IesProfilePath;
    // Glowing area of the mesh the light shines from; 0 without such a mesh.
    f32 SourceAreaM2 = 0.0f;
    u64 EntityId = 0;

    [[nodiscard]] bool operator==(const RenderLocalLight&) const = default;
};

struct RenderDecal {
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Vec3 Right = core::Axis::Right;
    core::Vec3 Up = core::Axis::Up;
    core::Vec3 Forward = core::Axis::Forward;
    core::Vec3 HalfExtentsM{0.5f, 0.5f, 0.25f};
    std::string BaseColorTexturePath;
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 Opacity = 1.0f;
    f32 Roughness = 0.5f;
    f32 RoughnessBlend = 0.0f;
    f32 WetnessRatio = 0.0f;
    f32 CosFadeStart = 0.5f;
    f32 CosFadeEnd = 0.17f;
    i32 SortOrder = 0;
    // With banks the decal is their box, looking down with Up along -Z of the map, and wets everything up to their
    // height, whichever way it faces.
    std::shared_ptr<const asset::RiverBanks> Banks;
};

inline constexpr usize RenderParticleCurveMaxKeys = 8;

struct RenderParticleEmitter {
    u64 Key = 0;
    // The same for all emitters of one effect, which stand next to each other in the scene: their smoke shades each
    // other.
    u64 EffectKey = 0;
    u32 MaxParticles = 256;
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Axis = core::Axis::Forward;
    bool MovesWithEffect = false;
    bool SpawnsContinuously = false;
    f32 ConeHalfAngleRadians = 0.0f;
    f32 ConeInnerHalfAngleRadians = 0.0f;
    f32 SpawnSphereRadiusM = 0.0f;
    f32 SpawnRingRadiusM = 0.0f;
    f32 SpawnRingWidthM = 0.0f;
    core::Vec2 SpeedMps{0.0f, 0.0f};
    core::Vec2 LifetimeSec{1.0f, 1.0f};
    core::Vec2 SizeM{0.1f, 0.1f};
    core::Vec4 ColorMin{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 ColorMax{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec3 AccelerationMps2{0.0f, 0.0f, 0.0f};
    f32 DragPerSec = 0.0f;
    f32 TurbulenceStrengthMps2 = 0.0f;
    f32 TurbulenceScaleM = 0.5f;
    f32 VortexPullMps2 = 0.0f;
    f32 VortexSwirlMps2 = 0.0f;
    f32 VortexEndRadiusM = 0.0f;
    u32 SizeKeyCount = 0;
    std::array<core::Vec2, RenderParticleCurveMaxKeys> SizeKeys{};
    u32 ColorKeyCount = 0;
    std::array<f32, RenderParticleCurveMaxKeys> ColorKeyLifeFractions{};
    std::array<core::Vec4, RenderParticleCurveMaxKeys> ColorKeys{};
    bool DepthCollision = false;
    f32 CollisionBounce = 0.0f;
    f32 CollisionFriction = 0.0f;
    f32 CollisionLifetimeLoss = 0.0f;
    f32 CollisionSurfaceThicknessM = 0.0f;
    core::Vec2 RotationRadians{0.0f, 0.0f};
    core::Vec2 RotationSpeedRadiansPerSec{0.0f, 0.0f};
    f32 EmissiveScale = 0.0f;
    bool Lit = false;
    bool Additive = false;
    f32 RefractionStrength = 0.0f;
    std::string TexturePath;
    std::string SixWayNegativePath;
    f32 SelfShadow = 0.0f;
    bool ShadesEffect = false;
    u32 FlipbookColumns = 1;
    u32 FlipbookRows = 1;
    std::string FlipbookMotionPath;
    f32 FlipbookFramesPerSec = 0.0f;
    bool FlipbookRandomStartFrame = false;
    u32 FlipbookSkipFrames = 0;
    f32 StandingHeightRatio = 0.0f;
    bool FacesEffect = false;
    f32 VelocityStretchSec = 0.0f;
    core::Vec2 UvScrollPerSec{0.0f, 0.0f};
    std::string AlphaMaskPath;
    std::string EmissionTexturePath;
    std::string DistortionTexturePath;
    f32 DistortionStrength = 0.0f;
    core::Vec2 DistortionScrollPerSec{0.0f, 0.0f};
    std::string DissolveTexturePath;
    u32 DissolveKeyCount = 0;
    std::array<core::Vec2, RenderParticleCurveMaxKeys> DissolveKeys{};
    f32 DissolveEdgeWidth = 0.0f;
    bool DissolveAligned = false;
    core::Vec3 DissolveEdgeRadiance{0.0f, 0.0f, 0.0f};
    bool Ribbon = false;
    i32 SortPriority = 0;
    std::string MeshPath;
    std::string MaterialPath;
};

struct RenderParticleSpawn {
    u64 EmitterKey = 0;
    u32 Count = 0;
    u32 Seed = 0;
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Axis = core::Axis::Forward;
};

struct RenderParticleStep {
    f32 DeltaSec = 0.0f;
    std::vector<RenderParticleSpawn> Spawns;
};

// A body in the surface of water, taken as an ellipsoid.
struct RenderWaterContact {
    core::WorldPosition64 Center{0.0, 0.0, 0.0};
    core::Vec3 MovedM{0.0f, 0.0f, 0.0f};  // through the water, since the step before
    core::Vec3 WaterVelocityMps{0.0f, 0.0f, 0.0f};
    f64 SurfaceY = 0.0;
    f32 HalfWidthM = 0.0f;
    f32 HalfHeightM = 0.0f;
};

struct RenderWaterStep {
    u64 Tick = 0;
    f32 DeltaSec = 0.0f;
    std::vector<RenderWaterContact> Contacts;
};

struct RenderSeaPoint {
    core::Vec3 OffsetM{0.0f, 0.0f, 0.0f};  // of the water that rests at this place
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec2 Slope{0.0f, 0.0f};
    f32 Foam = 0.0f;
};

// A square of waves that repeats over the whole sea, along the x and z of the object that is the sea.
struct RenderSeaPatch {
    static constexpr u32 Cells = 128;

    f32 SizeM = 0.0f;
    std::vector<RenderSeaPoint> Points;
};

inline constexpr usize RenderSeaPatchCount = 3;

// The beach the waves of the sea run up.
struct RenderSeaShore {
    std::shared_ptr<const asset::SeaShoreMap> Map;
    core::WorldPosition64 WorldPosition{};  // of the terrain it was baked over
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 WaveHeightM = 0.0f;
    f32 WavePeriodSec = 1.0f;
};

struct RenderSea {
    f64 TimeSec = 0.0;
    core::Vec2 HalfExtentsXzM{0.0f, 0.0f};
    std::array<RenderSeaPatch, RenderSeaPatchCount> Patches;
    std::optional<RenderSeaShore> Shore;
};

struct RenderReflectionProbe {
    u64 EntityId = 0;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Vec3 HalfExtentsM{5.0f, 3.0f, 5.0f};
    f32 BlendDistanceM = 1.0f;
    u32 RecaptureSerial = 0;

    [[nodiscard]] bool operator==(const RenderReflectionProbe&) const = default;
};

struct RenderGiVolume {
    u64 EntityId = 0;
    core::WorldPosition64 WorldPosition{0.0, 0.0, 0.0};
    core::Vec3 HalfExtentsM{5.0f, 2.0f, 5.0f};
    f32 ProbeSpacingM = 1.0f;
};

using MaterialOverrideMap = std::map<std::string, asset::MaterialBinaryDescription, std::less<>>;

struct RenderScene {
    u64 SimTick = 0;
    f32 DeltaSec = static_cast<f32>(core::DefaultFixedTickSec);
    f32 ElapsedSec = 0.0f;
    CameraData Camera{};
    u64 CameraCutKey = 0;
    core::Vec3 DirectionToSun = glm::normalize(core::Vec3{0.55f, 0.80f, 0.65f});
    RenderEnvironmentSettings Environment{};
    RenderWind Wind{};
    RenderWeatherSettings Weather{};
    // Lights, sky and particles arrive multiplied by this already; materials keep their nits.
    f32 CameraExposure = 1.0f;
    RenderPostProcessSettings PostProcess{};
    RenderToonSettings Toon{};
    std::vector<RenderObject> Objects;
    // The GPU keeps the places as long as someone holds the pointer.
    std::vector<std::shared_ptr<const RenderMeshCopies>> MeshCopies;
    std::vector<RenderLocalLight> LocalLights;
    RenderLocalLightSettings LocalLightSettings{};
    RenderVolumetricSettings Volumetrics{};
    std::vector<RenderDecal> Decals;
    RenderDecalSettings DecalSettings{};
    std::vector<RenderReflectionProbe> ReflectionProbes;
    std::vector<RenderGiVolume> GiVolumes;
    RenderPoses Poses;
    RenderPoses PreviousPoses;
    std::vector<RenderMorphWeight> MorphChannels;
    std::vector<DebugLineSegment> DebugLines;
    std::vector<RenderParticleEmitter> ParticleEmitters;
    std::vector<RenderParticleStep> ParticleSteps;
    u64 ParticleFrame = 0;
    std::vector<RenderWaterStep> WaterSteps;  // of the last ticks, oldest first, drawn before or not
    std::optional<RenderSea> Sea;
    std::shared_ptr<const MaterialOverrideMap> MaterialOverrides;
};

}  // namespace plana::render
