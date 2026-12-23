#include <algorithm>
#include <array>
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
#include "plana/world/DrawPose.h"
#include "plana/world/LightUnits.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::render_extract {

namespace {

u64 MakeCameraCutKey(world::EntityId Entity, u32 CutSerial) noexcept {
    const u64 EntityBits = (static_cast<u64>(Entity.Index) << 32u) | static_cast<u64>(Entity.Generation);
    const u64 Key = (EntityBits * 0x9E3779B97F4A7C15ULL) + static_cast<u64>(CutSerial) + 1ULL;
    return Key != 0ULL ? Key : 1ULL;
}

u64 MakeGameCameraCutKey(u32 ViewCutSerial) noexcept {
    constexpr u64 GameCameraSalt = 0x5851F42D4C957F2DULL;
    const u64 Key = MakeCameraCutKey(world::EntityId{}, ViewCutSerial) ^ GameCameraSalt;
    return Key != 0ULL ? Key : 1ULL;
}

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

void DrawFromViewerCamera(render::RenderScene& Scene, const ViewerCameraState& Viewer) {
    Scene.CameraCutKey = MakeCameraCutKey(world::EntityId{}, Viewer.CutSerial);
    Scene.Camera.WorldOrigin = Viewer.Pose.Position;
    Scene.Camera.Forward = Viewer.Pose.GetForward();
    Scene.Camera.Up = Viewer.Pose.GetUp();
    Scene.Camera.Orthographic = false;
    Scene.PostProcess.DepthOfField.Enabled = false;
}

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

// A mesh that a light shines from this frame.
struct LightSourceMesh {
    core::Vec3 EmissionScale{1.0f, 1.0f, 1.0f};
    f32 AreaM2 = 0.0f;
    // Index of the light in RenderScene::LocalLights.
    u32 LightIndex = 0;
    // The color of the mesh's emission at luminance 1.
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
};

struct RenderExtractContext {
    RenderExtractWorld ActiveWorld;
    asset::AssetManager& Assets;
    const RenderTuningParams& RenderParams;
    bool WaitForAssets = false;
    render::RenderScene& Scene;
    const world::FrameTime& Time;
    const world::DrawnCamera& Camera;
    std::unordered_set<std::string>& ReportedUnskinnedModels;
    std::unordered_set<u64>& ReportedLightSources;
    std::unordered_map<std::string, asset::MeshLease>& LightSourceMeshes;
    std::unordered_map<u64, LightSourceMesh> LightSources;
};

const world::MaterialOverrideComponent& FindMaterialOverride(
    const RenderExtractWorld& ActiveWorld,
    world::EntityId Entity
) {
    static const world::MaterialOverrideComponent Defaults{};
    const auto* Found = ActiveWorld.TryGet<world::MaterialOverrideComponent>(Entity);
    return Found != nullptr ? *Found : Defaults;
}

void ReportUnskinnedModel(RenderExtractContext& Context, world::EntityId Entity, const std::string& MeshAssetPath) {
    if (!Context.ReportedUnskinnedModels.insert(MeshAssetPath).second) {
        return;
    }
    const auto* Name = Context.ActiveWorld.TryGet<world::NameComponent>(Entity);
    PLANA_LOG_ERROR(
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
    if (const asset::CookedModelEntry* DirectModel = Assets.FindCookedModel(MeshLogicalPath)) {
        if (!DirectModel->SkeletonLogicalPath.empty()) {
            return DirectModel->SkeletonLogicalPath;
        }
    }
    const usize Slash = MeshLogicalPath.rfind('/');
    if (Slash != std::string_view::npos && Slash > 0u) {
        const std::string_view Prefix = MeshLogicalPath.substr(0u, Slash);
        if (const asset::CookedModelEntry* ParentModel = Assets.FindCookedModel(Prefix)) {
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

world::GlobalTransformComponent DrawTransformOf(
    const RenderExtractContext& Context,
    world::EntityId Entity,
    const world::GlobalTransformComponent& Current
) {
    return world::ResolveDrawTransform(Context.ActiveWorld, Context.Time, &Context.Camera, Entity, Current);
}

template <typename ComponentType, typename Visitor>
void EachVisible(const RenderExtractContext& Context, Visitor&& Visit) {
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::GlobalVisibilityComponent, ComponentType>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const world::GlobalVisibilityComponent& Visibility,
            const ComponentType& Component) {
            if (Visibility.Visible) {
                Visit(Entity, Transform, Component);
            }
        }
    );
}

[[nodiscard]] core::Result<std::optional<asset::MeshEmissionBinary>> ReadSourceMeshEmission(
    RenderExtractContext& Context,
    world::EntityId Source,
    f32& OutScale
) {
    const auto Refuse = [](const char* Reason) {
        return core::Fail(core::ErrorCode::InvalidData, Reason);
    };
    const auto* Mesh = Context.ActiveWorld.TryGet<world::MeshComponent>(Source);
    const auto* Transform = Context.ActiveWorld.TryGet<world::GlobalTransformComponent>(Source);
    if (Mesh == nullptr || Transform == nullptr) {
        return Refuse("the source has no Mesh");
    }
    if (FindMaterialOverride(Context.ActiveWorld, Source).MaterialAssetPath.IsSet()) {
        return Refuse("the source replaces its material, so its cooked emission is not what it shows");
    }
    const core::Vec3 Scale = glm::abs(Transform->Scale);
    OutScale = Scale.x;
    if (std::max({Scale.x, Scale.y, Scale.z}) > std::min({Scale.x, Scale.y, Scale.z}) * 1.001f) {
        return Refuse("the source is scaled differently along its axes");
    }
    const std::string& Path = Mesh->MeshAssetPath.GetPath();
    asset::MeshLease& Lease = Context.LightSourceMeshes[Path];
    if (!Lease.HoldsSlot()) {
        Lease = Context.WaitForAssets ? Context.Assets.LoadMeshSync(Path) : Context.Assets.LoadMeshAsync(Path);
    }
    if (Context.Assets.GetState(Lease.Get()) == asset::AssetLoadState::Loading) {
        return std::nullopt;
    }
    const asset::MeshAssetPtr Loaded = Context.Assets.GetMesh(Lease.Get());
    if (Loaded == nullptr || !Loaded->Emission) {
        return Refuse("the source mesh does not glow, or was cooked before meshes stored their emission");
    }
    return Loaded->Emission;
}

// Ties a light to the mesh it shines from, whose emission is scaled to the light's lumens. Without a source, while the
// mesh is loading and after an error in the scene it returns a mesh of no area.
[[nodiscard]] LightSourceMesh LinkSourceMesh(
    RenderExtractContext& Context,
    world::EntityId Light,
    const world::EntityRef& SourceMesh,
    const core::Vec3& Color,
    f32 IntensityLm
) {
    if (!SourceMesh.IsSet()) {
        return {};
    }
    const world::EntityId Source = Context.ActiveWorld.Resolve(SourceMesh);
    f32 Scale = 1.0f;
    core::Result<std::optional<asset::MeshEmissionBinary>> Emission = ReadSourceMeshEmission(Context, Source, Scale);
    if (Emission && Context.LightSources.contains(Source.Pack64())) {
        Emission = core::Fail(core::ErrorCode::InvalidData, "another light already has this source");
    }
    if (!Emission) {
        if (Context.ReportedLightSources.insert(Light.Pack64()).second) {
            const auto* Name = Context.ActiveWorld.TryGet<world::NameComponent>(Light);
            PLANA_LOG_ERROR(
                "Light '{}' ignores its source_mesh: {}",
                (Name != nullptr) ? Name->Name : std::string{},
                Emission.error().Message
            );
        }
        return {};
    }
    if (!Emission->has_value()) {
        return {};
    }
    const asset::MeshEmissionBinary& Glow = **Emission;
    const core::Vec3 NitsM2 = glm::make_vec3(Glow.NitsM2.data());
    const f32 LuminanceM2 = glm::dot(NitsM2, core::Vec3{0.2126f, 0.7152f, 0.0722f});
    const LightSourceMesh Linked{
        .EmissionScale = Color * world::light_units::NitsFromLumens(IntensityLm, LuminanceM2 * Scale * Scale),
        .AreaM2 = Glow.AreaM2 * Scale * Scale,
        .LightIndex = static_cast<u32>(Context.Scene.LocalLights.size()),
        .Color = NitsM2 / LuminanceM2,
    };
    Context.LightSources.emplace(Source.Pack64(), Linked);
    return Linked;
}

void ExtractLights(RenderExtractContext& Context, f32 Exposure) {
    render::RenderScene& Scene = Context.Scene;
    const RenderTuningParams& RenderParams = Context.RenderParams;

    bool FoundSun = false;
    EachVisible<world::DirectionalLightComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& LightTransform,
            const world::DirectionalLightComponent& Light) {
            if (FoundSun) {
                return;
            }
            const auto* const Keyed = Context.ActiveWorld.TryGet<world::DirectionalLightRuntimeComponent>(Entity);
            const core::Quat Rotation =
                (Keyed != nullptr && Keyed->RotationKeyed) ? Keyed->Rotation : LightTransform.Rotation;
            const core::Vec3 SunColor = (Keyed != nullptr && Keyed->ColorKeyed) ? Keyed->Color : Light.Color;
            Scene.SunDirection = glm::normalize(core::SafeNormalizeQuat(Rotation) * -core::Axis::Forward);
            Scene.Environment.SunColor = SunColor;
            Scene.Environment.SunIntensity = std::max(Light.IlluminanceLux, 0.0f) * Exposure;
            Scene.Environment.ShadowMaxDistanceM = Light.ShadowMaxDistanceM;
            Scene.Environment.ShadowNormalBiasM = Light.ShadowNormalBiasM;
            Scene.Environment.ShadowCascadeCount = Light.ShadowCascadeCount;
            Scene.Environment.ContactShadowLengthM = std::max(Light.ContactShadowLengthM, 0.0f);
            FoundSun = true;
        }
    );

    Scene.Environment.ShadowMapResolution =
        static_cast<u32>(std::clamp(RenderParams.SunShadowMapResolution, 512, 8192));
    Scene.Environment.ShadowCascadeSplitBlend = RenderParams.SunShadowCascadeSplitBlend;
    Scene.LocalLightSettings.MaxShadowedLights = static_cast<u32>(std::clamp(RenderParams.LocalShadowMaxLights, 0, 8));
    Scene.LocalLightSettings.ShadowAtlasResolution =
        static_cast<u32>(std::clamp(RenderParams.LocalShadowAtlasResolution, 512, 8192));
    EachVisible<world::PointLightComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::PointLightComponent& Light) {
            if (!(Light.RangeM > 0.0f) || !(Light.IntensityLm > 0.0f)) {
                return;
            }
            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);
            const LightSourceMesh Source =
                LinkSourceMesh(Context, Entity, Light.SourceMesh, Light.Color, Light.IntensityLm);
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Point,
                    .WorldPosition = Transform.Position,
                    .Direction = Transform.GetForward(),
                    .Color = Light.Color * Source.Color,
                    .Intensity = world::light_units::CandelaFromLumens(Light.IntensityLm) * Exposure,
                    .RangeM = Light.RangeM,
                    .InnerConeRadians = 0.0f,
                    .OuterConeRadians = 0.0f,
                    .CastShadows = Light.CastShadows,
                    .VolumetricScale = Light.VolumetricScale,
                    .ToonKeyLight = false,
                    .SourceAreaM2 = Source.AreaM2,
                    .EntityId = Entity.Pack64(),
                }
            );
        }
    );
    EachVisible<world::SpotLightComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::SpotLightComponent& Light) {
            if (!(Light.RangeM > 0.0f) || !(Light.IntensityLm > 0.0f)) {
                return;
            }
            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);
            const f32 Outer =
                core::ToRadians(std::clamp(Light.OuterConeDeg, core::Degrees{0.5f}, core::Degrees{89.0f})).Value;
            const f32 Inner = std::min(core::ToRadians(std::max(Light.InnerConeDeg, core::Degrees{0.0f})).Value, Outer);
            const LightSourceMesh Source =
                LinkSourceMesh(Context, Entity, Light.SourceMesh, Light.Color, Light.IntensityLm);
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Spot,
                    .WorldPosition = Transform.Position,
                    .Direction = Transform.GetForward(),
                    .Right = Transform.GetRight(),
                    .Color = Light.Color * Source.Color,
                    .Intensity = world::light_units::CandelaFromLumens(Light.IntensityLm) * Exposure,
                    .RangeM = Light.RangeM,
                    .InnerConeRadians = Inner,
                    .OuterConeRadians = Outer,
                    .CastShadows = Light.CastShadows,
                    .VolumetricScale = Light.VolumetricScale,
                    .ToonKeyLight = Light.ToonKeyLight,
                    .CookieTexturePath = Light.CookieTexturePath.GetPath(),
                    .IesProfilePath = Light.IesProfilePath.GetPath(),
                    .SourceAreaM2 = Source.AreaM2,
                    .EntityId = Entity.Pack64(),
                }
            );
        }
    );
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::RectLightComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::RectLightComponent& Light) {
            const core::Vec2 HalfSizeM = Light.SizeM * glm::abs(core::Vec2(TickTransform.Scale)) * 0.5f;
            const f32 LitAreaM2 = 4.0f * HalfSizeM.x * HalfSizeM.y * (Light.TwoSided ? 2.0f : 1.0f);
            if (!Light.Enabled || !(Light.RangeM > 0.0f) || !(Light.IntensityLm > 0.0f) || !(LitAreaM2 > 0.0f)) {
                return;
            }
            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);
            const LightSourceMesh Source =
                LinkSourceMesh(Context, Entity, Light.SourceMesh, Light.Color, Light.IntensityLm);
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Rect,
                    .WorldPosition = Transform.Position,
                    .Direction = Transform.GetForward(),
                    .Right = Transform.GetRight(),
                    .Color = Light.Color * Source.Color,
                    .Intensity = world::light_units::NitsFromLumens(Light.IntensityLm, LitAreaM2) * Exposure,
                    .RectHalfSizeM = HalfSizeM,
                    .RectTwoSided = Light.TwoSided,
                    .RangeM = Light.RangeM,
                    .CastShadows = Light.CastShadows,
                    .VolumetricScale = Light.VolumetricScale,
                    .SourceAreaM2 = Source.AreaM2,
                    .EntityId = Entity.Pack64(),
                }
            );
        }
    );
    Scene.DecalSettings.MaxDecals = static_cast<u32>(std::clamp(Context.RenderParams.MaxDecals, 0, 4096));
    EachVisible<world::DecalComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::DecalComponent& Decal) {
            const core::Vec3 HalfExtents = glm::abs(Decal.SizeM * TickTransform.Scale) * 0.5f;
            if (!(std::min({HalfExtents.x, HalfExtents.y, HalfExtents.z}) > 0.0f)) {
                return;
            }
            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);
            const core::Degrees FadeEnd = std::clamp(Decal.FadeEndAngleDeg, core::Degrees{0.0f}, core::Degrees{90.0f});
            const core::Degrees FadeStart = std::min(std::max(Decal.FadeStartAngleDeg, core::Degrees{0.0f}), FadeEnd);
            Scene.Decals.push_back(
                render::RenderDecal{
                    .WorldPosition = Transform.Position,
                    .Right = Transform.GetRight(),
                    .Up = Transform.GetUp(),
                    .Forward = Transform.GetForward(),
                    .HalfExtentsM = HalfExtents,
                    .BaseColorTexturePath = Decal.BaseColorTexturePath.GetPath(),
                    .Color = glm::max(Decal.Color, core::Vec3{0.0f}),
                    .Opacity = std::clamp(Decal.Opacity, 0.0f, 1.0f),
                    .Roughness = std::clamp(Decal.Roughness, 0.0f, 1.0f),
                    .RoughnessBlend = std::clamp(Decal.RoughnessBlend, 0.0f, 1.0f),
                    .WetnessRatio = std::clamp(Decal.WetnessRatio, 0.0f, 1.0f),
                    .CosFadeStart = std::cos(core::ToRadians(FadeStart).Value),
                    .CosFadeEnd = std::cos(core::ToRadians(FadeEnd).Value),
                    .SortOrder = Decal.SortOrder,
                    .EntityId = Entity.Pack64(),
                }
            );
        }
    );
    EachVisible<world::ReflectionProbeComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const world::ReflectionProbeComponent& Probe) {
            const core::Vec3 HalfExtents = glm::max(Probe.HalfExtentsM, core::Vec3{0.0f});
            if (!(std::min({HalfExtents.x, HalfExtents.y, HalfExtents.z}) > 0.0f)) {
                return;
            }
            Scene.ReflectionProbes.push_back(
                render::RenderReflectionProbe{
                    .EntityId = Entity.Pack64(),
                    .WorldPosition = Transform.Position,
                    .HalfExtentsM = HalfExtents,
                    .BlendDistanceM = std::max(Probe.BlendDistanceM, 0.0f),
                    .RecaptureSerial = Probe.RecaptureSerial,
                }
            );
        }
    );
    EachVisible<world::GiVolumeComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const world::GiVolumeComponent& Volume) {
            const core::Vec3 HalfExtents = glm::max(Volume.HalfExtentsM, core::Vec3{0.0f});
            if (!(std::min({HalfExtents.x, HalfExtents.y, HalfExtents.z}) > 0.0f) || !(Volume.ProbeSpacingM > 0.0f)) {
                return;
            }
            Scene.GiVolumes.push_back(
                render::RenderGiVolume{
                    .EntityId = Entity.Pack64(),
                    .WorldPosition = Transform.Position,
                    .HalfExtentsM = HalfExtents,
                    .ProbeSpacingM = Volume.ProbeSpacingM,
                }
            );
        }
    );
}

