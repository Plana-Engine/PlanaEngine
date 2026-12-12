// render_extract.extract: extracts the world into a render::RenderScene (RenderExtract.h).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "CameraLensSystems.h"
#include "RenderExtractWorld.h"
#include "SceneToon.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/ShaderInterop.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/LightUnits.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::render_extract {

namespace {

// Distinct per (camera entity, cut serial) and never 0 while a camera exists, so switching the active camera is a
// cut too.
u64 MakeCameraCutKey(world::EntityId Entity, u32 CutSerial) noexcept {
    const u64 EntityBits = (static_cast<u64>(Entity.Index) << 32u) | static_cast<u64>(Entity.Generation);
    const u64 Key = (EntityBits * 0x9E3779B97F4A7C15ULL) + static_cast<u64>(CutSerial) + 1ULL;
    return Key != 0ULL ? Key : 1ULL;
}

// The first frame the viewer camera (Runtime::SetViewerCameraEnabled) is drawn after a scene opens places it where the
// active camera is drawn (DrawnGameCamera; without one, where the default view is).
void PlaceViewerCamera(
    ViewerCameraState& Viewer,
    const std::optional<world::GlobalTransformComponent>& DrawnGameCamera
) {
    if (Viewer.Placed) {
        return;
    }
    Viewer.Pose = world::TransformComponent{};
    Viewer.Pose.Position = render::CameraData{}.WorldOrigin;
    if (DrawnGameCamera.has_value()) {
        Viewer.Pose.Position = DrawnGameCamera->Position;
        Viewer.Pose.Rotation = DrawnGameCamera->Rotation;
    }
    Viewer.Placed = true;
    ++Viewer.CutSerial;
}

// Draws the frame from the viewer camera with the active camera's projection and exposure but no depth of field, whose
// focus belongs to the game camera's view.
void DrawFromViewerCamera(render::RenderScene& Scene, const ViewerCameraState& Viewer) {
    // No entity has the invalid id, so the viewer's cut key never equals a camera entity's.
    Scene.CameraCutKey = MakeCameraCutKey(world::EntityId{}, Viewer.CutSerial);
    Scene.Camera.WorldOrigin = Viewer.Pose.Position;
    Scene.Camera.Forward = Viewer.Pose.GetForward();
    Scene.Camera.Up = Viewer.Pose.GetUp();
    Scene.PostProcess.DepthOfField.Enabled = false;
}

// The world -> render converter below has no `default:`, so -Wswitch fails the build when the world enum gains a
// value without a render mapping. The return after each switch only covers out-of-range values.
render::RenderShadingModelOverride ToRenderShadingOverride(world::ShadingModelOverride Override) noexcept {
    switch (Override) {
        case world::ShadingModelOverride::LitPbr:
            return render::RenderShadingModelOverride::LitPbr;
        case world::ShadingModelOverride::Unlit:
            return render::RenderShadingModelOverride::Unlit;
        case world::ShadingModelOverride::Toon:
            return render::RenderShadingModelOverride::Toon;
        case world::ShadingModelOverride::FromMaterial:
            return render::RenderShadingModelOverride::FromMaterial;
    }
    return render::RenderShadingModelOverride::FromMaterial;
}

// What the render extraction stages below read and fill. Extraction only reads the world; its debug-draw buffer and
// asset loads are the parts it changes.
// What decides where an entity is drawn this frame (ResolveDrawTransform).
struct DrawPoses {
    RenderExtractWorld ActiveWorld;
    // FrameTime::InterpolationAlpha for the per-frame extraction, 1 (the latest tick as is) otherwise.
    f64 InterpolationAlpha = 1.0;
    // RuntimeStats::SimTicksExecuted: the tick the world state is from.
    u64 LatestTick = 0;
    // The active camera and where it is drawn, when that is not its blend between ticks (a rig's look turned ahead of
    // the ticks). Its ChildOf descendants hang on it as drawn (ResolveDrawTransform).
    std::optional<std::pair<world::EntityId, world::GlobalTransformComponent>> DrawnCamera{};
};

struct RenderExtractContext {
    RenderExtractWorld ActiveWorld;
    asset::AssetManager& Assets;
    const RenderTuningParams& RenderParams;
    bool WaitForAssets = false;
    render::RenderScene& Scene;
    DrawPoses Poses;
    // RenderExtractor::ReportedUnskinnedModels.
    std::unordered_set<std::string>& ReportedUnskinnedModels;
};

// The MaterialOverride of Entity, or the defaults (the mesh's own material, untinted) without one.
const world::MaterialOverrideComponent& FindMaterialOverride(
    const RenderExtractWorld& ActiveWorld,
    world::EntityId Entity
) {
    static const world::MaterialOverrideComponent Defaults{};
    const auto* Found = ActiveWorld.TryGet<world::MaterialOverrideComponent>(Entity);
    return Found != nullptr ? *Found : Defaults;
}

// A Mesh whose asset is a skinned model needs a SkinnedMesh to be posed; drawn rigid it would stand in its bind pose,
// so it is not drawn and the error names the fix (once per model).
void ReportUnskinnedModel(RenderExtractContext& Context, world::EntityId Entity, const std::string& MeshAssetPath) {
    if (!Context.ReportedUnskinnedModels.insert(MeshAssetPath).second) {
        return;
    }
    const auto* Name = Context.ActiveWorld.TryGet<world::NameComponent>(Entity);
    PLANA_LOG_ERROR(
        Render,
        "Entity '{}' draws the skinned model '{}' with a Mesh alone: add a SkinnedMesh (its skeleton_asset_path) "
        "to pose it; it is not drawn until then",
        (Name != nullptr) ? Name->Name : std::string{},
        MeshAssetPath
    );
}

[[nodiscard]] std::string LookupExpectedSkeletonForMesh(
    const asset::AssetManager& Assets,
    std::string_view MeshLogicalPath
) {
    if (MeshLogicalPath.empty()) {
        return {};
    }
    if (const asset::CookedModelEntry* DirectModel = Assets.FindModelPrefab(MeshLogicalPath)) {
        if (!DirectModel->SkeletonLogicalPath.empty()) {
            return DirectModel->SkeletonLogicalPath;
        }
    }
    const usize Slash = MeshLogicalPath.rfind('/');
    if (Slash != std::string_view::npos && Slash > 0u) {
        const std::string_view Prefix = MeshLogicalPath.substr(0u, Slash);
        if (const asset::CookedModelEntry* ParentModel = Assets.FindModelPrefab(Prefix)) {
            for (const asset::CookedModelNodeDescription& Node : ParentModel->Nodes) {
                if (Node.MeshLogicalPath == MeshLogicalPath && !Node.SkeletonLogicalPath.empty()) {
                    return Node.SkeletonLogicalPath;
                }
            }
            if (!ParentModel->SkeletonLogicalPath.empty()) {
                return ParentModel->SkeletonLogicalPath;
            }
        }
    }
    return {};
}

// Whether a skinned part mesh is content-hash compatible with an owner entity's skeleton.
bool IsPartMeshCompatibleWithSkeleton(
    const asset::AssetManager& Assets,
    std::string_view PartMeshLogicalPath,
    std::string_view OwnerSkeletonLogicalPath
) {
    if (PartMeshLogicalPath.empty() || OwnerSkeletonLogicalPath.empty()) {
        return true;
    }
    const std::string PartSkeletonKey = LookupExpectedSkeletonForMesh(Assets, PartMeshLogicalPath);
    if (PartSkeletonKey.empty()) {
        return true;
    }
    const std::string PartSkeletonCooked = Assets.ResolveCookedPath(PartSkeletonKey);
    const std::string OwnerSkeletonCooked = Assets.ResolveCookedPath(OwnerSkeletonLogicalPath);
    if (PartSkeletonCooked.empty() || OwnerSkeletonCooked.empty()) {
        return true;
    }
    return PartSkeletonCooked == OwnerSkeletonCooked;
}

// FrameTime::InterpolationAlpha of the frame being rendered (1 before the first frame sets it).
f64 FrameInterpolationAlpha(const RenderExtractWorld& ActiveWorld) {
    const auto* Time = ActiveWorld.TryGetResource<world::FrameTime>();
    return Time != nullptr ? Time->InterpolationAlpha : 1.0;
}

// Entity's GlobalTransform blended from where it was when the latest tick started (GlobalTransformRuntimeComponent) by
// InterpolationAlpha, so a screen faster than the tick rate moves evenly. The tick pose as is when the frame shows the
// latest tick, when the entity has no record from right before that tick (spawned by it, restored world), or when it
// jumped (TeleportSerial) or its camera cut (CutSerial) during the tick.
world::GlobalTransformComponent BlendBetweenTicks(
    const DrawPoses& Poses,
    world::EntityId Entity,
    const world::GlobalTransformComponent& Current
) {
    if (!(Poses.InterpolationAlpha < 1.0) || Poses.LatestTick == 0u) {
        return Current;
    }
    const auto* Previous = Poses.ActiveWorld.TryGet<world::GlobalTransformRuntimeComponent>(Entity);
    if (Previous == nullptr || Previous->Tick != Poses.LatestTick - 1u ||
        Previous->TeleportSerial != Current.TeleportSerial) {
        return Current;
    }
    if (const auto* Camera = Poses.ActiveWorld.TryGet<world::CameraComponent>(Entity);
        Camera != nullptr && Camera->CutSerial != Previous->CameraCutSerial) {
        return Current;
    }
    const f64 Alpha = std::max(Poses.InterpolationAlpha, 0.0);
    world::GlobalTransformComponent Drawn = Current;
    Drawn.Position = Previous->Position.Translated(Current.Position.OffsetFrom(Previous->Position) * Alpha);
    Drawn.Rotation = core::SlerpShortest(Previous->Rotation, Current.Rotation, static_cast<f32>(Alpha));
    Drawn.Scale = glm::mix(Previous->Scale, Current.Scale, static_cast<f32>(Alpha));
    return Drawn;
}

// The pose Entity is drawn at: its blend between ticks (BlendBetweenTicks), hung on its ChildOf parent as the parent is
// drawn. A child keeps the pose it has relative to its parent, so whatever draws a parent away from its own blend (the
// active camera's look, turned ahead of the ticks) carries every descendant with it.
world::GlobalTransformComponent ResolveDrawTransform(
    const DrawPoses& Poses,
    world::EntityId Entity,
    const world::GlobalTransformComponent& Current,
    u32 Depth = 0u
) {
    if (!Poses.DrawnCamera.has_value()) {
        return BlendBetweenTicks(Poses, Entity, Current);
    }
    if (Entity == Poses.DrawnCamera->first) {
        return Poses.DrawnCamera->second;
    }
    const world::GlobalTransformComponent Blended = BlendBetweenTicks(Poses, Entity, Current);
    const auto* ChildOf = Poses.ActiveWorld.TryGet<world::ChildOfComponent>(Entity);
    if (ChildOf == nullptr || Depth >= world::World::MaxTransformParentDepth) {
        return Blended;
    }
    const world::EntityId Parent = Poses.ActiveWorld.Resolve(ChildOf->Parent);
    const auto* ParentTick = Poses.ActiveWorld.TryGet<world::GlobalTransformComponent>(Parent);
    if (ParentTick == nullptr || Parent == Entity) {
        return Blended;
    }
    const world::GlobalTransformComponent ParentDrawn = ResolveDrawTransform(Poses, Parent, *ParentTick, Depth + 1u);
    const world::GlobalTransformComponent ParentBlended = BlendBetweenTicks(Poses, Parent, *ParentTick);
    if (ParentDrawn.Position == ParentBlended.Position && ParentDrawn.Rotation == ParentBlended.Rotation) {
        return Blended;
    }
    const core::Quat ToParent = glm::inverse(ParentBlended.Rotation);
    const core::Vec3 Offset = ToParent * core::Vec3{Blended.Position.OffsetFrom(ParentBlended.Position)};
    world::GlobalTransformComponent Drawn = Blended;
    Drawn.Position = ParentDrawn.Position.Translated(ParentDrawn.Rotation * Offset);
    Drawn.Rotation = glm::normalize(ParentDrawn.Rotation * ToParent * Blended.Rotation);
    return Drawn;
}

// A first-person camera drawn between ticks looks where the look input no tick has taken yet already turned it
// (PendingLook, mouse and stick), so turning the view waits for no tick; the tick that takes the input turns the rig
// the same way. Its position still blends (ResolveDrawTransform). nullopt (draw the blended rotation) for any other
// camera or when the frame shows the latest tick.
std::optional<core::Quat> ResolveFirstPersonDrawLook(
    const DrawPoses& Poses,
    const gameplay::CameraRigEngine& CameraRig,
    const core::Vec2& PendingLook,
    world::EntityId CameraEntity,
    const world::GlobalTransformComponent& TickTransform
) {
    if (!(Poses.InterpolationAlpha < 1.0) || Poses.LatestTick == 0u) {
        return std::nullopt;
    }
    const auto* Local = Poses.ActiveWorld.TryGet<world::TransformComponent>(CameraEntity);
    const std::optional<core::Quat> Turned =
        CameraRig.ResolveFirstPersonLook(Poses.ActiveWorld, CameraEntity, PendingLook);
    if (Local == nullptr || !Turned.has_value()) {
        return std::nullopt;
    }
    // The rig turns the local rotation; a parent's rotation (ChildOf) stays as the tick has it.
    return glm::normalize(TickTransform.Rotation * glm::inverse(Local->Rotation) * *Turned);
}

// A spring-arm camera drawn between ticks orbits by the look input no tick has taken yet, around its focus as drawn
// this frame, with the arm swept against walls again (gameplay::CameraRigEngine::ResolveThirdPersonView). nullopt in
// the same cases as ResolveFirstPersonDrawLook. When simulation and rendering run on separate threads (ROADMAP "CPU
// ?꾨젅??蹂묐젹??), this sweep must not query the physics world the simulation thread is changing.
std::optional<gameplay::CameraRigView> ResolveThirdPersonDrawView(
    const DrawPoses& Poses,
    const gameplay::CameraRigEngine& CameraRig,
    const physics::PhysicsWorld& Physics,
    const core::Vec2& PendingLook,
    world::EntityId CameraEntity
) {
    if (!(Poses.InterpolationAlpha < 1.0) || Poses.LatestTick == 0u) {
        return std::nullopt;
    }
    const world::EntityId Pivot = CameraRig.FindThirdPersonPivot(Poses.ActiveWorld, CameraEntity);
    const auto* PivotTick = Poses.ActiveWorld.TryGet<world::GlobalTransformComponent>(Pivot);
    if (PivotTick == nullptr) {
        return std::nullopt;
    }
    const core::DVec3 PivotDrawOffset =
        ResolveDrawTransform(Poses, Pivot, *PivotTick).Position.OffsetFrom(PivotTick->Position);
    return CameraRig.ResolveThirdPersonView(Poses.ActiveWorld, Physics, CameraEntity, PendingLook, PivotDrawOffset);
}

// Sun (first enabled directional light, shining along its entity's forward, with the color and rotation a timeline
// keyed on it this tick, DirectionalLightRuntimeComponent; dark when every directional light is disabled), local point
// / spot lights pre-exposed with Exposure, and enabled reflection probes. Local lights keep deterministic entity order;
// disabled or zero-range lights are skipped.
void ExtractLights(RenderExtractContext& Context, f32 Exposure) {
    render::RenderScene& Scene = Context.Scene;
    const RenderTuningParams& RenderParams = Context.RenderParams;

    bool FoundSun = false;
    bool FoundDisabledSun = false;
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::DirectionalLightComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& LightTransform,
            const world::DirectionalLightComponent& Light) {
            if (!Light.Enabled) {
                FoundDisabledSun = true;
                return;
            }
            const auto* const Keyed = Context.ActiveWorld.TryGet<world::DirectionalLightRuntimeComponent>(Entity);
            const core::Quat Rotation =
                (Keyed != nullptr && Keyed->RotationKeyed) ? Keyed->Rotation : LightTransform.Rotation;
            const core::Vec3 SunColor = (Keyed != nullptr && Keyed->ColorKeyed) ? Keyed->Color : Light.Color;
            if (!FoundSun) {
                // The scene's SunDirection points toward the sun: against the light's travel.
                Scene.SunDirection = glm::normalize(core::SafeNormalizeQuat(Rotation) * -core::Axis::Forward);
                Scene.Environment.SunColor = SunColor;
                Scene.Environment.SunIntensity = std::max(Light.IlluminanceLux, 0.0f) * Exposure;
                Scene.Environment.ShadowMaxDistanceM = Light.ShadowMaxDistanceM;
                Scene.Environment.ShadowNormalBias = Light.ShadowNormalBias;
                Scene.Environment.ShadowCascadeCount = Light.ShadowCascadeCount;
                Scene.Environment.ContactShadowLengthM = std::max(Light.ContactShadowLengthM, 0.0f);
                FoundSun = true;
            }
        }
    );
    if (!FoundSun && FoundDisabledSun) {
        Scene.Environment.SunIntensity = 0.0f;
        Scene.Environment.ContactShadowLengthM = 0.0f;
    }

    Scene.Environment.ShadowMapResolution =
        static_cast<u32>(std::clamp(RenderParams.SunShadowMapResolution, 512, 8192));
    Scene.LocalLightSettings.MaxShadowedLights = static_cast<u32>(std::clamp(RenderParams.LocalShadowMaxLights, 0, 8));
    Scene.LocalLightSettings.ShadowAtlasResolution =
        static_cast<u32>(std::clamp(RenderParams.LocalShadowAtlasResolution, 512, 8192));
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::PointLightComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::PointLightComponent& Light) {
            if (!Light.Enabled || !(Light.RangeM > 0.0f) || !(Light.IntensityLm > 0.0f)) {
                return;
            }
            const world::GlobalTransformComponent Transform =
                ResolveDrawTransform(Context.Poses, Entity, TickTransform);
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Point,
                    .WorldPosition = Transform.Position,
                    .Direction = Transform.GetForward(),
                    .Color = Light.Color,
                    .Intensity = world::light_units::CandelaFromLumens(Light.IntensityLm) * Exposure,
                    .RangeM = Light.RangeM,
                    .InnerConeRadians = 0.0f,
                    .OuterConeRadians = 0.0f,
                    .CastShadows = Light.CastShadows,
                    .VolumetricScale = Light.VolumetricScale,
                    .ToonKeyLight = false,
                    .EntityId = Entity.Pack64(),
                }
            );
        }
    );
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::SpotLightComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::SpotLightComponent& Light) {
            if (!Light.Enabled || !(Light.RangeM > 0.0f) || !(Light.IntensityLm > 0.0f)) {
                return;
            }
            const world::GlobalTransformComponent Transform =
                ResolveDrawTransform(Context.Poses, Entity, TickTransform);
            const f32 Outer =
                core::ToRadians(std::clamp(Light.OuterConeDeg, core::Degrees{0.5f}, core::Degrees{89.0f})).Value;
            const f32 Inner = std::min(core::ToRadians(std::max(Light.InnerConeDeg, core::Degrees{0.0f})).Value, Outer);
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Spot,
                    .WorldPosition = Transform.Position,
                    .Direction = Transform.GetForward(),
                    .Right = Transform.GetRight(),
                    .Color = Light.Color,
                    .Intensity = world::light_units::CandelaFromLumens(Light.IntensityLm) * Exposure,
                    .RangeM = Light.RangeM,
                    .InnerConeRadians = Inner,
                    .OuterConeRadians = Outer,
                    .CastShadows = Light.CastShadows,
                    .VolumetricScale = Light.VolumetricScale,
                    .ToonKeyLight = Light.ToonKeyLight,
                    .CookieTexturePath = Light.CookieTexturePath,
                    .IesProfilePath = Light.IesProfilePath,
                    .EntityId = Entity.Pack64(),
                }
            );
        }
    );
    Scene.DecalSettings.MaxDecals = static_cast<u32>(std::clamp(Context.RenderParams.MaxDecals, 0, 4096));
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::DecalComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::DecalComponent& Decal) {
            const core::Vec3 HalfExtents = glm::abs(Decal.SizeM * TickTransform.Scale) * 0.5f;
            if (!Decal.Enabled || !(std::min({HalfExtents.x, HalfExtents.y, HalfExtents.z}) > 0.0f)) {
                return;
            }
            const world::GlobalTransformComponent Transform =
                ResolveDrawTransform(Context.Poses, Entity, TickTransform);
            const core::Degrees FadeEnd = std::clamp(Decal.FadeEndAngleDeg, core::Degrees{0.0f}, core::Degrees{90.0f});
            const core::Degrees FadeStart = std::min(std::max(Decal.FadeStartAngleDeg, core::Degrees{0.0f}), FadeEnd);
            Scene.Decals.push_back(
                render::RenderDecal{
                    .WorldPosition = Transform.Position,
                    .Right = Transform.GetRight(),
                    .Up = Transform.GetUp(),
                    .Forward = Transform.GetForward(),
                    .HalfExtentsM = HalfExtents,
                    .BaseColorTexturePath = Decal.BaseColorTexturePath,
                    .Color = glm::max(Decal.Color, core::Vec3{0.0f}),
                    .Opacity = std::clamp(Decal.Opacity, 0.0f, 1.0f),
                    .Roughness = std::clamp(Decal.Roughness, 0.0f, 1.0f),
                    .RoughnessBlend = std::clamp(Decal.RoughnessBlend, 0.0f, 1.0f),
                    .CosFadeStart = std::cos(core::ToRadians(FadeStart).Value),
                    .CosFadeEnd = std::cos(core::ToRadians(FadeEnd).Value),
                    .SortOrder = Decal.SortOrder,
                    .EntityId = Entity.Pack64(),
                }
            );
        }
    );
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::ReflectionProbeComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const world::ReflectionProbeComponent& Probe) {
            const core::Vec3 HalfExtents = glm::max(Probe.HalfExtentsM, core::Vec3{0.0f});
            if (!Probe.Enabled || !(std::min({HalfExtents.x, HalfExtents.y, HalfExtents.z}) > 0.0f)) {
                return;
            }
            Scene.ReflectionProbes.push_back(
                render::RenderReflectionProbe{
                    .EntityId = Entity.Pack64(),
                    .WorldPosition = Transform.Position,
                    .HalfExtentsM = HalfExtents,
                    .BlendDistanceM = std::max(Probe.BlendDistanceM, 0.0f),
                    .IntensityScale = std::max(Probe.IntensityScale, 0.0f),
                    .RecaptureSerial = Probe.RecaptureSerial,
                }
            );
        }
    );
}

