// RenderSync: extracts the world into a render::RenderScene (Runtime::BuildWorldRenderScene).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <thread>
#include <vector>

#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/ShaderInterop.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/LightUnits.h"
#include "plana/world/ParticleSimulation.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TimelineComponent.h"

namespace plana::runtime {

namespace {

// Distinct per (camera entity, cut serial) and never 0 while a camera exists, so switching the active camera is a
// cut too.
u64 MakeCameraCutKey(world::EntityId Entity, u32 CutSerial) noexcept {
    const u64 EntityBits = (static_cast<u64>(Entity.Index) << 32u) | static_cast<u64>(Entity.Generation);
    const u64 Key = (EntityBits * 0x9E3779B97F4A7C15ULL) + static_cast<u64>(CutSerial) + 1ULL;
    return Key != 0ULL ? Key : 1ULL;
}

// The tuning -> render converters below have no `default:`, so -Wswitch fails the build when a tuning enum gains a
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

u32 ToRenderVisualizationMode(world::TuningVisualizationMode Mode) noexcept {
    switch (Mode) {
        case world::TuningVisualizationMode::Lit:
            return render::interop::VisualizationModeLit;
        case world::TuningVisualizationMode::WorldNormal:
            return render::interop::VisualizationModeWorldNormal;
        case world::TuningVisualizationMode::OrmMaterial:
            return render::interop::VisualizationModeOrmMaterial;
        case world::TuningVisualizationMode::CsmCascades:
            return render::interop::VisualizationModeCsmCascades;
        case world::TuningVisualizationMode::ScreenOcclusion:
            return render::interop::VisualizationModeScreenOcclusion;
        case world::TuningVisualizationMode::ToonRamp:
            return render::interop::VisualizationModeToonRamp;
        case world::TuningVisualizationMode::ToonShadow:
            return render::interop::VisualizationModeToonShadow;
        case world::TuningVisualizationMode::ToonFaceSdf:
            return render::interop::VisualizationModeToonFaceSdf;
        case world::TuningVisualizationMode::PartRole:
            return render::interop::VisualizationModePartRole;
        case world::TuningVisualizationMode::Unlit:
            return render::interop::VisualizationModeUnlit;
        case world::TuningVisualizationMode::BaseColor:
            return render::interop::VisualizationModeBaseColor;
        case world::TuningVisualizationMode::LightingOnly:
            return render::interop::VisualizationModeLightingOnly;
        case world::TuningVisualizationMode::DetailLighting:
            return render::interop::VisualizationModeDetailLighting;
        case world::TuningVisualizationMode::Roughness:
            return render::interop::VisualizationModeRoughness;
        case world::TuningVisualizationMode::Metallic:
            return render::interop::VisualizationModeMetallic;
        case world::TuningVisualizationMode::ShadingModel:
            return render::interop::VisualizationModeShadingModel;
        case world::TuningVisualizationMode::Wireframe:
            return render::interop::VisualizationModeWireframe;
        case world::TuningVisualizationMode::MeshLod:
            return render::interop::VisualizationModeMeshLod;
        case world::TuningVisualizationMode::SceneDepth:
            return render::interop::VisualizationModeSceneDepth;
        case world::TuningVisualizationMode::MotionVectors:
            return render::interop::VisualizationModeMotionVectors;
        case world::TuningVisualizationMode::LightComplexity:
            return render::interop::VisualizationModeLightComplexity;
    }
    return render::interop::VisualizationModeLit;
}

render::ToneMapOperator ToRenderToneMapper(world::TuningToneMapOperator Mapper) noexcept {
    switch (Mapper) {
        case world::TuningToneMapOperator::Agx:
            return render::ToneMapOperator::Agx;
        case world::TuningToneMapOperator::Gt:
            return render::ToneMapOperator::Gt;
        case world::TuningToneMapOperator::Neutral:
            return render::ToneMapOperator::Neutral;
        case world::TuningToneMapOperator::AgxPunchy:
            return render::ToneMapOperator::AgxPunchy;
        case world::TuningToneMapOperator::Gt7:
            return render::ToneMapOperator::Gt7;
        case world::TuningToneMapOperator::TonyMcMapface:
            return render::ToneMapOperator::TonyMcMapface;
        case world::TuningToneMapOperator::Aces:
            return render::ToneMapOperator::Aces;
    }
    return render::ToneMapOperator::Aces;
}

render::AntiAliasingMode ToRenderAntiAliasing(world::TuningAntiAliasingMode Mode) noexcept {
    switch (Mode) {
        case world::TuningAntiAliasingMode::None:
            return render::AntiAliasingMode::None;
        case world::TuningAntiAliasingMode::Taa:
            return render::AntiAliasingMode::Taa;
        case world::TuningAntiAliasingMode::Fxaa:
            return render::AntiAliasingMode::Fxaa;
    }
    return render::AntiAliasingMode::Fxaa;
}

// What the render extraction stages below read and fill (Runtime::Impl itself is private to Runtime). Extraction
// only reads the world; its debug-draw buffer is the one part it writes, so AppendDebugLines gets a mutable World.
struct RenderExtractContext {
    const world::World& ActiveWorld;
    asset::AssetManager& Assets;
    anim::AnimationSystem& Animation;
    const world::EngineTuningParams& EngineParams;
    bool WaitForAssets = false;
    render::RenderScene& Scene;
};

// The light keys (TimelineRuntimeComponent::SunColor / SunDirection) a timeline sampled this tick for Light, over the
// DirectionalLight's own values. Several timelines on one light: the last in entity order wins.
void ApplyTimelineSunKeys(
    const world::World& ActiveWorld,
    world::EntityId Light,
    core::Vec3& InOutSunDirection,
    core::Vec3& InOutColor
) {
    ActiveWorld.EachDeterministic<world::TimelineComponent, world::TimelineRuntimeComponent>(
        [&](world::EntityId /*Entity*/,
            const world::TimelineComponent& Timeline,
            const world::TimelineRuntimeComponent& TimelineRun) {
            if (ActiveWorld.Resolve(Timeline.Light) != Light) {
                return;
            }
            if (TimelineRun.SunColorKeyed) {
                InOutColor = TimelineRun.SunColor;
            }
            if (TimelineRun.SunDirectionKeyed) {
                InOutSunDirection = TimelineRun.SunDirection;
            }
        }
    );
}

// Sun (first directional light with a direction, with the light keys a timeline sampled for it this tick), local
// point / spot lights pre-exposed with Exposure, and enabled reflection probes.
// Local lights keep deterministic entity order; disabled or zero-range lights are skipped.
void ExtractLights(RenderExtractContext& Context, f32 Exposure) {
    render::RenderScene& Scene = Context.Scene;
    const world::EngineTuningParams& EngineParams = Context.EngineParams;

    bool FoundSun = false;
    Context.ActiveWorld.EachDeterministic<world::DirectionalLightComponent>(
        [&](world::EntityId Entity, const world::DirectionalLightComponent& Light) {
            core::Vec3 SunDirection = Light.SunDirection;
            core::Vec3 SunColor = Light.Color;
            ApplyTimelineSunKeys(Context.ActiveWorld, Entity, SunDirection, SunColor);
            if (!FoundSun && glm::dot(SunDirection, SunDirection) > 0.0f) {
                Scene.SunDirection = glm::normalize(SunDirection);
                Scene.Environment.SunColor = SunColor;
                Scene.Environment.SunIntensity = std::max(Light.IlluminanceLux, 0.0f) * Exposure;
                Scene.Environment.ShadowMaxDistance = Light.ShadowMaxDistance;
                Scene.Environment.ShadowNormalBias = Light.ShadowNormalBias;
                Scene.Environment.ShadowCascadeCount = Light.ShadowCascadeCount;
                Scene.Environment.ShadowMapResolution = Light.ShadowMapResolution;
                Scene.Environment.ContactShadowLengthM = std::max(Light.ContactShadowLengthM, 0.0f);
                FoundSun = true;
            }
        }
    );

    Scene.LocalLightSettings.MaxShadowedLights = static_cast<u32>(std::clamp(EngineParams.LocalShadowMaxLights, 0, 8));
    Scene.LocalLightSettings.ShadowAtlasResolution =
        static_cast<u32>(std::clamp(EngineParams.LocalShadowAtlasResolution, 512, 8192));
    Context.ActiveWorld.EachDeterministic<world::GlobalTransformComponent, world::PointLightComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const world::PointLightComponent& Light) {
            if (!Light.Enabled || !(Light.RangeM > 0.0f) || !(Light.IntensityLm > 0.0f)) {
                return;
            }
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
    Context.ActiveWorld.EachDeterministic<world::GlobalTransformComponent, world::SpotLightComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const world::SpotLightComponent& Light) {
            if (!Light.Enabled || !(Light.RangeM > 0.0f) || !(Light.IntensityLm > 0.0f)) {
                return;
            }
            const f32 Outer =
                core::ToRadians(std::clamp(Light.OuterConeDeg, core::Degrees{0.5f}, core::Degrees{89.0f})).Value;
            const f32 Inner = std::min(core::ToRadians(std::max(Light.InnerConeDeg, core::Degrees{0.0f})).Value, Outer);
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Spot,
                    .WorldPosition = Transform.Position,
                    .Direction = Transform.GetForward(),
                    .Color = Light.Color,
                    .Intensity = world::light_units::CandelaFromLumens(Light.IntensityLm) * Exposure,
                    .RangeM = Light.RangeM,
                    .InnerConeRadians = Inner,
                    .OuterConeRadians = Outer,
                    .CastShadows = Light.CastShadows,
                    .VolumetricScale = Light.VolumetricScale,
                    .ToonKeyLight = Light.ToonKeyLight,
                    .EntityId = Entity.Pack64(),
                }
            );
        }
    );
    Context.ActiveWorld.EachDeterministic<world::GlobalTransformComponent, world::ReflectionProbeComponent>(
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
                    .RecaptureCounter = Probe.RecaptureCounter,
                }
            );
        }
    );
}