void ExtractInstanceParticles(
    render::RenderScene& Scene,
    const particles::ParticleEffectInstance& Instance,
    f32 Exposure
) {
    for (usize Index = 0; Index < Instance.States.size(); ++Index) {
        const particles::ParticleEmitterDescription& Emitter = Instance.Emitters[Index];
        render::RenderParticleEmitter Out{
            .Key = Instance.States[Index].RenderKey,
            .MaxParticles = Emitter.MaxParticles,
            .Origin = Instance.Origin,
            .ConeHalfAngleRadians = core::ToRadians(Emitter.ConeVelocity.AngleDeg).Value,
            .SpawnSphereRadiusM = std::max(Emitter.SpawnSphere.RadiusM, 0.0f),
            .SpeedMps = core::Vec2{Emitter.ConeVelocity.SpeedMps.Min, Emitter.ConeVelocity.SpeedMps.Max},
            .LifetimeSec = core::Vec2{Emitter.Lifetime.Sec.Min, Emitter.Lifetime.Sec.Max},
            .SizeM = core::Vec2{Emitter.Size.M.Min, Emitter.Size.M.Max},
            .ColorMin = Emitter.Color.Color.Min,
            .ColorMax = Emitter.Color.Color.Max,
            .AccelerationMps2 = Emitter.Acceleration.Mps2,
            .DragPerSec = std::max(Emitter.Drag.PerSec, 0.0f),
            .DepthCollision = Emitter.DepthCollision.Enabled,
            .CollisionBounce = Emitter.DepthCollision.Bounce,
            .CollisionFriction = Emitter.DepthCollision.Friction,
            .CollisionLifetimeLoss = Emitter.DepthCollision.LifetimeLoss,
            .CollisionSurfaceThicknessM = Emitter.DepthCollision.SurfaceThicknessM,
            .RotationRadians =
                core::Vec2{
                    core::ToRadians(core::Degrees{Emitter.Rotation.AngleDeg.Min}).Value,
                    core::ToRadians(core::Degrees{Emitter.Rotation.AngleDeg.Max}).Value,
                },
            .RotationSpeedRadiansPerSec =
                core::Vec2{
                    core::ToRadians(core::Degrees{Emitter.Rotation.SpeedDegPerSec.Min}).Value,
                    core::ToRadians(core::Degrees{Emitter.Rotation.SpeedDegPerSec.Max}).Value,
                },
            .EmissiveScale = std::max(Emitter.Render.EmissiveNits, 0.0f) * Exposure,
            .Lit = Emitter.Render.Lighting == particles::ParticleLighting::Lit,
            .Additive = Emitter.Render.BlendMode == particles::ParticleBlendMode::Additive,
            .RefractionStrength = Emitter.Render.RefractionStrength,
            .TexturePath = Emitter.Render.Texture.GetPath(),
            .FlipbookColumns = Emitter.Render.Flipbook.Columns,
            .FlipbookRows = Emitter.Render.Flipbook.Rows,
            .FlipbookFramesPerSec = Emitter.Render.Flipbook.FramesPerSec,
            .FlipbookRandomStartFrame = Emitter.Render.Flipbook.RandomStartFrame,
            .VelocityStretchSec = std::max(Emitter.Render.VelocityStretchSec, 0.0f),
            .UvScrollPerSec = Emitter.Render.UvScroll,
            .AlphaMaskPath = Emitter.Render.AlphaMask.GetPath(),
            .DistortionTexturePath = Emitter.Render.UvDistortion.Texture.GetPath(),
            .DistortionStrength = Emitter.Render.UvDistortion.Strength,
            .DistortionScrollPerSec = Emitter.Render.UvDistortion.Scroll,
            .DissolveTexturePath = Emitter.Dissolve.Enabled ? Emitter.Dissolve.Texture.GetPath() : std::string{},
            .DissolveEdgeWidth = Emitter.Dissolve.EdgeWidth,
            .DissolveEdgeRadiance = Emitter.Dissolve.EdgeColor * (std::max(Emitter.Dissolve.EdgeNits, 0.0f) * Exposure),
            .Ribbon = Emitter.Render.Type == particles::ParticleRendererType::Ribbon,
            .SortPriority = Emitter.Render.SortPriority,
            .MeshPath = Emitter.Render.Type == particles::ParticleRendererType::Mesh ? Emitter.Render.Mesh.GetPath()
                                                                                     : std::string{},
            .MaterialPath = Emitter.Render.Material.GetPath(),
        };
        const usize DissolveKeys = std::min(Emitter.Dissolve.Amount.Keys.size(), render::RenderParticleCurveMaxKeys);
        Out.DissolveKeyCount = static_cast<u32>(DissolveKeys);
        for (usize Key = 0; Key < DissolveKeys; ++Key) {
            const particles::ParticleCurveKey& Value = Emitter.Dissolve.Amount.Keys[Key];
            Out.DissolveKeys[Key] = core::Vec2{Value.LifeFraction, Value.Value};
        }
        const usize SizeKeys = std::min(Emitter.SizeOverLife.Scale.Keys.size(), render::RenderParticleCurveMaxKeys);
        for (usize Key = 0; Key < SizeKeys; ++Key) {
            const particles::ParticleCurveKey& Value = Emitter.SizeOverLife.Scale.Keys[Key];
            Out.SizeKeys[Key] = core::Vec2{Value.LifeFraction, Value.Value};
        }
        Out.SizeKeyCount = static_cast<u32>(SizeKeys);
        const usize ColorKeys = std::min(Emitter.ColorOverLife.Color.Keys.size(), render::RenderParticleCurveMaxKeys);
        for (usize Key = 0; Key < ColorKeys; ++Key) {
            Out.ColorKeyLifeFractions[Key] = Emitter.ColorOverLife.Color.Keys[Key].LifeFraction;
            Out.ColorKeys[Key] = Emitter.ColorOverLife.Color.Keys[Key].Color;
        }
        Out.ColorKeyCount = static_cast<u32>(ColorKeys);
        Scene.ParticleEmitters.push_back(Out);
    }
}