// Every emitter of an effect instance (detached ones too, so their particles finish), with the particles it starts
// this frame. Emitted light is pre-exposed like the lights.
void ExtractInstanceParticles(
    render::RenderScene& Scene,
    const particles::ParticleEffectInstance& Instance,
    f32 Exposure
) {
    for (usize Index = 0; Index < Instance.States.size(); ++Index) {
        const particles::ParticleEmitterDescription& Emitter = Instance.Emitters[Index];
        const particles::ParticleEmitterState& State = Instance.States[Index];
        render::RenderParticleEmitter Out{
            .Key = State.RenderKey,
            .MaxParticles = Emitter.MaxParticles,
            .SpawnCount = State.FrameSpawnCount,
            .SpawnSeed = particles::MakeParticleSpawnSeed(State),
            .Origin = Instance.Origin,
            .Axis = Instance.Axis,
            .ConeHalfAngleRadians = core::ToRadians(Emitter.ConeAngleDeg).Value,
            .SpawnSphereRadiusM = std::max(Emitter.SpawnSphereRadiusM, 0.0f),
            .SpeedMps = core::Vec2{Emitter.SpeedMps.Min, Emitter.SpeedMps.Max},
            .LifetimeSec = core::Vec2{Emitter.LifetimeSec.Min, Emitter.LifetimeSec.Max},
            .SizeM = core::Vec2{Emitter.SizeM.Min, Emitter.SizeM.Max},
            .ColorMin = Emitter.Color.Min,
            .ColorMax = Emitter.Color.Max,
            .AccelerationMps2 = Emitter.AccelerationMps2,
            .DragPerSec = std::max(Emitter.DragPerSec, 0.0f),
            .DepthCollision = Emitter.DepthCollision.Enabled,
            .CollisionBounce = Emitter.DepthCollision.Bounce,
            .CollisionFriction = Emitter.DepthCollision.Friction,
            .CollisionLifetimeLoss = Emitter.DepthCollision.LifetimeLoss,
            .CollisionSurfaceThicknessM = Emitter.DepthCollision.SurfaceThicknessM,
            .RotationRadians =
                core::Vec2{
                    core::ToRadians(core::Degrees{Emitter.RotationDeg.Min}).Value,
                    core::ToRadians(core::Degrees{Emitter.RotationDeg.Max}).Value,
                },
            .RotationSpeedRadiansPerSec =
                core::Vec2{
                    core::ToRadians(core::Degrees{Emitter.RotationSpeedDegPerSec.Min}).Value,
                    core::ToRadians(core::Degrees{Emitter.RotationSpeedDegPerSec.Max}).Value,
                },
            .EmissiveScale = std::max(Emitter.EmissiveNits, 0.0f) * Exposure,
            .Lit = Emitter.Lighting == particles::ParticleLighting::Lit,
            .Additive = Emitter.BlendMode == particles::ParticleBlendMode::Additive,
            .TexturePath = Emitter.TexturePath,
            .FlipbookColumns = Emitter.FlipbookColumns,
            .FlipbookRows = Emitter.FlipbookRows,
            .FlipbookFramesPerSec = Emitter.FlipbookFramesPerSec,
            .FlipbookRandomStartFrame = Emitter.FlipbookRandomStartFrame,
            .VelocityStretchSec = std::max(Emitter.VelocityStretchSec, 0.0f),
            .Ribbon = Emitter.Renderer == particles::ParticleRendererType::Ribbon,
            .SortPriority = Emitter.SortPriority,
            .MeshPath = Emitter.Renderer == particles::ParticleRendererType::Mesh ? Emitter.MeshPath : std::string{},
            .MaterialPath = Emitter.MaterialPath,
        };
        const usize SizeKeys = std::min(Emitter.SizeOverLife.Keys.size(), render::RenderParticleCurveMaxKeys);
        for (usize Key = 0; Key < SizeKeys; ++Key) {
            const particles::ParticleCurveKey& Value = Emitter.SizeOverLife.Keys[Key];
            Out.SizeKeys[Key] = core::Vec2{Value.LifeFraction, Value.Value};
        }
        Out.SizeKeyCount = static_cast<u32>(SizeKeys);
        const usize ColorKeys = std::min(Emitter.ColorOverLife.Keys.size(), render::RenderParticleCurveMaxKeys);
        for (usize Key = 0; Key < ColorKeys; ++Key) {
            Out.ColorKeyLifeFractions[Key] = Emitter.ColorOverLife.Keys[Key].LifeFraction;
            Out.ColorKeys[Key] = Emitter.ColorOverLife.Keys[Key].Color;
        }
        Out.ColorKeyCount = static_cast<u32>(ColorKeys);
        Scene.ParticleEmitters.push_back(Out);
    }
}

