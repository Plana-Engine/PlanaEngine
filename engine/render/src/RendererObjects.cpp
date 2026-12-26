#include <limits>

#include "RendererState.h"

namespace plana::render {

namespace {

f32 LargestScale(const core::Mat4& Model) {
    const f32 ScaleX = glm::length(core::Vec3{Model[0]});
    const f32 ScaleY = glm::length(core::Vec3{Model[1]});
    const f32 ScaleZ = glm::length(core::Vec3{Model[2]});
    return std::max({ScaleX, ScaleY, ScaleZ, 0.001f});
}

struct ObjectFrame {
    core::Mat4 CameraRelativeModel{1.0f};
    core::Mat4 PreviousCameraRelativeModel{1.0f};
    core::Mat4 CopyLocalModel{1.0f};
    core::Vec3 RootCameraRelative{0.0f};
    f32 MaxScale = 0.0f;
    MeshWinding Winding = MeshWinding::AsCooked;
};

ObjectFrame MakeObjectFrame(
    const RenderObject& Object,
    const core::WorldPosition64& CameraOrigin,
    const core::WorldPosition64& PreviousCameraOrigin
) {
    ObjectFrame Frame;
    Frame.CameraRelativeModel = Object.BuildCameraRelativeModelMatrix(CameraOrigin);
    Frame.PreviousCameraRelativeModel = Object.BuildPreviousCameraRelativeModelMatrix(PreviousCameraOrigin);
    const bool Mirrored = glm::determinant(core::Mat3{Frame.CameraRelativeModel}) < 0.0f;
    if (Object.MeshCopiesIndex && Object.HasLocalMatrix) {
        const core::Mat4 OutOfLocal = glm::inverse(Object.LocalMatrix);
        Frame.CameraRelativeModel *= OutOfLocal;
        Frame.PreviousCameraRelativeModel *= OutOfLocal;
        Frame.CopyLocalModel = Object.LocalMatrix;
    }
    Frame.RootCameraRelative = core::Vec3{Frame.CameraRelativeModel[3]};
    Frame.MaxScale = LargestScale(Frame.CameraRelativeModel);
    Frame.Winding = Mirrored ? MeshWinding::Reversed : MeshWinding::AsCooked;
    return Frame;
}

struct SliceBounds {
    core::Vec3 Center{0.0f};
    f32 Radius = 0.0f;
    f32 RestRadius = 0.0f;
};

// How far the wind can carry the top of a mesh that is this high.
f32 WindReachM(const GpuMaterialData* Material, const RenderWind& Wind, f32 HeightM) {
    if (Material == nullptr || (Material->WindBend <= 0.0f && Material->WindFlutterM <= 0.0f)) {
        return 0.0f;
    }
    constexpr f32 ReferenceWindMps = 10.0f;
    constexpr f32 SwayShare = 0.25f;
    const f32 Push = glm::length(Wind.VelocityMps) / ReferenceWindMps * (1.0f + Wind.Gustiness + SwayShare);
    return std::min(Push * Material->WindBend * HeightM * HeightM, HeightM) + Push * Material->WindFlutterM;
}

SliceBounds ComputeCopyGroupBounds(
    const RenderMeshCopyGroup& Group,
    const GpuSubmeshDrawSlice& Slice,
    const ObjectFrame& Frame
) {
    const core::Vec3 MeshCenter = core::Vec3{Frame.CopyLocalModel * core::Vec4{Slice.LocalSphereCenter, 1.0f}};
    const f32 MeshRadius = (glm::length(MeshCenter) + Slice.LocalSphereRadius * LargestScale(Frame.CopyLocalModel)) *
        Group.MaxScale * Frame.MaxScale;
    return SliceBounds{
        .Center = core::Vec3{Frame.CameraRelativeModel * core::Vec4{Group.Center, 1.0f}},
        .Radius = Group.RadiusM * Frame.MaxScale + MeshRadius,
        .RestRadius = MeshRadius,
    };
}

SliceBounds ComputeSliceBounds(const RenderObject& Object, const GpuSubmeshDrawSlice& Slice, const ObjectFrame& Frame) {
    const core::Vec3 RestWorldCenter =
        core::Vec3{Frame.CameraRelativeModel * core::Vec4{Slice.LocalSphereCenter, 1.0f}};
    const f32 RestWorldRadius = Slice.LocalSphereRadius * Frame.MaxScale;
    SliceBounds Bounds{.Center = RestWorldCenter, .Radius = RestWorldRadius, .RestRadius = RestWorldRadius};
    if (Object.BoundsRadiusOverride > 0.0f) {
        Bounds.Center = Frame.RootCameraRelative;
        Bounds.Radius = std::max(
            Object.BoundsRadiusOverride,
            glm::length(RestWorldCenter - Frame.RootCameraRelative) + RestWorldRadius
        );
    } else if (Object.HasSkinning) {
        Bounds.Radius = std::max(
            RestWorldRadius * 1.25f,
            glm::length(RestWorldCenter - Frame.RootCameraRelative) + 0.55f * Frame.MaxScale
        );
    }
    return Bounds;
}

u32 ChooseSliceLod(
    const RenderObject& Object,
    const GpuSubmeshDrawSlice& Slice,
    f32 WorldScale,
    const SliceBounds& Bounds,
    const CameraData& Camera,
    f32 ViewHeightPixels
) {
    if (Object.ForcedLodLevel >= 0) {
        return std::min(static_cast<u32>(Object.ForcedLodLevel), std::max(1u, Slice.LodCount) - 1u);
    }
    const f32 PixelM =
        PixelSizeM(Camera.ComputeViewShape(), ViewHeightPixels, MeshLodDistance(Bounds.Center, Bounds.Radius));
    return SelectMeshLod(
        std::span(Slice.Lods).first(Slice.LodCount),
        PixelM / (std::max(0.1f, Object.LodBias) * WorldScale)
    );
}

u32 SliceInstanceFlags(const RenderObject& Object, const GpuSubmeshDrawSlice& Slice, u32 ChosenLod) {
    u32 InstanceFlags = Object.CastShadows ? interop::InstanceFlagCastShadow : 0u;
    InstanceFlags |= (Slice.VertexFlags & interop::InstanceVertexFlagsMask) << interop::InstanceVertexFlagsShift;
    InstanceFlags |= (ChosenLod & interop::InstanceLodLevelMask) << interop::InstanceLodLevelShift;
    if (Object.ShadingOverride != RenderShadingModelOverride::FromMaterial) {
        const u32 OverrideModel = static_cast<u32>(Object.ShadingOverride) - 1u;
        InstanceFlags |= interop::InstanceFlagOverrideShading |
            ((OverrideModel & interop::InstanceOverrideModelMask) << interop::InstanceOverrideModelShift);
    }
    InstanceFlags |= Object.SourceOfLight ? interop::InstanceFlagLightSource : 0u;
    InstanceFlags |= Slice.DoubleSided ? interop::InstanceFlagDoubleSided : 0u;
    InstanceFlags |= Slice.AlphaBlend ? interop::InstanceFlagAlphaBlend : 0u;
    if ((Slice.VertexFlags & asset::MeshVertexFlags::HasOutlineNormal) != 0u) {
        InstanceFlags |= interop::InstanceFlagOutlineNormal;
    }
    return InstanceFlags;
}

struct SliceShading {
    bool IsToon = false;
    asset::MaterialPartRole PartRole = asset::MaterialPartRole::None;
    u32 ToonFlags = 0u;