void ExtractParticles(render::RenderScene& Scene, const particles::ParticleInstances& Particles, f32 Exposure) {
    Scene.ParticleFrame = Particles.Frame;
    Scene.ParticleSteps.reserve(Particles.FrameSteps.size());
    for (const particles::ParticleStep& Step : Particles.FrameSteps) {
        render::RenderParticleStep& Out =
            Scene.ParticleSteps.emplace_back(render::RenderParticleStep{.DeltaSec = Step.DeltaSec});
        Out.Spawns.reserve(Step.Spawns.size());
        for (const particles::ParticleSpawn& Spawn : Step.Spawns) {
            Out.Spawns.push_back(
                render::RenderParticleSpawn{
                    .EmitterKey = Spawn.RenderKey,
                    .Count = Spawn.Count,
                    .Seed = Spawn.Seed,
                    .Origin = Spawn.Origin,
                    .Axis = Spawn.Axis,
                }
            );
        }
    }
    for (const auto& [Id, Instance] : Particles.EntityInstances) {
        if (Instance.Source == nullptr ||
            glm::length(Instance.Origin.ToCameraRelative(Scene.Camera.WorldOrigin)) > Instance.Source->CullDistanceM) {
            continue;
        }
        ExtractInstanceParticles(Scene, Instance, Exposure);
    }
}

