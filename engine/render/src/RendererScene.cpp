#include "RendererState.h"

namespace plana::render {

namespace {

[[nodiscard]] f32 GpuLightType(RenderLocalLightType Type) {
    switch (Type) {
        case RenderLocalLightType::Point:
            return LocalLightPoint;
        case RenderLocalLightType::Spot:
            return LocalLightSpot;
        case RenderLocalLightType::Rect:
            return LocalLightRect;
    }
    return LocalLightPoint;
}

struct ObjectFrame {
    core::Mat4 CameraRelativeModel{1.0f};
    core::Mat4 PreviousCameraRelativeModel{1.0f};
    core::Vec3 RootCameraRelative{0.0f};
    f32 MaxScale = 0.0f;
};

ObjectFrame MakeObjectFrame(
    const RenderObject& Object,
    const core::WorldPosition64& CameraOrigin,
    const core::WorldPosition64& PreviousCameraOrigin
) {
    ObjectFrame Frame;
    Frame.CameraRelativeModel = Object.BuildCameraRelativeModelMatrix(CameraOrigin);
    Frame.PreviousCameraRelativeModel = Object.BuildPreviousCameraRelativeModelMatrix(PreviousCameraOrigin);
    Frame.RootCameraRelative = core::Vec3{Frame.CameraRelativeModel[3]};
    const f32 ScaleX = glm::length(core::Vec3{Frame.CameraRelativeModel[0]});
    const f32 ScaleY = glm::length(core::Vec3{Frame.CameraRelativeModel[1]});
    const f32 ScaleZ = glm::length(core::Vec3{Frame.CameraRelativeModel[2]});
    Frame.MaxScale = std::max({ScaleX, ScaleY, ScaleZ, 0.001f});
    return Frame;
}

struct SliceBounds {
    core::Vec3 Center{0.0f};
    f32 Radius = 0.0f;
    f32 RestRadius = 0.0f;
};

SliceBounds ComputeSliceBounds(const RenderObject& Object, const GpuSubmeshDrawSlice& Slice, const ObjectFrame& Frame) {
    const core::Vec3 RestWorldCenter =
        core::Vec3{Frame.CameraRelativeModel * core::Vec4{Slice.LocalSphereCenter, 1.0f}};
    const f32 RestWorldRadius = Slice.LocalSphereRadius * Frame.MaxScale;
    SliceBounds Bounds{.Center = RestWorldCenter, .Radius = RestWorldRadius, .RestRadius = RestWorldRadius};
    if (Object.BoundsRadiusOverride > 0.0f) {
        Bounds.Center = Frame.RootCameraRelative;
        Bounds.Radius = std::max(
            Object.BoundsRadiusOverride * Frame.MaxScale,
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
    const ObjectFrame& Frame,
    const SliceBounds& Bounds
) {
    if (Object.ForcedLodLevel >= 0) {
        return std::min(static_cast<u32>(Object.ForcedLodLevel), std::max(1u, Slice.LodCount) - 1u);
    }
    if (Slice.LodCount > 1u) {
        const f32 LodDistance =
            Object.HasSkinning ? glm::length(Frame.RootCameraRelative) : MeshLodDistance(Bounds.Center, Bounds.Radius);
        return SelectMeshLod(LodDistance, Object.LodBias, Slice.LodCount);
    }
    return 0u;
}

u32 SliceInstanceFlags(const RenderObject& Object, const GpuSubmeshDrawSlice& Slice, u32 ChosenLod) {
    u32 InstanceFlags = (Object.CastShadows && !Slice.AlphaBlend) ? interop::InstanceFlagCastShadow : 0u;
    InstanceFlags |= (Slice.VertexFlags & interop::InstanceVertexFlagsMask) << interop::InstanceVertexFlagsShift;
    InstanceFlags |= (ChosenLod & interop::InstanceLodLevelMask) << interop::InstanceLodLevelShift;
    if (Object.ShadingOverride != RenderShadingModelOverride::FromMaterial) {
        const u32 OverrideModel = static_cast<u32>(Object.ShadingOverride) - 1u;
        InstanceFlags |= interop::InstanceFlagOverrideShading |
            ((OverrideModel & interop::InstanceOverrideModelMask) << interop::InstanceOverrideModelShift);
    }
    if (Slice.DoubleSided) {
        InstanceFlags |= interop::InstanceFlagDoubleSided;
    }
    if (Slice.AlphaBlend) {
        InstanceFlags |= interop::InstanceFlagAlphaBlend;
    }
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

SliceShading ClassifySliceShading(const RenderObject& Object, const GpuMaterialData* MaterialData) {
    u32 EffectiveShadingModel = (MaterialData != nullptr) ? MaterialData->ShadingModel : 0u;
    if (Object.ShadingOverride != RenderShadingModelOverride::FromMaterial) {
        EffectiveShadingModel = static_cast<u32>(Object.ShadingOverride) - 1u;
    }
    return SliceShading{
        .IsToon = EffectiveShadingModel == static_cast<u32>(asset::ShadingModelId::Toon),
        .PartRole = (MaterialData != nullptr) ? static_cast<asset::MaterialPartRole>(MaterialData->PartRole)
                                              : asset::MaterialPartRole::None,
        .ToonFlags = (MaterialData != nullptr) ? MaterialData->ToonFlags : 0u,
    };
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

i32 ResolveMorphTarget(
    const RenderMorphWeight& Source,
    std::span<const std::string> MorphNames,
    u32 MeshMorphTargetCount
) {
    i32 ResolvedTarget = -1;
    if (!Source.TargetName.empty()) {
        for (usize NameIndex = 0; NameIndex < MorphNames.size(); ++NameIndex) {
            if (MorphNames[NameIndex] == Source.TargetName) {
                ResolvedTarget = static_cast<i32>(NameIndex);
                break;
            }
        }
    }
    if (ResolvedTarget < 0 && Source.TargetIndex >= 0 && std::cmp_less(Source.TargetIndex, MeshMorphTargetCount)) {
        ResolvedTarget = Source.TargetIndex;
    }
    if (ResolvedTarget < 0 || std::cmp_greater_equal(ResolvedTarget, MeshMorphTargetCount)) {
        return -1;
    }
    return ResolvedTarget;
}

std::vector<GpuActiveMorphChannel> MergeMorphChannels(
    std::span<const f32> DefaultWeights,
    std::span<const RenderMorphWeight> SceneChannels,
    std::span<const std::string> MorphNames,
    u32 MeshMorphTargetCount
) {
    std::vector<GpuActiveMorphChannel> Deduped;
    Deduped.reserve(std::min<usize>(MeshMorphTargetCount, DefaultWeights.size() + SceneChannels.size()));

    const usize DefaultCount = std::min<usize>(DefaultWeights.size(), MeshMorphTargetCount);
    for (usize DefaultIndex = 0; DefaultIndex < DefaultCount; ++DefaultIndex) {
        const f32 DefaultWeight = DefaultWeights[DefaultIndex];
        if (std::isfinite(DefaultWeight) && std::abs(DefaultWeight) > 1e-4f) {
            Deduped.push_back(
                GpuActiveMorphChannel{
                    .TargetIndex = static_cast<u32>(DefaultIndex),
                    .Weight = DefaultWeight,
                    .PreviousWeight = DefaultWeight,
                }
            );
        }
    }

    for (const RenderMorphWeight& Source : SceneChannels) {
        if (!std::isfinite(Source.Weight) || !std::isfinite(Source.PreviousWeight)) {
            continue;
        }
        const i32 ResolvedTarget = ResolveMorphTarget(Source, MorphNames, MeshMorphTargetCount);
        if (ResolvedTarget < 0) {
            continue;
        }
        const auto TargetIndexU32 = static_cast<u32>(ResolvedTarget);
        bool MergedExisting = false;
        for (GpuActiveMorphChannel& Existing : Deduped) {
            if (Existing.TargetIndex == TargetIndexU32) {
                Existing.Weight = std::clamp(Source.Weight, -2.0f, 2.0f);
                Existing.PreviousWeight = std::clamp(Source.PreviousWeight, -2.0f, 2.0f);
                MergedExisting = true;
                break;
            }
        }
        if (!MergedExisting && (std::abs(Source.Weight) > 1e-4f || std::abs(Source.PreviousWeight) > 1e-4f)) {
            Deduped.push_back(
                GpuActiveMorphChannel{
                    .TargetIndex = TargetIndexU32,
                    .Weight = std::clamp(Source.Weight, -2.0f, 2.0f),
                    .PreviousWeight = std::clamp(Source.PreviousWeight, -2.0f, 2.0f),
                }
            );
        }
    }
    return Deduped;
}

[[nodiscard]] core::Vec3 WrapToWorldPatternPeriod(const core::WorldPosition64& Position) noexcept {
    constexpr auto Period = static_cast<f64>(interop::WorldPatternPeriodM);
    const auto Wrap = [](f64 Value) {
        return static_cast<f32>(Value - (std::round(Value / Period) * Period));
    };
    return core::Vec3{Wrap(Position.X), Wrap(Position.Y), Wrap(Position.Z)};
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

bool Renderer::ImplState::ResolveObjectSlices(
    const RenderObject& Object,
    std::vector<GpuSubmeshDrawSlice>& SubmeshSlices
) {
    SubmeshSlices.clear();
    if (!Object.CookedMeshPath.empty() && Assets != nullptr) {
        return AssetCache.ResolveCookedMesh(
            *Assets,
            Object.CookedMeshPath,
            Object.MaterialOverridePath,
            Object.WaitForAssetLoad,
            SubmeshSlices
        );
    }
    GpuSubmeshDrawSlice ProceduralSlice = AssetCache.GetProceduralSlice(Object.MeshKind, Object.UseBindlessChecker);
    if (!Object.MaterialOverridePath.empty() && Assets != nullptr) {
        ProceduralSlice.MaterialIndex =
            AssetCache.ResolveMaterial(*Assets, Object.MaterialOverridePath, Object.WaitForAssetLoad);
        ProceduralSlice.DoubleSided = AssetCache.IsMaterialDoubleSided(ProceduralSlice.MaterialIndex);
        ProceduralSlice.AlphaBlend = AssetCache.IsMaterialAlphaBlend(ProceduralSlice.MaterialIndex);
    }
    SubmeshSlices.push_back(ProceduralSlice);
    return true;
}

ActiveMorphRange Renderer::ImplState::AppendObjectMorphChannels(
    FrameState& F,
    const RenderObject& Object,
    u32 MeshMorphTargetCount
) {
    if (MeshMorphTargetCount == 0u) {
        return {};
    }
    const auto DefaultWeights = AssetCache.FindMeshDefaultMorphWeights(Object.CookedMeshPath);
    const bool HasSceneMorphs = Object.MorphChannelCount > 0u &&
        (static_cast<usize>(Object.MorphChannelOffset) + Object.MorphChannelCount <= ActiveScene.MorphChannels.size());
    if (DefaultWeights.empty() && !HasSceneMorphs) {
        return {};
    }

    const std::span<const RenderMorphWeight> SceneChannels = HasSceneMorphs
        ? std::span<const RenderMorphWeight>(ActiveScene.MorphChannels)
              .subspan(Object.MorphChannelOffset, Object.MorphChannelCount)
        : std::span<const RenderMorphWeight>{};
    const std::vector<GpuActiveMorphChannel> Deduped = MergeMorphChannels(
        DefaultWeights,
        SceneChannels,
        AssetCache.FindMeshMorphTargetNames(Object.CookedMeshPath),
        MeshMorphTargetCount
    );

    ActiveMorphRange Range{.Offset = static_cast<u32>(F.CpuActiveMorphs.size()), .Count = 0u};
    for (const GpuActiveMorphChannel& Entry : Deduped) {
        if (std::abs(Entry.Weight) > 1e-4f || std::abs(Entry.PreviousWeight) > 1e-4f) {
            F.CpuActiveMorphs.push_back(Entry);
            ++Range.Count;
        }
    }
    return Range;
}

void Renderer::ImplState::AppendSliceDrawItems(
    FrameState& F,
    const RenderObject& Object,
    const GpuSubmeshDrawSlice& Slice,
    const GpuInstanceData& Instance,
    u32 InstanceIndex,
    u64 TieKey,
    bool DrawSeeThrough,
    const std::array<core::Vec4, 6>& PreparedFrustumPlanes
) {
    const bool AlphaBlend = Slice.AlphaBlend;
    const bool DoubleSided = Slice.DoubleSided;
    const std::string_view CustomShaderPath = AssetCache.GetMaterialCustomShaderPath(Slice.MaterialIndex);
    const core::Vec3 WorldCenter{Instance.BoundingSphere};
    const auto InCpuFrustum = [&]() {
        return !ActiveScene.PostProcess.GpuCullingEnabled ||
            IsSphereInCpuFrustum(PreparedFrustumPlanes, Instance.BoundingSphere);
    };

    if (AlphaBlend) {
        if (InCpuFrustum()) {
            F.TransparentDraws.push_back(
                TransparentDrawItem{
                    .InstanceIndex = InstanceIndex,
                    .DoubleSided = DoubleSided,
                    .CameraDepthSquared = glm::dot(WorldCenter, WorldCenter),
                    .TieKey = TieKey,
                    .CustomShaderPath = std::string(CustomShaderPath),
                }
            );
        }
    } else if (!CustomShaderPath.empty()) {
        if (InCpuFrustum()) {
            F.CustomOpaqueDraws.push_back(
                CustomOpaqueDrawItem{
                    .InstanceIndex = InstanceIndex,
                    .DoubleSided = DoubleSided,
                    .CustomShaderPath = std::string(CustomShaderPath),
                }
            );
        }
    }

    if (DrawSeeThrough && InCpuFrustum()) {
        F.SeeThroughDraws.push_back(
            TransparentDrawItem{
                .InstanceIndex = InstanceIndex,
                .DoubleSided = DoubleSided,
                .CameraDepthSquared = glm::dot(WorldCenter, WorldCenter),
                .TieKey = TieKey,
            }
        );
    }

    if (std::ranges::binary_search(SelectedEntityIds, Object.EntityId)) {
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

void Renderer::ImplState::AppendDeformJob(
    FrameState& F,
    const RenderObject& Object,
    const GpuSubmeshDrawSlice& Slice,
    bool HasBones,
    const ActiveMorphRange& Morphs
) const {
    DeformPushConstants Job{};
    Job.SourceVertexBase = static_cast<u32>(Slice.BaseVertex);
    Job.DeformedVertexBase = F.DeformedVertexCount;
    Job.VertexCount = Slice.VertexCount;
    Job.ExtraVertexBase = Slice.ExtraVertexBase;
    constexpr u32 OutlineNormalFlags =
        asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasOutlineNormal;
    Job.HasOutlineNormal = (Slice.VertexFlags & OutlineNormalFlags) == OutlineNormalFlags ? 1u : 0u;
    if (HasBones) {
        const bool HasPreviousPalette = static_cast<usize>(Object.PreviousBonePaletteOffset) + Object.BoneCount <=
            ActiveScene.PreviousBoneMatrices.size();
        Job.SkinVertexBase = Slice.SkinVertexBase;
        Job.BonePaletteOffset = Object.BonePaletteOffset;
        Job.PreviousBonePaletteOffset = HasPreviousPalette
            ? static_cast<u32>(ActiveScene.BoneMatrices.size()) + Object.PreviousBonePaletteOffset
            : Object.BonePaletteOffset;
        Job.BoneCount = Object.BoneCount;
    }
    Job.MorphDeltaBase = Slice.MorphDeltaBase;
    Job.MorphVertexStride = Slice.MorphVertexStride;
    Job.ActiveMorphOffset = Morphs.Offset;
    Job.ActiveMorphCount = Morphs.Count;
    F.DeformedVertexCount += Slice.VertexCount;
    if (F.DeformJobs.empty() || !ContinuesDeformJob(F.DeformJobs.back(), Job)) {
        F.DeformJobs.push_back(Job);
    } else {
        F.DeformJobs.back().VertexCount += Job.VertexCount;
    }
}

namespace {

// Everything ShadowDepth.slang reads of an instance, so that equal keys draw equal shadows.
[[nodiscard]] u64 MakeShadowCasterKey(
    const RenderObject& Object,
    const GpuInstanceData& Instance,
    const GpuMaterialData* Material
) {
    ShadowContentKey Key;
    Key.Add(Object.WorldPosition.X).Add(Object.WorldPosition.Y).Add(Object.WorldPosition.Z);
    Key.Add(core::Vec2{Object.Rotation.x, Object.Rotation.y});
    Key.Add(core::Vec2{Object.Rotation.z, Object.Rotation.w});
    Key.Add(Object.Scale);
    if (Object.HasLocalMatrix) {
        Key.Add(Object.LocalMatrix);
    }
    Key.Add((u64{Instance.FirstIndex} << 32u) | Instance.IndexCount);
    Key.Add((u64{static_cast<u32>(Instance.BaseVertex)} << 32u) | Instance.ExtraVertexBase);
    Key.Add(f64{Instance.FaceForward.w});
    if (Material != nullptr && (Material->MaterialFlags & interop::MaterialFlagAlphaMask) != 0u) {
        constexpr u32 VertexAlphaFlags = interop::InstanceFlagHasExtra | interop::InstanceFlagColor0;
        Key.Add(static_cast<u64>(Instance.Flags & VertexAlphaFlags)).Add(f64{Instance.TintColor.a});
        Key.Add(core::Vec2{Instance.UvScale.x, Instance.UvScale.y});
        Key.Add(u64{Material->AlbedoBindlessIndex})
            .Add(f64{Material->BaseColorFactor.a})
            .Add(f64{Material->PbrFactors.w});
    }
    return Key.GetValue();
}

}  // namespace

void Renderer::ImplState::AppendObjectInstances(
    FrameState& F,
    usize ObjectIndex,
    const core::WorldPosition64& EffectivePreviousCameraOrigin,
    const std::array<core::Vec4, 6>& PreparedFrustumPlanes,
    std::vector<GpuSubmeshDrawSlice>& SubmeshSlices
) {
    const RenderObject& Object = ActiveScene.Objects[ObjectIndex];
    if (!ResolveObjectSlices(Object, SubmeshSlices)) {
        return;
    }
    const ObjectFrame Frame = MakeObjectFrame(Object, ActiveScene.Camera.WorldOrigin, EffectivePreviousCameraOrigin);

    std::optional<ActiveMorphRange> ObjectMorphs;
    std::optional<u32> CharacterId;

    for (usize SubIndex = 0; SubIndex < SubmeshSlices.size(); ++SubIndex) {
        const GpuSubmeshDrawSlice& Slice = SubmeshSlices[SubIndex];
        if (Slice.IndexCount == 0u) {
            continue;
        }
        const SliceBounds Bounds = ComputeSliceBounds(Object, Slice, Frame);
        const u32 ChosenLod = ChooseSliceLod(Object, Slice, Frame, Bounds);
        const u32 LodFirstIndex = Slice.Lods[ChosenLod].FirstIndex;
        const u32 LodIndexCount = Slice.Lods[ChosenLod].IndexCount;
        if (LodIndexCount == 0u) {
            continue;
        }

        u32 InstanceFlags = SliceInstanceFlags(Object, Slice, ChosenLod);
        const SliceShading Shading = ClassifySliceShading(Object, AssetCache.FindMaterialData(Slice.MaterialIndex));
        if (!CharacterId && (Shading.IsToon || Object.CharacterEntityId.has_value())) {
            CharacterId = AssignShadowCharacterId(F, Object);
        }
        if (Shading.IsToon) {
            ++F.ToonInstanceCount;
            InstanceFlags |= interop::InstanceFlagToon;
            if (F.ToonConfig.Shading.OutlineEnabled && !Slice.AlphaBlend && !Shading.IsEyeOrBrow() &&
                (Shading.ToonFlags & asset::MaterialToonFlags::DisableOutline) == 0u) {
                InstanceFlags |= interop::InstanceFlagOutline;
                ++F.OutlineInstanceCount;
            }
            if (Shading.PartRole == asset::MaterialPartRole::Hair && !Slice.AlphaBlend) {
                InstanceFlags |= interop::InstanceFlagHairStencil;
                ++F.HairStencilInstanceCount;
            }
        }

        const bool HasValidCurrentPalette = Object.HasSkinning && Object.BoneCount > 0u &&
            (static_cast<usize>(Object.BonePaletteOffset) + Object.BoneCount <= ActiveScene.BoneMatrices.size());
        const bool UseMeshSkinning =
            HasValidCurrentPalette && (Slice.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0u;

        ActiveMorphRange SubMorphs{};
        if (Slice.MorphTargetCount > 0u && ChosenLod < 2u) {
            if (!ObjectMorphs) {
                ObjectMorphs = AppendObjectMorphChannels(F, Object, Slice.MorphTargetCount);
            }
            SubMorphs = *ObjectMorphs;
        }
        const u32 DeformedVertexBase = F.DeformedVertexCount;
        if (UseMeshSkinning || SubMorphs.Count > 0u) {
            InstanceFlags |= interop::InstanceFlagDeformed;
            AppendDeformJob(F, Object, Slice, UseMeshSkinning, SubMorphs);
        }

        if (!Slice.AlphaBlend && !AssetCache.GetMaterialCustomShaderPath(Slice.MaterialIndex).empty()) {
            InstanceFlags |= interop::InstanceFlagCustomShader;
        }

        if (!Slice.AlphaBlend) {
            F.MainViewHasInstances[MainViewOf(InstanceFlags)] = true;
        }

        const auto CurrentInstanceIndex = static_cast<u32>(F.CpuInstances.size());
        GpuInstanceData Instance{};
        Instance.CameraRelativeModel = Frame.CameraRelativeModel;
        Instance.PreviousCameraRelativeModel = Frame.PreviousCameraRelativeModel;
        Instance.BoundingSphere = core::Vec4{Bounds.Center, Bounds.Radius};
        Instance.TintColor = Object.TintColor;
        Instance.ShaderParams = Object.ShaderParams;
        Instance.FirstIndex = LodFirstIndex;
        Instance.IndexCount = LodIndexCount;
        Instance.BaseVertex = Slice.BaseVertex;
        Instance.MaterialIndex = Slice.MaterialIndex;
        Instance.UvScale = Object.UvScale;
        Instance.EmissionScale = Object.EmissionScale;
        if (Object.SourceOfLight) {
            Instance.SourceOfLight = *Object.SourceOfLight;
            InstanceFlags |= interop::InstanceFlagLightSource;
        }
        Instance.Flags = InstanceFlags;
        Instance.ExtraVertexBase = Slice.ExtraVertexBase;
        Instance.DeformedVertexBase = DeformedVertexBase;
        Instance.FaceForward.w = static_cast<f32>(CharacterId.value_or(0u));
        if (Shading.IsToon) {
            SetToonFaceFrame(Instance, Object, Frame, Bounds.RestRadius, ActiveScene.Camera.WorldOrigin);
        }
        F.CpuInstances.push_back(Instance);
        if (F.HasLocalShadows && Object.CastShadows && !Slice.AlphaBlend &&
            (InstanceFlags & interop::InstanceFlagDeformed) == 0u) {
            F.ShadowCasterKeys.resize(F.CpuInstances.size());
            F.ShadowCasterKeys.back() =
                MakeShadowCasterKey(Object, Instance, AssetCache.FindMaterialData(Slice.MaterialIndex));
        }
        F.TotalPbrTriangles += LodIndexCount / 3u;

        const bool DrawSeeThrough = Shading.IsToon && Shading.IsEyeOrBrow() && F.ToonConfig.Shading.SeeThroughEnabled &&
            (Shading.ToonFlags & asset::MaterialToonFlags::DisableSeeThrough) == 0u;
        const u64 TieKey = (static_cast<u64>(ObjectIndex) << 16u) | (static_cast<u64>(SubIndex) & 0xFFFFULL);
        AppendSliceDrawItems(
            F,
            Object,
            Slice,
            Instance,
            CurrentInstanceIndex,
            TieKey,
            DrawSeeThrough,
            PreparedFrustumPlanes
        );
    }
}

bool Renderer::ImplState::PreparePbrFrame(FrameState& F) {
    F.SurfacePipelines = &SelectSurfacePipelines();
    core::Vec3& SafeSun = F.SafeSun;
    u32& PbrInstanceCount = F.PbrInstanceCount;
    std::vector<GpuInstanceData>& CpuInstances = F.CpuInstances;
    std::vector<GpuActiveMorphChannel>& CpuActiveMorphs = F.CpuActiveMorphs;
    std::vector<TransparentDrawItem>& TransparentDraws = F.TransparentDraws;
    std::vector<TransparentDrawItem>& SeeThroughDraws = F.SeeThroughDraws;
    u32& ToonInstanceCount = F.ToonInstanceCount;
    u32& HairStencilInstanceCount = F.HairStencilInstanceCount;
    bool& RunDepthPrepass = F.RunDepthPrepass;
    bool& RunSeeThrough = F.RunSeeThrough;
    bool& RunScreenOcclusion = F.RunScreenOcclusion;
    RenderToonSettings& ToonConfig = F.ToonConfig;

    PLANA_PROFILE_SCOPE("Renderer::PreparePbrFrame");
    AssetCache.BeginFrameUploads();
    AssetCache.SetMaterialSampler(EnsureMaterialSampler(ActiveScene.PostProcess.TextureMaxAnisotropy));
    AssetCache.SetMaterialOverrides(ActiveScene.MaterialOverrides);

    if (!EnsureShadowMapArray(ActiveScene.Environment.ShadowMapResolution)) {
        return false;
    }
    BakeIblEnvironmentIfNeeded(SafeSun, ActiveScene.Environment);
    UpdateToonRampAtlas(ToonConfig);
    EnsureToonMatCap();
    UpdateColorLut(ActiveScene.PostProcess.ColorGrading);
    if (ActiveScene.PostProcess.ToneMapper == ToneMapOperator::TonyMcMapface) {
        EnsureTonyLut();
    }

    const core::WorldPosition64 EffectivePreviousCameraOrigin =
        CameraHistory.HasPreviousCamera ? CameraHistory.PreviousCameraOrigin : ActiveScene.Camera.WorldOrigin;
    CameraData PreparedCamera = ActiveScene.Camera;
    const u32 PreparedWidth = ViewportCompositionMode ? ViewportWidth : TargetWidth;
    const u32 PreparedHeight = ViewportCompositionMode ? ViewportHeight : TargetHeight;
    if (PreparedHeight > 0) {
        PreparedCamera.AspectRatio = static_cast<f32>(PreparedWidth) / static_cast<f32>(PreparedHeight);
    }
    const std::array<core::Vec4, 6> PreparedFrustumPlanes =
        ExtractFrustumPlanesZo(PreparedCamera.ComputeCameraRelativeViewProj());

    F.HasLocalShadows = ActiveScene.LocalLightSettings.MaxShadowedLights > 0u &&
        std::ranges::any_of(ActiveScene.LocalLights, &RenderLocalLight::CastShadows);
    CpuInstances.reserve(ActiveScene.Objects.size() * 2u + 1u);
    std::vector<GpuSubmeshDrawSlice> SubmeshSlices;

    for (usize ObjectIndex = 0; ObjectIndex < ActiveScene.Objects.size(); ++ObjectIndex) {
        AppendObjectInstances(F, ObjectIndex, EffectivePreviousCameraOrigin, PreparedFrustumPlanes, SubmeshSlices);
    }
    AppendParticleMeshInstances(F);
    MarkStillCasters(F);
    for (CasterMap& Map : Shadows.CascadeCasterMaps) {
        if (!EnsureCasterMap(Map, F.ToonInstanceCount > 0u ? Shadows.ShadowMapResolution : 0u)) {
            return false;
        }
    }

    PLANA_PROFILE_SCOPE("Renderer::FinalizePbrInstances");
    const auto BackToFront = [](const TransparentDrawItem& Lhs, const TransparentDrawItem& Rhs) {
        const f32 DepthL = std::isfinite(Lhs.CameraDepthSquared) ? Lhs.CameraDepthSquared : 0.0f;
        const f32 DepthR = std::isfinite(Rhs.CameraDepthSquared) ? Rhs.CameraDepthSquared : 0.0f;
        if (DepthL != DepthR) {
            return DepthL > DepthR;
        }
        return Lhs.TieKey < Rhs.TieKey;
    };
    std::ranges::sort(TransparentDraws, BackToFront);
    std::ranges::sort(SeeThroughDraws, BackToFront);

    const bool WantsSeeThrough = ToonConfig.Shading.SeeThroughEnabled && HairStencilInstanceCount > 0u &&
        !SeeThroughDraws.empty() && Pipelines.PrepassHairStencilPipeline.IsValid() &&
        F.SurfacePipelines->SeeThroughSingleSidedPipeline.IsValid() &&
        F.SurfacePipelines->SeeThroughDoubleSidedPipeline.IsValid();
    const bool PrepassAvailable =
        Pipelines.PrepassSingleSidedPipeline.IsValid() && Pipelines.PrepassDoubleSidedPipeline.IsValid();
    const bool WantsScreenOcclusion = !CpuInstances.empty() &&
        (ActiveScene.PostProcess.AmbientOcclusion.Enabled || ActiveScene.Environment.ContactShadowLengthM > 0.0f) &&
        Pipelines.ScreenOcclusionPipeline.IsValid() && Pipelines.ScreenOcclusionDenoisePipeline.IsValid();
    const RenderScreenReflectionSettings& ReflectionConfig = ActiveScene.PostProcess.ScreenReflections;
    const bool WantsScreenReflections = !CpuInstances.empty() &&
        ReflectionConfig.Quality != ScreenReflectionQuality::Off && ReflectionConfig.MaxRoughness > 0.0f &&
        ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa &&
        Pipelines.PrepassNormalRoughnessSingleSidedPipeline.IsValid() &&
        Pipelines.PrepassNormalRoughnessDoubleSidedPipeline.IsValid() &&
        Pipelines.PrepassNormalRoughnessHairStencilPipeline.IsValid() &&
        Pipelines.ScreenReflectionTracePipeline.IsValid() && Pipelines.ScreenReflectionResolvePipeline.IsValid();
    const bool WantsLightVisibility = !CpuInstances.empty() && RhiDevice.GetProperties().SupportsRayQuery &&
        ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa && Pipelines.LightVisibilityPipeline.IsValid() &&
        Pipelines.LightVisibilityFilterPipeline.IsValid();
    const bool WantsHairDepth = ToonInstanceCount > 0u && HairStencilInstanceCount > 0u &&
        (ToonConfig.Shading.HairShadowEnabled || WantsSeeThrough) && Pipelines.HairDepthOnlyPipeline.IsValid();
    F.RunHairDepth = WantsHairDepth;
    RunDepthPrepass = PrepassAvailable &&
        ((ToonInstanceCount > 0u &&
          (ToonConfig.Shading.RimEnabled || (ToonConfig.Shading.HairShadowEnabled && !WantsHairDepth) ||
           WantsSeeThrough)) ||
         WantsScreenOcclusion || WantsScreenReflections || WantsLightVisibility);
    RunScreenOcclusion = RunDepthPrepass && WantsScreenOcclusion;
    RunSeeThrough = RunDepthPrepass && WantsSeeThrough;
    F.RunScreenReflections = RunDepthPrepass && WantsScreenReflections;
    F.RunLightVisibility = RunDepthPrepass && WantsLightVisibility;
    F.RunOcclusionCulling = PrepassAvailable && !CpuInstances.empty() && ActiveScene.PostProcess.GpuCullingEnabled &&
        ActiveScene.PostProcess.OcclusionCullingEnabled && Pipelines.OcclusionCullPipeline.IsValid() &&
        Pipelines.DepthPyramidBuildPipeline.IsValid();

    if (!PlaceDeformedVertices(F)) {
        return false;
    }
    AssetCache.SyncMaterialBuffer();
    PbrInstanceCount = static_cast<u32>(CpuInstances.size());
    const usize TotalBoneMatrices = ActiveScene.BoneMatrices.size() + ActiveScene.PreviousBoneMatrices.size();
    if (!EnsureInstanceAndIndirectCapacity(PbrInstanceCount) || !EnsureBonePaletteCapacity(TotalBoneMatrices) ||
        !EnsureActiveMorphCapacity(CpuActiveMorphs.size())) {
        return false;
    }
    return true;
}

void Renderer::ImplState::UploadInstanceBuffers(const FrameState& F) {
    const std::vector<GpuInstanceData>& CpuInstances = F.CpuInstances;
    const std::vector<GpuActiveMorphChannel>& CpuActiveMorphs = F.CpuActiveMorphs;
    const u32 RingSlot = F.RingSlot;
    if (!CpuInstances.empty() &&
        !FrameBuffers.InstanceBuffers[RingSlot]
             .Upload(RhiDevice, CpuInstances.data(), CpuInstances.size() * sizeof(GpuInstanceData))) {
        PLANA_LOG_ERROR("The {} instances of this frame could not be uploaded", CpuInstances.size());
    }
    const usize CurrentBoneCount = ActiveScene.BoneMatrices.size();
    const usize PreviousBoneCount = ActiveScene.PreviousBoneMatrices.size();
    if (CurrentBoneCount + PreviousBoneCount > 0u) {
        if (void* MappedBones = RhiDevice.MapBuffer(FrameBuffers.BonePaletteBuffers[RingSlot]);
            MappedBones != nullptr) {
            auto* DestinationMatrices = static_cast<core::Mat4*>(MappedBones);
            if (CurrentBoneCount > 0u) {
                std::memcpy(
                    DestinationMatrices,
                    ActiveScene.BoneMatrices.data(),
                    CurrentBoneCount * sizeof(core::Mat4)
                );
            }
            if (PreviousBoneCount > 0u) {
                std::memcpy(
                    DestinationMatrices + CurrentBoneCount,
                    ActiveScene.PreviousBoneMatrices.data(),
                    PreviousBoneCount * sizeof(core::Mat4)
                );
            }
            RhiDevice.UnmapBuffer(FrameBuffers.BonePaletteBuffers[RingSlot]);
        }
    }
    if (!CpuActiveMorphs.empty()) {
        if (void* MappedMorphs = RhiDevice.MapBuffer(FrameBuffers.ActiveMorphBuffers[RingSlot]);
            MappedMorphs != nullptr) {
            std::memcpy(MappedMorphs, CpuActiveMorphs.data(), CpuActiveMorphs.size() * sizeof(GpuActiveMorphChannel));
            RhiDevice.UnmapBuffer(FrameBuffers.ActiveMorphBuffers[RingSlot]);
        }
    }
}

void Renderer::ImplState::PopulateToonSceneGlobals(
    const FrameState& F,
    f32 PixelScale,
    GpuSceneGlobals& Globals
) const {
    const RenderToonSettings& ToonConfig = F.ToonConfig;
    Globals.ExposureBufferBindless = AutoExposure.ExposureStateBuffer.GetIndexForGpuTable();
    Globals.ToonLightParams = core::Vec4{
        ToonConfig.Shading.DirectLightScale,
        ToonConfig.Shading.AmbientScale,
        ToonConfig.Shading.IblFlattenBlend,
        ToonConfig.Shading.MinShadowLightRatio,
    };
    Globals.ToonIndirectParams = core::Vec4{
        ToonConfig.Shading.IndirectCameraPullBlend,
        ToonConfig.Shading.IndirectHeadSphericalBlend,
        ToonConfig.Shading.IndirectMaxSaturation,
        ToonConfig.Shading.IndirectSkinSaturation,
    };
    Globals.ToonIndirectRangeAndOutline = core::Vec4{
        ToonConfig.Shading.IndirectMinValueRatio,
        ToonConfig.Shading.IndirectMaxValueRatio,
        0.0f,
        ToonConfig.Shading.OutlineFlattenViewZBlend,
    };
    Globals.ToonLightLimitParams = core::Vec4{
        ToonConfig.Shading.LightMaxRatio,
        ToonConfig.Shading.RimLightFacingBlend,
        ToonConfig.Shading.RimFresnelExponent,
        ToonConfig.Shading.RimDarkStrength,
    };
    Globals.ToonCoolTintAndBlend = core::Vec4{ToonConfig.Shading.ShadowCoolTint, ToonConfig.Shading.ShadowCoolBlend};
    const f32 HorizontalCosSpan = std::max(
        1.0f - std::cos(glm::radians(std::clamp(ToonConfig.Shading.SeeThroughHorizontalAngleDeg, 5.0f, 90.0f))),
        1e-3f
    );
    const f32 VerticalCosSpan = std::max(
        1.0f - std::cos(glm::radians(std::clamp(ToonConfig.Shading.SeeThroughVerticalAngleDeg, 5.0f, 90.0f))),
        1e-3f
    );
    Globals.ToonSeeThroughParams = core::Vec4{
        ToonConfig.Shading.SeeThroughMaxDepthM,
        HorizontalCosSpan,
        VerticalCosSpan,
        ToonConfig.Shading.LocalLightValuePreserveBlend,
    };
    Globals.ToonFabricParams = core::Vec4{
        ToonConfig.Shading.FabricSheenStrength,
        ToonConfig.Shading.FabricRimDarkeningStrength,
        0.0f,
        0.0f,
    };
    Globals.ToonSssTintAndStrength = core::Vec4{ToonConfig.Shading.SssTint, ToonConfig.Shading.SssStrength};
    Globals.ToonRimColorAndStrength = core::Vec4{ToonConfig.Shading.RimColor, ToonConfig.Shading.RimStrength};
    Globals.ToonRimParams = core::Vec4{
        ToonConfig.Shading.RimWidthPixels * PixelScale,
        ToonConfig.Shading.RimDepthThresholdM,
        ToonConfig.Shading.RimShadowSideScale,
        ToonConfig.Shading.RimEnabled ? 1.0f : 0.0f,
    };
    Globals.ToonFaceParams = core::Vec4{
        ToonConfig.Shading.FaceSdfSoftnessRatio,
        ToonConfig.Shading.FaceSphericalNormalBlend,
        ToonConfig.Shading.FaceNoseLineStrength,
        ToonConfig.Shading.EyeAlwaysLitRatio,
    };
    Globals.ToonHairShadowParams = core::Vec4{
        ToonConfig.Shading.HairShadowOffsetPixels * PixelScale,
        ToonConfig.Shading.HairShadowStrength,
        ToonConfig.Shading.HairShadowMaxDepthM,
        ToonConfig.Shading.HairShadowEnabled ? 1.0f : 0.0f,
    };
    Globals.ToonHairSpecularParams = core::Vec4{
        ToonConfig.Shading.HairSpecularStrength,
        ToonConfig.Shading.HairSpecularExponent,
        ToonConfig.Shading.HairSpecularShiftRatio,
        ToonConfig.Shading.HairSphericalBlend,
    };
    Globals.ToonHairSpecularParams2 = core::Vec4{
        ToonConfig.Shading.HairSecondaryStrength,
        ToonConfig.Shading.HairSecondaryExponent,
        ToonConfig.Shading.HairSecondaryShiftRatio,
        ToonConfig.Shading.HairViewLockBlend,
    };
    Globals.ToonEyeParams = core::Vec4{
        ToonConfig.Shading.EyeParallaxDepthUv,
        ToonConfig.Shading.EyeHighlightStrength,
        ToonConfig.Shading.EyeHighlightExponent,
        ToonConfig.Shading.SeeThroughOpacity,
    };
    Globals.ToonSpecularParams = core::Vec4{
        ToonConfig.Shading.SpecularStrength,
        ToonConfig.Shading.MatCapStrength,
        ToonConfig.Shading.MatCapShadowScale,
        0.0f,
    };
    Globals.ToonOutlineParams = core::Vec4{
        ToonConfig.Shading.OutlineWidthPixels * PixelScale,
        ToonConfig.Shading.OutlineMaxWidthM,
        ToonConfig.Shading.OutlineFadeStartM,
        ToonConfig.Shading.OutlineFadeStartM + ToonConfig.Shading.OutlineFadeLengthM,
    };
    Globals.ToonOutlineColorAndBias =
        core::Vec4{ToonConfig.Shading.OutlineDarkTint, ToonConfig.Shading.OutlineDepthBiasNdc};
    Globals.ToonRampAtlasBindless = LookTextures.ToonRampAtlasBindless;
    Globals.ToonMatCapBindless = LookTextures.ToonMatCapBindless;
    Globals.PrepassDepthBindless =
        F.RunDepthPrepass ? Targets.PrepassDepth.GetIndexForGpuTable() : rhi::Device::InvalidBindlessIndex;
    Globals.ToonHairDepthBindless =
        F.RunHairDepth ? Targets.ToonHairDepth.GetIndexForGpuTable() : rhi::Device::InvalidBindlessIndex;
    Globals.ScreenOcclusionBindless =
        F.RunScreenOcclusion ? Targets.ScreenOcclusion[1].GetIndexForGpuTable() : rhi::Device::InvalidBindlessIndex;
    Globals.ToonScreenAoStrength = ToonConfig.Shading.ScreenAoStrength;
}

bool Renderer::ImplState::UploadPbrFrameData(FrameState& F) {
    core::Vec3& SafeSun = F.SafeSun;
    core::Vec2& ScreenJitterNdc = F.ScreenJitterNdc;
    RenderToonSettings& ToonConfig = F.ToonConfig;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    std::array<core::Mat4, 4>& CascadeMatrices = F.CascadeMatrices;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;

    core::Vec4 CascadeSplits{};
    ComputeCascadedShadowMatrices(
        Camera,
        SafeSun,
        ActiveScene.Environment,
        Shadows.ShadowMapResolution,
        ActiveCascadeCount,
        CascadeSplits,
        CascadeMatrices
    );
    Shadows.LastCascadeSplits = {CascadeSplits.x, CascadeSplits.y, CascadeSplits.z, CascadeSplits.w};

    core::Mat4 JitteredProj = Camera.ComputeProjection();
    if (ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa) {
        const u32 SampleIndex = static_cast<u32>((TemporalFrame() % 8ULL) + 1ULL);
        const f32 JitterX = (HaltonSequence(SampleIndex, 2u) - 0.5f) * 2.0f / static_cast<f32>(std::max(1u, ViewW));
        const f32 JitterY = (HaltonSequence(SampleIndex, 3u) - 0.5f) * 2.0f / static_cast<f32>(std::max(1u, ViewH));
        const i32 ShiftColumn = Camera.Orthographic ? 3 : 2;
        JitteredProj[ShiftColumn][0] += JitterX;
        JitteredProj[ShiftColumn][1] += JitterY;
        ScreenJitterNdc = core::Vec2{-JitterX, -JitterY};
    }
    const core::Mat4 JitteredViewProj = JitteredProj * Camera.ComputeCameraRelativeView();

    const core::Mat4 PreviousAdjustedViewProj =
        CameraHistory.HasPreviousCamera ? CameraHistory.PreviousUnjitteredViewProj : UnjitteredViewProj;

    GpuSceneGlobals Globals{};
    Globals.CameraRelativeViewProj = JitteredViewProj;
    Globals.UnjitteredViewProj = UnjitteredViewProj;
    Globals.PreviousUnjitteredViewProj = PreviousAdjustedViewProj;
    Globals.InverseViewProj = glm::inverse(UnjitteredViewProj);
    Globals.CascadeViewProj = CascadeMatrices;
    Globals.CascadeSplitsViewZ = CascadeSplits;
    Globals.SunDirectionAndIntensity = core::Vec4{SafeSun, ActiveScene.Environment.SunIntensity};
    Globals.SunColorAndIblIntensity = core::Vec4{
        ActiveScene.Environment.SunColor,
        ActiveScene.Environment.IblIntensity,
    };
    Globals.SkyHorizonColor = core::Vec4{ActiveScene.Environment.SkyHorizonColor, 1.0f};
    Globals.SkyZenithColor = core::Vec4{ActiveScene.Environment.SkyZenithColor, 1.0f};
    Globals.GroundAlbedoColor = core::Vec4{ActiveScene.Environment.GroundColor, 1.0f};
    Globals.PatternOriginAndTime = core::Vec4{WrapToWorldPatternPeriod(Camera.WorldOrigin), ActiveScene.ElapsedSec};
    Globals.IrradianceCubeBindless = Ibl.IrradianceCubeBindless;
    Globals.PrefilteredCubeBindless = Ibl.PrefilteredCubeBindless;
    Globals.SkyCubeBindless = Ibl.SkyCubeBindless;
    Globals.BrdfLutBindless = Ibl.BrdfLutBindless;
    Globals.ShadowArrayBindless = Shadows.ShadowArray.GetIndexForGpuTable();
    Globals.NoiseFrame = ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa
        ? static_cast<u32>(TemporalFrame() % 64ULL)
        : 0u;
    Globals.CascadeCount = ActiveCascadeCount;
    for (u32 Index = 0; Index < MaxShadowCascades; ++Index) {
        Globals.CascadeCasterMapBindless[Index] = Shadows.CascadeCasterMaps[Index].Texture.GetIndexForGpuTable();
    }
    Globals.CameraExposure = ActiveScene.CameraExposure;
    Globals.VertexBufferBindless = AssetCache.GetVertexBuffer().GetIndexForGpuTable();
    Globals.InstanceBufferBindless = FrameBuffers.InstanceBuffers[RingSlot].GetIndexForGpuTable();
    Globals.IndexBufferBindless = AssetCache.GetIndexBuffer().GetIndexForGpuTable();
    Globals.ExtraVertexBufferBindless = AssetCache.GetExtraVertexBuffer().GetIndexForGpuTable();
    Globals.MaterialBufferBindless = AssetCache.GetMaterialBuffer().GetIndexForGpuTable();
    Globals.ShadowNormalBias = ActiveScene.Environment.ShadowNormalBiasM;
    Globals.ShadowPcfRadius = ActiveScene.PostProcess.Advanced.SunShadowFilterScale /
        static_cast<f32>(std::max(1u, Shadows.ShadowMapResolution));
    Globals.VisualizationMode = ActiveScene.PostProcess.VisualizationMode;
    Globals.GiSurfaceBias = ActiveScene.PostProcess.Advanced.GiSurfaceBiasFraction;
    Globals.LocalShadowFilterScale = ActiveScene.PostProcess.Advanced.LocalShadowFilterScale;
    Globals.DeformedVertexBufferBindless = Deform.DeformedVertexBuffer.GetIndexForGpuTable();

    const f32 ViewWf = static_cast<f32>(std::max(1u, ViewW));
    const f32 ViewHf = static_cast<f32>(std::max(1u, ViewH));
    const f32 PixelScale = ViewHf / std::max(1.0f, ToonConfig.OutlineReferenceHeightPixels);
    Globals.CameraRelativeView = Camera.ComputeCameraRelativeView();
    Globals.ViewportSizeAndInverse = core::Vec4{ViewWf, ViewHf, 1.0f / ViewWf, 1.0f / ViewHf};
    Globals.CameraParams = core::Vec4{
        Camera.NearPlane,
        Camera.FarPlane,
        std::tan(Camera.FovYRadians * 0.5f),
        Camera.AspectRatio,
    };
    Globals.CameraOrthographic = Camera.Orthographic ? 1u : 0u;
    Globals.CameraOrthographicHalfHeight = Camera.Orthographic ? 0.5f * Camera.OrthographicHeight : 0.0f;
    PopulateToonSceneGlobals(F, PixelScale, Globals);
    if (F.RunScreenReflections) {
        const ScreenReflectionTraceShape Shape =
            ScreenReflectionTraceShapeFor(ActiveScene.PostProcess.ScreenReflections.Quality);
        F.RunScreenReflections = Targets.TaaHistoryValid && CameraHistory.HasPreviousCamera &&
            EnsureScreenReflectionTargets(ViewW / Shape.ResolutionDivisor, ViewH / Shape.ResolutionDivisor);
    }
    Globals.ScreenReflectionBindless = F.RunScreenReflections
        ? Targets.ScreenReflection[AccumulatedReflectionIndex(RenderedFrames)].GetIndexForGpuTable()
        : rhi::Device::InvalidBindlessIndex;
    OrderTransparentRuns(F);
    if (!PrepareLocalLights(Camera, RingSlot, Globals) || !PrepareDecals(Camera, RingSlot, Globals) ||
        !PrepareVolumetrics(Camera, RingSlot, ViewW, ViewH) || !PrepareParticles(Camera, RingSlot)) {
        return false;
    }
    PlanLocalShadowDraws(F);
    HideIdleParticleMeshInstances(F);
    UploadInstanceBuffers(F);
    if (VolumetricFog.FogActive) {
        Globals.FogParamsBindless = VolumetricFog.FogParamsRing.Bindless[RingSlot];
        Globals.FogIntegratedBindless = VolumetricFog.FogIntegrated.GetIndexForGpuTable();
    }
    PrepareReflectionProbes(Camera, RingSlot, SafeSun, Globals);
    if (!PrepareRayScene(F) || !PrepareProbeGi(F, Globals)) {
        return false;
    }
    Globals.HasRayScene = RayScene.Active ? 1u : 0u;
    Globals.LightVisibilityBindless =
        RayScene.Active && F.RunLightVisibility ? Targets.LightVisibility.GetIndexForGpuTable() : rhi::Device::InvalidBindlessIndex;
    PrepareOcclusionCulling(F);

    if (void* MappedGlobals = RhiDevice.MapBuffer(FrameBuffers.GlobalsBuffers[RingSlot]); MappedGlobals != nullptr) {
        std::memcpy(MappedGlobals, &Globals, sizeof(GpuSceneGlobals));
        RhiDevice.UnmapBuffer(FrameBuffers.GlobalsBuffers[RingSlot]);
    }
    return true;
}

PbrPushConstants Renderer::ImplState::ReadPbrGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder) {
    PbrPushConstants Push{};
    Push.GlobalsBufferBindless = FrameBuffers.GlobalsBindless[F.RingSlot];
    Push.InstanceBufferBindless = Builder.ReadBuffer(FrameBuffers.InstanceBuffers[F.RingSlot]);
    Builder.ReadBuffer(AssetCache.GetVertexBuffer(), rhi::ResourceState::VertexAndIndexBuffer);
    Builder.ReadBuffer(AssetCache.GetIndexBuffer(), rhi::ResourceState::VertexAndIndexBuffer);
    Builder.ReadBuffer(AssetCache.GetMaterialBuffer());
    Builder.ReadBuffer(AssetCache.GetExtraVertexBuffer());
    if (!F.DeformJobs.empty()) {
        Builder.ReadBuffer(Deform.DeformedVertexBuffer);
    }
    Builder.ReadBuffer(AutoExposure.ExposureStateBuffer);
    for (CasterMap& Map : Shadows.CascadeCasterMaps) {
        if (Map.Texture.IsValid()) {
            Builder.ReadTexture(Map.Texture);
        }
    }
    if (Shadows.LocalCasterMap.Texture.IsValid()) {
        Builder.ReadTexture(Shadows.LocalCasterMap.Texture);
    }
    ReadProbeGi(Builder);
    return Push;
}

ShadowPushConstants Renderer::ImplState::ReadShadowGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder) {
    Builder.ReadBuffer(AssetCache.GetVertexBuffer(), rhi::ResourceState::VertexAndIndexBuffer);
    Builder.ReadBuffer(AssetCache.GetIndexBuffer(), rhi::ResourceState::VertexAndIndexBuffer);
    ShadowPushConstants Push{};
    Push.InstanceBufferBindless = Builder.ReadBuffer(FrameBuffers.InstanceBuffers[F.RingSlot]);
    Push.MaterialBufferBindless = Builder.ReadBuffer(AssetCache.GetMaterialBuffer());
    Push.ExtraVertexBufferBindless = Builder.ReadBuffer(AssetCache.GetExtraVertexBuffer());
    return Push;
}

void Renderer::ImplState::ReadRayHitGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder) {
    Builder.ReadBuffer(FrameBuffers.InstanceBuffers[F.RingSlot]);
    Builder.ReadBuffer(AssetCache.GetVertexBuffer());
    Builder.ReadBuffer(AssetCache.GetIndexBuffer());
    Builder.ReadBuffer(AssetCache.GetMaterialBuffer());
    ReadProbeGi(Builder);
}

void Renderer::ImplState::ReadIndirectDraws(const FrameState& F, RenderGraph::PassBuilder& Builder) {
    Builder.ReadBuffer(FrameBuffers.IndirectBuffers[F.RingSlot], rhi::ResourceState::IndirectArgument);
    Builder.ReadBuffer(FrameBuffers.DrawCountBuffers[F.RingSlot], rhi::ResourceState::IndirectArgument);
}

void Renderer::ImplState::ReadProbeGi(RenderGraph::PassBuilder& Builder) {
    if (ProbeGi.Active) {
        Builder.ReadTexture(ProbeGi.IrradianceAtlas.Texture);
        Builder.ReadTexture(ProbeGi.DistanceAtlas.Texture);
        Builder.ReadBuffer(ProbeGi.ProbeStates);
    }
}

core::Vec4 Renderer::ImplState::MakeCookieRightAndTexture(const RenderLocalLight& Light, const core::Vec3& Direction) {
    const core::Vec3 Across = Light.Right - Direction * glm::dot(Light.Right, Direction);
    const f32 LengthSquared = glm::dot(Across, Across);
    const core::Vec3 Right = (LengthSquared > 1e-8f) ? Across / std::sqrt(LengthSquared) : core::Axis::Right;
    return core::Vec4{Right, ResolveLightTextureSlot(Light.CookieTexturePath)};
}

f32 Renderer::ImplState::ResolveLightTextureSlot(const std::string& TexturePath) {
    u32 Texture = rhi::Device::InvalidBindlessIndex;
    if (!TexturePath.empty() && Assets != nullptr) {
        Texture = AssetCache.ResolveTexture(*Assets, TexturePath, true);
    }
    return Texture == rhi::Device::InvalidBindlessIndex ? 0.0f : static_cast<f32>(Texture + 1u);
}

void Renderer::ImplState::MarkBeamLights(const CameraData& Camera) {
    VolumetricFog.CpuFogParams.BeamCount = 0;
    const RenderVolumetricSettings& Fog = ActiveScene.Volumetrics;
    if (!Fog.Enabled || !Fog.SpotBeamsEnabled || Fog.BeamMaxLights == 0u) {
        return;
    }
    const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
    VolumetricFog.BeamCandidates.clear();
    for (u32 Index = 0; Index < static_cast<u32>(Lights.size()); ++Index) {
        const RenderLocalLight& Light = Lights[Index];
        if (Light.Type != RenderLocalLightType::Spot || Light.VolumetricScale <= 0.0f ||
            !IsLightSphereInFrustum(Index, Camera)) {
            continue;
        }
        const f32 Distance =
            std::max(glm::length(core::Vec3(LightClusters.CpuLocalLights[Index].PositionAndRange)), 0.5f);
        VolumetricFog.BeamCandidates.push_back(
            LocalShadowCandidate{.LightIndex = Index, .Priority = std::max(Light.RangeM, 0.01f) / Distance}
        );
    }
    std::ranges::stable_sort(
        VolumetricFog.BeamCandidates,
        [](const LocalShadowCandidate& Lhs, const LocalShadowCandidate& Rhs) {
            return Lhs.Priority > Rhs.Priority;
        }
    );
    const u32 MaxBeams =
        std::min<u32>(Fog.BeamMaxLights, 4u * static_cast<u32>(VolumetricFog.CpuFogParams.BeamLightIndices.size()));
    for (const LocalShadowCandidate& Candidate : VolumetricFog.BeamCandidates) {
        if (VolumetricFog.CpuFogParams.BeamCount >= MaxBeams) {
            break;
        }
        LightClusters.CpuLocalLights[Candidate.LightIndex].RadianceAndType.w = LocalLightSpotBeam;
        const u32 Beam = VolumetricFog.CpuFogParams.BeamCount++;
        VolumetricFog.CpuFogParams.BeamLightIndices[Beam / 4u][static_cast<i32>(Beam % 4u)] = Candidate.LightIndex;
    }
}

bool Renderer::ImplState::PrepareLocalLights(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals) {
    const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
    LightClusters.LastToonKeyLightIndex = 0xFFFFFFFFu;
    VolumetricFog.CpuFogParams.BeamCount = 0;
    LightClusters.CpuLocalLights.clear();
    LightClusters.CpuLightSpheres.clear();
    const core::Mat4 View = Camera.ComputeCameraRelativeView();
    for (const RenderLocalLight& Light : Lights) {
        const core::Vec3 Position = Light.WorldPosition.ToCameraRelative(Camera.WorldOrigin);
        const f32 Range = std::max(Light.RangeM, 0.01f);
        const f32 LengthSquared = glm::dot(Light.Direction, Light.Direction);
        const core::Vec3 Direction =
            (LengthSquared > 1e-8f) ? (Light.Direction / std::sqrt(LengthSquared)) : core::Axis::Forward;
        const bool IsPoint = Light.Type == RenderLocalLightType::Point;
        const bool IsSpot = Light.Type == RenderLocalLightType::Spot;
        if (Light.Type == RenderLocalLightType::Rect && !EnsureAreaLightTable()) {
            return false;
        }
        const f32 CosOuter = IsSpot ? std::cos(Light.OuterConeRadians) : -1.0f;
        const f32 CosInner = IsSpot ? std::cos(Light.InnerConeRadians) : 1.0f;
        if (IsSpot && Light.ToonKeyLight && LightClusters.LastToonKeyLightIndex == 0xFFFFFFFFu) {
            LightClusters.LastToonKeyLightIndex = static_cast<u32>(LightClusters.CpuLocalLights.size());
        }
        LightClusters.CpuLocalLights.push_back(
            GpuLocalLight{
                .PositionAndRange = core::Vec4{Position, Range},
                .RadianceAndType = core::Vec4{Light.Color * std::max(Light.Intensity, 0.0f), GpuLightType(Light.Type)},
                .DirectionAndCosOuter = core::Vec4{Direction, CosOuter},
                .SpotParams =
                    core::Vec4{
                        CosInner,
                        1.0f / std::max(CosInner - CosOuter, 1.0e-4f),
                        Light.VolumetricScale,
                        -1.0f,
                    },
                .CookieRightAndTexture =
                    IsPoint ? core::Vec4{1.0f, 0.0f, 0.0f, 0.0f} : MakeCookieRightAndTexture(Light, Direction),
                .IesProfile =
                    core::Vec4{IsSpot ? ResolveLightTextureSlot(Light.IesProfilePath) : 0.0f, 0.0f, 0.0f, 0.0f},
                .RectSizeAndSource = core::Vec4{
                    Light.RectHalfSizeM,
                    Light.RectTwoSided ? 2.0f : 1.0f,
                    Light.SourceAreaM2,
                },
            }
        );
        LightClusterSphere Sphere{.ViewCenter = Position, .Radius = Range};
        if (IsSpot) {
            Sphere = ComputeSpotBoundingSphere(Position, Direction, Range, Light.OuterConeRadians);
        }
        Sphere.ViewCenter = core::Vec3(View * core::Vec4{Sphere.ViewCenter, 1.0f});
        LightClusters.CpuLightSpheres.push_back(Sphere);
    }

    const LightClusterView ClusterView{
        .Shape = Camera.ComputeViewShape(),
        .NearPlane = Camera.NearPlane,
        .FarPlane = Camera.FarPlane,
    };
    BuildLightClusters(
        LightClusters.ClusterGrid,
        ClusterView,
        LightClusters.CpuLightSpheres,
        LightClusters.ClusterScratch
    );
    LightClusters.LastClusterStats = LightClusters.ClusterScratch.Stats;

    Globals.ClusterTilesX = LightClusters.ClusterGrid.TilesX;
    Globals.ClusterTilesY = LightClusters.ClusterGrid.TilesY;
    Globals.ClusterSlices = LightClusters.ClusterGrid.Slices;
    Globals.ClusterZParams =
        core::Vec4{LightClusters.ClusterScratch.ZScale, LightClusters.ClusterScratch.ZBias, 0.0f, 0.0f};
    if (LightClusters.CpuLocalLights.empty()) {
        Shadows.LocalShadowViews.clear();
        return EnsureCasterMap(Shadows.LocalCasterMap, 0u) && EnsureCasterMap(Shadows.LocalStillCasterMap, 0u);
    }
    if (!PrepareLocalShadows(Camera)) {
        return false;
    }
    const u32 CasterMapResolution = NeedsLocalCasterMap() ? Shadows.LocalShadowAtlasResolution : 0u;
    if (!EnsureCasterMap(Shadows.LocalCasterMap, CasterMapResolution) ||
        !EnsureCasterMap(Shadows.LocalStillCasterMap, CasterMapResolution)) {
        return false;
    }
    if (!Shadows.LocalShadowViews.empty()) {
        const usize ShadowBytes = Shadows.CpuLocalShadows.size() * sizeof(GpuLocalShadow);
        if (!Shadows.LocalShadowRing.Ensure(RhiDevice, ShadowBytes, "LocalShadowBuffer")) {
            return false;
        }
        Shadows.LocalShadowRing.Upload(RhiDevice, RingSlot, Shadows.CpuLocalShadows.data(), ShadowBytes);
        Globals.LocalShadowBufferBindless = Shadows.LocalShadowRing.Bindless[RingSlot];
        Globals.LocalShadowAtlasBindless = Shadows.LocalShadowAtlas.GetIndexForGpuTable();
        Globals.LocalCasterMapBindless = Shadows.LocalCasterMap.Texture.GetIndexForGpuTable();
        Globals.LocalShadowCount = static_cast<u32>(Shadows.LocalShadowViews.size());
        Globals.LocalShadowAtlasTexel = 1.0f / static_cast<f32>(Shadows.LocalShadowAtlasResolution);
    }

    MarkBeamLights(Camera);
    const usize LightBytes = LightClusters.CpuLocalLights.size() * sizeof(GpuLocalLight);
    const usize GridBytes = LightClusters.ClusterScratch.ClusterOffsetCount.size() * sizeof(u32);
    const usize IndexBytes = std::max<usize>(LightClusters.ClusterScratch.LightIndices.size(), 1u) * sizeof(u32);
    if (!LightClusters.LocalLightRing.Ensure(RhiDevice, LightBytes, "LocalLightBuffer") ||
        !LightClusters.ClusterGridRing.Ensure(RhiDevice, GridBytes, "LightClusterGrid") ||
        !LightClusters.ClusterIndexRing.Ensure(RhiDevice, IndexBytes, "LightClusterIndices")) {
        return false;
    }
    LightClusters.LocalLightRing.Upload(RhiDevice, RingSlot, LightClusters.CpuLocalLights.data(), LightBytes);
    LightClusters.ClusterGridRing
        .Upload(RhiDevice, RingSlot, LightClusters.ClusterScratch.ClusterOffsetCount.data(), GridBytes);
    LightClusters.ClusterIndexRing.Upload(
        RhiDevice,
        RingSlot,
        LightClusters.ClusterScratch.LightIndices.data(),
        LightClusters.ClusterScratch.LightIndices.size() * sizeof(u32)
    );

    Globals.AreaLightTableBindless = LookTextures.AreaLightTableBindless;
    Globals.LocalLightBufferBindless = LightClusters.LocalLightRing.Bindless[RingSlot];
    Globals.ClusterGridBindless = LightClusters.ClusterGridRing.Bindless[RingSlot];
    Globals.ClusterLightIndexBindless = LightClusters.ClusterIndexRing.Bindless[RingSlot];
    Globals.LocalLightCount = static_cast<u32>(LightClusters.CpuLocalLights.size());
    Globals.ToonKeyLightIndex = LightClusters.LastToonKeyLightIndex;
    Globals.FirstLightWithSource = FindFirstLocalLight(Lights, LocalLightKind::PointOrSpotWithSource);
    Globals.FirstRectLight = FindFirstLocalLight(Lights, LocalLightKind::Rect);
    return true;
}

}  // namespace plana::render