void ExtractParticles(render::RenderScene& Scene, const particles::ParticleSimulation& Particles, f32 Exposure) {
    Scene.ParticleDeltaSec = Particles.GetFrameDeltaSec();
    Scene.ParticleFrameSerial = Particles.GetFrameSerial();
    for (const auto& [Id, Instance] : Particles.GetEntityInstances()) {
        ExtractInstanceParticles(Scene, Instance, Exposure);
    }
    for (const particles::ParticleEffectInstance& Instance : Particles.GetPlayedInstances()) {
        ExtractInstanceParticles(Scene, Instance, Exposure);
    }
}

// Meshes without a SkinnedMesh: built-in primitives are emitted ahead of cooked meshes (the order the scene objects had
// before primitives became mesh keys) and, unlike cooked meshes, never force the PBR pipeline on.
void ExtractRigidMeshes(RenderExtractContext& Context, render::MotionHistoryCache& Motion) {
    render::RenderScene& Scene = Context.Scene;
    const RenderTuningParams& RenderParams = Context.RenderParams;
    const bool WaitForAssets = Context.WaitForAssets;
    const auto PopulatePreviousTransform = [&](render::RenderObject& Object, u32 SubNodeIndex) {
        Motion.TrackObject(Object, SubNodeIndex);
    };

    std::vector<render::RenderObject> CookedMeshObjects;
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::MeshComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::MeshComponent& Mesh) {
            if (Mesh.MeshAssetPath.empty() || Context.ActiveWorld.Has<anim::SkinnedMeshComponent>(Entity) ||
                !world::IsShown(Context.ActiveWorld, Entity)) {
                return;
            }
            const world::MaterialOverrideComponent& Material = FindMaterialOverride(Context.ActiveWorld, Entity);
            const world::GlobalTransformComponent Transform =
                ResolveDrawTransform(Context.Poses, Entity, TickTransform);

            render::RenderObject Object{};
            Object.EntityId = Entity.Pack64();
            Object.WorldPosition = Transform.Position;
            Object.Rotation = Transform.Rotation;
            Object.Scale = Transform.Scale;
            Object.TintColor = Material.TintColor;
            Object.UvScale = Material.UvScale;
            Object.CastShadows = Mesh.CastShadows;
            Object.ShadingOverride = ToRenderShadingOverride(Material.ShadingModel);

            if (const std::optional<render::RenderMeshKind> Primitive = render::FindBuiltinMesh(Mesh.MeshAssetPath)) {
                Object.MeshKind = *Primitive;
                const bool Checker = (Material.MaterialAssetPath == render::BuiltinCheckerMaterialPath);
                Object.UseBindlessChecker = Checker;
                if (!Checker) {
                    Object.MaterialOverridePath = Material.MaterialAssetPath;
                    Object.WaitForAssetLoad = WaitForAssets;
                }
                PopulatePreviousTransform(Object, 0u);
                Scene.Objects.push_back(std::move(Object));
                return;
            }

            Object.MaterialOverridePath = Material.MaterialAssetPath;
            Object.WaitForAssetLoad = WaitForAssets;
            Object.LodBias = Context.RenderParams.MeshLodDistanceScale;
            Object.ForcedLodLevel = RenderParams.ForceMeshLod;

            const asset::CookedModelEntry* Prefab = Context.Assets.FindModelPrefab(Mesh.MeshAssetPath);
            if (Prefab != nullptr && !Prefab->SkeletonLogicalPath.empty()) {
                ReportUnskinnedModel(Context, Entity, Mesh.MeshAssetPath);
                return;
            }
            if (Prefab != nullptr && !Prefab->Nodes.empty()) {
                u32 SubNodeIndex = 1u;
                for (const asset::CookedModelNodeDescription& Node : Prefab->Nodes) {
                    if (Node.MeshLogicalPath.empty()) {
                        ++SubNodeIndex;
                        continue;
                    }
                    render::RenderObject NodeObject = Object;
                    NodeObject.CookedMeshPath = Node.MeshLogicalPath;
                    NodeObject.HasLocalMatrix = true;
                    NodeObject.LocalMatrix = Node.LocalToModel;
                    PopulatePreviousTransform(NodeObject, SubNodeIndex++);
                    CookedMeshObjects.push_back(std::move(NodeObject));
                }
                return;
            }

            Object.CookedMeshPath = Mesh.MeshAssetPath;
            PopulatePreviousTransform(Object, 0u);
            CookedMeshObjects.push_back(std::move(Object));
        }
    );
    Scene.Objects.insert(
        Scene.Objects.end(),
        std::make_move_iterator(CookedMeshObjects.begin()),
        std::make_move_iterator(CookedMeshObjects.end())
    );
}