void ExtractRigidMeshes(RenderExtractContext& Context, render::MotionHistoryCache& Motion) {
    render::RenderScene& Scene = Context.Scene;
    const RenderTuningParams& RenderParams = Context.RenderParams;
    const bool WaitForAssets = Context.WaitForAssets;
    const auto PopulatePreviousTransform = [&](render::RenderObject& Object, u32 SubNodeIndex) {
        Motion.TrackObject(Object, SubNodeIndex);
    };

    std::vector<render::RenderObject> CookedMeshObjects;
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::MeshComponent, world::GlobalVisibilityComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::MeshComponent& Mesh,
            const world::GlobalVisibilityComponent& Visibility) {
            if (!Visibility.Visible || !Mesh.MeshAssetPath.IsSet() ||
                Context.ActiveWorld.Has<anim::SkinnedMeshComponent>(Entity)) {
                return;
            }
            const world::MaterialOverrideComponent& Material = FindMaterialOverride(Context.ActiveWorld, Entity);
            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);

            render::RenderObject Object{};
            Object.EntityId = Entity.Pack64();
            Object.WorldPosition = Transform.Position;
            Object.Rotation = Transform.Rotation;
            Object.Scale = Transform.Scale;
            Object.TintColor = Material.TintColor;
            Object.ShaderParams = Material.ShaderParams;
            Object.UvScale = Material.UvScale;
            Object.CastShadows = Mesh.CastShadows;
            if (const auto Found = Context.LightSources.find(Object.EntityId); Found != Context.LightSources.end()) {
                Object.EmissionScale = Found->second.EmissionScale;
                Object.SourceOfLight = Found->second.LightIndex;
            }
            Object.ShadingOverride = ToRenderShadingOverride(Material.ShadingModel);

            if (const std::optional<render::RenderMeshKind> Primitive =
                    render::FindBuiltinMesh(Mesh.MeshAssetPath.GetPath())) {
                Object.MeshKind = *Primitive;
                const bool Checker = (Material.MaterialAssetPath.GetPath() == render::BuiltinCheckerMaterialPath);
                Object.UseBindlessChecker = Checker;
                if (!Checker) {
                    Object.MaterialOverridePath = Material.MaterialAssetPath.GetPath();
                    Object.WaitForAssetLoad = WaitForAssets;
                }
                PopulatePreviousTransform(Object, 0u);
                Scene.Objects.push_back(std::move(Object));
                return;
            }

            Object.MaterialOverridePath = Material.MaterialAssetPath.GetPath();
            Object.WaitForAssetLoad = WaitForAssets;
            Object.LodBias = Context.RenderParams.MeshLodDistanceScale;
            Object.ForcedLodLevel = RenderParams.ForceMeshLod;

            const asset::CookedModelEntry* Prefab = Context.Assets.FindCookedModel(Mesh.MeshAssetPath.GetPath());
            if (Prefab != nullptr && !Prefab->SkeletonLogicalPath.empty()) {
                ReportUnskinnedModel(Context, Entity, Mesh.MeshAssetPath.GetPath());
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

            Object.CookedMeshPath = Mesh.MeshAssetPath.GetPath();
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

std::span<const core::Mat4> ResolveDrawPalette(
    const RenderExtractContext& Context,
    world::EntityId PoseOwner,
    std::span<const core::Mat4> Current,
    std::vector<core::Mat4>& Scratch
) {
    if (!(Context.Time.InterpolationAlpha < 1.0) || Context.Time.LatestTick == 0u || Current.empty()) {
        return Current;
    }
    const auto* Previous = Context.ActiveWorld.TryGet<world::PreviousGlobalTransformRuntimeComponent>(PoseOwner);
    if (Previous == nullptr || Previous->Tick != Context.Time.LatestTick - 1u ||
        Previous->SkinningMatrices.size() != Current.size()) {
        return Current;
    }
    const auto Alpha = static_cast<f32>(std::max(Context.Time.InterpolationAlpha, 0.0));
    Scratch.resize(Current.size());
    for (usize Joint = 0; Joint < Current.size(); ++Joint) {
        Scratch[Joint] = BlendSkinningMatrix(Previous->SkinningMatrices[Joint], Current[Joint], Alpha);
    }
    return Scratch;
}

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
                ? std::string_view(LeaderSkeletonMesh->SkeletonAssetPath.GetPath())
                : std::string_view{};
            bool CompatibleLeader = true;
            if (SkeletonMesh.SkeletonAssetPath.IsSet() && !LeaderSkeletonPath.empty()) {
                CompatibleLeader = Context.Assets.ResolveCookedPath(SkeletonMesh.SkeletonAssetPath.GetPath()) ==
                    Context.Assets.ResolveCookedPath(LeaderSkeletonPath);
            } else if (Mesh.MeshAssetPath.IsSet() && !LeaderSkeletonPath.empty()) {
                CompatibleLeader =
                    IsPartMeshCompatibleWithSkeleton(Context.Assets, Mesh.MeshAssetPath.GetPath(), LeaderSkeletonPath);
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
                    "Rejected LeaderPose palette sharing for entity '{}' due to incompatible skeleton",
                    (EntityName != nullptr) ? EntityName->Name : std::string{}
                );
                if (!SkeletonMesh.SkeletonAssetPath.IsSet()) {
                    return false;
                }
            }
        }
    }
    return true;
}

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

    PLANA_PROFILE_SCOPE("RenderExtract::BuildSkeletalRenderObjects");
    if (!Mesh.MeshAssetPath.IsSet()) {
        return;
    }
    const world::MaterialOverrideComponent& Material = FindMaterialOverride(Context.ActiveWorld, Entity);

    world::EntityId PoseOwner = Entity;
    const world::GlobalTransformComponent* EffectiveTransform = &Transform;
    if (!ResolveSkinnedPoseOwner(Context, Entity, Mesh, SkeletonMesh, PoseOwner, EffectiveTransform)) {
        return;
    }
    const world::GlobalTransformComponent DrawnTransform =
        DrawTransformOf(Context, EffectiveTransform == &Transform ? Entity : PoseOwner, *EffectiveTransform);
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
    if (Motion.NeedsMorphWeights(PoseKey)) {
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

    const auto* Ragdoll = Context.ActiveWorld.TryGet<physics::RagdollRuntimeComponent>(PoseOwner);
    const f32 RagdollBoundsOverride = Ragdoll != nullptr ? Ragdoll->GetDrawBoundsRadiusM() : 0.0f;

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
        Object.MaterialOverridePath = Material.MaterialAssetPath.GetPath();
        Object.WorldPosition = EffectiveTransform->Position;
        Object.Rotation = EffectiveTransform->Rotation;
        Object.Scale = EffectiveTransform->Scale;
        Object.TintColor = Material.TintColor;
        Object.ShaderParams = Material.ShaderParams;
        Object.UvScale = Material.UvScale;
        Object.CastShadows = Mesh.CastShadows;
        Object.ShadingOverride = ToRenderShadingOverride(Material.ShadingModel);
        Object.WaitForAssetLoad = WaitForAssets;
        Object.BoundsRadiusOverride = RagdollBoundsOverride;
        Object.LodBias = Context.RenderParams.MeshLodDistanceScale;
        Object.ForcedLodLevel = RenderParams.ForceMeshLod;
        Object.CharacterEntityId = PoseOwner.Pack64();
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
        const asset::CookedModelEntry* Prefab = Context.Assets.FindCookedModel(Mesh.MeshAssetPath.GetPath());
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
            EmitSkinnedPart(Mesh.MeshAssetPath.GetPath());
        }
    }
}