// Every emitter of an effect instance (detached ones too, so their particles finish), with the particles it starts
// this frame. Emitted light is pre-exposed like the lights.
void ExtractInstanceParticles(render::RenderScene& Scene, const world::ParticleEffectInstance& Instance, f32 Exposure) {
    for (usize Index = 0; Index < Instance.States.size(); ++Index) {
        const world::ParticleEmitterDescription& Emitter = Instance.Emitters[Index];
        const world::ParticleEmitterState& State = Instance.States[Index];
        render::RenderParticleEmitter Out{
            .Key = State.RenderKey,
            .MaxParticles = Emitter.MaxParticles,
            .SpawnCount = State.FrameSpawnCount,
            .SpawnSeed = world::MakeParticleSpawnSeed(State),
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
            .Lit = Emitter.Lighting == world::ParticleLighting::Lit,
            .Additive = Emitter.BlendMode == world::ParticleBlendMode::Additive,
            .TexturePath = Emitter.TexturePath,
            .FlipbookColumns = Emitter.FlipbookColumns,
            .FlipbookRows = Emitter.FlipbookRows,
            .FlipbookFramesPerSec = Emitter.FlipbookFramesPerSec,
            .FlipbookRandomStartFrame = Emitter.FlipbookRandomStartFrame,
            .VelocityStretchSec = std::max(Emitter.VelocityStretchSec, 0.0f),
            .Ribbon = Emitter.Renderer == world::ParticleRendererType::Ribbon,
            .SortPriority = Emitter.SortPriority,
            .MeshPath = Emitter.Renderer == world::ParticleRendererType::Mesh ? Emitter.MeshPath : std::string{},
            .MaterialPath = Emitter.MaterialPath,
        };
        const usize SizeKeys = std::min(Emitter.SizeOverLife.Keys.size(), render::RenderParticleCurveMaxKeys);
        for (usize Key = 0; Key < SizeKeys; ++Key) {
            const world::ParticleCurveKey& Value = Emitter.SizeOverLife.Keys[Key];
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

void ExtractParticles(render::RenderScene& Scene, const world::ParticleSimulation& Particles, f32 Exposure) {
    Scene.ParticleDeltaSec = Particles.GetFrameDeltaSec();
    Scene.ParticleFrameSerial = Particles.GetFrameSerial();
    for (const auto& [Id, Instance] : Particles.GetEntityInstances()) {
        ExtractInstanceParticles(Scene, Instance, Exposure);
    }
    for (const world::ParticleEffectInstance& Instance : Particles.GetPlayedInstances()) {
        ExtractInstanceParticles(Scene, Instance, Exposure);
    }
}

// Static meshes: built-in primitives are emitted ahead of cooked meshes (the order the scene objects had before
// primitives became StaticMesh keys) and, unlike cooked meshes, never force the PBR pipeline on.
void ExtractStaticMeshes(RenderExtractContext& Context, render::MotionHistoryCache& Motion) {
    render::RenderScene& Scene = Context.Scene;
    const world::EngineTuningParams& EngineParams = Context.EngineParams;
    const bool WaitForAssets = Context.WaitForAssets;
    const auto PopulatePreviousTransform = [&](render::RenderObject& Object, u32 SubNodeIndex) {
        Motion.TrackObject(Object, SubNodeIndex);
    };

    std::vector<render::RenderObject> CookedMeshObjects;
    Context.ActiveWorld.EachDeterministic<world::GlobalTransformComponent, world::StaticMeshComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const world::StaticMeshComponent& Mesh) {
            if (!Mesh.Visible || Mesh.MeshAssetPath.empty()) {
                return;
            }

            if (Mesh.WireframeDebug) {
                world::DebugDrawBuffer TemporaryWire;
                TemporaryWire.AddWireBox(
                    Transform.Position,
                    Transform.Scale * 0.5f,
                    Transform.Rotation,
                    core::Vec4{1.0f, 0.90f, 0.20f, 1.0f},
                    true,
                    1
                );
                for (const world::DebugLineCommand& Command : TemporaryWire.GetLines()) {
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

            render::RenderObject Object{};
            Object.EntityId = Entity.Pack64();
            Object.WorldPosition = Transform.Position;
            Object.Rotation = Transform.Rotation;
            Object.Scale = Transform.Scale;
            Object.TintColor = Mesh.TintColor;
            Object.UvScale = Mesh.UvScale;
            Object.CastShadows = Mesh.CastShadows;
            Object.ShadingOverride = ToRenderShadingOverride(Mesh.ShadingOverride);

            if (const std::optional<render::RenderMeshKind> Primitive = render::FindBuiltinMesh(Mesh.MeshAssetPath)) {
                Object.MeshKind = *Primitive;
                const bool Checker = (Mesh.MaterialOverridePath == render::BuiltinCheckerMaterialPath);
                Object.UseBindlessChecker = Checker;
                if (!Checker) {
                    Object.MaterialOverridePath = Mesh.MaterialOverridePath;
                    Object.WaitForAssetLoad = WaitForAssets;
                }
                PopulatePreviousTransform(Object, 0u);
                Scene.Objects.push_back(std::move(Object));
                return;
            }

            Object.MaterialOverridePath = Mesh.MaterialOverridePath;
            Object.WaitForAssetLoad = WaitForAssets;
            Object.LodBias = EngineParams.MeshLodBias;
            Object.ForcedLodLevel = EngineParams.ForceMeshLod;

            const asset::CookedModelEntry* Prefab = Context.Assets.FindModelPrefab(Mesh.MeshAssetPath);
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

// Appends OwnerEntity's skinning palette to the scene once; MasterPose parts reuse the owner's slice.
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
    const auto Palette = Context.Animation.FindSkinningPalette(OwnerEntity);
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

// MasterPose: a part mesh shares its master's pose (palette and transform) when the skeletons match. Returns false
// when the part must not be drawn (incompatible master and no skeleton of its own).
bool ResolveSkinnedPoseOwner(
    RenderExtractContext& Context,
    world::EntityId Entity,
    const anim::SkeletalMeshComponent& SkeletonMesh,
    world::EntityId& PoseOwner,
    const world::GlobalTransformComponent*& EffectiveTransform
) {
    if (SkeletonMesh.MasterPose.IsSet()) {
        const world::EntityId MasterEntity = Context.ActiveWorld.Resolve(SkeletonMesh.MasterPose);
        if (Context.ActiveWorld.IsAlive(MasterEntity) && MasterEntity != Entity) {
            const auto* MasterSkeletonMesh = Context.ActiveWorld.TryGet<anim::SkeletalMeshComponent>(MasterEntity);
            const std::string_view MasterSkeletonPath = (MasterSkeletonMesh != nullptr)
                ? std::string_view(MasterSkeletonMesh->SkeletonAssetPath)
                : std::string_view{};
            bool CompatibleMaster = true;
            if (!SkeletonMesh.SkeletonAssetPath.empty() && !MasterSkeletonPath.empty()) {
                CompatibleMaster = Context.Assets.ResolveCookedPath(SkeletonMesh.SkeletonAssetPath) ==
                    Context.Assets.ResolveCookedPath(MasterSkeletonPath);
            } else if (!SkeletonMesh.MeshAssetPath.empty() && !MasterSkeletonPath.empty()) {
                CompatibleMaster =
                    IsPartMeshCompatibleWithSkeleton(Context.Assets, SkeletonMesh.MeshAssetPath, MasterSkeletonPath);
            }
            if (CompatibleMaster) {
                PoseOwner = MasterEntity;
                if (const auto* MasterTransform =
                        Context.ActiveWorld.TryGet<world::GlobalTransformComponent>(MasterEntity)) {
                    EffectiveTransform = MasterTransform;
                }
            } else {
                const auto* EntityName = Context.ActiveWorld.TryGet<world::NameComponent>(Entity);
                PLANA_LOG_WARN(
                    Runtime,
                    "Rejected MasterPose palette sharing for entity '{}' due to incompatible skeleton",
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
// (+Z = face forward, +X = face right) lifted to the face center. Leaves the outputs unchanged without a head.
void ComputeFaceFrame(
    RenderExtractContext& Context,
    const ToonTuningParams& ToonParams,
    world::EntityId PoseOwner,
    const world::GlobalTransformComponent* EffectiveTransform,
    bool& HasFaceFrame,
    core::WorldPosition64& FaceCenterWorld,
    core::Vec3& FaceForward,
    core::Vec3& FaceRight,
    f32& FaceRadius
) {
    if (const asset::HumanoidAvatarData* Avatar = Context.Animation.FindEntityAvatar(PoseOwner); Avatar != nullptr) {
        const auto ModelMatrices = Context.Animation.FindModelSpaceMatrices(PoseOwner);
        const i32 HeadJoint = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].JointIndex;
        if (HeadJoint >= 0 && std::cmp_less(HeadJoint, ModelMatrices.size())) {
            const core::Mat4 EntityMatrix =
                glm::mat4_cast(EffectiveTransform->Rotation) * glm::scale(core::Mat4{1.0f}, EffectiveTransform->Scale);
            const core::Mat4 HeadMatrix = EntityMatrix * ModelMatrices[static_cast<usize>(HeadJoint)];
            // Head joint axes are rig specific (VRM 0.x joints keep their -Z facing local frame),
            // so rotate the character-space bind axes (+Z forward, +X right, +Y up) by the
            // head's rotation delta from its bind pose instead of reading joint axes directly.
            const core::Mat3 BindRotation =
                glm::mat3_cast(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].BindModelRotation);
            core::Mat3 CurrentRotation{HeadMatrix};
            for (i32 Column = 0; Column < 3; ++Column) {
                const f32 ColumnLength = glm::length(CurrentRotation[Column]);
                CurrentRotation[Column] =
                    (ColumnLength > 1e-6f) ? (CurrentRotation[Column] / ColumnLength) : core::Mat3{1.0f}[Column];
            }
            const core::Mat3 BindToCurrent = CurrentRotation * glm::transpose(BindRotation);
            const core::Vec3 HeadUp = BindToCurrent * core::Vec3{0.0f, 1.0f, 0.0f};
            const f32 UpLength = glm::length(HeadUp);
            const f32 ScaleY = std::max(std::abs(EffectiveTransform->Scale.y), 1e-4f);
            if (UpLength > 1e-6f) {
                const core::Vec3 CenterOffset =
                    core::Vec3{HeadMatrix[3]} + (HeadUp / UpLength) * (ToonParams.Shading.FaceCenterHeightM * ScaleY);
                FaceCenterWorld = EffectiveTransform->Position;
                FaceCenterWorld.X += static_cast<f64>(CenterOffset.x);
                FaceCenterWorld.Y += static_cast<f64>(CenterOffset.y);
                FaceCenterWorld.Z += static_cast<f64>(CenterOffset.z);
                FaceForward = BindToCurrent * core::Vec3{0.0f, 0.0f, 1.0f};
                FaceRight = BindToCurrent * core::Vec3{1.0f, 0.0f, 0.0f};
                FaceRadius = ToonParams.Shading.FaceRadiusM * ScaleY;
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
void AppendSkeletalMeshObjects(
    RenderExtractContext& Context,
    render::MotionHistoryCache& Motion,
    const ToonTuningParams& ToonParams,
    std::unordered_map<u64, SharedBonePaletteSlice>& SharedPalettesByOwner,
    world::EntityId Entity,
    const world::GlobalTransformComponent& Transform,
    const anim::SkeletalMeshComponent& SkeletonMesh
) {
    render::RenderScene& Scene = Context.Scene;
    const world::EngineTuningParams& EngineParams = Context.EngineParams;
    const bool WaitForAssets = Context.WaitForAssets;
    const auto PopulatePreviousTransform = [&](render::RenderObject& Object, u32 SubNodeIndex) {
        Motion.TrackObject(Object, SubNodeIndex);
    };

    if (!SkeletonMesh.Visible) {
        return;
    }
    PLANA_PROFILE_SCOPE("Runtime::BuildSkeletalRenderObjects");
    if (SkeletonMesh.MeshAssetPath.empty()) {
        return;
    }

    world::EntityId PoseOwner = Entity;
    const world::GlobalTransformComponent* EffectiveTransform = &Transform;
    if (!ResolveSkinnedPoseOwner(Context, Entity, SkeletonMesh, PoseOwner, EffectiveTransform)) {
        return;
    }

    const SharedBonePaletteSlice SharedPalette =
        AcquireSharedPalette(Context, Motion, SharedPalettesByOwner, PoseOwner);
    const auto CurrentMorphs = Context.Animation.FindActiveMorphWeights(PoseOwner);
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
    core::Vec3 FaceForward{0.0f, 0.0f, 1.0f};
    core::Vec3 FaceRight{1.0f, 0.0f, 0.0f};
    f32 FaceRadius = ToonParams.Shading.FaceRadiusM;
    ComputeFaceFrame(
        Context,
        ToonParams,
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
        Object.MaterialOverridePath = SkeletonMesh.MaterialOverridePath;
        Object.WorldPosition = EffectiveTransform->Position;
        Object.Rotation = EffectiveTransform->Rotation;
        Object.Scale = EffectiveTransform->Scale;
        Object.TintColor = SkeletonMesh.TintColor;
        Object.UvScale = SkeletonMesh.UvScale;
        Object.CastShadows = SkeletonMesh.CastShadows;
        Object.WaitForAssetLoad = WaitForAssets;
        Object.BoundsRadiusOverride = RagdollBoundsOverride;
        Object.LodBias = EngineParams.MeshLodBias;
        Object.ForcedLodLevel = EngineParams.ForceMeshLod;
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

    if (!SkeletonMesh.MeshAssetPath.empty()) {
        const asset::CookedModelEntry* Prefab = Context.Assets.FindModelPrefab(SkeletonMesh.MeshAssetPath);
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
            EmitSkinnedPart(SkeletonMesh.MeshAssetPath);
        }
    }
}

// Skeletal meshes (modular characters share one palette per pose owner).
void ExtractSkeletalMeshes(
    RenderExtractContext& Context,
    render::MotionHistoryCache& Motion,
    const ToonTuningParams& ToonParams
) {
    std::unordered_map<u64, SharedBonePaletteSlice> SharedPalettesByOwner;
    Context.ActiveWorld.EachDeterministic<world::GlobalTransformComponent, anim::SkeletalMeshComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const anim::SkeletalMeshComponent& SkeletonMesh) {
            AppendSkeletalMeshObjects(
                Context,
                Motion,
                ToonParams,
                SharedPalettesByOwner,
                Entity,
                Transform,
                SkeletonMesh
            );
        }
    );
}

// Physics / skeleton / origin-axes debug draw plus the world's queued debug lines, as camera-relative segments.
void AppendDebugLines(
    RenderExtractContext& Context,
    world::World& DebugDrawWorld,
    physics::PhysicsWorld& Physics,
    const RenderExtractOptions& Options
) {
    render::RenderScene& Scene = Context.Scene;
    const world::EngineTuningParams& EngineParams = Context.EngineParams;

    if (EngineParams.DrawPhysicsColliders || EngineParams.DrawPhysicsContacts || EngineParams.DrawPhysicsVelocities ||
        EngineParams.DrawPhysicsConstraints) {
        physics::PhysicsDebugDrawSettings PhysicsDebug{};
        PhysicsDebug.DrawColliders = EngineParams.DrawPhysicsColliders;
        PhysicsDebug.DrawContacts = EngineParams.DrawPhysicsContacts;
        PhysicsDebug.DrawVelocities = EngineParams.DrawPhysicsVelocities;
        PhysicsDebug.DrawConstraints = EngineParams.DrawPhysicsConstraints;
        Physics
            .EmitDebugDraw(Context.ActiveWorld, DebugDrawWorld.GetDebugDraw(), Scene.Camera.WorldOrigin, PhysicsDebug);
    }

    if (EngineParams.DrawHumanoidSkeleton) {
        EmitHumanoidSkeletonDebugDraw(DebugDrawWorld, Context.Animation, Context.Assets);
    }

    if (EngineParams.DrawWorldOriginAxes && !Scene.Objects.empty()) {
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

    const auto RawDebugLines = DebugDrawWorld.GetDebugDraw().GetLines();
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
        DebugDrawWorld.GetDebugDraw().EndFrame();
    }
}

}  // namespace

render::RenderScene Runtime::BuildWorldRenderScene(const RenderExtractOptions& Options) {
    const bool WaitForAssets = Options.WaitForAssets;
    PLANA_PROFILE_SCOPE("Runtime::BuildWorldRenderScene");
    Self->ActiveWorld.SyncTransforms();

    const world::EngineTuningParams& EngineParams = Self->EngineTuning.GetEngineParams();

    render::RenderScene Scene{};
    Scene.FrameIndex = Self->Stats.FramesExecuted;
    Scene.SimTick = Self->Stats.SimTicksExecuted;
    Scene.DeltaSec = static_cast<f32>(Self->Config.FixedTimestepSec);
    Scene.PostProcess.ToneMapper = ToRenderToneMapper(EngineParams.ToneMapper);
    Scene.PostProcess.AntiAliasing = ToRenderAntiAliasing(EngineParams.AntiAliasing);
    Scene.PostProcess.AutoExposureEnabled = EngineParams.AutoExposureEnabled;
    Scene.PostProcess.ExposureCompensationEv = EngineParams.ExposureCompensationEv;
    Scene.PostProcess.AutoExposureMinCompensationEv = EngineParams.AutoExposureMinCompensationEv;
    Scene.PostProcess.AutoExposureMaxCompensationEv = EngineParams.AutoExposureMaxCompensationEv;
    Scene.PostProcess.AdaptationSpeed = EngineParams.ExposureAdaptationSpeed;
    Scene.PostProcess.GpuCullingEnabled = EngineParams.GpuCullingEnabled;
    Scene.PostProcess.OcclusionCullingEnabled = EngineParams.OcclusionCullingEnabled;
    Scene.PostProcess.VisualizationMode = ToRenderVisualizationMode(EngineParams.VisualizationMode);
    Scene.MaterialOverrides = Self->MaterialOverrides;

    if (Self->RendererLayer != nullptr && Self->RendererLayer->GetViewportHeight() > 0) {
        Scene.Camera.AspectRatio = static_cast<f32>(Self->RendererLayer->GetViewportWidth()) /
            static_cast<f32>(Self->RendererLayer->GetViewportHeight());
    } else if (Self->PlatformLayer.GetWindowHeight() > 0) {
        Scene.Camera.AspectRatio = static_cast<f32>(Self->PlatformLayer.GetWindowWidth()) /
            static_cast<f32>(Self->PlatformLayer.GetWindowHeight());
    }
    RenderExtractContext Context{
        .ActiveWorld = Self->ActiveWorld,
        .Assets = Self->Assets,
        .Animation = Self->Animation,
        .EngineParams = EngineParams,
        .WaitForAssets = WaitForAssets,
        .Scene = Scene,
    };

    // Physical light units (ARCHITECTURE 3.3): lux / lumens / nits are pre-exposed with the active camera's EV100
    // here, so the renderer receives display-range values (no camera = the ExposureComponent default EV100).
    Scene.PostProcess.CameraExposureEv100 = world::ExposureComponent{}.Ev100;
    const world::EntityId CameraEntity = UpdateActiveCamera();
    const auto* CameraTransform = Context.ActiveWorld.TryGet<world::GlobalTransformComponent>(CameraEntity);
    const auto* Camera = Context.ActiveWorld.TryGet<world::CameraComponent>(CameraEntity);
    if (CameraTransform != nullptr && Camera != nullptr) {
        const auto* Found = Context.ActiveWorld.TryGet<world::ProjectionComponent>(CameraEntity);
        const world::ProjectionComponent Projection = Found != nullptr ? *Found : world::ProjectionComponent{};
        Scene.CameraCutKey = MakeCameraCutKey(CameraEntity, Camera->CutSerial);
        Scene.Camera.WorldOrigin = CameraTransform->Position;
        Scene.Camera.Forward = CameraTransform->GetForward();
        Scene.Camera.Up = CameraTransform->GetUp();
        Scene.Camera.FovYRadians = core::ToRadians(Projection.FovYDeg).Value;
        Scene.Camera.NearPlane = Projection.NearPlaneM;
        Scene.Camera.FarPlane = std::max(Scene.Camera.NearPlane + 1.0f, Projection.FarPlaneM);

        // Lens / focus: the smoothed runtime.camera_focus distance when evaluated, else the raw target or manual
        // distance (first frame, direct captures).
        if (const auto* Lens = Context.ActiveWorld.TryGet<world::DepthOfFieldComponent>(CameraEntity);
            Lens != nullptr) {
            f32 FocusDistance = Lens->FocusDistanceM;
            if (Lens->FocusMode == world::CameraFocusMode::TrackTarget) {
                const auto* Focus = Context.ActiveWorld.TryGet<world::DepthOfFieldRuntimeComponent>(CameraEntity);
                if (Focus != nullptr && Focus->FocusDistanceM > 0.0f) {
                    FocusDistance = Focus->FocusDistanceM;
                } else {
                    (void)ComputeCameraFocusTargetDistance(*CameraTransform, *Lens, FocusDistance);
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
    }
    const f32 Exposure = world::light_units::ExposureFromEv100(Scene.PostProcess.CameraExposureEv100);

    ExtractLights(Context, Exposure);
    ExtractParticles(Scene, Self->Particles, Exposure);

    Scene.Environment.IblIntensity =
        world::EnvironmentComponent{}.SkyLuminanceNits * Exposure * EngineParams.AmbientIntensity;
    bool FoundEnvironment = false;
    std::string ToonProfileName;
    std::string PostProcessProfileName;
    std::string FogProfileName;
    Context.ActiveWorld.EachDeterministic<world::EnvironmentComponent>(
        [&](world::EntityId /*Entity*/, const world::EnvironmentComponent& Environment) {
            if (!FoundEnvironment) {
                ToonProfileName = Environment.ToonProfile;
                PostProcessProfileName = Environment.PostProcessProfile;
                FogProfileName = Environment.FogProfile;
                Scene.Environment.SkyZenithColor = Environment.SkyZenithColor;
                Scene.Environment.SkyHorizonColor = Environment.SkyHorizonColor;
                Scene.Environment.GroundColor = Environment.GroundColor;
                Scene.Environment.IblIntensity =
                    Environment.SkyLuminanceNits * Exposure * EngineParams.AmbientIntensity;
                FoundEnvironment = true;
            }
        }
    );

    // Look profiles: Toon character shading + cinematic post-processing ("toon" / "post_process"
    // tuning domains, zero-restart Hot Reload).
    const ToonTuningParams& ToonParams = Self->ToonTuning.GetProfile(ToonProfileName);
    Scene.Toon = ToonParams.ToRenderSettings(Self->ToonTuning.GetRevision());
    const PostProcessTuningParams& PostParams = Self->PostProcessTuning.GetProfile(PostProcessProfileName);
    PostParams.ApplyTo(Scene.PostProcess);
    Self->LookLutCache
        .Resolve(Self->Vfs, PostParams, Self->PostProcessTuning.GetRevision(), Scene.PostProcess.ColorGrading);
    // Volumetric fog ("environment" tuning domain).
    Self->EnvironmentTuning.GetProfile(FogProfileName).ApplyTo(Scene.Volumetrics);

    render::MotionHistoryCache& Motion = Self->MotionHistory;
    Motion.BeginExtraction();

    ExtractStaticMeshes(Context, Motion);
    ExtractSkeletalMeshes(Context, Motion, ToonParams);

    if (Options.CommitMotionHistory) {
        Motion.Commit();
    }

    AppendDebugLines(Context, Self->ActiveWorld, Self->Physics, Options);
    return Scene;
}

}  // namespace plana::runtime