struct SharedBonePaletteSlice {
    bool HasPalette = false;
    u32 Offset = 0;
    u32 PreviousOffset = 0;
    u32 Count = 0;
};

// A to B by Alpha for one skinning matrix: rotation slerped, translation and per-axis scale lerped. A mirrored or
// degenerate matrix (no clean rotation to slerp) is lerped per element.
core::Mat4 BlendSkinningMatrix(const core::Mat4& A, const core::Mat4& B, f32 Alpha) {
    const core::Vec3 ScaleA{
        glm::length(core::Vec3(A[0])),
        glm::length(core::Vec3(A[1])),
        glm::length(core::Vec3(A[2]))
    };
    const core::Vec3 ScaleB{
        glm::length(core::Vec3(B[0])),
        glm::length(core::Vec3(B[1])),
        glm::length(core::Vec3(B[2]))
    };
    constexpr f32 MinScale = 1.0e-6f;
    const bool Degenerate = glm::any(glm::lessThan(glm::min(ScaleA, ScaleB), core::Vec3{MinScale}));
    if (Degenerate || glm::determinant(core::Mat3(A)) < 0.0f || glm::determinant(core::Mat3(B)) < 0.0f) {
        return A + (B - A) * Alpha;
    }
    const core::Quat RotationA = glm::quat_cast(
        core::Mat3{core::Vec3(A[0]) / ScaleA.x, core::Vec3(A[1]) / ScaleA.y, core::Vec3(A[2]) / ScaleA.z}
    );
    const core::Quat RotationB = glm::quat_cast(
        core::Mat3{core::Vec3(B[0]) / ScaleB.x, core::Vec3(B[1]) / ScaleB.y, core::Vec3(B[2]) / ScaleB.z}
    );
    const core::Vec3 Scale = glm::mix(ScaleA, ScaleB, Alpha);
    core::Mat4 Blended = glm::mat4_cast(core::SlerpShortest(RotationA, RotationB, Alpha));
    Blended[0] *= Scale.x;
    Blended[1] *= Scale.y;
    Blended[2] *= Scale.z;
    Blended[3] = glm::mix(A[3], B[3], Alpha);
    return Blended;
}