void ExtractSkinnedMeshes(
    RenderExtractContext& Context,
    render::MotionHistoryCache& Motion,
    const ToonComponent& SceneToon
) {
    std::unordered_map<u64, SharedBonePaletteSlice> SharedPalettesByOwner;
    Context.ActiveWorld.Each<
        world::GlobalTransformComponent,
        world::MeshComponent,
        anim::SkinnedMeshComponent,
        world::GlobalVisibilityComponent>([&](world::EntityId Entity,
                                              const world::GlobalTransformComponent& Transform,
                                              const world::MeshComponent& Mesh,
                                              const anim::SkinnedMeshComponent& SkeletonMesh,
                                              const world::GlobalVisibilityComponent& Visibility) {
        if (!Visibility.Visible) {
            return;
        }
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
    });
}

// False while the mesh reaches past the view's edges, up to a view inside it. A mesh that is still loading has no size
// yet and does not fit either.
bool FitsInView(RenderExtractContext& Context, const render::RenderObject& Object) {
    // Just under the distance Runtime::FocusViewerCamera backs off to, so a focused mesh always fits.
    constexpr f32 FitDistanceRatio = 0.95f;
    const asset::MeshLease Lease = Object.WaitForAssetLoad ? Context.Assets.LoadMeshSync(Object.CookedMeshPath)
                                                           : Context.Assets.LoadMeshAsync(Object.CookedMeshPath);
    const asset::MeshAssetPtr Mesh = Context.Assets.GetMesh(Lease.Get());
    if (Mesh == nullptr) {
        return false;
    }
    const render::CameraData& View = Context.Scene.Camera;
    const std::array<f32, 4>& Sphere = Mesh->Header.BoundingSphere;
    const core::Mat4 Model = Object.BuildCameraRelativeModelMatrix(View.WorldOrigin);
    const f32 DistanceM = glm::length(core::Vec3{Model * core::Vec4{Sphere[0], Sphere[1], Sphere[2], 1.0f}});
    return DistanceM >= FitDistanceRatio * Sphere[3] / std::sin(0.5f * View.FovYRadians);
}

