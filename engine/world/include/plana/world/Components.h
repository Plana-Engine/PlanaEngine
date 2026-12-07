#pragma once

#include <string>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/EntityRef.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime

namespace plana::world {

struct NameComponent {
    std::string Name;
    std::string Tag;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The entity's own placement, the only transform saved in scenes. With a parent (ChildOfComponent) Position, Rotation
// and Scale are relative to the parent; without one they are world values. Systems that move an entity write this. The
// world pose of every entity is GlobalTransformComponent, computed from this by World::SyncTransforms(). Position stays
// 64-bit (WorldPosition64) so roots keep full precision in multi-kilometer worlds. The entity's parent (Bevy
// `ChildOf`). With it the entity's Transform is relative to the parent, and despawning the parent despawns it too.
// Components marked root-only (TypeBuilder::MarkRootOnly: physics bodies, camera rigs...) refuse a parent because their
// systems write world values into Transform.
struct ChildOfComponent {
    EntityRef Parent{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TransformComponent {
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};

    // Engine-wide convention (AGENTS.md): right-handed, +Y up, every entity (cameras included) faces local +Z,
    // local -X is its right, units are meters. Only the renderer's view matrix flips to the -Z view space.
    [[nodiscard]] core::Vec3 GetForward() const noexcept {
        const core::Vec3 Raw = Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
        const f32 LengthSquared = glm::dot(Raw, Raw);
        return (LengthSquared > 1e-8f) ? (Raw / std::sqrt(LengthSquared)) : core::Vec3{0.0f, 0.0f, 1.0f};
    }

    [[nodiscard]] core::Vec3 GetUp() const noexcept {
        const core::Vec3 Raw = Rotation * core::Vec3{0.0f, 1.0f, 0.0f};
        const f32 LengthSquared = glm::dot(Raw, Raw);
        return (LengthSquared > 1e-8f) ? (Raw / std::sqrt(LengthSquared)) : core::Vec3{0.0f, 1.0f, 0.0f};
    }

    [[nodiscard]] core::Vec3 GetRight() const noexcept {
        const core::Vec3 Raw = Rotation * core::Vec3{-1.0f, 0.0f, 0.0f};
        const f32 LengthSquared = glm::dot(Raw, Raw);
        return (LengthSquared > 1e-8f) ? (Raw / std::sqrt(LengthSquared)) : core::Vec3{-1.0f, 0.0f, 0.0f};
    }

    // Target is in the same space as Position (world for a root entity, the parent's space for a child).
    void SetLookAt(
        const core::WorldPosition64& Target,
        const core::Vec3& WorldUp = core::Vec3{0.0f, 1.0f, 0.0f}
    ) noexcept {
        const core::DVec3 Delta = Target.OffsetFrom(Position);
        const f64 DistanceSquared = glm::dot(Delta, Delta);
        if (DistanceSquared <= 1e-16) {
            return;
        }
        const core::DVec3 NormalizedDelta = Delta / std::sqrt(DistanceSquared);
        const core::Vec3 Forward{
            static_cast<f32>(NormalizedDelta.x),
            static_cast<f32>(NormalizedDelta.y),
            static_cast<f32>(NormalizedDelta.z),
        };
        const f32 UpLengthSquared = glm::dot(WorldUp, WorldUp);
        core::Vec3 SafeUp =
            (UpLengthSquared > 1e-8f) ? (WorldUp / std::sqrt(UpLengthSquared)) : core::Vec3{0.0f, 1.0f, 0.0f};
        if (std::abs(glm::dot(Forward, SafeUp)) > 0.9995f) {
            SafeUp = (std::abs(Forward.z) < 0.99f) ? core::Vec3{0.0f, 0.0f, 1.0f} : core::Vec3{1.0f, 0.0f, 0.0f};
        }
        // Columns: local +X = left = cross(up, forward), local +Y = up, local +Z = forward.
        const core::Vec3 Left = glm::normalize(glm::cross(SafeUp, Forward));
        const core::Vec3 Up = glm::cross(Forward, Left);
        Rotation = glm::normalize(glm::quat_cast(core::Mat3{Left, Up, Forward}));
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WorldWriteKey;

// World pose of an entity: TransformComponent combined with every parent's. Runtime only (never saved or replicated)
// and owned by World (WorldWriteKey): only World::SyncTransforms() writes it, and it adds it to every entity with a
// TransformComponent. Read this
// for where an entity is in the world (rendering, audio, particles, cameras looking at targets); write
// TransformComponent to move it.
// Scale combines per axis; a child rotated under a non-uniformly scaled parent gets no shear (like Unity lossyScale).
struct GlobalTransformComponent {
    using WriteKey = WorldWriteKey;

    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};

    // Same axes as TransformComponent: +Z forward, +Y up, -X right.
    [[nodiscard]] core::Vec3 GetForward() const noexcept {
        return glm::normalize(Rotation * core::Vec3{0.0f, 0.0f, 1.0f});
    }
    [[nodiscard]] core::Vec3 GetUp() const noexcept {
        return glm::normalize(Rotation * core::Vec3{0.0f, 1.0f, 0.0f});
    }
    [[nodiscard]] core::Vec3 GetRight() const noexcept {
        return glm::normalize(Rotation * core::Vec3{-1.0f, 0.0f, 0.0f});
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class ShadingModelOverride : u8 {
    FromMaterial = 0,
    LitPbr = 1,
    Unlit = 2,
    Toon = 3,
};

// Static mesh renderer: a cooked mesh / glTF model prefab key, or a built-in engine primitive
// (engine://primitives/box, sphere, plane, capsule, cylinder, cone, ramp; see plana/asset/BuiltinPrimitives.h).
struct StaticMeshComponent {
    std::string MeshAssetPath;
    std::string MaterialOverridePath;
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    ShadingModelOverride ShadingOverride = ShadingModelOverride::FromMaterial;
    bool CastShadows = true;
    bool WireframeDebug = false;
    bool Visible = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Split-Sum IBL sky environment and look profiles (sun shadow settings live on DirectionalLightComponent).
struct EnvironmentComponent {
    core::Vec3 SkyZenithColor{0.10f, 0.27f, 0.68f};
    core::Vec3 SkyHorizonColor{0.58f, 0.74f, 0.94f};
    core::Vec3 GroundColor{0.14f, 0.13f, 0.12f};
    // Physical light units (ARCHITECTURE 3.3): brightness in cd/m2 of the visible sky and of the ambient (IBL)
    // light it casts; exposed by the camera's EV100 like every light.
    f32 SkyLuminanceNits = 28000.0f;
    // Named look profiles resolved by the runtime "toon" / "post_process" / "environment" tuning domains
    // (empty = each domain's default profile).
    std::string ToonProfile;
    std::string PostProcessProfile;
    std::string FogProfile;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class CameraFocusMode : u8 {
    Manual = 0,
    TrackTarget = 1,
};

// Vertical field of view a Camera may have (its FovYDegrees range). Code that sets the field from outside data, such
// as a camera clip, clamps to these.
inline constexpr core::Degrees CameraMinFovYDeg{5.0f};
inline constexpr core::Degrees CameraMaxFovYDeg{150.0f};

struct CameraComponent {
    core::Degrees FovYDegrees{55.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 2000.0f;
    bool Primary = true;
    // Moved by the free-fly controls (right mouse + WASD, the "FreeCamera" input context) while it is the primary
    // camera and the free camera is enabled.
    bool FreeFly = false;
    // Physical exposure (ARCHITECTURE 3.3): every light value is multiplied by 1 / (1.2 * 2^ExposureEv100) before
    // shading. Higher = darker. Auto-exposure (engine tuning) then adapts within a few stops around this value.
    f32 ExposureEv100 = 14.5f;

    // Thin-lens focus state consumed by Bokeh depth of field (enabled per "post_process" look profile).
    // TrackTarget keeps FocusTarget in focus (humanoids: face center) while the camera or the
    // target moves; it falls back to FocusDistanceM when the target is missing.
    CameraFocusMode FocusMode = CameraFocusMode::Manual;
    f32 FocusDistanceM = 2.0f;
    f32 ApertureFStop = 2.0f;
    f32 SensorHeightMm = 24.0f;
    EntityRef FocusTarget{};
    // Exponential focus-pull rate in 1/s. 0 (default) snaps every frame, which is what a freely
    // moved camera needs; set ~4..10 for a cinematic rack focus between targets.
    f32 FocusSmoothingSpeed = 0.0f;
    // Telemetry: smoothed focus distance currently fed to the renderer (0 = not evaluated yet).
    f32 CurrentFocusDistanceM = 0.0f;
    // Command input: bumped by MarkCut() whenever the view jumps instead of moving (timeline camera cut,
    // teleport). The renderer drops its temporal history for the new view (render::RenderScene::CameraCutKey).
    u32 CutSerial = 0;

    // Marks a hard cut: renderer history resets on the next rendered frame and focus smoothing snaps.
    void MarkCut() noexcept {
        ++CutSerial;
        CurrentFocusDistanceM = 0.0f;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DirectionalLightComponent {
    core::Vec3 SunDirection = glm::normalize(core::Vec3{0.55f, 0.80f, 0.65f});
    core::Vec3 Color{1.0f, 0.97f, 0.92f};
    // Illuminance in lux on a surface facing the light (ARCHITECTURE 3.3).
    f32 IlluminanceLux = 100000.0f;
    // Cascaded shadow map settings of this sun (the first sun in entity order drives the CSM).
    f32 ShadowMaxDistance = 85.0f;
    f32 ShadowNormalBias = 0.025f;
    u32 ShadowCascadeCount = 4;
    u32 ShadowMapResolution = 1024;
    // Screen-space contact shadows: ray length in meters toward the sun from every visible pixel (0 = off). They add
    // the small shadows the shadow map is too coarse for (feet on the floor, fingers, hair on the neck).
    f32 ContactShadowLengthM = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The sun a DirectionalLightComponent shines this frame (runtime only, never saved): its own SunDirection and Color,
// or what a timeline's light keys (TimelineComponent::Light) sampled this tick. runtime.directional_light adds it to
// every DirectionalLightComponent each rendered frame and is its only writer (AGENTS.md rule `write-owner`); the
// renderer reads the sun from here and the shadow settings from DirectionalLightComponent.
struct DirectionalLightRuntimeComponent {
    using WriteKey = runtime::RuntimeWriteKey;

    core::Vec3 SunDirection = glm::normalize(core::Vec3{0.55f, 0.80f, 0.65f});
    core::Vec3 Color{1.0f, 0.97f, 0.92f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Local lights. Positions come from the entity's TransformComponent; a spot light shines along the entity's
// local +Z (AGENTS.md rule `axis-convention`). IntensityLm is luminous power in lumens (ARCHITECTURE 3.3): the luminous
// intensity is IntensityLm / (4 pi) candela for points and spots alike (inverse-square falloff, windowed to zero
// at RangeM), so changing a spot's cone never changes its brightness.
struct PointLightComponent {
    bool Enabled = true;
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 IntensityLm = 1000.0f;
    f32 RangeM = 8.0f;
    // CastShadows gives the light six cube-face tiles in the local shadow atlas (by priority, like spot lights).
    // VolumetricScale scales this light's in-scatter in the volumetric fog.
    bool CastShadows = false;
    f32 VolumetricScale = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SpotLightComponent {
    bool Enabled = true;
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 IntensityLm = 1000.0f;
    f32 RangeM = 12.0f;
    // Full intensity inside the inner half-angle, fading to zero at the outer half-angle.
    core::Degrees InnerConeDeg{18.0f};
    core::Degrees OuterConeDeg{26.0f};
    bool CastShadows = false;
    f32 VolumetricScale = 1.0f;
    // Toon characters take their ramp / face shadow direction from this light instead of the sun (first enabled
    // one in entity order).
    bool ToonKeyLight = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Box reflection / light probe: captures the static scene around the entity position into cubemaps, which replace
// the sky IBL for diffuse and specular light inside the box (box-projected reflections, fading out over
// BlendDistanceM at the box faces). The box is axis-aligned; entity rotation and scale are ignored. Characters are
// left out of the capture. The renderer recaptures when the probe moves or its fields change, and after asset loads.
struct ReflectionProbeComponent {
    bool Enabled = true;
    core::Vec3 HalfExtentsM{5.0f, 3.0f, 5.0f};
    f32 BlendDistanceM = 1.0f;
    f32 IntensityScale = 1.0f;
    // Bump to force a recapture (for example after a lighting change the renderer cannot see).
    u32 RecaptureCounter = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct KinematicMotionComponent {
    core::Vec3 LinearVelocity{0.0f, 0.0f, 0.0f};
    core::Vec3 AngularVelocityRad{0.0f, 0.0f, 0.0f};
    bool Enabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A particle effect file (`.particle.json`, world::ParticleEffectDescription) played on the entity: it emits along
// the entity's local +Z, continuously while enabled and in bursts that game code requests (ParticleBurstRequest).
// Particles are not entities: the GPU simulates them (world::ParticleSimulation only decides when they start), they
// are visual only (never read by gameplay, physics or the network) and keep flying in world space after they leave the
// entity, also when it is destroyed.
struct ParticleEffectComponent {
    bool Enabled = true;
    // Content path of the effect file (`game://particles/muzzle_flash.particle.json`).
    std::string EffectPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