// The skinning palette PoseOwner is drawn with: blended from the palette recorded when the latest tick started
// (GlobalTransformRuntimeComponent) by InterpolationAlpha, into Scratch; the latest palette as is in the cases
// ResolveDrawTransform lists (teleports aside: a jump moves the body, not the pose) or when the joint count changed.
std::span<const core::Mat4> ResolveDrawPalette(
    const RenderExtractContext& Context,
    world::EntityId PoseOwner,
    std::span<const core::Mat4> Current,
    std::vector<core::Mat4>& Scratch
) {
    if (!(Context.Poses.InterpolationAlpha < 1.0) || Context.Poses.LatestTick == 0u || Current.empty()) {
        return Current;
    }
    const auto* Previous = Context.ActiveWorld.TryGet<world::GlobalTransformRuntimeComponent>(PoseOwner);
    if (Previous == nullptr || Previous->Tick != Context.Poses.LatestTick - 1u ||
        Previous->SkinningMatrices.size() != Current.size()) {
        return Current;
    }
    const auto Alpha = static_cast<f32>(std::max(Context.Poses.InterpolationAlpha, 0.0));
    Scratch.resize(Current.size());
    for (usize Joint = 0; Joint < Current.size(); ++Joint) {
        Scratch[Joint] = BlendSkinningMatrix(Previous->SkinningMatrices[Joint], Current[Joint], Alpha);
    }
    return Scratch;
}

// Appends OwnerEntity's skinning palette to the scene once; LeaderPose parts reuse the owner's slice.
SharedBonePaletteSlice AcquireSharedPalette(
    RenderExtractContext& Context,
    render::MotionHistoryCache& Motion,
    std::unordered_map<u64, SharedBonePaletteSlice>& SharedPalettesByOwner,
    world::EntityId OwnerEntity
) {
    render::RenderScene& Scene = Context.Scene;

    const u64 OwnerKey = OwnerEntity.Pack64();
    if (const auto Found = SharedPalettesByOwner.find(OwnerKey); Found != SharedPalettesByOwner.end()) {
        return Found->second;
    }
    SharedBonePaletteSlice Slice{};
    std::vector<core::Mat4> BlendedPalette;
    const std::span<const core::Mat4> Palette = ResolveDrawPalette(
        Context,
        OwnerEntity,
        anim::FindSkinningPalette(Context.ActiveWorld, OwnerEntity),
        BlendedPalette
    );
    if (!Palette.empty()) {
        Slice.HasPalette = true;
        Slice.Offset = static_cast<u32>(Scene.BoneMatrices.size());
        Slice.Count = static_cast<u32>(Palette.size());
        Scene.BoneMatrices.insert(Scene.BoneMatrices.end(), Palette.begin(), Palette.end());

        Slice.PreviousOffset = static_cast<u32>(Scene.PreviousBoneMatrices.size());
        Motion.TrackBonePalette(OwnerKey, Palette, Scene.PreviousBoneMatrices);
    }
    SharedPalettesByOwner.emplace(OwnerKey, Slice);
    return Slice;
}

// LeaderPose: a part mesh shares its leader's pose (palette and transform) when the skeletons match. Returns false
// when the part must not be drawn (incompatible leader and no skeleton of its own).
bool ResolveSkinnedPoseOwner(
    RenderExtractContext& Context,
    world::EntityId Entity,
    const world::MeshComponent& Mesh,
    const anim::SkinnedMeshComponent& SkeletonMesh,
    world::EntityId& PoseOwner,
    const world::GlobalTransformComponent*& EffectiveTransform
) {
    const auto* Follower = Context.ActiveWorld.TryGet<anim::LeaderPoseComponent>(Entity);
    if (Follower != nullptr && Follower->Leader.IsSet()) {
        const world::EntityId LeaderEntity = Context.ActiveWorld.Resolve(Follower->Leader);
        if (Context.ActiveWorld.IsAlive(LeaderEntity) && LeaderEntity != Entity) {
            const auto* LeaderSkeletonMesh = Context.ActiveWorld.TryGet<anim::SkinnedMeshComponent>(LeaderEntity);
            const std::string_view LeaderSkeletonPath = (LeaderSkeletonMesh != nullptr)
                ? std::string_view(LeaderSkeletonMesh->SkeletonAssetPath)
                : std::string_view{};
            bool CompatibleLeader = true;
            if (!SkeletonMesh.SkeletonAssetPath.empty() && !LeaderSkeletonPath.empty()) {
                CompatibleLeader = Context.Assets.ResolveCookedPath(SkeletonMesh.SkeletonAssetPath) ==
                    Context.Assets.ResolveCookedPath(LeaderSkeletonPath);
            } else if (!Mesh.MeshAssetPath.empty() && !LeaderSkeletonPath.empty()) {
                CompatibleLeader =
                    IsPartMeshCompatibleWithSkeleton(Context.Assets, Mesh.MeshAssetPath, LeaderSkeletonPath);
            }
            if (CompatibleLeader) {
                PoseOwner = LeaderEntity;
                if (const auto* LeaderTransform =
                        Context.ActiveWorld.TryGet<world::GlobalTransformComponent>(LeaderEntity)) {
                    EffectiveTransform = LeaderTransform;
                }
            } else {
                const auto* EntityName = Context.ActiveWorld.TryGet<world::NameComponent>(Entity);
                PLANA_LOG_WARN(
                    Render,
                    "Rejected LeaderPose palette sharing for entity '{}' due to incompatible skeleton",
                    (EntityName != nullptr) ? EntityName->Name : std::string{}
                );
                if (SkeletonMesh.SkeletonAssetPath.empty()) {
                    return false;
                }
            }
        }
    }
    return true;
}

// Head frame for ToonFace SDF shadows / spherical normals / eye see-through: humanoid head bone model matrix
// (core::Axis: face forward, right, up) lifted to the face center. Leaves the outputs unchanged without a head.
void ComputeFaceFrame(
    RenderExtractContext& Context,
    const ToonComponent& SceneToon,
    world::EntityId PoseOwner,
    const world::GlobalTransformComponent* EffectiveTransform,
    bool& HasFaceFrame,
    core::WorldPosition64& FaceCenterWorld,
    core::Vec3& FaceForward,
    core::Vec3& FaceRight,
    f32& FaceRadius
) {
    if (const asset::HumanoidAvatarData* Avatar = anim::FindEntityAvatar(Context.ActiveWorld, PoseOwner);
        Avatar != nullptr) {
        const auto ModelMatrices = anim::FindModelSpaceMatrices(Context.ActiveWorld, PoseOwner);
        const i32 HeadJoint = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].JointIndex;
        if (HeadJoint >= 0 && std::cmp_less(HeadJoint, ModelMatrices.size())) {
            const core::Mat4 EntityMatrix =
                glm::mat4_cast(EffectiveTransform->Rotation) * glm::scale(core::Mat4{1.0f}, EffectiveTransform->Scale);
            const core::Mat4 HeadMatrix = EntityMatrix * ModelMatrices[static_cast<usize>(HeadJoint)];
            // Head joint axes are rig specific, so rotate the character-space bind axes (core::Axis forward,
            // right, up) by the head's rotation delta from its bind pose instead of reading joint axes directly.
            const core::Mat3 BindRotation =
                glm::mat3_cast(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].BindModelRotation);
            core::Mat3 CurrentRotation{HeadMatrix};
            for (i32 Column = 0; Column < 3; ++Column) {
                const f32 ColumnLength = glm::length(CurrentRotation[Column]);
                CurrentRotation[Column] =
                    (ColumnLength > 1e-6f) ? (CurrentRotation[Column] / ColumnLength) : core::Mat3{1.0f}[Column];
            }
            const core::Mat3 BindToCurrent = CurrentRotation * glm::transpose(BindRotation);
            const core::Vec3 HeadUp = BindToCurrent * core::Axis::Up;
            const f32 UpLength = glm::length(HeadUp);
            const f32 ScaleY = std::max(std::abs(EffectiveTransform->Scale.y), 1e-4f);
            if (UpLength > 1e-6f) {
                const core::Vec3 CenterOffset =
                    core::Vec3{HeadMatrix[3]} + (HeadUp / UpLength) * (SceneToon.Shading.FaceCenterHeightM * ScaleY);
                FaceCenterWorld = EffectiveTransform->Position;
                FaceCenterWorld.X += static_cast<f64>(CenterOffset.x);
                FaceCenterWorld.Y += static_cast<f64>(CenterOffset.y);
                FaceCenterWorld.Z += static_cast<f64>(CenterOffset.z);
                FaceForward = BindToCurrent * core::Axis::Forward;
                FaceRight = BindToCurrent * core::Axis::Right;
                FaceRadius = SceneToon.Shading.FaceRadiusM * ScaleY;
                HasFaceFrame = true;
            }
        }
    }
}