void ExtractCameraPreviews(RenderExtractContext& Context, render::MotionHistoryCache& Motion, bool ViewerCameraActive) {
    if (!Context.ActiveWorld.GetResource<world::DebugDrawParams>().Cameras ||
        (Context.Time.SceneStarted && !ViewerCameraActive)) {
        return;
    }
    constexpr std::string_view EditorCameraModelPath = "engine://models/editor_camera";
    constexpr std::string_view EditorCameraFallbackMeshPath = "engine://models/editor_camera/mesh_0";
    const asset::CookedModelEntry* const Prefab = Context.Assets.FindCookedModel(EditorCameraModelPath);
    Context.ActiveWorld.Each<world::GlobalTransformComponent, world::CameraComponent, world::GlobalVisibilityComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::CameraComponent&,
            const world::GlobalVisibilityComponent& Visibility) {
            if (!Visibility.Visible || Context.ActiveWorld.IsSpawnedAtRuntime(Entity) ||
                Context.ActiveWorld.Has<world::MeshComponent>(Entity) ||
                Context.ActiveWorld.Has<anim::SkinnedMeshComponent>(Entity)) {
                return;
            }
            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);
            render::RenderObject BaseObject{};
            BaseObject.EntityId = Entity.Pack64();
            BaseObject.WorldPosition = Transform.Position;
            BaseObject.Rotation = Transform.Rotation;
            BaseObject.Scale = core::Vec3{1.0f, 1.0f, 1.0f};
            BaseObject.UseBindlessChecker = false;
            BaseObject.CastShadows = false;
            BaseObject.WaitForAssetLoad = Context.WaitForAssets;

            std::vector<render::RenderObject> Parts;
            if (Prefab != nullptr && !Prefab->Nodes.empty()) {
                for (const asset::CookedModelNodeDescription& Node : Prefab->Nodes) {
                    if (Node.MeshLogicalPath.empty()) {
                        continue;
                    }
                    render::RenderObject& Part = Parts.emplace_back(BaseObject);
                    Part.CookedMeshPath = Node.MeshLogicalPath;
                    Part.HasLocalMatrix = true;
                    Part.LocalMatrix = Node.LocalToModel;
                }
            } else {
                Parts.emplace_back(BaseObject).CookedMeshPath = std::string(EditorCameraFallbackMeshPath);
            }

            if (!std::ranges::all_of(Parts, [&](const render::RenderObject& Part) {
                    return FitsInView(Context, Part);
                })) {
                return;
            }
            for (u32 PartIndex = 0; render::RenderObject& Part : Parts) {
                Motion.TrackObject(Part, PartIndex++);
                Context.Scene.Objects.push_back(std::move(Part));
            }
        }
    );
}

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