    [[nodiscard]] bool IsEyeOrBrow() const noexcept {
        return PartRole == asset::MaterialPartRole::Eye || PartRole == asset::MaterialPartRole::Brow;
    }
};

SliceShading ClassifySliceShading(const RenderObject& Object, const GpuMaterialData* Material) {
    SliceShading Shading;
    u32 ShadingModel = 0u;
    if (Material != nullptr) {
        ShadingModel = Material->ShadingModel;
        Shading.PartRole = static_cast<asset::MaterialPartRole>(Material->PartRole);
        Shading.ToonFlags = Material->ToonFlags;
    }
    if (Object.ShadingOverride != RenderShadingModelOverride::FromMaterial) {
        ShadingModel = static_cast<u32>(Object.ShadingOverride) - 1u;
    }
    Shading.IsToon = ShadingModel == static_cast<u32>(asset::ShadingModelId::Toon);
    return Shading;
}

u32 ToonInstanceFlags(const SliceShading& Shading, const ToonShadingParams& Settings, bool AlphaBlend) {
    if (!Shading.IsToon) {
        return 0u;
    }
    u32 Flags = interop::InstanceFlagToon;
    const bool OutlineDisabled = (Shading.ToonFlags & asset::MaterialToonFlags::DisableOutline) != 0u;
    if (Settings.OutlineEnabled && !AlphaBlend && !Shading.IsEyeOrBrow() && !OutlineDisabled) {
        Flags |= interop::InstanceFlagOutline;
    }
    if (Shading.PartRole == asset::MaterialPartRole::Hair && !AlphaBlend) {
        Flags |= interop::InstanceFlagHairStencil;
    }
    return Flags;
}

f32 OpacityThroughHair(const SliceShading& Shading, const ToonShadingParams& Settings) {
    if (!Shading.IsToon || !Settings.SeeThroughEnabled ||
        (Shading.ToonFlags & asset::MaterialToonFlags::DisableSeeThrough) != 0u) {
        return 0.0f;
    }
    if (Shading.PartRole == asset::MaterialPartRole::Eye) {
        return Settings.SeeThroughEyeOpacity;
    }
    return Shading.PartRole == asset::MaterialPartRole::Brow ? Settings.SeeThroughBrowOpacity : 0.0f;
}

// Every part of one character gets the same id, so a toon receiver can tell its own casters from the rest.
[[nodiscard]] u32 AssignShadowCharacterId(FrameState& F, const RenderObject& Object) {
    const auto NextId = [&F] {
        return 1u + (F.ShadowCharacterCount++ % MaxShadowCharacterId);
    };
    if (!Object.CharacterEntityId) {
        return NextId();
    }
    const auto Known = F.ShadowCharacterIds.find(*Object.CharacterEntityId);
    if (Known != F.ShadowCharacterIds.end()) {
        return Known->second;
    }
    const u32 Id = NextId();
    F.ShadowCharacterIds.emplace(*Object.CharacterEntityId, Id);
    return Id;
}

void SetToonFaceFrame(
    GpuInstanceData& Instance,
    const RenderObject& Object,
    const ObjectFrame& Frame,
    f32 RestWorldRadius,
    const core::WorldPosition64& CameraOrigin
) {
    core::Vec3 FaceCenter = Frame.RootCameraRelative;
    core::Vec3 FaceForward = core::Mat3{Frame.CameraRelativeModel} * core::Axis::Forward;
    core::Vec3 FaceRight = core::Mat3{Frame.CameraRelativeModel} * core::Axis::Right;
    f32 FaceRadius = std::max(RestWorldRadius, 0.05f);
    if (Object.HasFaceFrame) {
        FaceCenter = Object.FaceCenterWorld.ToCameraRelative(CameraOrigin);
        FaceForward = Object.FaceForward;
        FaceRight = Object.FaceRight;
        FaceRadius = std::max(Object.FaceRadius, 0.01f);
    }
    const auto SafeNormalize = [](const core::Vec3& Direction, const core::Vec3& Fallback) {
        const f32 LengthSquared = glm::dot(Direction, Direction);
        return (LengthSquared > 1e-10f && std::isfinite(LengthSquared)) ? (Direction / std::sqrt(LengthSquared))
                                                                        : Fallback;
    };
    Instance.FaceCenterAndRadius = core::Vec4{FaceCenter, FaceRadius};
    Instance.FaceForward = core::Vec4{SafeNormalize(FaceForward, core::Axis::Forward), Instance.FaceForward.w};
    Instance.FaceRight = core::Vec4{SafeNormalize(FaceRight, core::Axis::Right), 0.0f};
}

GpuInstanceData MakeSliceInstance(
    const RenderObject& Object,
    const GpuSubmeshDrawSlice& Slice,
    const ObjectFrame& Frame,
    const SliceBounds& Bounds,
    u32 Lod
) {
    GpuInstanceData Instance{};
    Instance.CameraRelativeModel = Frame.CameraRelativeModel;
    Instance.PreviousCameraRelativeModel = Frame.PreviousCameraRelativeModel;
    Instance.BoundingSphere = core::Vec4{Bounds.Center, Bounds.Radius};
    Instance.TintColor = Object.TintColor;
    Instance.ShaderParams = Object.ShaderParams;
    Instance.UvScale = Object.UvScale;
    Instance.EmissionScale = Object.EmissionScale;
    Instance.SourceOfLight = Object.SourceOfLight.value_or(Instance.SourceOfLight);
    Instance.FirstIndex = Slice.Lods[Lod].FirstIndex;
    Instance.IndexCount = Slice.Lods[Lod].IndexCount;
    Instance.BaseVertex = Slice.BaseVertex;
    Instance.ExtraVertexBase = Slice.ExtraVertexBase;
    Instance.MaterialIndex = Slice.MaterialIndex;
    return Instance;
}

constexpr f32 MinMorphWeight = 1.0e-4f;

bool IsActiveMorph(const GpuActiveMorphChannel& Channel) {
    return std::abs(Channel.Weight) > MinMorphWeight || std::abs(Channel.PreviousWeight) > MinMorphWeight;
}

// The name wins; the index is for meshes without target names.
std::optional<u32> FindMorphTarget(
    const RenderMorphWeight& Source,
    std::span<const std::string> TargetNames,
    u32 TargetCount
) {
    const auto Named =
        Source.TargetName.empty() ? TargetNames.end() : std::ranges::find(TargetNames, Source.TargetName);
    const i64 Target = Named != TargetNames.end() ? Named - TargetNames.begin() : i64{Source.TargetIndex};
    if (Target < 0 || std::cmp_greater_equal(Target, TargetCount)) {
        return std::nullopt;
    }
    return static_cast<u32>(Target);
}

// The mesh's default weights, with the weights the scene sets written over them.
std::vector<GpuActiveMorphChannel> MergeMorphChannels(
    std::span<const f32> DefaultWeights,
    std::span<const RenderMorphWeight> SceneChannels,
    std::span<const std::string> TargetNames,
    u32 TargetCount
) {
    std::vector<GpuActiveMorphChannel> Merged;
    for (u32 Target = 0; Target < TargetCount && Target < DefaultWeights.size(); ++Target) {
        const f32 Weight = DefaultWeights[Target];
        if (std::isfinite(Weight) && std::abs(Weight) > MinMorphWeight) {
            Merged.push_back({.TargetIndex = Target, .Weight = Weight, .PreviousWeight = Weight});
        }
    }
    for (const RenderMorphWeight& Source : SceneChannels) {
        const std::optional<u32> Target = FindMorphTarget(Source, TargetNames, TargetCount);
        if (!Target || !std::isfinite(Source.Weight) || !std::isfinite(Source.PreviousWeight)) {
            continue;
        }
        const GpuActiveMorphChannel Channel{
            .TargetIndex = *Target,
            .Weight = std::clamp(Source.Weight, -2.0f, 2.0f),
            .PreviousWeight = std::clamp(Source.PreviousWeight, -2.0f, 2.0f),
        };
        const auto Existing = std::ranges::find(Merged, *Target, &GpuActiveMorphChannel::TargetIndex);
        if (Existing != Merged.end()) {
            *Existing = Channel;
        } else {
            Merged.push_back(Channel);
        }
    }
    std::erase_if(Merged, std::not_fn(IsActiveMorph));
    return Merged;
}

// A mesh of many small submeshes is deformed in one dispatch when its vertices lie next to each other.
[[nodiscard]] bool ContinuesDeformJob(const DeformPushConstants& Previous, const DeformPushConstants& Next) {
    const u32 Count = Previous.VertexCount;
    return Next.SourceVertexBase == Previous.SourceVertexBase + Count &&
        Next.DeformedVertexBase == Previous.DeformedVertexBase + Count &&
        Next.HasOutlineNormal == Previous.HasOutlineNormal &&
        (Next.HasOutlineNormal == 0u || Next.ExtraVertexBase == Previous.ExtraVertexBase + Count) &&
        Next.BoneCount == Previous.BoneCount && Next.BonePaletteOffset == Previous.BonePaletteOffset &&
        Next.PreviousBonePaletteOffset == Previous.PreviousBonePaletteOffset &&
        (Next.BoneCount == 0u || Next.SkinVertexBase == Previous.SkinVertexBase + Count) &&
        Next.ActiveMorphCount == Previous.ActiveMorphCount &&
        (Next.ActiveMorphCount == 0u ||
         (Next.ActiveMorphOffset == Previous.ActiveMorphOffset &&
          Next.MorphVertexStride == Previous.MorphVertexStride &&
          Next.MorphDeltaBase == Previous.MorphDeltaBase + Count));
}

}  // namespace

GpuSubmeshDrawSlice Renderer::ImplState::ResolveProceduralSlice(
    RenderMeshKind Mesh,
    bool Checker,
    std::string_view MaterialPath,
    MeshWinding Winding,
    bool WaitForAssetLoad
) {
    GpuSubmeshDrawSlice Slice = AssetCache.GetProceduralSlice(Mesh, Checker, Winding);
    if (!MaterialPath.empty() && Assets != nullptr) {
        Slice.MaterialIndex = AssetCache.ResolveMaterial(*Assets, MaterialPath, WaitForAssetLoad);
        Slice.DoubleSided = AssetCache.IsMaterialDoubleSided(Slice.MaterialIndex);
        Slice.AlphaBlend = AssetCache.IsMaterialAlphaBlend(Slice.MaterialIndex);
    }
    return Slice;
}

void Renderer::ImplState::ResolveSceneAssets(const RenderScene& Scene) {
    const auto LoadTexture = [this](const std::string& Path) {
        AssetCache.ResolveTexture(*Assets, Path, false);
    };
    const auto MakePipelines = [this](const GpuSubmeshDrawSlice& Slice) {
        ResolveCustomSurfacePipelines(AssetCache.GetMaterialCustomShaderPath(Slice.MaterialIndex));
    };
    const core::WorldPosition64& Origin = Scene.Camera.WorldOrigin;
    for (const RenderObject& Object : Scene.Objects) {
        const MeshWinding Winding = MakeObjectFrame(Object, Origin, Origin).Winding;
        if (Object.CookedMeshPath.IsEmpty()) {
            MakePipelines(ResolveProceduralSlice(
                Object.MeshKind,
                Object.UseBindlessChecker,
                Object.MaterialOverridePath.GetText(),
                Winding,
                false
            ));
            continue;
        }
        std::ranges::for_each(
            AssetCache.ResolveCookedMesh(*Assets, Object.CookedMeshPath, Object.MaterialOverridePath, Winding, false),
            MakePipelines
        );
    }
    for (const RenderParticleEmitter& Emitter : Scene.ParticleEmitters) {
        if (!Emitter.MeshPath.empty()) {
            ResolveParticleMeshSlices(Emitter);
        }
        LoadTexture(Emitter.TexturePath);
        LoadTexture(Emitter.DissolveTexturePath);
        LoadTexture(Emitter.DistortionTexturePath);
        LoadTexture(Emitter.AlphaMaskPath);
    }
    for (const RenderLocalLight& Light : Scene.LocalLights) {
        LoadTexture(Light.CookieTexturePath);
        LoadTexture(Light.IesProfilePath);
    }
    for (const RenderDecal& Decal : Scene.Decals) {
        LoadTexture(Decal.BaseColorTexturePath);
    }
    LoadTexture(Scene.Environment.SkyTexturePath);
}

ActiveMorphRange Renderer::ImplState::AppendObjectMorphChannels(
    FrameState& F,
    const RenderObject& Object,
    u32 MeshMorphTargetCount
) {
    std::span<const RenderMorphWeight> SceneChannels;
    if (static_cast<usize>(Object.MorphChannelOffset) + Object.MorphChannelCount <= ActiveScene.MorphChannels.size()) {
        SceneChannels =
            std::span(ActiveScene.MorphChannels).subspan(Object.MorphChannelOffset, Object.MorphChannelCount);
    }
    const std::vector<GpuActiveMorphChannel> Channels = MergeMorphChannels(
        AssetCache.FindMeshDefaultMorphWeights(Object.CookedMeshPath),
        SceneChannels,
        AssetCache.FindMeshMorphTargetNames(Object.CookedMeshPath),
        MeshMorphTargetCount
    );
    const ActiveMorphRange Range{
        .Offset = static_cast<u32>(F.CpuActiveMorphs.size()),
        .Count = static_cast<u32>(Channels.size()),
    };
    F.CpuActiveMorphs.insert(F.CpuActiveMorphs.end(), Channels.begin(), Channels.end());
    return Range;
}

// Only the bones of characters that are seen go to the GPU.
DrawnBonePalette Renderer::ImplState::UseBonePalette(FrameState& F, const RenderObject& Object) const {
    const std::span Current = ActiveScene.GetBoneMatrices().subspan(Object.BonePaletteOffset, Object.BoneCount);
    if (F.BonePalettes.empty() || F.BonePalettes.back().Current.data() != Current.data()) {
        DrawnBonePalette Palette{.Current = Current, .Previous = {}, .Offset = F.BoneMatrixCount};
        if (Object.PreviousBonePaletteOffset) {
            Palette.Previous =
                ActiveScene.GetPreviousBoneMatrices().subspan(*Object.PreviousBonePaletteOffset, Object.BoneCount);
        }
        F.BonePalettes.push_back(Palette);
        F.BoneMatrixCount += static_cast<u32>(Palette.Current.size() + Palette.Previous.size());
    }
    return F.BonePalettes.back();
}

// Itself or its shadow. Rays to mirrors and light panels go anywhere, so then everything counts as seen.
bool Renderer::ImplState::IsSeenThisFrame(const FrameState& F, const core::Vec4& Sphere, bool CastsShadow) const {
    if (!ActiveScene.PostProcess.GpuCullingEnabled || WantsScreenReflections() || WantsTracedPanelShadows() ||
        IsSphereInCpuFrustum(F.CameraPlanes, Sphere)) {
        return true;
    }
    const auto IsInLocalLight = [&Sphere](const LocalShadowView& Light) {
        return IsSphereInCpuFrustum(Light.Planes, Sphere);
    };
    return CastsShadow &&
        (IsSunShadowInCpuFrustum(F.CameraPlanes, Sphere, F.SafeSun) ||
         std::ranges::any_of(Shadows.LocalShadowViews, IsInLocalLight));
}

void Renderer::ImplState::AppendDeformJob(
    FrameState& F,
    const GpuSubmeshDrawSlice& Slice,
    u32 Lod,
    const std::optional<DrawnBonePalette>& Bones,
    const ActiveMorphRange& Morphs
) const {
    DeformPushConstants Job{};
    Job.SourceVertexBase = static_cast<u32>(Slice.BaseVertex);
    Job.DeformedVertexBase = F.DeformedVertexCount;
    Job.VertexCount = Slice.Lods[Lod].DeformedVertexCount;
    Job.ExtraVertexBase = Slice.ExtraVertexBase;
    constexpr u32 OutlineNormalFlags =
        asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasOutlineNormal;
    Job.HasOutlineNormal = (Slice.VertexFlags & OutlineNormalFlags) == OutlineNormalFlags ? 1u : 0u;
    if (Bones) {
        Job.SkinVertexBase = Slice.SkinVertexBase;
        Job.BonePaletteOffset = Bones->Offset;
        Job.PreviousBonePaletteOffset = Bones->PreviousOffset();
        Job.BoneCount = static_cast<u32>(Bones->Current.size());
    }
    Job.MorphDeltaBase = Slice.MorphDeltaBase;
    Job.MorphVertexStride = Slice.MorphVertexStride;
    Job.ActiveMorphOffset = Morphs.Offset;
    Job.ActiveMorphCount = Morphs.Count;
    F.DeformedVertexCount += Job.VertexCount;
    if (F.DeformJobs.empty() || !ContinuesDeformJob(F.DeformJobs.back(), Job)) {
        F.DeformJobs.push_back(Job);
    } else {
        F.DeformJobs.back().VertexCount += Job.VertexCount;
    }
}

// The copies that the camera is near enough to see, which come first in the group.
u32 CountSeenCopies(const RenderMeshCopies& Copies, const RenderMeshCopyGroup& Group, const ObjectFrame& Frame) {
    const core::Vec3 Center = core::Vec3{Frame.CameraRelativeModel * core::Vec4{Group.Center, 1.0f}};
    const f32 NearestM = std::max(glm::length(Center) - Group.RadiusM * Frame.MaxScale, 0.0f);
    const auto InGroup = std::span(Copies.Copies).subspan(Group.First, Group.Count);
    const auto FirstUnseen = std::ranges::partition_point(InGroup, [NearestM](const RenderMeshCopy& Copy) {
        return Copy.VisibleDistanceM > NearestM;
    });
    return static_cast<u32>(FirstUnseen - InGroup.begin());
}

struct Renderer::ImplState::PreparedObject {
    const RenderObject& Object;
    usize ObjectIndex = 0;
    ObjectFrame Frame{};
    // Both are the same for all slices, and made when the first slice needs them.
    std::optional<ActiveMorphRange> Morphs;
    std::optional<u32> ShadowCharacterId;
};

// One draw: the whole object, or a group of its copies.
struct Renderer::ImplState::DrawnCopies {
    const RenderMeshCopyGroup* Group = nullptr;
    u32 First = 0xFFFFFFFFu;
    u32 Count = 1;
};

void Renderer::ImplState::AppendObjectInstances(FrameState& F, usize ObjectIndex) {
    const RenderObject& Object = ActiveScene.Objects[ObjectIndex];
    PreparedObject Prepared{
        .Object = Object,
        .ObjectIndex = ObjectIndex,
        .Frame = MakeObjectFrame(Object, F.Camera.WorldOrigin, F.PreviousCameraOrigin),
        .Morphs = std::nullopt,
        .ShadowCharacterId = std::nullopt,
    };
    if (Object.IsSea) {
        AppendSliceInstance(F, Prepared, MakeSeaSlice(Object), 0, {});
        return;
    }
    const MeshWinding Winding = Prepared.Frame.Winding;
    if (Object.CookedMeshPath.IsEmpty() || Assets == nullptr) {
        const GpuSubmeshDrawSlice Slice = ResolveProceduralSlice(
            Object.MeshKind,
            Object.UseBindlessChecker,
            Object.MaterialOverridePath.GetText(),
            Winding,
            Object.WaitForAssetLoad
        );
        AppendObjectSlices(F, Prepared, std::span(&Slice, 1u));
        return;
    }
    const std::span<const GpuSubmeshDrawSlice> Slices = AssetCache.ResolveCookedMesh(
        *Assets,
        Object.CookedMeshPath,
        Object.MaterialOverridePath,
        Winding,
        Object.WaitForAssetLoad
    );
    AppendObjectSlices(F, Prepared, Slices);
}

void Renderer::ImplState::AppendObjectSlices(
    FrameState& F,
    PreparedObject& Prepared,
    std::span<const GpuSubmeshDrawSlice> Slices
) {
    const auto AppendSlices = [&](const DrawnCopies& Drawn) {
        for (usize SliceIndex = 0; SliceIndex < Slices.size(); ++SliceIndex) {
            AppendSliceInstance(F, Prepared, Slices[SliceIndex], SliceIndex, Drawn);
        }
    };
    const RenderObject& Object = Prepared.Object;
    if (!Object.MeshCopiesIndex) {
        AppendSlices({});
        return;
    }
    const std::shared_ptr<const RenderMeshCopies>& Copies = ActiveScene.MeshCopies[*Object.MeshCopiesIndex];
    const std::optional<u32> FirstCopy = Slices.empty() ? std::nullopt : AssetCache.ResolveMeshCopies(Copies);
    if (!FirstCopy) {
        return;
    }
    for (const RenderMeshCopyGroup& Group : Copies->Groups) {
        if (const u32 Seen = CountSeenCopies(*Copies, Group, Prepared.Frame); Seen > 0u) {
            F.MeshCopiesDrawn += Seen;
            F.CopiesCastShadows |= Object.CastShadows;
            AppendSlices({.Group = &Group, .First = *FirstCopy + Group.First, .Count = Seen});
        }
    }
}

void Renderer::ImplState::AppendSliceInstance(
    FrameState& F,
    PreparedObject& Prepared,
    const GpuSubmeshDrawSlice& Slice,
    usize SliceIndex,
    const DrawnCopies& Drawn
) {
    const RenderObject& Object = Prepared.Object;
    const ObjectFrame& Frame = Prepared.Frame;
    const ToonShadingParams& ToonShading = F.ToonConfig.Shading;
    const f32 WorldScale = Drawn.Group != nullptr
        ? Frame.MaxScale * Drawn.Group->MaxScale * LargestScale(Frame.CopyLocalModel)
        : Frame.MaxScale;
    const GpuMaterialData* const Material = AssetCache.FindMaterialData(Slice.MaterialIndex);
    SliceBounds Bounds = Drawn.Group != nullptr ? ComputeCopyGroupBounds(*Drawn.Group, Slice, Frame)
                                                : ComputeSliceBounds(Object, Slice, Frame);
    const u32 Lod = ChooseSliceLod(Object, Slice, WorldScale, Bounds, F.Camera, F.ViewSize.y);
    const f32 HeightM = Drawn.Group != nullptr
        ? Bounds.RestRadius
        : (glm::length(Slice.LocalSphereCenter) + Slice.LocalSphereRadius) * WorldScale;
    Bounds.Radius += WindReachM(Material, ActiveScene.Wind, HeightM);
    if (Slice.Lods[Lod].IndexCount == 0u) {
        return;
    }

    const SliceShading Shading = ClassifySliceShading(Object, Material);
    const std::string_view CustomShaderPath = AssetCache.GetMaterialCustomShaderPath(Slice.MaterialIndex);
    u32 Flags = SliceInstanceFlags(Object, Slice, Lod) | ToonInstanceFlags(Shading, ToonShading, Slice.AlphaBlend);
    if (!Slice.AlphaBlend && !CustomShaderPath.empty()) {
        Flags |= interop::InstanceFlagCustomShader;
    }
    if (!Prepared.ShadowCharacterId && (Shading.IsToon || Object.CharacterEntityId.has_value())) {
        Prepared.ShadowCharacterId = AssignShadowCharacterId(F, Object);
    }
    const bool AlphaMask = AssetCache.IsMaterialAlphaMask(Slice.MaterialIndex);
    Flags |= AlphaMask ? interop::InstanceFlagAlphaMask : 0u;
    Flags |= Prepared.ShadowCharacterId || AlphaMask ? interop::InstanceFlagShadedCaster : 0u;

    const bool HasPalette = Object.HasSkinning && Object.BoneCount > 0u &&
        static_cast<usize>(Object.BonePaletteOffset) + Object.BoneCount <= ActiveScene.GetBoneMatrices().size();
    const bool UseSkinning = HasPalette && (Slice.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0u;
    ActiveMorphRange Morphs{};
    if (Slice.MorphTargetCount > 0u) {
        if (!Prepared.Morphs) {
            Prepared.Morphs = AppendObjectMorphChannels(F, Object, Slice.MorphTargetCount);
        }
        Morphs = *Prepared.Morphs;
    }

    GpuInstanceData Instance = MakeSliceInstance(Object, Slice, Frame, Bounds, Lod);
    if (UseSkinning || Morphs.Count > 0u) {
        Flags |= interop::InstanceFlagDeformed;
        if (IsSeenThisFrame(F, Instance.BoundingSphere, Object.CastShadows && !Slice.AlphaBlend)) {
            Instance.DeformedVertexBase = F.DeformedVertexCount;
            AppendDeformJob(
                F,
                Slice,
                Lod,
                UseSkinning ? std::optional(UseBonePalette(F, Object)) : std::nullopt,
                Morphs
            );
        } else {
            // It keeps its place among the instances but draws nothing, as its vertices are not up to date.
            Instance.IndexCount = 0u;
        }
    } else if (Object.IsSea) {
        Flags |= interop::InstanceFlagDeformed;
        Instance.DeformedVertexBase = F.DeformedVertexCount;
        Sea.DeformedVertexBase = F.DeformedVertexCount;
        F.DeformedVertexCount += Slice.Lods[Lod].DeformedVertexCount;
    }
    Instance.Flags = Flags;
    Instance.CopyCount = Drawn.Count;
    Instance.FirstCopy = Drawn.First;
    Instance.CopyLocalModel = Frame.CopyLocalModel;
    Instance.FaceForward.w = static_cast<f32>(Prepared.ShadowCharacterId.value_or(0u));
    if (Shading.IsToon) {
        SetToonFaceFrame(Instance, Object, Frame, Bounds.RestRadius, F.Camera.WorldOrigin);
    }

    F.TotalPbrTriangles += Instance.IndexCount / 3u * Drawn.Count;
    F.ToonInstanceCount += Shading.IsToon ? 1u : 0u;
    F.OutlineInstanceCount += (Flags & interop::InstanceFlagOutline) != 0u ? 1u : 0u;
    F.HairStencilInstanceCount += (Flags & interop::InstanceFlagHairStencil) != 0u ? 1u : 0u;
    if (!Slice.AlphaBlend) {
        F.MainViewHasInstances[MainViewOf(Flags)] = true;
    }

    const auto InstanceIndex = static_cast<u32>(F.CpuInstances.size());
    F.CpuInstances.push_back(Instance);
    AppendCpuDraws(
        F,
        ExplicitDraw{
            .InstanceIndex = InstanceIndex,
            .DoubleSided = Slice.DoubleSided,
            .OpaqueFacePart = Shading.IsToon && !Slice.AlphaBlend &&
                (Shading.PartRole == asset::MaterialPartRole::Face || Shading.IsEyeOrBrow()),
            .SeeThroughOpacity = OpacityThroughHair(Shading, ToonShading),
            .Toon = Shading.IsToon,
            // What floats on the sea or flies over it is drawn on top.
            .CameraDistanceSquared =
                Object.IsSea ? std::numeric_limits<f32>::max() : glm::dot(Bounds.Center, Bounds.Center),
            .TieKey = (static_cast<u64>(Prepared.ObjectIndex) << 16u) | (static_cast<u64>(SliceIndex) & 0xFFFFULL),
            .CustomShaderPath = std::string(CustomShaderPath),
        }
    );
    if (Drawn.Group == nullptr && std::ranges::binary_search(SelectedEntityIds, Object.EntityId)) {
        F.SelectedDraws.push_back(
            SelectedOutlineDrawItem{
                .CameraRelativeModel = Instance.CameraRelativeModel,
                .MaterialIndex = Slice.MaterialIndex,
                .UvScale = Object.UvScale,
                .TintAlpha = Object.TintColor.w,
                .InstanceIndex = InstanceIndex,
            }
        );
    }
}

// The GPU culls and draws ordinary opaque instances. The rest is culled here and drawn one by one.
void Renderer::ImplState::AppendCpuDraws(FrameState& F, const ExplicitDraw& Draw) const {
    const GpuInstanceData& Instance = F.CpuInstances[Draw.InstanceIndex];
    if (ActiveScene.PostProcess.GpuCullingEnabled && !IsSphereInCpuFrustum(F.CameraPlanes, Instance.BoundingSphere)) {
        return;
    }
    if ((Instance.Flags & interop::InstanceFlagAlphaBlend) != 0u) {
        F.TransparentDraws.push_back(Draw);
    } else if (!Draw.CustomShaderPath.empty()) {
        F.CustomOpaqueDraws.push_back(Draw);
    }
    if (Draw.OpaqueFacePart) {
        F.FaceDepthDraws.push_back(Draw);
    }
    if (Draw.SeeThroughOpacity > 0.0f) {
        F.SeeThroughDraws.push_back(Draw);
    }
}

}  // namespace plana::render
