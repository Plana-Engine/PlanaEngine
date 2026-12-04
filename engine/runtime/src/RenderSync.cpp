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
#include "plana/world/SceneSerializer.h"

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

u32 ToRenderDebugView(world::TuningDebugView View) noexcept {
    switch (View) {
        case world::TuningDebugView::WorldNormal:
            return render::interop::DebugViewWorldNormal;
        case world::TuningDebugView::OrmMaterial:
            return render::interop::DebugViewOrmMaterial;
        case world::TuningDebugView::CsmCascades:
            return render::interop::DebugViewCsmCascades;
        case world::TuningDebugView::ScreenOcclusion:
            return render::interop::DebugViewScreenOcclusion;
        case world::TuningDebugView::ToonRamp:
            return render::interop::DebugViewToonRamp;
        case world::TuningDebugView::ToonShadow:
            return render::interop::DebugViewToonShadow;
        case world::TuningDebugView::ToonFaceSdf:
            return render::interop::DebugViewToonFaceSdf;
        case world::TuningDebugView::PartRole:
            return render::interop::DebugViewPartRole;
        case world::TuningDebugView::Lit:
            return render::interop::DebugViewLit;
    }
    return render::interop::DebugViewLit;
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

// What the render extraction stages below read and fill (Runtime::Impl itself is private to Runtime).
struct RenderExtractContext {
    world::World& ActiveWorld;
    asset::AssetManager& Assets;
    anim::AnimationSystem& Anim;
    const world::EngineTuningParams& EngineParams;
    bool WaitForAssets = false;
    render::RenderScene& Scene;
};

// Sun (first directional light with a direction) and local point / spot lights, pre-exposed with Exposure.
// Local lights keep deterministic entity order; disabled or zero-range lights are skipped.
void ExtractLights(RenderExtractContext& Ctx, f32 Exposure) {
    render::RenderScene& Scene = Ctx.Scene;
    const world::EngineTuningParams& EngineParams = Ctx.EngineParams;

    bool FoundSun = false;
    Ctx.ActiveWorld.EachDeterministic<world::DirectionalLightComponent>(
        [&](world::EntityId /*Entity*/, const world::DirectionalLightComponent& Light) {
            if (!FoundSun && glm::dot(Light.SunDirection, Light.SunDirection) > 1e-8f) {
                Scene.SunDirection = glm::normalize(Light.SunDirection);
                Scene.Environment.SunColor = Light.Color;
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
    Ctx.ActiveWorld.EachDeterministic<world::TransformComponent, world::PointLightComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Transform,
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
    Ctx.ActiveWorld.EachDeterministic<world::TransformComponent, world::SpotLightComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Transform,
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
}

// Static meshes: built-in primitives are emitted ahead of cooked meshes (the order the scene objects had before
// primitives became StaticMesh keys) and, unlike cooked meshes, never force the PBR pipeline on.
void ExtractStaticMeshes(RenderExtractContext& Ctx, render::MotionHistoryCache& Motion) {
    render::RenderScene& Scene = Ctx.Scene;
    const world::EngineTuningParams& EngineParams = Ctx.EngineParams;
    const bool WaitForAssets = Ctx.WaitForAssets;
    const auto PopulatePrevTransform = [&](render::RenderObject& Obj, u32 SubNodeIndex) {
        Motion.TrackObject(Obj, SubNodeIndex);
    };

    std::vector<render::RenderObject> CookedMeshObjects;
    Ctx.ActiveWorld.EachDeterministic<world::TransformComponent, world::StaticMeshComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Transform,
            const world::StaticMeshComponent& Mesh) {
            if (!Mesh.Visible || Mesh.MeshAssetPath.empty()) {
                return;
            }

            if (Mesh.WireframeDebug) {
                world::DebugDrawBuffer TempWire;
                TempWire.AddWireBox(
                    Transform.Position,
                    Transform.Scale * 0.5f,
                    Transform.Rotation,
                    core::Vec4{1.0f, 0.90f, 0.20f, 1.0f},
                    true,
                    1
                );
                for (const world::DebugLineCommand& Cmd : TempWire.GetLines()) {
                    Scene.DebugLines.push_back(
                        render::DebugLineSegment{
                            .CameraRelativeStart = Cmd.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
                            .CameraRelativeEnd = Cmd.End.ToCameraRelative(Scene.Camera.WorldOrigin),
                            .Color = Cmd.Color,
                            .DepthTest = Cmd.DepthTest,
                        }
                    );
                }
            }

            render::RenderObject Obj{};
            Obj.EntityId = Entity.Pack64();
            Obj.WorldPosition = Transform.Position;
            Obj.Rotation = Transform.Rotation;
            Obj.Scale = Transform.Scale;
            Obj.TintColor = Mesh.TintColor;
            Obj.UvScale = Mesh.UvScale;
            Obj.CastShadows = Mesh.CastShadows;
            Obj.ShadingOverride = ToRenderShadingOverride(Mesh.ShadingOverride);

            if (const std::optional<render::RenderMeshKind> Primitive = render::FindBuiltinMesh(Mesh.MeshAssetPath)) {
                Obj.MeshKind = *Primitive;
                const bool Checker = (Mesh.MaterialOverridePath == render::BuiltinCheckerMaterialPath);
                Obj.UseBindlessChecker = Checker;
                if (!Checker) {
                    Obj.MaterialOverridePath = Mesh.MaterialOverridePath;
                    Obj.WaitForAssetLoad = WaitForAssets;
                }
                PopulatePrevTransform(Obj, 0u);
                Scene.Objects.push_back(std::move(Obj));
                return;
            }

            Scene.UsePbrPipeline = true;
            Obj.MaterialOverridePath = Mesh.MaterialOverridePath;
            Obj.WaitForAssetLoad = WaitForAssets;
            Obj.LodBias = EngineParams.MeshLodBias;
            Obj.ForcedLodLevel = EngineParams.ForceMeshLod;

            const asset::CookedModelEntry* Prefab = Ctx.Assets.FindModelPrefab(Mesh.MeshAssetPath);
            if (Prefab != nullptr && !Prefab->Nodes.empty()) {
                u32 SubNodeIdx = 1u;
                for (const asset::CookedModelNodeDesc& Node : Prefab->Nodes) {
                    if (Node.MeshLogicalPath.empty()) {
                        ++SubNodeIdx;
                        continue;
                    }
                    render::RenderObject NodeObj = Obj;
                    NodeObj.CookedMeshPath = Node.MeshLogicalPath;
                    NodeObj.HasLocalMatrix = true;
                    NodeObj.LocalMatrix = Node.LocalToModel;
                    PopulatePrevTransform(NodeObj, SubNodeIdx++);
                    CookedMeshObjects.push_back(std::move(NodeObj));
                }
                return;
            }

            Obj.CookedMeshPath = Mesh.MeshAssetPath;
            PopulatePrevTransform(Obj, 0u);
            CookedMeshObjects.push_back(std::move(Obj));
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
    u32 PrevOffset = 0;
    u32 Count = 0;
};

// Appends OwnerEnt's skinning palette to the scene once; MasterPose parts reuse the owner's slice.
SharedBonePaletteSlice AcquireSharedPalette(
    RenderExtractContext& Ctx,
    render::MotionHistoryCache& Motion,
    std::unordered_map<u64, SharedBonePaletteSlice>& SharedPalettesByOwner,
    world::EntityId OwnerEnt
) {
    render::RenderScene& Scene = Ctx.Scene;

    const u64 OwnerKey = OwnerEnt.Pack64();
    if (const auto Found = SharedPalettesByOwner.find(OwnerKey); Found != SharedPalettesByOwner.end()) {
        return Found->second;
    }
    SharedBonePaletteSlice Slice{};
    const auto Palette = Ctx.Anim.FindSkinningPalette(OwnerEnt);
    if (!Palette.empty()) {
        Slice.HasPalette = true;
        Slice.Offset = static_cast<u32>(Scene.BoneMatrices.size());
        Slice.Count = static_cast<u32>(Palette.size());
        Scene.BoneMatrices.insert(Scene.BoneMatrices.end(), Palette.begin(), Palette.end());

        Slice.PrevOffset = static_cast<u32>(Scene.PrevBoneMatrices.size());
        Motion.TrackBonePalette(OwnerKey, Palette, Scene.PrevBoneMatrices);
    }
    SharedPalettesByOwner.emplace(OwnerKey, Slice);
    return Slice;
}

// MasterPose: a part mesh shares its master's pose (palette and transform) when the skeletons match. Returns false
// when the part must not be drawn (incompatible master and no skeleton of its own).
bool ResolveSkinnedPoseOwner(
    RenderExtractContext& Ctx,
    world::EntityId Entity,
    const anim::SkeletalMeshComponent& SkelMesh,
    world::EntityId& PoseOwner,
    const world::TransformComponent*& EffectiveTransform
) {
    if (SkelMesh.MasterPose.IsSet()) {
        const world::EntityId MasterEnt = Ctx.ActiveWorld.Resolve(SkelMesh.MasterPose);
        if (Ctx.ActiveWorld.IsAlive(MasterEnt) && MasterEnt != Entity) {
            const auto* MasterSkelMesh = Ctx.ActiveWorld.TryGet<anim::SkeletalMeshComponent>(MasterEnt);
            const std::string_view MasterSkelPath =
                (MasterSkelMesh != nullptr) ? std::string_view(MasterSkelMesh->SkeletonAssetPath) : std::string_view{};
            bool CompatibleMaster = true;
            if (!SkelMesh.SkeletonAssetPath.empty() && !MasterSkelPath.empty()) {
                CompatibleMaster = Ctx.Assets.ResolveCookedPath(SkelMesh.SkeletonAssetPath) ==
                    Ctx.Assets.ResolveCookedPath(MasterSkelPath);
            } else if (!SkelMesh.MeshAssetPath.empty() && !MasterSkelPath.empty()) {
                CompatibleMaster = IsPartMeshCompatibleWithSkeleton(Ctx.Assets, SkelMesh.MeshAssetPath, MasterSkelPath);
            }
            if (CompatibleMaster) {
                PoseOwner = MasterEnt;
                if (const auto* MasterTransform = Ctx.ActiveWorld.TryGet<world::TransformComponent>(MasterEnt)) {
                    EffectiveTransform = MasterTransform;
                }
            } else {
                const auto* NameComp = Ctx.ActiveWorld.TryGet<world::NameComponent>(Entity);
                PLANA_LOG_WARN(
                    "Runtime",
                    "Rejected MasterPose palette sharing for entity '{}' due to incompatible skeleton",
                    (NameComp != nullptr) ? NameComp->Name : std::string{}
                );
                if (SkelMesh.SkeletonAssetPath.empty()) {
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
    RenderExtractContext& Ctx,
    const ToonLookParams& ToonParams,
    world::EntityId PoseOwner,
    const world::TransformComponent* EffectiveTransform,
    bool& HasFaceFrame,
    core::WorldPos64& FaceCenterWorld,
    core::Vec3& FaceForward,
    core::Vec3& FaceRight,
    f32& FaceRadius
) {
    if (const asset::HumanoidAvatarData* Avatar = Ctx.Anim.FindEntityAvatar(PoseOwner); Avatar != nullptr) {
        const auto ModelMats = Ctx.Anim.FindModelSpaceMatrices(PoseOwner);
        const i32 HeadJoint = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].JointIndex;
        if (HeadJoint >= 0 && std::cmp_less(HeadJoint, ModelMats.size())) {
            const core::Mat4 EntityMatrix =
                glm::mat4_cast(EffectiveTransform->Rotation) * glm::scale(core::Mat4{1.0f}, EffectiveTransform->Scale);
            const core::Mat4 HeadMatrix = EntityMatrix * ModelMats[static_cast<usize>(HeadJoint)];
            // Head joint axes are rig specific (VRM 0.x joints keep their -Z facing local frame),
            // so rotate the character-space bind axes (+Z forward, +X right, +Y up) by the
            // head's rotation delta from its bind pose instead of reading joint axes directly.
            const core::Mat3 BindRot =
                glm::mat3_cast(Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].BindModelRotation);
            core::Mat3 CurrentRot{HeadMatrix};
            for (int Col = 0; Col < 3; ++Col) {
                const f32 ColLen = glm::length(CurrentRot[Col]);
                CurrentRot[Col] = (ColLen > 1e-6f) ? (CurrentRot[Col] / ColLen) : core::Mat3{1.0f}[Col];
            }
            const core::Mat3 BindToCurrent = CurrentRot * glm::transpose(BindRot);
            const core::Vec3 HeadUp = BindToCurrent * core::Vec3{0.0f, 1.0f, 0.0f};
            const f32 UpLen = glm::length(HeadUp);
            const f32 ScaleY = std::max(std::abs(EffectiveTransform->Scale.y), 1e-4f);
            if (UpLen > 1e-6f) {
                const core::Vec3 CenterOffset =
                    core::Vec3{HeadMatrix[3]} + (HeadUp / UpLen) * (ToonParams.Shading.FaceCenterHeightM * ScaleY);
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
    std::span<const anim::ActiveMorphWeightEntry> CurrMorphs,
    std::span<const render::MotionMorphWeight> PrevMorphs,
    bool HasPrevMorphHistory,
    render::RenderObject& Obj
) {
    const auto MorphEntriesMatch = [](const anim::ActiveMorphWeightEntry& Lhs, const render::MotionMorphWeight& Rhs) {
        if (!Lhs.MorphTargetName.empty() || !Rhs.MorphTargetName.empty()) {
            return Lhs.MorphTargetName == Rhs.MorphTargetName;
        }
        return Lhs.MorphTargetIndex == Rhs.MorphTargetIndex;
    };
    const auto StartOff = static_cast<u32>(Scene.MorphChannels.size());
    for (const anim::ActiveMorphWeightEntry& Cm : CurrMorphs) {
        if (!Cm.MeshLogicalPath.empty() && Cm.MeshLogicalPath != MeshPath) {
            continue;
        }
        f32 PrevVal = HasPrevMorphHistory ? 0.0f : Cm.Weight;
        if (HasPrevMorphHistory) {
            for (const render::MotionMorphWeight& Pm : PrevMorphs) {
                if ((Pm.MeshLogicalPath.empty() || Pm.MeshLogicalPath == MeshPath) && MorphEntriesMatch(Cm, Pm)) {
                    PrevVal = Pm.Weight;
                    break;
                }
            }
        }
        Scene.MorphChannels.push_back(
            render::RenderMorphWeight{
                .TargetName = Cm.MorphTargetName,
                .TargetIndex = Cm.MorphTargetIndex,
                .Weight = Cm.Weight,
                .PrevWeight = PrevVal,
            }
        );
    }
    if (HasPrevMorphHistory) {
        for (const render::MotionMorphWeight& Pm : PrevMorphs) {
            if (std::abs(Pm.Weight) <= 1e-4f || (!Pm.MeshLogicalPath.empty() && Pm.MeshLogicalPath != MeshPath)) {
                continue;
            }
            bool StillActive = false;
            for (const anim::ActiveMorphWeightEntry& Cm : CurrMorphs) {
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
                        .PrevWeight = Pm.Weight,
                    }
                );
            }
        }
    }
    Obj.MorphChannelOffset = StartOff;
    Obj.MorphChannelCount = static_cast<u32>(Scene.MorphChannels.size()) - StartOff;
}

// Render objects of one skeletal mesh entity: one per distinct prefab part mesh (or the mesh itself), sharing the
// pose owner's bone palette, morph channels, ragdoll bounds and face frame.
void AppendSkeletalMeshObjects(
    RenderExtractContext& Ctx,
    render::MotionHistoryCache& Motion,
    const ToonLookParams& ToonParams,
    std::unordered_map<u64, SharedBonePaletteSlice>& SharedPalettesByOwner,
    world::EntityId Entity,
    const world::TransformComponent& Transform,
    const anim::SkeletalMeshComponent& SkelMesh
) {
    render::RenderScene& Scene = Ctx.Scene;
    const world::EngineTuningParams& EngineParams = Ctx.EngineParams;
    const bool WaitForAssets = Ctx.WaitForAssets;
    const auto PopulatePrevTransform = [&](render::RenderObject& Obj, u32 SubNodeIndex) {
        Motion.TrackObject(Obj, SubNodeIndex);
    };

    if (!SkelMesh.Visible) {
        return;
    }
    PLANA_PROFILE_SCOPE("Runtime::BuildSkeletalRenderObjects");
    if (SkelMesh.MeshAssetPath.empty()) {
        return;
    }
    Scene.UsePbrPipeline = true;

    world::EntityId PoseOwner = Entity;
    const world::TransformComponent* EffectiveTransform = &Transform;
    if (!ResolveSkinnedPoseOwner(Ctx, Entity, SkelMesh, PoseOwner, EffectiveTransform)) {
        return;
    }

    const SharedBonePaletteSlice SharedPalette = AcquireSharedPalette(Ctx, Motion, SharedPalettesByOwner, PoseOwner);
    const auto CurrMorphs = Ctx.Anim.FindActiveMorphWeights(PoseOwner);
    const u64 PoseKey = PoseOwner.Pack64();
    const std::vector<render::MotionMorphWeight>* PrevMorphHistory = Motion.FindPrevMorphWeights(PoseKey);
    const bool HasPrevMorphHistory = (PrevMorphHistory != nullptr);
    const std::span<const render::MotionMorphWeight> PrevMorphs = HasPrevMorphHistory
        ? std::span<const render::MotionMorphWeight>(*PrevMorphHistory)
        : std::span<const render::MotionMorphWeight>{};
    if (!Motion.HasRecordedMorphWeights(PoseKey)) {
        std::vector<render::MotionMorphWeight> Recorded;
        Recorded.reserve(CurrMorphs.size());
        for (const anim::ActiveMorphWeightEntry& Cm : CurrMorphs) {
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
    if (const auto* Rag = Ctx.ActiveWorld.TryGet<physics::RagdollComponent>(PoseOwner);
        Rag != nullptr && (Rag->IsPhysicsActive() || Rag->IsRecovering())) {
        RagdollBoundsOverride =
            Rag->IsPhysicsActive() ? Rag->CurrentBoundsRadiusM : std::max(1.85f, Rag->CurrentBoundsRadiusM);
    }

    bool HasFaceFrame = false;
    core::WorldPos64 FaceCenterWorld{};
    core::Vec3 FaceForward{0.0f, 0.0f, 1.0f};
    core::Vec3 FaceRight{1.0f, 0.0f, 0.0f};
    f32 FaceRadius = ToonParams.Shading.FaceRadiusM;
    ComputeFaceFrame(
        Ctx,
        ToonParams,
        PoseOwner,
        EffectiveTransform,
        HasFaceFrame,
        FaceCenterWorld,
        FaceForward,
        FaceRight,
        FaceRadius
    );

    u32 PartSubIdx = 0u;
    const auto EmitSkinnedPart = [&](std::string_view MeshPath) {
        if (MeshPath.empty()) {
            return;
        }
        render::RenderObject Obj{};
        Obj.EntityId = Entity.Pack64();
        Obj.CookedMeshPath = std::string(MeshPath);
        Obj.MaterialOverridePath = SkelMesh.MaterialOverridePath;
        Obj.WorldPosition = EffectiveTransform->Position;
        Obj.Rotation = EffectiveTransform->Rotation;
        Obj.Scale = EffectiveTransform->Scale;
        Obj.TintColor = SkelMesh.TintColor;
        Obj.UvScale = SkelMesh.UvScale;
        Obj.CastShadows = SkelMesh.CastShadows;
        Obj.WaitForAssetLoad = WaitForAssets;
        Obj.BoundsRadiusOverride = RagdollBoundsOverride;
        Obj.LodBias = EngineParams.MeshLodBias;
        Obj.ForcedLodLevel = EngineParams.ForceMeshLod;
        Obj.HasFaceFrame = HasFaceFrame;
        Obj.FaceCenterWorld = FaceCenterWorld;
        Obj.FaceForward = FaceForward;
        Obj.FaceRight = FaceRight;
        Obj.FaceRadius = FaceRadius;

        if (SharedPalette.HasPalette) {
            Obj.HasSkinning = true;
            Obj.BonePaletteOffset = SharedPalette.Offset;
            Obj.PrevBonePaletteOffset = SharedPalette.PrevOffset;
            Obj.BoneCount = SharedPalette.Count;
        }

        if (!CurrMorphs.empty() || !PrevMorphs.empty()) {
            AppendSkinnedPartMorphs(Scene, MeshPath, CurrMorphs, PrevMorphs, HasPrevMorphHistory, Obj);
        }

        PopulatePrevTransform(Obj, PartSubIdx++);
        Scene.Objects.push_back(std::move(Obj));
    };

    if (!SkelMesh.MeshAssetPath.empty()) {
        const asset::CookedModelEntry* Prefab = Ctx.Assets.FindModelPrefab(SkelMesh.MeshAssetPath);
        if (Prefab != nullptr && !Prefab->Nodes.empty()) {
            std::vector<std::string_view> EmittedPaths;
            EmittedPaths.reserve(Prefab->Nodes.size());
            for (const asset::CookedModelNodeDesc& Node : Prefab->Nodes) {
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
            EmitSkinnedPart(SkelMesh.MeshAssetPath);
        }
    }
}

// Skeletal meshes (modular characters share one palette per pose owner).
void ExtractSkeletalMeshes(
    RenderExtractContext& Ctx,
    render::MotionHistoryCache& Motion,
    const ToonLookParams& ToonParams
) {
    std::unordered_map<u64, SharedBonePaletteSlice> SharedPalettesByOwner;
    Ctx.ActiveWorld.EachDeterministic<world::TransformComponent, anim::SkeletalMeshComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Transform,
            const anim::SkeletalMeshComponent& SkelMesh) {
            AppendSkeletalMeshObjects(Ctx, Motion, ToonParams, SharedPalettesByOwner, Entity, Transform, SkelMesh);
        }
    );
}

// Physics / skeleton / origin-axes debug draw plus the world's queued debug lines, as camera-relative segments.
void AppendDebugLines(RenderExtractContext& Ctx, physics::PhysicsWorld& Physics, const RenderExtractOptions& Options) {
    render::RenderScene& Scene = Ctx.Scene;
    const world::EngineTuningParams& EngineParams = Ctx.EngineParams;

    if (EngineParams.DrawPhysicsColliders || EngineParams.DrawPhysicsContacts || EngineParams.DrawPhysicsVelocities ||
        EngineParams.DrawPhysicsConstraints) {
        physics::PhysicsDebugDrawSettings PhysDbg{};
        PhysDbg.DrawColliders = EngineParams.DrawPhysicsColliders;
        PhysDbg.DrawContacts = EngineParams.DrawPhysicsContacts;
        PhysDbg.DrawVelocities = EngineParams.DrawPhysicsVelocities;
        PhysDbg.DrawConstraints = EngineParams.DrawPhysicsConstraints;
        Physics.EmitDebugDraw(Ctx.ActiveWorld, Ctx.ActiveWorld.GetDebugDraw(), Scene.Camera.WorldOrigin, PhysDbg);
    }

    if (EngineParams.DrawHumanoidSkeleton) {
        EmitHumanoidSkeletonDebugDraw(Ctx.ActiveWorld, Ctx.Anim, Ctx.Assets);
    }

    if (EngineParams.DrawWorldOriginAxes && !Scene.Objects.empty()) {
        world::DebugDrawBuffer TempAxes;
        TempAxes.AddWorldAxes(core::WorldPos64{0.0, 0.05, 0.0}, 1.5f, true, 1);
        for (const world::DebugLineCommand& Cmd : TempAxes.GetLines()) {
            Scene.DebugLines.push_back(
                render::DebugLineSegment{
                    .CameraRelativeStart = Cmd.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
                    .CameraRelativeEnd = Cmd.End.ToCameraRelative(Scene.Camera.WorldOrigin),
                    .Color = Cmd.Color,
                    .DepthTest = Cmd.DepthTest,
                }
            );
        }
    }

    const auto RawDebugLines = Ctx.ActiveWorld.GetDebugDraw().GetLines();
    Scene.DebugLines.reserve(Scene.DebugLines.size() + RawDebugLines.size());
    for (const world::DebugLineCommand& Cmd : RawDebugLines) {
        Scene.DebugLines.push_back(
            render::DebugLineSegment{
                .CameraRelativeStart = Cmd.Start.ToCameraRelative(Scene.Camera.WorldOrigin),
                .CameraRelativeEnd = Cmd.End.ToCameraRelative(Scene.Camera.WorldOrigin),
                .Color = Cmd.Color,
                .DepthTest = Cmd.DepthTest,
            }
        );
    }

    if (Options.AgeDebugPrimitives) {
        Ctx.ActiveWorld.GetDebugDraw().EndFrame();
    }
}

}  // namespace

render::RenderScene Runtime::BuildWorldRenderScene(const RenderExtractOptions& Options) {
    const bool WaitForAssets = Options.WaitForAssets;
    PLANA_PROFILE_SCOPE("Runtime::BuildWorldRenderScene");
    Self->ActiveWorld.SyncTransforms();

    const world::EngineTuningParams& EngineParams = Self->Tuning.GetEngineParams();

    render::RenderScene Scene{};
    Scene.FrameIndex = Self->Stats.FramesExecuted;
    Scene.SimTick = Self->Stats.SimTicksExecuted;
    Scene.DeltaSeconds = static_cast<f32>(Self->Config.FixedTimestepSeconds);
    Scene.UsePbrPipeline = EngineParams.EnablePbrPipeline;
    Scene.PostProcess.ToneMapper = ToRenderToneMapper(EngineParams.ToneMapper);
    Scene.PostProcess.AntiAliasing = ToRenderAntiAliasing(EngineParams.AntiAliasing);
    Scene.PostProcess.AutoExposureEnabled = EngineParams.AutoExposureEnabled;
    Scene.PostProcess.ExposureCompensationEv = EngineParams.ExposureCompensationEv;
    Scene.PostProcess.AutoExposureMinCompensationEv = EngineParams.AutoExposureMinCompensationEv;
    Scene.PostProcess.AutoExposureMaxCompensationEv = EngineParams.AutoExposureMaxCompensationEv;
    Scene.PostProcess.AdaptationSpeed = EngineParams.ExposureAdaptationSpeed;
    Scene.PostProcess.GpuCullingEnabled = EngineParams.GpuCullingEnabled;
    Scene.PostProcess.DebugViewMode = ToRenderDebugView(EngineParams.RenderDebugView);
    Scene.MaterialOverrides = Self->MaterialOverrides;

    if (Self->RendererLayer != nullptr && Self->RendererLayer->GetViewportHeight() > 0) {
        Scene.Camera.AspectRatio = static_cast<f32>(Self->RendererLayer->GetViewportWidth()) /
            static_cast<f32>(Self->RendererLayer->GetViewportHeight());
    } else if (Self->PlatformLayer.GetWindowHeight() > 0) {
        Scene.Camera.AspectRatio = static_cast<f32>(Self->PlatformLayer.GetWindowWidth()) /
            static_cast<f32>(Self->PlatformLayer.GetWindowHeight());
    }
    RenderExtractContext Ctx{
        .ActiveWorld = Self->ActiveWorld,
        .Assets = Self->Assets,
        .Anim = Self->Anim,
        .EngineParams = EngineParams,
        .WaitForAssets = WaitForAssets,
        .Scene = Scene,
    };

    bool FoundPrimaryCamera = false;
    bool FoundAnyCamera = false;
    // Physical light units (ARCHITECTURE 3.3): lux / lumens / nits are pre-exposed with the active camera's EV100
    // here, so the renderer receives display-range values (no camera = the CameraComponent default EV100).
    Scene.PostProcess.CameraExposureEv100 = world::CameraComponent{}.ExposureEv100;
    f32 Exposure = world::light_units::ExposureFromEv100(Scene.PostProcess.CameraExposureEv100);
    Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Transform, const world::CameraComponent& Cam) {
            if (FoundPrimaryCamera) {
                return;
            }
            if (Cam.Primary || !FoundAnyCamera) {
                Scene.CameraCutKey = MakeCameraCutKey(Entity, Cam.CutSerial);
                Scene.Camera.WorldOrigin = Transform.Position;
                Scene.Camera.Forward = Transform.GetForward();
                Scene.Camera.Up = Transform.GetUp();
                Scene.Camera.FovYRadians =
                    core::ToRadians(std::clamp(Cam.FovYDegrees, core::Degrees{5.0f}, core::Degrees{150.0f})).Value;
                Scene.Camera.NearPlane = std::max(0.01f, Cam.NearPlane);
                Scene.Camera.FarPlane = std::max(Scene.Camera.NearPlane + 1.0f, Cam.FarPlane);

                // Lens / focus: smoothed tracking distance when evaluated, else the raw target or
                // manual distance (first frame, direct captures).
                f32 FocusDistance = Cam.FocusDistanceM;
                if (Cam.FocusMode == world::CameraFocusMode::TrackTarget) {
                    if (Cam.CurrentFocusDistanceM > 0.0f) {
                        FocusDistance = Cam.CurrentFocusDistanceM;
                    } else {
                        (void)ComputeCameraFocusTargetDistance(Transform, Cam, FocusDistance);
                    }
                }
                Scene.PostProcess.DepthOfField.FocusDistanceM = std::max(0.05f, FocusDistance);
                Scene.PostProcess.DepthOfField.ApertureFStop = std::clamp(Cam.ApertureFStop, 0.5f, 64.0f);
                Scene.PostProcess.DepthOfField.SensorHeightMm = std::clamp(Cam.SensorHeightMm, 4.0f, 100.0f);
                Scene.PostProcess.CameraExposureEv100 = std::clamp(Cam.ExposureEv100, -10.0f, 30.0f);
                Exposure = world::light_units::ExposureFromEv100(Scene.PostProcess.CameraExposureEv100);
                FoundAnyCamera = true;
                if (Cam.Primary) {
                    FoundPrimaryCamera = true;
                }
            }
        }
    );

    ExtractLights(Ctx, Exposure);

    Scene.Environment.IblIntensity =
        world::EnvironmentComponent{}.SkyLuminanceNits * Exposure * EngineParams.AmbientIntensity;
    bool FoundEnvironment = false;
    std::string ToonProfileName;
    std::string PostProcessProfileName;
    std::string FogProfileName;
    Self->ActiveWorld.EachDeterministic<world::EnvironmentComponent>([&](world::EntityId /*Entity*/,
                                                                         const world::EnvironmentComponent& Env) {
        if (!FoundEnvironment) {
            ToonProfileName = Env.ToonProfile;
            PostProcessProfileName = Env.PostProcessProfile;
            FogProfileName = Env.FogProfile;
            Scene.Environment.SkyZenithColor = Env.SkyZenithColor;
            Scene.Environment.SkyHorizonColor = Env.SkyHorizonColor;
            Scene.Environment.GroundColor = Env.GroundColor;
            Scene.Environment.IblIntensity = Env.SkyLuminanceNits * Exposure * EngineParams.AmbientIntensity;
            Scene.UsePbrPipeline = true;
            FoundEnvironment = true;
        }
    });

    // Look profiles: Toon character shading + cinematic post-processing ("toon" / "postprocess"
    // tuning domains, zero-restart Hot Reload).
    const ToonLookParams& ToonParams = Self->ToonLook.GetProfile(ToonProfileName);
    Scene.Toon = ToonParams.ToRenderSettings(Self->ToonLook.GetRevision());
    const PostProcessLookParams& PostParams = Self->PostProcessLook.GetProfile(PostProcessProfileName);
    PostParams.ApplyTo(Scene.PostProcess);
    Self->LookLutCache
        .Resolve(Self->Vfs, PostParams, Self->PostProcessLook.GetRevision(), Scene.PostProcess.ColorGrading);
    // Volumetric fog ("environment" tuning domain).
    Self->EnvironmentLook.GetProfile(FogProfileName).ApplyTo(Scene.Volumetrics);

    render::MotionHistoryCache& Motion = Self->MotionHistory;
    Motion.BeginExtraction();

    ExtractStaticMeshes(Ctx, Motion);
    ExtractSkeletalMeshes(Ctx, Motion, ToonParams);

    if (Options.CommitMotionHistory) {
        Motion.Commit();
    }

    AppendDebugLines(Ctx, Self->Physics, Options);
    return Scene;
}

}  // namespace plana::runtime