void ResolveFrameView(RenderExtractWorld& World) {
    RenderExtractor& Extractor = World.GetResource<RenderExtractor>();
    if (!Extractor.GetCaptureOptions().has_value() && !Extractor.IsGraphicsActive()) {
        return;
    }
    const world::DrawnCamera& Camera = World.GetResource<world::DrawnCamera>();
    const std::optional<world::GlobalTransformComponent> DrawnGameCamera =
        Camera.Entity.IsValid() ? std::optional{Camera.Pose} : std::nullopt;
    core::WorldPosition64 ViewOrigin =
        DrawnGameCamera.has_value() ? DrawnGameCamera->Position : render::CameraData{}.WorldOrigin;
    ViewerCameraState& Viewer = Extractor.GetSources().ViewerCamera;
    if (Viewer.Enabled) {
        PlaceViewerCamera(Viewer, DrawnGameCamera);
        ViewOrigin = Viewer.Pose.Position;
    }
    World.GetResource<world::DebugDrawBuffer>().SetViewOrigin(ViewOrigin);
}

render::RenderScene ExtractWorldRenderScene(RenderExtractWorld World, const RenderExtractOptions& Options);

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
        }
    );
    Built.DeltaSec = static_cast<f32>(World.GetResource<world::FrameTime>().DeltaSec);
    Extractor.SubmitToRenderer(std::move(Built));
}

}  // namespace

void RenderExtractor::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterGameTuning<RenderTuningParams>();
    RegisterGraphicsSettingsTypes(TargetWorld);
    TargetWorld.RegisterComponent<PostProcessComponent>();
    TargetWorld.RegisterComponent<FogComponent>();
    TargetWorld.RegisterComponent<ToonComponent>();
}

core::Result<void> AddRenderExtractSystems(world::SystemScheduler& Systems) {
    if (core::Result<void> Added = AddCameraLensSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddGraphicsSettingsSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "render_extract.view", .Stage = world::SystemStage::Extract, .Before = {"physics.debug_draw"}},
                &ResolveFrameView
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem({.Name = "render_extract.extract", .Stage = world::SystemStage::Extract}, &ExtractForRenderer)
    );
}

