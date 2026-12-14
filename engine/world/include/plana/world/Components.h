#pragma once

#include <limits>
#include <span>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/EntityRef.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime
namespace plana::render_extract {
struct RenderExtractWriteKey;
}  // namespace plana::render_extract

namespace plana::world {

struct NameComponent {
    std::string Name;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A grouping word for people and agents (entity_query's "tag" filter, the Hierarchy), such as "Environment". Authoring
// only: game systems cannot read it (world::AuthoringOnlyComponent), so game rules never hang on a label.
struct TagComponent {
    using AuthoringOnly = std::true_type;
    std::string Tag;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The entity's own placement, the only transform saved in scenes. With a parent (ChildOfComponent) Position, Rotation
// and Scale are relative to the parent; without one they are world values. Systems that move an entity write this. The
// world pose of every entity is GlobalTransformComponent, computed from this by World::SyncTransforms(). Position stays
// 64-bit (WorldPosition64) so roots keep full precision in multi-kilometer worlds. The entity's parent (Bevy
// `ChildOf`). With it the entity's Transform is relative to the parent, and despawning the parent despawns it too.
// Components marked root-only (TypeBuilder::MarkRootOnly: physics bodies, camera rigs...) refuse a parent because their
// systems write world values into Transform. Its pool keeps the children of every parent (World::ChildrenOf), so it is
// read only const: change a parent by replacing the whole component (AddOrReplace<ChildOfComponent>(Entity,
// ChildOfComponent{.Parent = ...}), Commands::Insert, a patch) or removing it.
struct ChildOfComponent;

// World::ChildrenOf, kept by the ChildOf pool (world::IndexedComponent): for each parent Uuid, the entities whose
// ChildOf names it, in the order they were attached. Keyed by Uuid, a child written before its parent exists (scene and
// prefab loads) is listed under it once it does.
class ChildrenIndex {
public:
    [[nodiscard]] std::span<const EntityId> ChildrenOf(const core::Uuid& Parent) const noexcept;
    void Add(EntityId Child, const ChildOfComponent& Value);
    // A child whose parent changed goes last under the new one; one that keeps its parent keeps its place.
    void Replace(EntityId Child, const ChildOfComponent& Old, const ChildOfComponent& New);
    void Remove(EntityId Child, const ChildOfComponent& Value);

private:
    std::unordered_map<core::Uuid, std::vector<EntityId>, core::UuidHasher> ChildrenByParent;
};

struct ChildOfComponent {
    using Index = ChildrenIndex;

    EntityRef Parent{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world

namespace plana::anim {
// Defined in engine/anim/src only: the animation module writes BoneSocketRuntimeComponent.
struct AnimationWriteKey;
}  // namespace plana::anim

namespace plana::world {

// Hangs a ChildOf child on a bone of its parent's skeleton: the parent's avatar socket of this name (RightHandSocket,
// HeadSocket...) or else its joint of this name. The child's Transform is then its offset from that socket, and nested
// sockets (a sword on a hand on a rider on a horse) compose like any other hierarchy.
struct BoneSocketComponent {
    std::string SocketName;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Where the BoneSocket's bone is this tick, in the parent entity's own space (its model space): the animation module
// writes it after posing the parent, and World::SyncTransforms() puts it between the parent and the child's Transform.
// Found is false (the child hangs from the parent's origin) while the parent has no pose or no such socket or joint.
struct BoneSocketRuntimeComponent {
    using WriteKey = anim::AnimationWriteKey;
    using RuntimeOf = BoneSocketComponent;

    bool Found = false;
    core::Vec3 OffsetM{0.0f, 0.0f, 0.0f};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Where an entity is, relative to its ChildOf parent. One owner per entity (AGENTS.md rule `write-owner`): physics
// writes it for what it moves (physics::TransformMovedByPhysics; send physics::TeleportRequest instead), otherwise the
// one module or game system that moves the entity.
struct TransformComponent {
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};

    // Engine-wide convention (AGENTS.md rule `axis-convention`): every entity (cameras included) faces
    // core::Axis::Forward (local -Z), its right is core::Axis::Right (local +X), its up core::Axis::Up (local +Y).
    [[nodiscard]] core::Vec3 GetForward() const noexcept {
        return core::SafeNormalize(Rotation * core::Axis::Forward, core::Axis::Forward);
    }

    [[nodiscard]] core::Vec3 GetUp() const noexcept {
        return core::SafeNormalize(Rotation * core::Axis::Up, core::Axis::Up);
    }

    [[nodiscard]] core::Vec3 GetRight() const noexcept {
        return core::SafeNormalize(Rotation * core::Axis::Right, core::Axis::Right);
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
        core::Vec3 SafeUp = core::SafeNormalize(WorldUp, core::Axis::Up);
        if (std::abs(glm::dot(Forward, SafeUp)) > 0.9995f) {
            // Looking straight along the up direction: the top of the view points toward world forward instead.
            SafeUp = (std::abs(Forward.z) < 0.99f) ? core::Axis::Forward : core::Axis::Right;
        }
        // Columns: local +X = right = cross(forward, up), local +Y = up, local +Z = back (-forward).
        const core::Vec3 Right = glm::normalize(glm::cross(Forward, SafeUp));
        const core::Vec3 Up = glm::cross(Right, Forward);
        Rotation = glm::normalize(glm::quat_cast(core::Mat3{Right, Up, -Forward}));
    }

    // Bumped by MarkTeleported() when the entity jumps instead of moving (respawn, teleport; physics TeleportRequest
    // bumps it). A frame drawn between fixed ticks then shows the new place at once instead of sliding there (render
    // interpolation, GlobalTransformRuntimeComponent). Never saved.
    u32 TeleportSerial = 0;

    void MarkTeleported() noexcept {
        ++TeleportSerial;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WorldWriteKey;

// The entity was made while the game ran (a prefab Commands::SpawnPrefab spawned, with every entity of its instance;
// the Player of a slot that joined), not by the scene. Runtime only: World adds it (World::SpawnAtRuntime,
// World::ApplyCommands) and a scene file holding it is refused. Scene saves leave such entities out and save links to
// them as unset, so a saved scene never holds a projectile, a spawned character or a Player.
struct RuntimeSpawnedComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// World pose of an entity: TransformComponent combined with every parent's. Runtime only (never saved or replicated)
// and owned by World (WorldWriteKey): only World::SyncTransforms() writes it, and it adds it to every entity with a
// TransformComponent. Read this
// for where an entity is in the world (rendering, audio, particles, cameras looking at targets); its TransformComponent
// owner moves it.
// Scale combines per axis; a child rotated under a non-uniformly scaled parent gets no shear (like Unity lossyScale).
struct GlobalTransformComponent {
    using WriteKey = WorldWriteKey;

    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    // Sum of the TeleportSerial of the entity's Transform and every parent's: a parent's jump is the child's too.
    u32 TeleportSerial = 0;

    // Same axes as TransformComponent (core::Axis).
    [[nodiscard]] core::Vec3 GetForward() const noexcept {
        return glm::normalize(Rotation * core::Axis::Forward);
    }
    [[nodiscard]] core::Vec3 GetUp() const noexcept {
        return glm::normalize(Rotation * core::Axis::Up);
    }
    [[nodiscard]] core::Vec3 GetRight() const noexcept {
        return glm::normalize(Rotation * core::Axis::Right);
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// How an entity was drawn when the latest fixed tick started: its GlobalTransform and, for a SkinnedMesh that owns
// its pose, its skinning palette. A frame rendered between ticks blends them with the current ones by
// FrameTime::InterpolationAlpha. Runtime only, never saved; engine/runtime records it on every entity with a
// GlobalTransform right before each tick's systems run (AGENTS.md rule `write-owner`). Simulation, physics, picking
// and raycasts use the tick state (GlobalTransform, SkinnedMeshRuntime), never the blended one.
struct GlobalTransformRuntimeComponent {
    using WriteKey = runtime::RuntimeWriteKey;
    using RuntimeOf = GlobalTransformComponent;

    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    // GlobalTransform::TeleportSerial then: a jump during the tick draws the new place without blending.
    u32 TeleportSerial = 0;
    // CameraComponent::CutSerial then (0 without a Camera): a camera cut during the tick snaps the view.
    u32 CameraCutSerial = 0;
    // RuntimeStats::SimTicksExecuted when recorded. Only a record taken right before the latest tick is blended, so an
    // entity spawned by the tick (never recorded yet) or a restored world draws its current pose.
    u64 Tick = std::numeric_limits<u64>::max();
    // anim::SkinnedMeshRuntimeComponent::SkinningMatrices then (empty without a pose of its own): each joint is
    // blended; a palette of another size (skeleton changed) draws the latest one.
    std::vector<core::Mat4> SkinningMatrices;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class ShadingModelOverride : u8 {
    FromMaterial = 0,
    LitPbr = 1,
    Unlit = 2,
    Toon = 3,
};

// What an entity draws (Bevy `Mesh3d`): a cooked mesh / glTF model prefab key, or a built-in engine primitive
// (engine://primitives/box, sphere, plane, capsule, cylinder, cone, ramp; see plana/asset/BuiltinPrimitives.h). A
// skinned model also needs anim::SkinnedMeshComponent, which poses it; without one it is not drawn and an error names
// the fix. Its material is the mesh's own unless a MaterialOverrideComponent is beside it; whether it is drawn follows
// VisibilityComponent.
struct MeshComponent {
    core::MeshPath MeshAssetPath;
    bool CastShadows = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Per-entity changes to the material a Mesh is drawn with; without this component the mesh's own material, untinted.
struct MaterialOverrideComponent {
    core::MaterialPath MaterialAssetPath;
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    ShadingModelOverride ShadingModel = ShadingModelOverride::FromMaterial;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Whether an entity is drawn, as set on it (Bevy `Visibility`). Inherited follows the ChildOf parent (a root is
// visible), Visible shows it whatever the parent, Hidden hides it and every child that inherits.
enum class Visibility : u8 {
    Inherited = 0,
    Visible = 1,
    Hidden = 2,
};

// An entity without this component is Inherited.
struct VisibilityComponent {
    Visibility Value = Visibility::Inherited;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Whether the entity is drawn once its parents' Visibility is applied (Bevy `InheritedVisibility`). Runtime only and
// owned by World (WorldWriteKey): World::SyncTransforms() writes it beside GlobalTransformComponent on every entity
// with a TransformComponent. Rendering and the animation of what is drawn read this, never VisibilityComponent.
struct GlobalVisibilityComponent {
    using WriteKey = WorldWriteKey;

    bool Visible = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Whether Entity is drawn (World::IsVisible) in a World or a system view that reads GlobalVisibility: visible until
// world.sync_transforms first reaches it.
template <typename SourceType>
[[nodiscard]] bool IsShown(const SourceType& Source, EntityId Entity) {
    const auto* Global = Source.template TryGet<GlobalVisibilityComponent>(Entity);
    return Global == nullptr || Global->Visible;
}

// Split-Sum IBL sky environment and look profiles (sun shadow settings live on DirectionalLightComponent).
struct EnvironmentComponent {
    core::Vec3 SkyZenithColor{0.10f, 0.27f, 0.68f};
    core::Vec3 SkyHorizonColor{0.58f, 0.74f, 0.94f};
    core::Vec3 GroundColor{0.14f, 0.13f, 0.12f};
    // Physical light units (ARCHITECTURE 3.3): brightness in cd/m2 of the visible sky and of the ambient (IBL)
    // light it casts; exposed by the camera's EV100 like every light.
    f32 SkyLuminanceNits = 28000.0f;
    // The scene's character look and fog are the render_extract::ToonComponent and render_extract::FogComponent on this
    // entity; post-processing is the render_extract::PostProcessComponent on the camera.

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Vertical field of view a camera may have (ProjectionComponent::FovYDeg range). Code that sets the field from
// outside data, such as a camera clip, clamps to these.
inline constexpr core::Degrees CameraMinFovYDeg{5.0f};
inline constexpr core::Degrees CameraMaxFovYDeg{150.0f};

// A view into the world (Bevy `Camera`). Its lens lives in the components beside it on the same entity:
// ProjectionComponent (field of view, clip planes), ExposureComponent and DepthOfFieldComponent; a missing one means
// its defaults. Of the cameras with IsActive, the one with the highest Order is the active camera every system and the
// renderer use (world::ActiveCamera, plana/world/ActiveCamera.h). Two active cameras with the same highest Order are
// a scene mistake: the lower entity id wins and a warning is logged.
struct CameraComponent {
    bool IsActive = true;
    i32 Order = 0;
    // Bumped by MarkCut() whenever the view jumps instead of moving (timeline camera cut, teleport). The renderer drops
    // its temporal history for the new view (render::RenderScene::CameraCutKey) and the focus pull snaps.
    u32 CutSerial = 0;

    void MarkCut() noexcept {
        ++CutSerial;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Perspective projection of a CameraComponent entity (Bevy `Projection`).
struct ProjectionComponent {
    core::Degrees FovYDeg{55.0f};
    f32 NearPlaneM = 0.1f;
    f32 FarPlaneM = 2000.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Physical exposure of a CameraComponent entity (Bevy `Exposure`, ARCHITECTURE 3.3): every light value is multiplied by
// 1 / (1.2 * 2^Ev100) before shading. Higher = darker. Auto-exposure (engine tuning) then adapts within a few stops
// around this value.
struct ExposureComponent {
    f32 Ev100 = 14.5f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Thin-lens focus of a CameraComponent entity (Bevy `DepthOfField`): Bokeh depth of field is on while the active camera
// has this component (the camera's PostProcess component only sets its maximum blur). A set FocusTarget is kept in
// focus (humanoids: face center) while the camera or the target moves; unset, or when the target is missing, the focus
// sits at FocusDistanceM.
struct DepthOfFieldComponent {
    f32 FocusDistanceM = 2.0f;
    f32 ApertureFStop = 2.0f;
    f32 SensorHeightMm = 24.0f;
    EntityRef FocusTarget{};
    // Exponential focus-pull rate in 1/s. 0 (default) snaps every frame, which is what a freely
    // moved camera needs; set ~4..10 for a cinematic rack focus between targets.
    f32 FocusSmoothingPerSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The focus distance render_extract.camera_focus feeds the renderer for a DepthOfFieldComponent entity (runtime only,
// never saved; engine/render_extract is its only writer, AGENTS.md rule `write-owner`).
struct DepthOfFieldRuntimeComponent {
    using WriteKey = render_extract::RenderExtractWriteKey;
    using RuntimeOf = DepthOfFieldComponent;

    // Smoothed focus distance in meters (0 = not evaluated yet).
    f32 FocusDistanceM = 0.0f;
    // Camera.CutSerial the last value was computed for: a new cut snaps the focus instead of pulling it.
    u32 CutSerial = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Marks a camera the free-fly controls move (right mouse + WASD, the "FreeCamera" input context) while it is the
// active camera and the free camera is enabled: remove it to stop the controls moving the camera.
struct FreeFlyCameraComponent {
    f32 MoveSpeedMps = 8.0f;
    f32 SprintMultiplier = 2.5f;
    f32 LookTurnPerPixelRad = 0.0025f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A sun or moon: parallel light shining along its entity's forward (Axis::Forward, -Z, turned by its Transform
// rotation), so turning the entity aims the light (core::RotationFacing builds the rotation for a direction).
struct DirectionalLightComponent {
    bool Enabled = true;
    core::Vec3 Color{1.0f, 0.97f, 0.92f};
    // Illuminance in lux on a surface facing the light (ARCHITECTURE 3.3).
    f32 IlluminanceLux = 100000.0f;
    // Cascaded shadow map settings of this sun (the first enabled sun in entity order drives the CSM).
    f32 ShadowMaxDistanceM = 85.0f;
    f32 ShadowNormalBias = 0.025f;
    u32 ShadowCascadeCount = 4;
    // Screen-space contact shadows: ray length in meters toward the sun from every visible pixel (0 = off). They add
    // the small shadows the shadow map is too coarse for (feet on the floor, fingers, hair on the neck).
    f32 ContactShadowLengthM = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What a DirectionalLight shines this tick when a timeline keys it (runtime.timeline, the Timeline's Light): the keyed
// color and rotation replace the component's Color and its entity's rotation for the renderer; the entity's
// Transform and the component keep their authored values. Runtime only, never saved; engine/runtime adds it and is
// its only writer (AGENTS.md rule `write-owner`).
struct DirectionalLightRuntimeComponent {
    using WriteKey = runtime::RuntimeWriteKey;
    using RuntimeOf = DirectionalLightComponent;

    bool ColorKeyed = false;
    core::Vec3 Color{0.0f, 0.0f, 0.0f};
    bool RotationKeyed = false;
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Local lights. Positions come from the entity's TransformComponent; a spot light shines along the entity's
// local forward (core::Axis::Forward, AGENTS.md rule `axis-convention`). IntensityLm is luminous power in lumens
// (ARCHITECTURE 3.3): the luminous intensity is IntensityLm / (4 pi) candela for points and spots alike (inverse-square
// falloff, windowed to zero at RangeM), so changing a spot's cone never changes its brightness.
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
    // Cooked texture key of a light cookie (gobo) projected along the cone, its square fitted around the outer cone
    // with the image's top toward the entity's local +Y; its color multiplies the light. Empty = no cookie.
    core::TexturePath CookieTexturePath;
    // Cooked key of an IES light profile (a photometric .ies file, cooked to a lookup texture) shaping how bright the
    // light is in each direction: vertical angle 0 along the cone axis, horizontal angle 0 toward local +X. The
    // profile's brightest direction gets the full intensity. Empty = none.
    core::LightProfilePath IesProfilePath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Projected decal: a texture laid onto the surfaces inside a box around the entity (SizeM along local +X, +Y and Z),
// projected along local -Z with the image's top toward local +Y. Where its alpha covers, the texture's color times
// Color replaces the surface's base color (scaled by Opacity), and RoughnessBlend moves the surface's roughness toward
// Roughness (wet or polished patches). Surfaces turned away from the projection fade out between FadeStartAngleDeg
// and FadeEndAngleDeg. A higher SortOrder lies on top; equal orders keep entity order.
struct DecalComponent {
    bool Enabled = true;
    core::TexturePath BaseColorTexturePath;
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 Opacity = 1.0f;
    f32 Roughness = 0.5f;
    f32 RoughnessBlend = 0.0f;
    core::Vec3 SizeM{1.0f, 1.0f, 0.5f};
    core::Degrees FadeStartAngleDeg{60.0f};
    core::Degrees FadeEndAngleDeg{80.0f};
    i32 SortOrder = 0;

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
    // Bumped by MarkRecapture() to force a recapture (for example after a lighting change the renderer cannot see).
    u32 RecaptureSerial = 0;

    void MarkRecapture() noexcept {
        ++RecaptureSerial;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Realtime probe GI volume: a grid of light probes filling an axis-aligned box around the entity (one probe every
// ProbeSpacingM, faces included). Each probe traces rays into the scene with hardware ray tracing and keeps the light
// arriving from every direction and how far the walls are, so bounced light from the sun, the sky and every light
// (a moving flashlight too) lights the inside of the box without baking, and walls stop it from leaking into the next
// room. Inside the box it replaces the sky IBL and reflection probes for diffuse light; reflections keep using them.
// Without ray tracing on the GPU the renderer ignores the volume. Rotation and scale are ignored.
struct GiVolumeComponent {
    bool Enabled = true;
    core::Vec3 HalfExtentsM{5.0f, 2.0f, 5.0f};
    f32 ProbeSpacingM = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