// Morph channels of one skinned part: current weights (with last frame's weight for motion vectors) plus channels
// that were active last frame and dropped to zero now.
void AppendSkinnedPartMorphs(
    render::RenderScene& Scene,
    std::string_view MeshPath,
    std::span<const anim::ActiveMorphWeightEntry> CurrentMorphs,
    std::span<const render::MotionMorphWeight> PreviousMorphs,
    bool HasPreviousMorphHistory,
    render::RenderObject& Object
) {
    const auto MorphEntriesMatch = [](const anim::ActiveMorphWeightEntry& Lhs, const render::MotionMorphWeight& Rhs) {
        if (!Lhs.MorphTargetName.empty() || !Rhs.MorphTargetName.empty()) {
            return Lhs.MorphTargetName == Rhs.MorphTargetName;
        }
        return Lhs.MorphTargetIndex == Rhs.MorphTargetIndex;
    };
    const auto StartOffset = static_cast<u32>(Scene.MorphChannels.size());
    for (const anim::ActiveMorphWeightEntry& Cm : CurrentMorphs) {
        if (!Cm.MeshLogicalPath.empty() && Cm.MeshLogicalPath != MeshPath) {
            continue;
        }
        f32 PreviousValue = HasPreviousMorphHistory ? 0.0f : Cm.Weight;
        if (HasPreviousMorphHistory) {
            for (const render::MotionMorphWeight& Pm : PreviousMorphs) {
                if ((Pm.MeshLogicalPath.empty() || Pm.MeshLogicalPath == MeshPath) && MorphEntriesMatch(Cm, Pm)) {
                    PreviousValue = Pm.Weight;
                    break;
                }
            }
        }
        Scene.MorphChannels.push_back(
            render::RenderMorphWeight{
                .TargetName = Cm.MorphTargetName,
                .TargetIndex = Cm.MorphTargetIndex,
                .Weight = Cm.Weight,
                .PreviousWeight = PreviousValue,
            }
        );
    }
    if (HasPreviousMorphHistory) {
        for (const render::MotionMorphWeight& Pm : PreviousMorphs) {
            if (std::abs(Pm.Weight) <= 1e-4f || (!Pm.MeshLogicalPath.empty() && Pm.MeshLogicalPath != MeshPath)) {
                continue;
            }
            bool StillActive = false;
            for (const anim::ActiveMorphWeightEntry& Cm : CurrentMorphs) {
                if ((Cm.MeshLogicalPath.empty() || Cm.MeshLogicalPath == MeshPath) && MorphEntriesMatch(Cm, Pm)) {
                    StillActive = true;
                    break;
                }
            }
            if (!StillActive) {
                Scene.MorphChannels.push_back(
                    render::RenderMorphWeight{
                        .TargetName = Pm.MorphTargetName,
                        .TargetIndex = Pm.MorphTargetIndex,
                        .Weight = 0.0f,
                        .PreviousWeight = Pm.Weight,
                    }
                );
            }
        }
    }
    Object.MorphChannelOffset = StartOffset;
    Object.MorphChannelCount = static_cast<u32>(Scene.MorphChannels.size()) - StartOffset;
}

// Render objects of one skeletal mesh entity: one per distinct prefab part mesh (or the mesh itself), sharing the
// pose owner's bone palette, morph channels, ragdoll bounds and face frame.
void AppendSkinnedMeshObjects(
    RenderExtractContext& Context,
    render::MotionHistoryCache& Motion,
    const ToonComponent& SceneToon,
    std::unordered_map<u64, SharedBonePaletteSlice>& SharedPalettesByOwner,
    world::EntityId Entity,
    const world::GlobalTransformComponent& Transform,
    const world::MeshComponent& Mesh,
    const anim::SkinnedMeshComponent& SkeletonMesh
) {
    render::RenderScene& Scene = Context.Scene;
    const RenderTuningParams& RenderParams = Context.RenderParams;
    const bool WaitForAssets = Context.WaitForAssets;
    const auto PopulatePreviousTransform = [&](render::RenderObject& Object, u32 SubNodeIndex) {
        Motion.TrackObject(Object, SubNodeIndex);
    };

    if (!world::IsShown(Context.ActiveWorld, Entity)) {
        return;
    }
    PLANA_PROFILE_SCOPE("RenderExtract::BuildSkeletalRenderObjects");
    if (Mesh.MeshAssetPath.empty()) {
        return;
    }
    const world::MaterialOverrideComponent& Material = FindMaterialOverride(Context.ActiveWorld, Entity);

    world::EntityId PoseOwner = Entity;
    const world::GlobalTransformComponent* EffectiveTransform = &Transform;
    if (!ResolveSkinnedPoseOwner(Context, Entity, Mesh, SkeletonMesh, PoseOwner, EffectiveTransform)) {
        return;
    }
    // The skeleton pose itself stays the latest tick's; only where the mesh is placed is blended between ticks.
    const world::GlobalTransformComponent DrawnTransform =
        ResolveDrawTransform(Context.Poses, EffectiveTransform == &Transform ? Entity : PoseOwner, *EffectiveTransform);
    EffectiveTransform = &DrawnTransform;

    const SharedBonePaletteSlice SharedPalette =
        AcquireSharedPalette(Context, Motion, SharedPalettesByOwner, PoseOwner);
    const auto CurrentMorphs = anim::FindActiveMorphWeights(Context.ActiveWorld, PoseOwner);
    const u64 PoseKey = PoseOwner.Pack64();
    const std::vector<render::MotionMorphWeight>* PreviousMorphHistory = Motion.FindPreviousMorphWeights(PoseKey);
    const bool HasPreviousMorphHistory = (PreviousMorphHistory != nullptr);
    const std::span<const render::MotionMorphWeight> PreviousMorphs = HasPreviousMorphHistory
        ? std::span<const render::MotionMorphWeight>(*PreviousMorphHistory)
        : std::span<const render::MotionMorphWeight>{};
    if (!Motion.HasRecordedMorphWeights(PoseKey)) {
        std::vector<render::MotionMorphWeight> Recorded;
        Recorded.reserve(CurrentMorphs.size());
        for (const anim::ActiveMorphWeightEntry& Cm : CurrentMorphs) {
            Recorded.push_back(
                render::MotionMorphWeight{
                    .MeshLogicalPath = Cm.MeshLogicalPath,
                    .MorphTargetName = Cm.MorphTargetName,
                    .MorphTargetIndex = Cm.MorphTargetIndex,
                    .Weight = Cm.Weight,
                }
            );
        }
        Motion.RecordMorphWeights(PoseKey, std::move(Recorded));
    }

    f32 RagdollBoundsOverride = 0.0f;
    if (const auto* Ragdoll = Context.ActiveWorld.TryGet<physics::RagdollRuntimeComponent>(PoseOwner);
        Ragdoll != nullptr && (Ragdoll->IsPhysicsActive() || Ragdoll->IsRecovering())) {
        RagdollBoundsOverride =
            Ragdoll->IsPhysicsActive() ? Ragdoll->CurrentBoundsRadiusM : std::max(1.85f, Ragdoll->CurrentBoundsRadiusM);
    }

    bool HasFaceFrame = false;
    core::WorldPosition64 FaceCenterWorld{};
    core::Vec3 FaceForward = core::Axis::Forward;
    core::Vec3 FaceRight = core::Axis::Right;
    f32 FaceRadius = SceneToon.Shading.FaceRadiusM;
    ComputeFaceFrame(
        Context,
        SceneToon,
        PoseOwner,
        EffectiveTransform,
        HasFaceFrame,
        FaceCenterWorld,
        FaceForward,
        FaceRight,
        FaceRadius
    );

    u32 PartSubIndex = 0u;
    const auto EmitSkinnedPart = [&](std::string_view MeshPath) {
        if (MeshPath.empty()) {
            return;
        }
        render::RenderObject Object{};
        Object.EntityId = Entity.Pack64();
        Object.CookedMeshPath = std::string(MeshPath);
        Object.MaterialOverridePath = Material.MaterialAssetPath;
        Object.WorldPosition = EffectiveTransform->Position;
        Object.Rotation = EffectiveTransform->Rotation;
        Object.Scale = EffectiveTransform->Scale;
        Object.TintColor = Material.TintColor;
        Object.UvScale = Material.UvScale;
        Object.CastShadows = Mesh.CastShadows;
        Object.ShadingOverride = ToRenderShadingOverride(Material.ShadingModel);
        Object.WaitForAssetLoad = WaitForAssets;
        Object.BoundsRadiusOverride = RagdollBoundsOverride;
        Object.LodBias = Context.RenderParams.MeshLodDistanceScale;
        Object.ForcedLodLevel = RenderParams.ForceMeshLod;
        Object.HasFaceFrame = HasFaceFrame;
        Object.FaceCenterWorld = FaceCenterWorld;
        Object.FaceForward = FaceForward;
        Object.FaceRight = FaceRight;
        Object.FaceRadius = FaceRadius;

        if (SharedPalette.HasPalette) {
            Object.HasSkinning = true;
            Object.BonePaletteOffset = SharedPalette.Offset;
            Object.PreviousBonePaletteOffset = SharedPalette.PreviousOffset;
            Object.BoneCount = SharedPalette.Count;
        }

        if (!CurrentMorphs.empty() || !PreviousMorphs.empty()) {
            AppendSkinnedPartMorphs(Scene, MeshPath, CurrentMorphs, PreviousMorphs, HasPreviousMorphHistory, Object);
        }

        PopulatePreviousTransform(Object, PartSubIndex++);
        Scene.Objects.push_back(std::move(Object));
    };

    {
        const asset::CookedModelEntry* Prefab = Context.Assets.FindModelPrefab(Mesh.MeshAssetPath);
        if (Prefab != nullptr && !Prefab->Nodes.empty()) {
            std::vector<std::string_view> EmittedPaths;
            EmittedPaths.reserve(Prefab->Nodes.size());
            for (const asset::CookedModelNodeDescription& Node : Prefab->Nodes) {
                if (Node.MeshLogicalPath.empty()) {
                    continue;
                }
                if (std::ranges::find(EmittedPaths, std::string_view(Node.MeshLogicalPath)) != EmittedPaths.end()) {
                    continue;
                }
                EmittedPaths.push_back(Node.MeshLogicalPath);
                EmitSkinnedPart(Node.MeshLogicalPath);
            }
        } else {
            EmitSkinnedPart(Mesh.MeshAssetPath);
        }
    }
}

