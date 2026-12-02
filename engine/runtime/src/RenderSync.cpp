// RenderSync: extracts the world into a render::RenderScene (Runtime::BuildWorldRenderScene).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <nlohmann/json.hpp>
#include <thread>

#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

namespace {

render::RenderMeshKind ToRenderMeshKind(world::PrimitiveShape Shape) noexcept {
    switch (Shape) {
        case world::PrimitiveShape::Sphere:
            return render::RenderMeshKind::Sphere;
        case world::PrimitiveShape::Plane:
            return render::RenderMeshKind::Plane;
        case world::PrimitiveShape::Box:
        default:
            return render::RenderMeshKind::Box;
    }
}

render::RenderShadingOverride ToRenderShadingOverride(world::ShadingModelOverride Override) noexcept {
    switch (Override) {
        case world::ShadingModelOverride::LitPbr:
            return render::RenderShadingOverride::LitPbr;
        case world::ShadingModelOverride::Unlit:
            return render::RenderShadingOverride::Unlit;
        case world::ShadingModelOverride::Toon:
            return render::RenderShadingOverride::Toon;
        case world::ShadingModelOverride::FromMaterial:
        default:
            return render::RenderShadingOverride::FromMaterial;
    }
}

render::ToneMapOperator ToRenderToneMapper(world::TuningToneMapper Mapper) noexcept {
    switch (Mapper) {
        case world::TuningToneMapper::Agx:
            return render::ToneMapOperator::Agx;
        case world::TuningToneMapper::Gt:
            return render::ToneMapOperator::Gt;
        case world::TuningToneMapper::Neutral:
            return render::ToneMapOperator::Neutral;
        case world::TuningToneMapper::Aces:
        default:
            return render::ToneMapOperator::Aces;
    }
}

render::AntiAliasingMode ToRenderAntiAliasing(world::TuningAntiAliasing Mode) noexcept {
    switch (Mode) {
        case world::TuningAntiAliasing::None:
            return render::AntiAliasingMode::None;
        case world::TuningAntiAliasing::Taa:
            return render::AntiAliasingMode::Taa;
        case world::TuningAntiAliasing::Fxaa:
        default:
            return render::AntiAliasingMode::Fxaa;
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
    Scene.Environment.IblIntensity = EngineParams.AmbientIntensity;
    Scene.PostProcess.ToneMapper = ToRenderToneMapper(EngineParams.ToneMapper);
    Scene.PostProcess.AntiAliasing = ToRenderAntiAliasing(EngineParams.AntiAliasing);
    Scene.PostProcess.AutoExposureEnabled = EngineParams.AutoExposureEnabled;
    Scene.PostProcess.ManualExposureEv = EngineParams.ManualExposureEv;
    Scene.PostProcess.AdaptationSpeed = EngineParams.ExposureAdaptationSpeed;
    Scene.PostProcess.GpuCullingEnabled = EngineParams.GpuCullingEnabled;
    Scene.PostProcess.DebugViewMode = static_cast<u32>(EngineParams.RenderDebugView);

    if (Self->RendererLayer != nullptr && Self->RendererLayer->GetViewportHeight() > 0) {
        Scene.Camera.AspectRatio = static_cast<f32>(Self->RendererLayer->GetViewportWidth()) /
            static_cast<f32>(Self->RendererLayer->GetViewportHeight());
    } else if (Self->PlatformLayer.GetWindowHeight() > 0) {
        Scene.Camera.AspectRatio = static_cast<f32>(Self->PlatformLayer.GetWindowWidth()) /
            static_cast<f32>(Self->PlatformLayer.GetWindowHeight());
    }

    bool FoundPrimaryCamera = false;
    bool FoundAnyCamera = false;
    Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId /*Entity*/, const world::TransformComponent& Trans, const world::CameraComponent& Cam) {
            if (FoundPrimaryCamera) {
                return;
            }
            if (Cam.Primary || !FoundAnyCamera) {
                Scene.Camera.WorldOrigin = Trans.Position;
                Scene.Camera.Forward = Trans.GetForward();
                Scene.Camera.Up = Trans.GetUp();
                Scene.Camera.FovYRadians = glm::radians(std::clamp(Cam.FovYDegrees, 5.0f, 150.0f));
                Scene.Camera.NearPlane = std::max(0.01f, Cam.NearPlane);
                Scene.Camera.FarPlane = std::max(Scene.Camera.NearPlane + 1.0f, Cam.FarPlane);

                // Lens / focus: smoothed tracking distance when evaluated, else the raw target or
                // manual distance (first frame, direct captures).
                f32 FocusDistance = Cam.FocusDistanceM;
                if (Cam.FocusMode == world::CameraFocusMode::TrackTarget) {
                    if (Cam.CurrentFocusDistanceM > 0.0f) {
                        FocusDistance = Cam.CurrentFocusDistanceM;
                    } else {
                        (void)ComputeCameraFocusTargetDistance(Trans, Cam, FocusDistance);
                    }
                }
                Scene.PostProcess.DepthOfField.FocusDistanceM = std::max(0.05f, FocusDistance);
                Scene.PostProcess.DepthOfField.ApertureFStop = std::clamp(Cam.ApertureFStop, 0.5f, 64.0f);
                Scene.PostProcess.DepthOfField.SensorHeightMm = std::clamp(Cam.SensorHeightMm, 4.0f, 100.0f);
                FoundAnyCamera = true;
                if (Cam.Primary) {
                    FoundPrimaryCamera = true;
                }
            }
        }
    );