namespace {

render::RenderScene ExtractWorldRenderScene(RenderExtractWorld World, const RenderExtractOptions& Options) {
    const bool WaitForAssets = Options.WaitForAssets;
    PLANA_PROFILE_SCOPE("RenderExtract::ExtractWorldRenderScene");

    RenderExtractor& Extractor = World.GetResource<RenderExtractor>();
    const RenderExtractor::Sources& From = Extractor.GetSources();
    const RenderTuningParams RenderParams = WithGraphicsQuality(
        World.GetResource<RenderTuningParams>(),
        World.GetResource<world::GraphicsSettingsResource>().Quality
    );

    render::RenderScene Scene{};
    Scene.FrameIndex = From.FramesExecuted;
    Scene.SimTick = From.SimTicksExecuted;
    Scene.DeltaSec = static_cast<f32>(From.Config.FixedTimestepSec);
    Scene.ElapsedSec = static_cast<f32>(static_cast<f64>(Scene.SimTick) * From.Config.FixedTimestepSec);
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
        .Time = World.GetResource<world::FrameTime>(),
        .Camera = World.GetResource<world::DrawnCamera>(),
        .ReportedUnskinnedModels = Extractor.ReportedUnskinnedModels,
        .ReportedLightSources = Extractor.ReportedLightSources,
        .LightSourceMeshes = Extractor.LightSourceMeshes,
    };

    Scene.PostProcess.CameraExposureEv100 = world::ExposureComponent{}.Ev100;
    const world::EntityId CameraEntity = Context.Camera.Entity;
    PostProcessComponent CameraPostProcess{};
    const auto* Camera = Context.ActiveWorld.TryGet<world::CameraComponent>(CameraEntity);
    if (Camera != nullptr) {
        const world::GlobalTransformComponent* const CameraTransform = &Context.Camera.Pose;
        const world::ProjectionComponent& Projection = Context.Camera.Projection;
        Scene.CameraCutKey = MakeGameCameraCutKey(Context.Camera.ViewCutSerial);
        Scene.Camera.WorldOrigin = CameraTransform->Position;
        Scene.Camera.Forward = CameraTransform->GetForward();
        Scene.Camera.Up = CameraTransform->GetUp();
        Scene.Camera.Orthographic = Projection.Kind == world::ProjectionKind::Orthographic;
        Scene.Camera.FovYRadians = core::ToRadians(Projection.FovYDeg).Value;
        Scene.Camera.OrthographicHeight = Projection.OrthographicHeightM;
        Scene.Camera.NearPlane = Projection.NearPlaneM;
        Scene.Camera.FarPlane = std::max(Scene.Camera.NearPlane + 1.0f, Projection.FarPlaneM);

        if (const auto* Lens = Context.ActiveWorld.TryGet<world::DepthOfFieldComponent>(CameraEntity);
            Lens != nullptr) {
            Scene.PostProcess.DepthOfField.Enabled = true;
            f32 FocusDistance = Lens->FocusDistanceM;
            if (Lens->FocusTarget.IsSet()) {
                const auto* Focus = Context.ActiveWorld.TryGet<world::DepthOfFieldRuntimeComponent>(CameraEntity);
                if (Focus != nullptr && Focus->FocusDistanceM > 0.0f) {
                    FocusDistance = Focus->FocusDistanceM;
                } else {
                    const f32 FaceCenterHeightM = FindSceneToon(Context.ActiveWorld).Shading.FaceCenterHeightM;
                    const std::optional<f32> TargetDistanceM = ComputeCameraFocusTargetDistance(
                        Context.ActiveWorld,
                        *CameraTransform,
                        *Lens,
                        FaceCenterHeightM
                    );
                    FocusDistance = TargetDistanceM.value_or(FocusDistance);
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

    Scene.CameraExposure = Exposure;
    ExtractLights(Context, Exposure);
    ExtractParticles(Scene, World.GetResource<particles::ParticleInstances>(), Exposure);

    Scene.Environment.IblIntensity = world::EnvironmentComponent{}.SkyLuminanceNits * Exposure;
    FogComponent Fog{};
    if (const world::EntityId EnvironmentEntity = Context.ActiveWorld.Find<world::EnvironmentComponent>();
        EnvironmentEntity.IsValid()) {
        const auto& Environment = Context.ActiveWorld.Get<world::EnvironmentComponent>(EnvironmentEntity);
        if (const auto* const EntityFog = Context.ActiveWorld.TryGet<FogComponent>(EnvironmentEntity)) {
            Fog = *EntityFog;
        }
        Scene.Environment.SkyZenithColor = Environment.SkyZenithColor;
        Scene.Environment.SkyHorizonColor = Environment.SkyHorizonColor;
        Scene.Environment.GroundColor = Environment.GroundColor;
        Scene.Environment.IblIntensity = Environment.SkyLuminanceNits * Exposure;
        Scene.Environment.SkyTexturePath = Environment.SkyTexturePath.GetPath();
        Scene.Environment.SkyYawRadians = core::ToRadians(Environment.SkyYawDeg).Value;
    }

    const ToonComponent SceneToon = FindSceneToon(Context.ActiveWorld);
    Scene.Toon = SceneToon.ToRenderSettings();
    CameraPostProcess.ApplyTo(Scene.PostProcess);
    Extractor.LookLutCache
        .Resolve(From.Vfs, CameraPostProcess, From.HotReloadEventsApplied, Scene.PostProcess.ColorGrading);
    Scene.Volumetrics = Fog.ToRenderSettings();

    render::MotionHistoryCache NoHistory;
    render::MotionHistoryCache& Motion = Options.HoldStill ? NoHistory : Extractor.MotionHistory;
    Motion.BeginExtraction(Options.CommitMotionHistory);
    Scene.Objects.reserve(Motion.PreviousObjectCount());

    ExtractRigidMeshes(Context, Motion);
    ExtractSkinnedMeshes(Context, Motion, SceneToon);
    ExtractCameraPreviews(Context, Motion, From.ViewerCamera.Enabled);

    Motion.Commit();

    AppendDebugLines(Context, Options);
    return Scene;
}

}  // namespace

}  // namespace plana::render_extract