// Skeletal meshes (modular characters share one palette per pose owner).
void ExtractSkinnedMeshes(
    RenderExtractContext& Context,
    render::MotionHistoryCache& Motion,
    const ToonComponent& SceneToon
) {
    std::unordered_map<u64, SharedBonePaletteSlice> SharedPalettesByOwner;
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::MeshComponent, anim::SkinnedMeshComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const world::MeshComponent& Mesh,
            const anim::SkinnedMeshComponent& SkeletonMesh) {
            AppendSkinnedMeshObjects(
                Context,
                Motion,
                SceneToon,
                SharedPalettesByOwner,
                Entity,
                Transform,
                Mesh,
                SkeletonMesh
            );
        }
    );
}

// The origin axes and the world's debug lines (what the Extract debug systems and others queued), as camera-relative
// segments.
void AppendDebugLines(RenderExtractContext& Context, const RenderExtractOptions& Options) {
    render::RenderScene& Scene = Context.Scene;
    world::DebugDrawBuffer& Debug = Context.ActiveWorld.GetResource<world::DebugDrawBuffer>();

    if (Context.ActiveWorld.GetResource<world::DebugDrawParams>().WorldOriginAxes && !Scene.Objects.empty()) {
        world::DebugDrawBuffer TemporaryAxes;
        TemporaryAxes.AddWorldAxes(core::WorldPosition64{0.0, 0.05, 0.0}, 1.5f, true, 1);
        for (const world::DebugLineCommand& Command : TemporaryAxes.GetLines()) {
            Scene.DebugLines.push_back(
                render::DebugLineSegment{
                    .CameraRelativeStart = Command.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
                    .CameraRelativeEnd = Command.End.ToCameraRelative(Scene.Camera.WorldOrigin),
                    .Color = Command.Color,
                    .DepthTest = Command.DepthTest,
                }
            );
        }
    }

    const auto RawDebugLines = Debug.GetLines();
    Scene.DebugLines.reserve(Scene.DebugLines.size() + RawDebugLines.size());
    for (const world::DebugLineCommand& Command : RawDebugLines) {
        Scene.DebugLines.push_back(
            render::DebugLineSegment{
                .CameraRelativeStart = Command.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
                .CameraRelativeEnd = Command.End.ToCameraRelative(Scene.Camera.WorldOrigin),
                .Color = Command.Color,
                .DepthTest = Command.DepthTest,
            }
        );
    }

    if (Options.AgeDebugPrimitives) {
        Debug.EndFrame();
    }
}

// render_extract.view, first in the Extract stage: the active camera and where this frame draws it (blended between
// ticks, a rig's look turned ahead of the ticks, or where it is for a free-fly camera on the wall clock), the viewer
// camera placed on its first frame, and the debug draw view origin the debug systems after it read. Runs when
// render_extract.extract draws (a capture, or a frame with the renderer up).
void ResolveFrameView(RenderExtractWorld& World) {
    RenderExtractor& Extractor = World.GetResource<RenderExtractor>();
    const std::optional<RenderExtractOptions> Capture = Extractor.GetCaptureOptions();
    if (!Capture.has_value() && !Extractor.IsGraphicsActive()) {
        return;
    }
    const RenderExtractor::Sources& From = Extractor.GetSources();
    const bool Interpolate = Capture.has_value() ? Capture->InterpolateBetweenTicks : true;
    FrameViewState View{
        .InterpolationAlpha = Interpolate ? FrameInterpolationAlpha(World) : 1.0,
        .CameraEntity = world::ActiveCameraOf(World),
    };
    const DrawPoses Poses{
        .ActiveWorld = World,
        .InterpolationAlpha = View.InterpolationAlpha,
        .LatestTick = From.SimTicksExecuted,
    };
    const world::EntityId CameraEntity = View.CameraEntity;
    const auto* CameraTickTransform = World.TryGet<world::GlobalTransformComponent>(CameraEntity);
    if (CameraTickTransform != nullptr && World.Has<world::CameraComponent>(CameraEntity)) {
        // The free-fly camera moves every frame on the wall clock (not in ticks) outside the deterministic clock, so it
        // is drawn where it is.
        const bool DeterministicClock = From.Config.DeterministicClock;
        const bool CameraMovesPerFrame =
            !DeterministicClock && From.FreeCameraEnabled && World.Has<world::FreeFlyCameraComponent>(CameraEntity);
        world::GlobalTransformComponent DrawnCameraTransform = CameraMovesPerFrame
            ? *CameraTickTransform
            : ResolveDrawTransform(Poses, CameraEntity, *CameraTickTransform);
        if (const std::optional<gameplay::CameraRigView> RigView = CameraMovesPerFrame
                ? std::nullopt
                : ResolveThirdPersonDrawView(
                      Poses,
                      World.GetResource<gameplay::CameraRigEngine>(),
                      World.GetResource<physics::PhysicsWorld>(),
                      From.PendingRigLook,
                      CameraEntity
                  )) {
            DrawnCameraTransform.Position = RigView->Position;
            DrawnCameraTransform.Rotation = RigView->Rotation;
        } else if (!CameraMovesPerFrame) {
            DrawnCameraTransform.Rotation = ResolveFirstPersonDrawLook(
                                                Poses,
                                                World.GetResource<gameplay::CameraRigEngine>(),
                                                From.PendingRigLook,
                                                CameraEntity,
                                                *CameraTickTransform
            )
                                                .value_or(DrawnCameraTransform.Rotation);
        }
        const world::GlobalTransformComponent Blended = ResolveDrawTransform(Poses, CameraEntity, *CameraTickTransform);
        View.CameraDrawnAhead =
            DrawnCameraTransform.Position != Blended.Position || DrawnCameraTransform.Rotation != Blended.Rotation;
        View.DrawnGameCamera = DrawnCameraTransform;
    }
    core::WorldPosition64 ViewOrigin =
        View.DrawnGameCamera.has_value() ? View.DrawnGameCamera->Position : render::CameraData{}.WorldOrigin;
    if (From.ViewerCamera.Enabled) {
        PlaceViewerCamera(From.ViewerCamera, View.DrawnGameCamera);
        ViewOrigin = From.ViewerCamera.Pose.Position;
    }
    World.GetResource<world::DebugDrawBuffer>().SetViewOrigin(ViewOrigin);
    Extractor.FrameView = View;
}

// The RenderScene of the world poses and active camera as they are (camera-relative), read through the extraction's
// view.
render::RenderScene ExtractWorldRenderScene(RenderExtractWorld World, const RenderExtractOptions& Options);

// render_extract.extract
void ExtractForRenderer(RenderExtractWorld& World) {
    RenderExtractor& Extractor = World.GetResource<RenderExtractor>();
    if (const std::optional<RenderExtractOptions> Capture = Extractor.GetCaptureOptions()) {
        Extractor.KeepCapturedScene(ExtractWorldRenderScene(World, *Capture));
        return;
    }
    if (!Extractor.IsGraphicsActive()) {
        World.GetResource<world::DebugDrawBuffer>().EndFrame();
        return;
    }
    render::RenderScene Built = ExtractWorldRenderScene(
        World,
        {
            .CommitMotionHistory = true,
            .AgeDebugPrimitives = true,
            .WaitForAssets = Extractor.WaitsForAssets(),
            .InterpolateBetweenTicks = true,
        }
    );
    Built.DeltaSec = static_cast<f32>(World.GetResource<world::FrameTime>().DeltaSec);
    Extractor.SubmitToRenderer(std::move(Built));
}

}  // namespace