    bool FoundSun = false;
    Self->ActiveWorld.EachDeterministic<world::DirectionalLightComponent>(
        [&](world::EntityId /*Entity*/, const world::DirectionalLightComponent& Light) {
            if (!FoundSun && glm::dot(Light.SunDirection, Light.SunDirection) > 1e-8f) {
                Scene.SunDirection = glm::normalize(Light.SunDirection);
                Scene.Environment.SunColor = Light.Color;
                Scene.Environment.SunIntensity = Light.Intensity;
                FoundSun = true;
            }
        }
    );

    // M7 local lights (deterministic entity order; disabled or zero-range lights are skipped).
    Scene.LocalLightSettings.MaxShadowedLights = static_cast<u32>(std::clamp(EngineParams.LocalShadowMaxLights, 0, 8));
    Scene.LocalLightSettings.ShadowAtlasResolution =
        static_cast<u32>(std::clamp(EngineParams.LocalShadowAtlasResolution, 512, 8192));
    Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::PointLightComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Trans, const world::PointLightComponent& Light) {
            if (!Light.Enabled || !(Light.RangeM > 0.0f) || !(Light.Intensity > 0.0f)) {
                return;
            }
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Point,
                    .WorldPosition = Trans.Position,
                    .Direction = Trans.GetForward(),
                    .Color = Light.Color,
                    .Intensity = Light.Intensity,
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
    Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::SpotLightComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Trans, const world::SpotLightComponent& Light) {
            if (!Light.Enabled || !(Light.RangeM > 0.0f) || !(Light.Intensity > 0.0f)) {
                return;
            }
            const f32 Outer = glm::radians(std::clamp(Light.OuterConeDeg, 0.5f, 89.0f));
            const f32 Inner = std::min(glm::radians(std::max(Light.InnerConeDeg, 0.0f)), Outer);
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Spot,
                    .WorldPosition = Trans.Position,
                    .Direction = Trans.GetForward(),
                    .Color = Light.Color,
                    .Intensity = Light.Intensity,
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
            Scene.Environment.IblIntensity = Env.IblIntensity * EngineParams.AmbientIntensity;
            Scene.Environment.ShadowMaxDistance = Env.ShadowMaxDistance;
            Scene.Environment.ShadowNormalBias = Env.ShadowNormalBias;
            Scene.Environment.ShadowCascadeCount = Env.ShadowCascadeCount;
            Scene.Environment.ShadowMapResolution = Env.ShadowMapResolution;
            Scene.UsePbrPipeline = true;
            FoundEnvironment = true;
        }
    });

    // M6 look profiles: Toon character shading + cinematic post-processing ("toon" / "postprocess"
    // tuning domains, zero-restart Hot Reload).
    const ToonLookParams& ToonParams = Self->ToonLook.GetProfile(ToonProfileName);
    Scene.Toon = ToonParams.ToRenderSettings(Self->ToonLook.GetRevision());
    const PostProcessLookParams& PostParams = Self->PostProcessLook.GetProfile(PostProcessProfileName);
    PostParams.ApplyTo(Scene.PostProcess);
    Self->LookLutCache
        .Resolve(Self->Vfs, PostParams, Self->PostProcessLook.GetRevision(), Scene.PostProcess.ColorGrading);
    // M7 volumetric fog ("environment" tuning domain).
    Self->EnvironmentLook.GetProfile(FogProfileName).ApplyTo(Scene.Volumetrics);

    render::MotionHistoryCache& Motion = Self->MotionHistory;
    Motion.BeginExtraction();
    const auto PopulatePrevTransform = [&](render::RenderObject& Obj, u32 SubNodeIndex) {
        Motion.TrackObject(Obj, SubNodeIndex);
    };

    Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::ProceduralMeshComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Trans,
            const world::ProceduralMeshComponent& Mesh) {
            if (!Mesh.Visible) {
                return;
            }

            render::RenderObject Obj{};
            Obj.EntityId = Entity.Pack64();
            Obj.MeshKind = ToRenderMeshKind(Mesh.Shape);
            Obj.WorldPosition = Trans.Position;
            Obj.Rotation = Trans.Rotation;
            Obj.Scale = Trans.Scale;
            Obj.TintColor = Mesh.TintColor;
            Obj.UvScale = Mesh.UvScale;
            Obj.UseBindlessChecker = Mesh.UseCheckerTexture;
            PopulatePrevTransform(Obj, 0u);
            Scene.Objects.push_back(std::move(Obj));

            if (Mesh.WireframeDebug) {
                world::DebugDrawBuffer TempWire;
                TempWire.AddWireBox(
                    Trans.Position,
                    Trans.Scale * 0.5f,
                    Trans.Rotation,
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
        }
    );

    Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::StaticMeshComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Trans, const world::StaticMeshComponent& Mesh) {
            if (!Mesh.Visible || Mesh.MeshAssetPath.empty()) {
                return;
            }
            Scene.UsePbrPipeline = true;

            const asset::CookedModelEntry* Prefab = Self->Assets.FindModelPrefab(Mesh.MeshAssetPath);
            if (Prefab != nullptr && !Prefab->Nodes.empty()) {
                u32 SubNodeIdx = 1u;
                for (const asset::CookedModelNodeDesc& Node : Prefab->Nodes) {
                    if (Node.MeshLogicalPath.empty()) {
                        ++SubNodeIdx;
                        continue;
                    }
                    render::RenderObject Obj{};
                    Obj.EntityId = Entity.Pack64();
                    Obj.CookedMeshPath = Node.MeshLogicalPath;
                    Obj.MaterialOverridePath = Mesh.MaterialOverridePath;
                    Obj.WorldPosition = Trans.Position;
                    Obj.Rotation = Trans.Rotation;
                    Obj.Scale = Trans.Scale;
                    Obj.HasLocalMatrix = true;
                    Obj.LocalMatrix = Node.LocalToModel;
                    Obj.TintColor = Mesh.TintColor;
                    Obj.UvScale = Mesh.UvScale;
                    Obj.CastShadows = Mesh.CastShadows;
                    Obj.WaitForAssetLoad = WaitForAssets;
                    Obj.LodBias = EngineParams.MeshLodBias;
                    Obj.ForcedLodLevel = EngineParams.ForceMeshLod;
                    Obj.ShadingOverride = ToRenderShadingOverride(Mesh.ShadingOverride);
                    PopulatePrevTransform(Obj, SubNodeIdx++);
                    Scene.Objects.push_back(std::move(Obj));
                }
                return;
            }

            render::RenderObject Obj{};
            Obj.EntityId = Entity.Pack64();
            Obj.CookedMeshPath = Mesh.MeshAssetPath;
            Obj.MaterialOverridePath = Mesh.MaterialOverridePath;
            Obj.WorldPosition = Trans.Position;
            Obj.Rotation = Trans.Rotation;
            Obj.Scale = Trans.Scale;
            Obj.TintColor = Mesh.TintColor;
            Obj.UvScale = Mesh.UvScale;
            Obj.CastShadows = Mesh.CastShadows;
            Obj.WaitForAssetLoad = WaitForAssets;
            Obj.LodBias = EngineParams.MeshLodBias;
            Obj.ForcedLodLevel = EngineParams.ForceMeshLod;
            Obj.ShadingOverride = ToRenderShadingOverride(Mesh.ShadingOverride);
            PopulatePrevTransform(Obj, 0u);
            Scene.Objects.push_back(std::move(Obj));
        }
    );

    struct SharedBonePaletteSlice {
        bool HasPalette = false;
        u32 Offset = 0;
        u32 PrevOffset = 0;
        u32 Count = 0;
    };
    std::unordered_map<u64, SharedBonePaletteSlice> SharedPalettesByOwner;

    const auto AcquireSharedPalette = [&](world::EntityId OwnerEnt) -> SharedBonePaletteSlice {
        const u64 OwnerKey = OwnerEnt.Pack64();
        if (const auto Found = SharedPalettesByOwner.find(OwnerKey); Found != SharedPalettesByOwner.end()) {
            return Found->second;
        }
        SharedBonePaletteSlice Slice{};
        const auto Palette = Self->Anim.FindSkinningPalette(OwnerEnt);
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
    };

    Self->ActiveWorld.EachDeterministic<world::TransformComponent, anim::SkeletalMeshComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& Trans,
            const anim::SkeletalMeshComponent& SkelMesh) {
            if (!SkelMesh.Visible) {
                return;
            }
            PLANA_PROFILE_SCOPE("Runtime::BuildSkeletalRenderObjects");
            const auto* Modular = Self->ActiveWorld.TryGet<anim::ModularCharacterComponent>(Entity);
            const bool HasModularSlots =
                (Modular != nullptr && Modular->Enabled &&
                 (!Modular->HeadMeshPath.empty() || !Modular->HairMeshPath.empty() || !Modular->TopMeshPath.empty() ||
                  !Modular->BottomMeshPath.empty() || !Modular->ShoesMeshPath.empty() ||
                  !Modular->AccessoryMeshPath.empty()));
            if (SkelMesh.MeshAssetPath.empty() && !HasModularSlots) {
                return;
            }
            Scene.UsePbrPipeline = true;

            world::EntityId PoseOwner = Entity;
            const world::TransformComponent* EffectiveTrans = &Trans;
            std::string_view OwnerSkeletonPath = SkelMesh.SkeletonAssetPath;
            if (SkelMesh.MasterPoseEntityUuid.IsValid()) {
                const world::EntityId MasterEnt = Self->ActiveWorld.FindEntityByUuid(SkelMesh.MasterPoseEntityUuid);
                if (Self->ActiveWorld.IsAlive(MasterEnt) && MasterEnt != Entity) {
                    const auto* MasterSkelMesh = Self->ActiveWorld.TryGet<anim::SkeletalMeshComponent>(MasterEnt);
                    const std::string_view MasterSkelPath = (MasterSkelMesh != nullptr)
                        ? std::string_view(MasterSkelMesh->SkeletonAssetPath)
                        : std::string_view{};
                    bool CompatibleMaster = true;
                    if (!SkelMesh.SkeletonAssetPath.empty() && !MasterSkelPath.empty()) {
                        CompatibleMaster = Self->Assets.ResolveCookedPath(SkelMesh.SkeletonAssetPath) ==
                            Self->Assets.ResolveCookedPath(MasterSkelPath);
                    } else if (!SkelMesh.MeshAssetPath.empty() && !MasterSkelPath.empty()) {
                        CompatibleMaster =
                            IsPartMeshCompatibleWithSkeleton(Self->Assets, SkelMesh.MeshAssetPath, MasterSkelPath);
                    }
                    if (CompatibleMaster) {
                        PoseOwner = MasterEnt;
                        OwnerSkeletonPath = MasterSkelPath;
                        if (const auto* MasterTrans = Self->ActiveWorld.TryGet<world::TransformComponent>(MasterEnt)) {
                            EffectiveTrans = MasterTrans;
                        }
                    } else {
                        const auto* NameComp = Self->ActiveWorld.TryGet<world::NameComponent>(Entity);
                        PLANA_LOG_WARN(
                            "Runtime",
                            "Rejected MasterPose palette sharing for entity '{}' due to incompatible skeleton",
                            (NameComp != nullptr) ? NameComp->Name : std::string{}
                        );
                        if (SkelMesh.SkeletonAssetPath.empty()) {
                            return;
                        }
                    }
                }
            }

            const SharedBonePaletteSlice SharedPalette = AcquireSharedPalette(PoseOwner);
            const auto CurrMorphs = Self->Anim.FindActiveMorphWeights(PoseOwner);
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
            if (const auto* Rag = Self->ActiveWorld.TryGet<physics::RagdollComponent>(PoseOwner);
                Rag != nullptr && (Rag->IsPhysicsActive() || Rag->IsRecovering())) {
                RagdollBoundsOverride =
                    Rag->IsPhysicsActive() ? Rag->CurrentBoundsRadiusM : std::max(1.85f, Rag->CurrentBoundsRadiusM);
            }

            // Head frame for ToonFace SDF shadows / spherical normals / eye see-through: humanoid head
            // bone model matrix (+Z = face forward, +X = face right) lifted to the face center.
            bool HasFaceFrame = false;
            core::WorldPos64 FaceCenterWorld{};
            core::Vec3 FaceForward{0.0f, 0.0f, 1.0f};
            core::Vec3 FaceRight{1.0f, 0.0f, 0.0f};
            f32 FaceRadius = ToonParams.FaceRadiusM;
            if (const asset::HumanoidAvatarData* Avatar = Self->Anim.FindEntityAvatar(PoseOwner); Avatar != nullptr) {
                const auto ModelMats = Self->Anim.FindModelSpaceMatrices(PoseOwner);
                const i32 HeadJoint = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].JointIndex;
                if (HeadJoint >= 0 && std::cmp_less(HeadJoint, ModelMats.size())) {
                    const core::Mat4 EntityMat =
                        glm::mat4_cast(EffectiveTrans->Rotation) * glm::scale(core::Mat4{1.0f}, EffectiveTrans->Scale);
                    const core::Mat4 HeadMat = EntityMat * ModelMats[static_cast<usize>(HeadJoint)];
                    // Head joint axes are rig specific (VRM 0.x joints keep their -Z facing local frame),
                    // so rotate the character-space bind axes (+Z forward, +X right, +Y up) by the
                    // head's rotation delta from its bind pose instead of reading joint axes directly.
                    const core::Mat3 BindRot = glm::mat3_cast(
                        Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].BindModelRotation
                    );
                    core::Mat3 CurrentRot{HeadMat};
                    for (int Col = 0; Col < 3; ++Col) {
                        const f32 ColLen = glm::length(CurrentRot[Col]);
                        CurrentRot[Col] = (ColLen > 1e-6f) ? (CurrentRot[Col] / ColLen) : core::Mat3{1.0f}[Col];
                    }
                    const core::Mat3 BindToCurrent = CurrentRot * glm::transpose(BindRot);
                    const core::Vec3 HeadUp = BindToCurrent * core::Vec3{0.0f, 1.0f, 0.0f};
                    const f32 UpLen = glm::length(HeadUp);
                    const f32 ScaleY = std::max(std::abs(EffectiveTrans->Scale.y), 1e-4f);
                    if (UpLen > 1e-6f) {
                        const core::Vec3 CenterOffset =
                            core::Vec3{HeadMat[3]} + (HeadUp / UpLen) * (ToonParams.FaceCenterHeightM * ScaleY);
                        FaceCenterWorld = EffectiveTrans->Position;
                        FaceCenterWorld.X += static_cast<f64>(CenterOffset.x);
                        FaceCenterWorld.Y += static_cast<f64>(CenterOffset.y);
                        FaceCenterWorld.Z += static_cast<f64>(CenterOffset.z);
                        FaceForward = BindToCurrent * core::Vec3{0.0f, 0.0f, 1.0f};
                        FaceRight = BindToCurrent * core::Vec3{1.0f, 0.0f, 0.0f};
                        FaceRadius = ToonParams.FaceRadiusM * ScaleY;
                        HasFaceFrame = true;
                    }
                }
            }

            u32 PartSubIdx = 0u;
            const auto EmitSkinnedPart = [&](std::string_view MeshPath, bool CheckModularCompat) {
                if (MeshPath.empty()) {
                    return;
                }
                if (CheckModularCompat && !OwnerSkeletonPath.empty() &&
                    !IsPartMeshCompatibleWithSkeleton(Self->Assets, MeshPath, OwnerSkeletonPath)) {
                    const auto* NameComp = Self->ActiveWorld.TryGet<world::NameComponent>(Entity);
                    PLANA_LOG_WARN(
                        "Runtime",
                        "Rejected modular part mesh '{}' on entity '{}': skeleton incompatible with '{}'",
                        MeshPath,
                        (NameComp != nullptr) ? NameComp->Name : std::string{},
                        OwnerSkeletonPath
                    );
                    return;
                }
                render::RenderObject Obj{};
                Obj.EntityId = Entity.Pack64();
                Obj.CookedMeshPath = std::string(MeshPath);
                Obj.MaterialOverridePath = SkelMesh.MaterialOverridePath;
                Obj.WorldPosition = EffectiveTrans->Position;
                Obj.Rotation = EffectiveTrans->Rotation;
                Obj.Scale = EffectiveTrans->Scale;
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
                    const auto MorphEntriesMatch = [](const anim::ActiveMorphWeightEntry& Lhs,
                                                      const render::MotionMorphWeight& Rhs) {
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
                                if ((Pm.MeshLogicalPath.empty() || Pm.MeshLogicalPath == MeshPath) &&
                                    MorphEntriesMatch(Cm, Pm)) {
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
                            if (std::abs(Pm.Weight) <= 1e-4f ||
                                (!Pm.MeshLogicalPath.empty() && Pm.MeshLogicalPath != MeshPath)) {
                                continue;
                            }
                            bool StillActive = false;
                            for (const anim::ActiveMorphWeightEntry& Cm : CurrMorphs) {
                                if ((Cm.MeshLogicalPath.empty() || Cm.MeshLogicalPath == MeshPath) &&
                                    MorphEntriesMatch(Cm, Pm)) {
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

                PopulatePrevTransform(Obj, PartSubIdx++);
                Scene.Objects.push_back(std::move(Obj));
            };

            if (!SkelMesh.MeshAssetPath.empty()) {
                const asset::CookedModelEntry* Prefab = Self->Assets.FindModelPrefab(SkelMesh.MeshAssetPath);
                if (Prefab != nullptr && !Prefab->Nodes.empty()) {
                    std::vector<std::string_view> EmittedPaths;
                    EmittedPaths.reserve(Prefab->Nodes.size());
                    for (const asset::CookedModelNodeDesc& Node : Prefab->Nodes) {
                        if (Node.MeshLogicalPath.empty()) {
                            continue;
                        }
                        if (std::ranges::find(EmittedPaths, std::string_view(Node.MeshLogicalPath)) !=
                            EmittedPaths.end()) {
                            continue;
                        }
                        EmittedPaths.push_back(Node.MeshLogicalPath);
                        EmitSkinnedPart(Node.MeshLogicalPath, false);
                    }
                } else {
                    EmitSkinnedPart(SkelMesh.MeshAssetPath, false);
                }
            }

            if (HasModularSlots) {
                EmitSkinnedPart(Modular->HeadMeshPath, true);
                EmitSkinnedPart(Modular->HairMeshPath, true);
                EmitSkinnedPart(Modular->TopMeshPath, true);
                EmitSkinnedPart(Modular->BottomMeshPath, true);
                EmitSkinnedPart(Modular->ShoesMeshPath, true);
                EmitSkinnedPart(Modular->AccessoryMeshPath, true);
            }
        }
    );

    if (Options.CommitMotionHistory) {
        Motion.Commit();
    }

    if (EngineParams.DrawPhysicsColliders || EngineParams.DrawPhysicsContacts || EngineParams.DrawPhysicsVelocities ||
        EngineParams.DrawPhysicsConstraints) {
        physics::PhysicsDebugDrawSettings PhysDbg{};
        PhysDbg.DrawColliders = EngineParams.DrawPhysicsColliders;
        PhysDbg.DrawContacts = EngineParams.DrawPhysicsContacts;
        PhysDbg.DrawVelocities = EngineParams.DrawPhysicsVelocities;
        PhysDbg.DrawConstraints = EngineParams.DrawPhysicsConstraints;
        Self->Physics
            .EmitDebugDraw(Self->ActiveWorld, Self->ActiveWorld.GetDebugDraw(), Scene.Camera.WorldOrigin, PhysDbg);
    }

    if (EngineParams.DrawHumanoidSkeleton) {
        EmitHumanoidSkeletonDebugDraw(Self->ActiveWorld, Self->Anim, Self->Assets);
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

    const auto RawDebugLines = Self->ActiveWorld.GetDebugDraw().GetLines();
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
        Self->ActiveWorld.GetDebugDraw().EndFrame();
    }
    return Scene;
}

}  // namespace plana::runtime