void RenderExtractor::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterTuning<RenderTuningParams>();
    TargetWorld.RegisterComponent<PostProcessComponent>();
    TargetWorld.RegisterComponent<FogComponent>();
    TargetWorld.RegisterComponent<ToonComponent>();
}

core::Result<void> AddRenderExtractSystems(world::SystemScheduler& Systems) {
    if (core::Result<void> Added = AddCameraLensSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem({.Name = "render_extract.view", .Stage = world::SystemStage::Extract}, &ResolveFrameView)
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem({.Name = "render_extract.extract", .Stage = world::SystemStage::Extract}, &ExtractForRenderer)
    );
}

namespace {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
render::RenderScene ExtractWorldRenderScene(RenderExtractWorld World, const RenderExtractOptions& Options) {
    const bool WaitForAssets = Options.WaitForAssets;
    PLANA_PROFILE_SCOPE("RenderExtract::ExtractWorldRenderScene");

    RenderExtractor& Extractor = World.GetResource<RenderExtractor>();
    const RenderExtractor::Sources& From = Extractor.GetSources();
    const RenderTuningParams& RenderParams = World.GetResource<RenderTuningParams>();

    render::RenderScene Scene{};
    Scene.FrameIndex = From.FramesExecuted;
    Scene.SimTick = From.SimTicksExecuted;
    Scene.DeltaSec = static_cast<f32>(From.Config.FixedTimestepSec);
    RenderParams.ApplyTo(Scene.PostProcess);
    Scene.MaterialOverrides = From.MaterialOverrides;

    if (From.RendererLayer != nullptr && From.RendererLayer->GetViewportHeight() > 0) {
        Scene.Camera.AspectRatio = static_cast<f32>(From.RendererLayer->GetViewportWidth()) /
            static_cast<f32>(From.RendererLayer->GetViewportHeight());
    } else if (From.PlatformLayer.GetWindowHeight() > 0) {
        Scene.Camera.AspectRatio = static_cast<f32>(From.PlatformLayer.GetWindowWidth()) /
            static_cast<f32>(From.PlatformLayer.GetWindowHeight());
    }
    RenderExtractContext Context{
        .ActiveWorld = World,
        .Assets = World.GetResource<asset::AssetManager>(),
        .RenderParams = RenderParams,
        .WaitForAssets = WaitForAssets,
        .Scene = Scene,
        .Poses =
            {.ActiveWorld = World,
             .InterpolationAlpha = Extractor.FrameView.InterpolationAlpha,
             .LatestTick = From.SimTicksExecuted},
        .ReportedUnskinnedModels = Extractor.ReportedUnskinnedModels,
    };

    // Physical light units (ARCHITECTURE 3.3): lux / lumens / nits are pre-exposed with the active camera's EV100
    // here, so the renderer receives display-range values (no camera = the ExposureComponent default EV100).
    Scene.PostProcess.CameraExposureEv100 = world::ExposureComponent{}.Ev100;
    const FrameViewState& View = Extractor.FrameView;
    const world::EntityId CameraEntity = View.CameraEntity;
    if (View.CameraDrawnAhead && View.DrawnGameCamera.has_value()) {
        Context.Poses.DrawnCamera.emplace(CameraEntity, *View.DrawnGameCamera);
    }
    // The active camera's post-processing (none = the component defaults); the viewer camera draws with it too.
    PostProcessComponent CameraPostProcess{};
    const auto* Camera = Context.ActiveWorld.TryGet<world::CameraComponent>(CameraEntity);
    if (View.DrawnGameCamera.has_value() && Camera != nullptr) {
        const world::GlobalTransformComponent* const CameraTransform = &*View.DrawnGameCamera;
        const auto* Found = Context.ActiveWorld.TryGet<world::ProjectionComponent>(CameraEntity);
        const world::ProjectionComponent Projection = Found != nullptr ? *Found : world::ProjectionComponent{};
        Scene.CameraCutKey = MakeCameraCutKey(CameraEntity, Camera->CutSerial);
        Scene.Camera.WorldOrigin = CameraTransform->Position;
        Scene.Camera.Forward = CameraTransform->GetForward();
        Scene.Camera.Up = CameraTransform->GetUp();
        Scene.Camera.FovYRadians = core::ToRadians(Projection.FovYDeg).Value;
        Scene.Camera.NearPlane = Projection.NearPlaneM;
        Scene.Camera.FarPlane = std::max(Scene.Camera.NearPlane + 1.0f, Projection.FarPlaneM);

        // Lens / focus: Bokeh is on while the camera has DepthOfField, focused at the smoothed
        // render_extract.camera_focus distance when evaluated, else the raw target or manual distance (first frame,
        // direct captures).
        if (const auto* Lens = Context.ActiveWorld.TryGet<world::DepthOfFieldComponent>(CameraEntity);
            Lens != nullptr) {
            Scene.PostProcess.DepthOfField.Enabled = true;
            f32 FocusDistance = Lens->FocusDistanceM;
            if (Lens->FocusTarget.IsSet()) {
                const auto* Focus = Context.ActiveWorld.TryGet<world::DepthOfFieldRuntimeComponent>(CameraEntity);
                if (Focus != nullptr && Focus->FocusDistanceM > 0.0f) {
                    FocusDistance = Focus->FocusDistanceM;
                } else {
                    (void)ComputeCameraFocusTargetDistance(
                        Context.ActiveWorld,
                        *CameraTransform,
                        *Lens,
                        FindSceneToon(Context.ActiveWorld).Shading.FaceCenterHeightM,
                        FocusDistance
                    );
                }
            }
            Scene.PostProcess.DepthOfField.FocusDistanceM = std::max(0.05f, FocusDistance);
            Scene.PostProcess.DepthOfField.ApertureFStop = Lens->ApertureFStop;
            Scene.PostProcess.DepthOfField.SensorHeightMm = Lens->SensorHeightMm;
        }
        if (const auto* CameraExposure = Context.ActiveWorld.TryGet<world::ExposureComponent>(CameraEntity);
            CameraExposure != nullptr) {
            Scene.PostProcess.CameraExposureEv100 = CameraExposure->Ev100;
        }
        if (const auto* const CameraPost = Context.ActiveWorld.TryGet<PostProcessComponent>(CameraEntity);
            CameraPost != nullptr) {
            CameraPostProcess = *CameraPost;
        }
    }
    if (From.ViewerCamera.Enabled) {
        DrawFromViewerCamera(Scene, From.ViewerCamera);
    }
    const f32 Exposure = world::light_units::ExposureFromEv100(Scene.PostProcess.CameraExposureEv100);

    ExtractLights(Context, Exposure);
    ExtractParticles(Scene, World.GetResource<particles::ParticleSimulation>(), Exposure);

    Scene.Environment.IblIntensity = world::EnvironmentComponent{}.SkyLuminanceNits * Exposure;
    bool FoundEnvironment = false;
    FogComponent Fog{};
    Context.ActiveWorld.Each<world::EnvironmentComponent>([&](world::EntityId Entity,
                                                              const world::EnvironmentComponent& Environment) {
        if (!FoundEnvironment) {
            if (const auto* const EntityFog = Context.ActiveWorld.TryGet<FogComponent>(Entity)) {
                Fog = *EntityFog;
            }
            Scene.Environment.SkyZenithColor = Environment.SkyZenithColor;
            Scene.Environment.SkyHorizonColor = Environment.SkyHorizonColor;
            Scene.Environment.GroundColor = Environment.GroundColor;
            Scene.Environment.IblIntensity = Environment.SkyLuminanceNits * Exposure;
            FoundEnvironment = true;
        }
    });

    // The scene's toon look (its environment entity's ToonComponent) and the camera's post-processing.
    const ToonComponent SceneToon = FindSceneToon(Context.ActiveWorld);
    Scene.Toon = SceneToon.ToRenderSettings();
    CameraPostProcess.ApplyTo(Scene.PostProcess);
    Extractor.LookLutCache
        .Resolve(From.Vfs, CameraPostProcess, From.HotReloadEventsApplied, Scene.PostProcess.ColorGrading);
    // Volumetric fog: the environment entity's FogComponent (none = off).
    Fog.ApplyTo(Scene.Volumetrics);

    render::MotionHistoryCache& Motion = Extractor.MotionHistory;
    Motion.BeginExtraction();

    ExtractRigidMeshes(Context, Motion);
    ExtractSkinnedMeshes(Context, Motion, SceneToon);

    if (Options.CommitMotionHistory) {
        Motion.Commit();
    }

    AppendDebugLines(Context, Options);
    return Scene;
}

}  // namespace

}  // namespace plana::render_extract
