#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "CameraLensSystems.h"
#include "GroundCoverPlacement.h"
#include "RenderExtractWorld.h"
#include "SceneToon.h"
#include "TerrainTiles.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/asset/Terrain.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/Uuid.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/ShaderInterop.h"
#include "plana/render/SkyAtmosphere.h"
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
    if (Viewer.FovY.has_value()) {
        Scene.Camera.FovYRadians = core::ToRadians(*Viewer.FovY).Value;
    }
    Scene.Camera.FarPlane = std::max(Scene.Camera.FarPlane, Viewer.ReachM);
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
    std::unordered_map<u64, DrawnTerrain>& Terrains;
    std::unordered_map<u64, DrawnGroundCover>& GroundCovers;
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

// Smooth noise in -1..1 made of three speeds, like a flame's.
f32 FlickerNoise(f32 Time, u32 Salt) {
    const auto LatticeValue = [Salt](f32 Cell) {
        u32 Bits = (static_cast<u32>(static_cast<i64>(Cell)) * 747796405u) ^ (Salt * 2891336453u);
        Bits = ((Bits >> 16u) ^ Bits) * 277803737u;
        Bits = ((Bits >> 15u) ^ Bits) * 747796405u;
        return (static_cast<f32>(Bits >> 8u) * (2.0f / 16777215.0f)) - 1.0f;
    };
    f32 Sum = 0.0f;
    f32 Weight = 0.55f;
    for (u32 Octave = 0; Octave < 3u; ++Octave) {
        const f32 Cell = std::floor(Time);
        const f32 Along = Time - Cell;
        Sum +=
            std::lerp(LatticeValue(Cell), LatticeValue(Cell + 1.0f), Along * Along * (3.0f - (2.0f * Along))) * Weight;
        Time = (Time * 2.3f) + 17.0f;
        Weight *= 0.55f;
    }
    return std::clamp(Sum, -1.0f, 1.0f);
}

struct LightFlickerNow {
    f32 Scale = 1.0f;
    core::Vec3 Offset{0.0f};
};

LightFlickerNow EvaluateLightFlicker(const RenderExtractContext& Context, world::EntityId Entity) {
    const auto* const Flicker = Context.ActiveWorld.TryGet<world::LightFlickerComponent>(Entity);
    if (Flicker == nullptr) {
        return {};
    }
    const f32 Time = Context.Scene.ElapsedSec * std::max(Flicker->SpeedHz, 0.0f);
    const u32 Salt = Entity.Index * 4u;
    return LightFlickerNow{
        .Scale = 1.0f + (std::clamp(Flicker->SwingRatio, 0.0f, 1.0f) * FlickerNoise(Time, Salt)),
        .Offset =
            core::Vec3{
                FlickerNoise(Time, Salt + 1u),
                FlickerNoise(Time, Salt + 2u),
                FlickerNoise(Time, Salt + 3u),
            } *
            Flicker->SwayM,
    };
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

void ExtractSun(RenderExtractContext& Context, f32 Exposure) {
    render::RenderScene& Scene = Context.Scene;
    std::optional<core::Uuid> Sun;
    EachVisible<world::DirectionalLightComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& LightTransform,
            const world::DirectionalLightComponent& Light) {
            // Entity ids change when a scene is loaded again; uuids do not.
            const core::Uuid Id = Context.ActiveWorld.GetUuid(Entity);
            if (Sun.has_value() && *Sun < Id) {
                return;
            }
            Sun = Id;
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
        }
    );
}

void ExtractRectLights(RenderExtractContext& Context, f32 Exposure) {
    render::RenderScene& Scene = Context.Scene;
    EachVisible<world::RectLightComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const world::RectLightComponent& Light) {
            const core::Vec2 HalfSizeM = Light.SizeM * glm::abs(core::Vec2(TickTransform.Scale)) * 0.5f;
            const f32 LitAreaM2 = 4.0f * HalfSizeM.x * HalfSizeM.y * (Light.TwoSided ? 2.0f : 1.0f);
            if (!(Light.RangeM > 0.0f) || !(Light.IntensityLm > 0.0f) || !(LitAreaM2 > 0.0f)) {
                return;
            }
            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);
            const LightFlickerNow Flicker = EvaluateLightFlicker(Context, Entity);
            const f32 IntensityLm = Light.IntensityLm * Flicker.Scale;
            const LightSourceMesh Source = LinkSourceMesh(Context, Entity, Light.SourceMesh, Light.Color, IntensityLm);
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Rect,
                    .WorldPosition = Transform.Position.Translated(Flicker.Offset),
                    .Direction = Transform.GetForward(),
                    .Right = Transform.GetRight(),
                    .Color = Light.Color * Source.Color,
                    .Intensity = world::light_units::NitsFromLumens(IntensityLm, LitAreaM2) * Exposure,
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
}

void ExtractLights(RenderExtractContext& Context, f32 Exposure) {
    render::RenderScene& Scene = Context.Scene;
    const RenderTuningParams& RenderParams = Context.RenderParams;

    ExtractSun(Context, Exposure);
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
            const LightFlickerNow Flicker = EvaluateLightFlicker(Context, Entity);
            const f32 IntensityLm = Light.IntensityLm * Flicker.Scale;
            const LightSourceMesh Source = LinkSourceMesh(Context, Entity, Light.SourceMesh, Light.Color, IntensityLm);
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Point,
                    .WorldPosition = Transform.Position.Translated(Flicker.Offset),
                    .Direction = Transform.GetForward(),
                    .Color = Light.Color * Source.Color,
                    .Intensity = world::light_units::CandelaFromLumens(IntensityLm) * Exposure,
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
            const LightFlickerNow Flicker = EvaluateLightFlicker(Context, Entity);
            const f32 IntensityLm = Light.IntensityLm * Flicker.Scale;
            const f32 Outer =
                core::ToRadians(std::clamp(Light.OuterConeDeg, core::Degrees{0.5f}, core::Degrees{89.0f})).Value;
            const f32 Inner = std::min(core::ToRadians(std::max(Light.InnerConeDeg, core::Degrees{0.0f})).Value, Outer);
            const LightSourceMesh Source = LinkSourceMesh(Context, Entity, Light.SourceMesh, Light.Color, IntensityLm);
            Scene.LocalLights.push_back(
                render::RenderLocalLight{
                    .Type = render::RenderLocalLightType::Spot,
                    .WorldPosition = Transform.Position.Translated(Flicker.Offset),
                    .Direction = Transform.GetForward(),
                    .Right = Transform.GetRight(),
                    .Color = Light.Color * Source.Color,
                    .Intensity = world::light_units::CandelaFromLumens(IntensityLm) * Exposure,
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
    ExtractRectLights(Context, Exposure);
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

void ExtractParticleLight(
    render::RenderScene& Scene,
    const particles::ParticleEffectInstance& Instance,
    usize EmitterIndex,
    f32 Exposure
) {
    const particles::ParticleEmitterDescription& Emitter = Instance.Emitters[EmitterIndex];
    const particles::ParticleEmitterState& State = Instance.States[EmitterIndex];
    const f32 LifeFraction = State.SinceSpawnSec / std::max(Emitter.Lifetime.Sec.Max, 0.01f);
    if (State.SpawnedTotal == 0u || LifeFraction >= 1.0f) {
        return;
    }
    const core::Vec4 Color = Emitter.Color.Color.Max * Emitter.ColorOverLife.Color.Evaluate(LifeFraction);
    const f32 IntensityLm = Emitter.Render.IntensityLm * Color.a;
    if (!(IntensityLm > 0.0f)) {
        return;
    }
    Scene.LocalLights.push_back(
        render::RenderLocalLight{
            .Type = render::RenderLocalLightType::Point,
            .WorldPosition = Instance.Origin.Translated(Instance.Axis * Emitter.Render.ForwardOffsetM),
            .Direction = Instance.Axis,
            .Color = core::Vec3{Color},
            .Intensity = world::light_units::CandelaFromLumens(IntensityLm) *
                world::light_units::WeightedExposure(Exposure, Emitter.Render.ExposureWeight),
            .RangeM = Emitter.Render.RangeM,
            .CastShadows = Emitter.Render.CastShadows,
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
        if (Emitter.Render.Type == particles::ParticleRendererType::Light) {
            ExtractParticleLight(Scene, Instance, Index, Exposure);
            continue;
        }
        const f32 GlowExposure = world::light_units::WeightedExposure(Exposure, Emitter.Render.ExposureWeight);
        render::RenderParticleEmitter Out{
            .Key = Instance.States[Index].RenderKey,
            .EffectKey = Instance.States.front().RenderKey,
            .MaxParticles = Emitter.MaxParticles,
            .Origin = Instance.Origin,
            .Axis = Instance.Axis,
            .MovesWithEffect = Emitter.MovesWithEffect,
            .SpawnsContinuously = Emitter.Spawn.RatePerSec > 0.0f,
            .ConeHalfAngleRadians = core::ToRadians(Emitter.ConeVelocity.AngleDeg).Value,
            .ConeInnerHalfAngleRadians = core::ToRadians(Emitter.ConeVelocity.InnerAngleDeg).Value,
            .SpawnSphereRadiusM = std::max(Emitter.SpawnSphere.RadiusM, 0.0f),
            .SpawnRingRadiusM = Emitter.SpawnRing.RadiusM,
            .SpawnRingWidthM = Emitter.SpawnRing.WidthM,
            .SpeedMps = core::Vec2{Emitter.ConeVelocity.SpeedMps.Min, Emitter.ConeVelocity.SpeedMps.Max},
            .LifetimeSec = core::Vec2{Emitter.Lifetime.Sec.Min, Emitter.Lifetime.Sec.Max},
            .SizeM = core::Vec2{Emitter.Size.M.Min, Emitter.Size.M.Max},
            .ColorMin = Emitter.Color.Color.Min,
            .ColorMax = Emitter.Color.Color.Max,
            .AccelerationMps2 = Emitter.Acceleration.Mps2,
            .DragPerSec = std::max(Emitter.Drag.PerSec, 0.0f),
            .TurbulenceStrengthMps2 = std::max(Emitter.Turbulence.StrengthMps2, 0.0f),
            .TurbulenceScaleM = Emitter.Turbulence.ScaleM,
            .VortexPullMps2 = Emitter.Vortex.PullMps2,
            .VortexSwirlMps2 = Emitter.Vortex.SwirlMps2,
            .VortexEndRadiusM = Emitter.Vortex.EndRadiusM,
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
            .EmissiveScale = std::max(Emitter.Render.EmissiveNits, 0.0f) * GlowExposure,
            .Lit = Emitter.Render.Lighting == particles::ParticleLighting::Lit,
            .Additive = Emitter.Render.BlendMode == particles::ParticleBlendMode::Additive,
            .RefractionStrength = Emitter.Render.RefractionStrength,
            .TexturePath = Emitter.Render.SixWayLight.PositiveTexture.IsSet()
                ? Emitter.Render.SixWayLight.PositiveTexture.GetPath()
                : Emitter.Render.Texture.GetPath(),
            .SixWayNegativePath = Emitter.Render.SixWayLight.NegativeTexture.GetPath(),
            .SelfShadow = std::max(Emitter.Render.SixWayLight.SelfShadow, 0.0f),
            .ShadesEffect = Emitter.Render.SixWayLight.ShadesEffect,
            .FlipbookColumns = Emitter.Render.Flipbook.Columns,
            .FlipbookRows = Emitter.Render.Flipbook.Rows,
            .FlipbookMotionPath = Emitter.Render.Flipbook.MotionTexture.GetPath(),
            .FlipbookFramesPerSec = Emitter.Render.Flipbook.FramesPerSec,
            .FlipbookRandomStartFrame = Emitter.Render.Flipbook.RandomStartFrame,
            .FlipbookSkipFrames = Emitter.Render.Flipbook.SkipFrames,
            .StandingHeightRatio = std::max(Emitter.Render.Standing.HeightRatio, 0.0f),
            .FacesEffect = Emitter.Render.Facing == particles::ParticleFacing::Effect,
            .VelocityStretchSec = std::max(Emitter.Render.VelocityStretchSec, 0.0f),
            .UvScrollPerSec = Emitter.Render.UvScroll,
            .AlphaMaskPath = Emitter.Render.AlphaMask.GetPath(),
            .EmissionTexturePath = Emitter.Render.EmissionTexture.GetPath(),
            .DistortionTexturePath = Emitter.Render.UvDistortion.Texture.GetPath(),
            .DistortionStrength = Emitter.Render.UvDistortion.Strength,
            .DistortionScrollPerSec = Emitter.Render.UvDistortion.Scroll,
            .DissolveTexturePath = Emitter.Dissolve.Enabled ? Emitter.Dissolve.Texture.GetPath() : std::string{},
            .DissolveEdgeWidth = Emitter.Dissolve.EdgeWidth,
            .DissolveAligned = Emitter.Dissolve.Aligned,
            .DissolveEdgeRadiance =
                Emitter.Dissolve.EdgeColor * (std::max(Emitter.Dissolve.EdgeNits, 0.0f) * GlowExposure),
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

void ExtractWaterContacts(render::RenderScene& Scene, const water::WaterContacts& Contacts) {
    Scene.WaterSteps.reserve(Contacts.RecentSteps.size());
    for (const water::WaterStep& Step : Contacts.RecentSteps) {
        render::RenderWaterStep& Out =
            Scene.WaterSteps.emplace_back(render::RenderWaterStep{.Tick = Step.Tick, .DeltaSec = Step.DeltaSec});
        Out.Contacts.reserve(Step.Contacts.size());
        for (const water::WaterContact& Contact : Step.Contacts) {
            Out.Contacts.push_back(
                render::RenderWaterContact{
                    .Center = Contact.Center,
                    .MovedM = Contact.MovedM,
                    .WaterVelocityMps = Contact.WaterVelocityMps,
                    .SurfaceY = Contact.SurfaceY,
                    .HalfWidthM = Contact.HalfWidthM,
                    .HalfHeightM = Contact.HalfHeightM,
                }
            );
        }
    }
}

std::shared_ptr<const render::RenderMeshCopies> MakeMeshCopies(
    const landscape::GroundCoverComponent& Cover,
    const GroundUnderCover* Ground
) {
    const GroundCoverPlacement Placement = PlaceGroundCover(Cover, Ground);
    auto Copies = std::make_shared<render::RenderMeshCopies>();
    Copies->Copies.reserve(Placement.Copies.size());
    for (const GroundCoverCopy& Copy : Placement.Copies) {
        Copies->Copies.push_back(
            render::RenderMeshCopy{
                .Position = Copy.Position,
                .Scale = Copy.Scale,
                .Rotation = Copy.Rotation,
                .VisibleDistanceM = Copy.VisibleDistanceM,
            }
        );
    }
    for (const GroundCoverPatch& Patch : Placement.Patches) {
        Copies->Groups.push_back(
            render::RenderMeshCopyGroup{
                .First = Patch.First,
                .Count = Patch.Count,
                .Center = Patch.Center,
                .RadiusM = Patch.RadiusM,
                .MaxScale = std::max(Cover.MinScale, Cover.MaxScale),
            }
        );
    }
    return Copies;
}

// The terrain that has the middle of an entity's GroundCover above, on or below it.
void FindGround(
    const RenderExtractContext& Context,
    const world::GlobalTransformComponent& Place,
    DrawnGroundCover& OutFound
) {
    for (const auto& [Id, Terrain] : Context.Terrains) {
        if (Terrain.Shown == nullptr) {
            continue;
        }
        const core::Mat4 Between =
            glm::translate(core::Mat4{1.0f}, Place.Position.ToCameraRelative(Terrain.Place.Position));
        const core::Mat4 CoverToWorld =
            Between * glm::mat4_cast(Place.Rotation) * glm::scale(core::Mat4{1.0f}, Place.Scale);
        const core::Mat4 TerrainToWorld =
            glm::mat4_cast(Terrain.Place.Rotation) * glm::scale(core::Mat4{1.0f}, Terrain.Place.Scale);
        const core::Mat4 ToGround = glm::inverse(TerrainToWorld) * CoverToWorld;
        if (asset::SampleTerrain(*Terrain.Shown, {ToGround[3].x, ToGround[3].z})) {
            OutFound.Ground = Terrain.Shown;
            OutFound.ToGround = ToGround;
            return;
        }
    }
}

// The index in RenderScene::MeshCopies; none for an entity without a GroundCover.
std::optional<u32> AddMeshCopies(
    RenderExtractContext& Context,
    world::EntityId Entity,
    const world::GlobalTransformComponent& Place
) {
    const auto* const Cover = Context.ActiveWorld.TryGet<landscape::GroundCoverComponent>(Entity);
    if (Cover == nullptr) {
        return std::nullopt;
    }
    DrawnGroundCover& Drawn = Context.GroundCovers[Entity.Pack64()];
    DrawnGroundCover Wanted{.MadeFrom = *Cover};
    FindGround(Context, Place, Wanted);
    if (Drawn.Copies == nullptr || Drawn.MadeFrom != Wanted.MadeFrom || Drawn.Ground != Wanted.Ground ||
        Drawn.ToGround != Wanted.ToGround) {
        Drawn = std::move(Wanted);
        if (Drawn.Ground != nullptr) {
            const GroundUnderCover Ground{.Terrain = *Drawn.Ground, .CoverToTerrain = Drawn.ToGround};
            Drawn.Copies = MakeMeshCopies(*Cover, &Ground);
        } else {
            Drawn.Copies = MakeMeshCopies(*Cover, nullptr);
        }
    }
    Context.Scene.MeshCopies.push_back(Drawn.Copies);
    return static_cast<u32>(Context.Scene.MeshCopies.size() - 1u);
}

void ExtractTerrains(RenderExtractContext& Context, render::MotionHistoryCache& Motion) {
    EachVisible<landscape::TerrainComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const landscape::TerrainComponent& Terrain) {
            const auto* const Collider = Context.ActiveWorld.TryGet<physics::ColliderComponent>(Entity);
            if (Collider == nullptr || Collider->Shape != physics::ColliderShapeKind::Terrain ||
                !Collider->TerrainAssetPath.IsSet()) {
                return;
            }
            const std::string& Path = Collider->TerrainAssetPath.GetPath();
            const std::string Name = std::format("{}/drawn_{}", Path, Entity.Pack64());
            DrawnTerrain& Drawn = Context.Terrains[Entity.Pack64()];
            Drawn.Place = TickTransform;
            UpdateDrawnTerrain(Context.Assets, Path, Terrain, Name, Context.WaitForAssets, Drawn);

            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);
            for (u32 Tile = 0; Tile < Drawn.Tiles.size(); ++Tile) {
                render::RenderObject Object{};
                Object.EntityId = Entity.Pack64();
                Object.CookedMeshPath = Drawn.Tiles[Tile].Name;
                Object.WorldPosition = Transform.Position;
                Object.Rotation = Transform.Rotation;
                Object.Scale = Transform.Scale;
                Object.UseBindlessChecker = false;
                Object.CastShadows = Terrain.CastShadows;
                Object.WaitForAssetLoad = Context.WaitForAssets;
                Object.LodBias = Context.RenderParams.MeshLodDistanceScale;
                Object.ForcedLodLevel = Context.RenderParams.ForceMeshLod;
                Motion.TrackObject(Object, Tile);
                Context.Scene.Objects.push_back(Object);
            }
        }
    );
}

[[nodiscard]] render::RenderSeaPoint BlendSeaPoints(const water::SeaPoint& A, const water::SeaPoint& B, f32 Alpha) {
    return {
        .OffsetM = glm::mix(A.OffsetM, B.OffsetM, Alpha),
        .VelocityMps = glm::mix(A.VelocityMps, B.VelocityMps, Alpha),
        .Slope = glm::mix(A.Slope, B.Slope, Alpha),
        .Foam = std::lerp(A.Foam, B.Foam, Alpha),
    };
}

[[nodiscard]] render::RenderSea MakeRenderSea(
    const RenderExtractContext& Context,
    const water::SeaComponent& Sea,
    const water::SeaRuntimeComponent& Moving
) {
    static_assert(render::RenderSeaPatch::Cells == water::SeaWavePatch::Cells);
    static_assert(render::RenderSeaPatchCount == water::SeaSurface::PatchCount);
    const water::SeaSurface& Surface = *Moving.Surface;
    const bool Between = Moving.TickBefore != nullptr && Context.Time.InterpolationAlpha < 1.0;
    const f64 Alpha = Between ? std::max(Context.Time.InterpolationAlpha, 0.0) : 1.0;
    const water::SeaSurface& From = Between ? *Moving.TickBefore : Surface;
    render::RenderSea Out{
        .TimeSec = (static_cast<f64>(Context.Scene.SimTick) - 1.0 + Alpha) * static_cast<f64>(Context.Scene.DeltaSec),
        .HalfExtentsXzM = Sea.HalfExtentsXzM,
    };
    for (usize Patch = 0; Patch < Out.Patches.size(); ++Patch) {
        const std::vector<water::SeaPoint>& Before = From.Patches[Patch].Points;
        const std::vector<water::SeaPoint>& Now = Surface.Patches[Patch].Points;
        Out.Patches[Patch].SizeM = Surface.Patches[Patch].SizeM;
        Out.Patches[Patch].Points.resize(Now.size());
        for (usize Index = 0; Index < Now.size(); ++Index) {
            Out.Patches[Patch].Points[Index] = BlendSeaPoints(Before[Index], Now[Index], static_cast<f32>(Alpha));
        }
    }
    return Out;
}

void ExtractRiverBanks(RenderExtractContext& Context) {
    EachVisible<water::RiverRuntimeComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const water::RiverRuntimeComponent& River) {
            if (River.Banks == nullptr) {
                return;
            }
            const asset::RiverBanks& Banks = *River.Banks;
            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);
            const core::Vec3 CenterM = 0.5f * (Banks.MinM + Banks.MaxM) * Transform.Scale;
            const core::Vec3 HalfSizeM = 0.5f * glm::abs((Banks.MaxM - Banks.MinM) * Transform.Scale);
            constexpr f32 DampRatio = 0.4f;
            Context.Scene.Decals.push_back(
                render::RenderDecal{
                    .WorldPosition = Transform.Position.Translated(Transform.Rotation * CenterM),
                    .Right = Transform.GetRight(),
                    .Up = Transform.GetForward(),
                    .Forward = -Transform.GetUp(),
                    .HalfExtentsM = {HalfSizeM.x, HalfSizeM.z, HalfSizeM.y},
                    .Opacity = 0.0f,
                    .WetnessRatio = DampRatio,
                    .Banks = River.Banks,
                }
            );
        }
    );
}

// One sea is drawn: the first that is visible.
void ExtractSea(RenderExtractContext& Context, render::MotionHistoryCache& Motion) {
    EachVisible<water::SeaComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const water::SeaComponent& Sea) {
            const water::SeaRuntimeComponent& Moving = Context.ActiveWorld.Get<water::SeaRuntimeComponent>(Entity);
            if (Context.Scene.Sea || Moving.Surface == nullptr || !Sea.Material.IsSet()) {
                return;
            }
            Context.Scene.Sea = MakeRenderSea(Context, Sea, Moving);
            const auto* const Shore = Context.ActiveWorld.TryGet<water::SeaShoreRuntimeComponent>(Moving.Beach);
            const auto* const ShorePlace = Context.ActiveWorld.TryGet<world::GlobalTransformComponent>(Moving.Beach);
            if (Shore != nullptr && Shore->Map != nullptr && ShorePlace != nullptr) {
                Context.Scene.Sea->Shore = render::RenderSeaShore{
                    .Map = Shore->Map,
                    .WorldPosition = ShorePlace->Position,
                    .Rotation = ShorePlace->Rotation,
                    .WaveHeightM = Moving.ShoreWaves.HeightM,
                    .WavePeriodSec = Moving.ShoreWaves.PeriodSec,
                };
            }
            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);
            render::RenderObject Object{};
            Object.EntityId = Entity.Pack64();
            Object.IsSea = true;
            Object.WorldPosition = Transform.Position;
            Object.Rotation = Transform.Rotation;
            Object.Scale = Transform.Scale;
            Object.MaterialOverridePath = core::StringId::FromText(Sea.Material.GetPath());
            Object.WaitForAssetLoad = Context.WaitForAssets;
            Object.CastShadows = false;
            Motion.TrackObject(Object, 0u);
            Context.Scene.Objects.push_back(Object);
        }
    );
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
            Object.MeshCopiesIndex = AddMeshCopies(Context, Entity, TickTransform);
            if (const auto Found = Context.LightSources.find(Object.EntityId); Found != Context.LightSources.end()) {
                Object.EmissionScale = Found->second.EmissionScale;
                Object.SourceOfLight = Found->second.LightIndex;
            }
            Object.ShadingOverride = ToRenderShadingOverride(Material.ShadingModel);

            if (const std::optional<render::RenderMeshKind> Primitive =
                    render::FindBuiltinMesh(Mesh.MeshAssetPath.GetPath())) {
                Object.MeshKind = *Primitive;
                const bool Checker = (Material.MaterialAssetPath.GetPath() == asset::BuiltinCheckerMaterialPath);
                Object.UseBindlessChecker = Checker;
                if (!Checker) {
                    Object.MaterialOverridePath = core::StringId::FromText(Material.MaterialAssetPath.GetPath());
                    Object.WaitForAssetLoad = WaitForAssets;
                }
                PopulatePreviousTransform(Object, 0u);
                Scene.Objects.push_back(Object);
                return;
            }

            Object.MaterialOverridePath = core::StringId::FromText(Material.MaterialAssetPath.GetPath());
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
                    NodeObject.CookedMeshPath = core::StringId::FromText(Node.MeshLogicalPath);
                    NodeObject.HasLocalMatrix = true;
                    NodeObject.LocalMatrix = Node.LocalToModel;
                    PopulatePreviousTransform(NodeObject, SubNodeIndex++);
                    CookedMeshObjects.push_back(NodeObject);
                }
                return;
            }

            Object.CookedMeshPath = core::StringId::FromText(Mesh.MeshAssetPath.GetPath());
            PopulatePreviousTransform(Object, 0u);
            CookedMeshObjects.push_back(Object);
        }
    );
    Scene.Objects.insert(
        Scene.Objects.end(),
        std::make_move_iterator(CookedMeshObjects.begin()),
        std::make_move_iterator(CookedMeshObjects.end())
    );
}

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

// The matrices to blend from while a frame lies between two ticks. Empty when the latest ones are drawn as they are.
std::span<const core::Mat4> FindTickStartMatrices(
    const RenderExtractContext& Context,
    world::EntityId PoseOwner,
    usize JointCount
) {
    const auto* Previous = world::TryGetTickBefore(Context.ActiveWorld, Context.Time, PoseOwner);
    if (Previous == nullptr || Previous->SkinningMatrices.size() != JointCount ||
        world::AppearedSince(Previous, Context.ActiveWorld, PoseOwner)) {
        return {};
    }
    return Previous->SkinningMatrices;
}

struct PoseSource {
    world::EntityId Owner;
    world::GlobalTransformComponent Transform;  // as drawn this frame
};

[[nodiscard]] bool CanUsePoseOf(
    const RenderExtractContext& Context,
    const world::MeshComponent& Mesh,
    const anim::SkinnedMeshComponent& SkeletonMesh,
    world::EntityId Leader
) {
    const auto* const LeaderMesh = Context.ActiveWorld.TryGet<anim::SkinnedMeshComponent>(Leader);
    if (LeaderMesh == nullptr || !LeaderMesh->SkeletonAssetPath.IsSet()) {
        return true;
    }
    const std::string_view LeaderSkeleton = LeaderMesh->SkeletonAssetPath.GetPath();
    if (SkeletonMesh.SkeletonAssetPath.IsSet()) {
        return Context.Assets.ResolveCookedPath(SkeletonMesh.SkeletonAssetPath.GetPath()) ==
            Context.Assets.ResolveCookedPath(LeaderSkeleton);
    }
    return IsPartMeshCompatibleWithSkeleton(Context.Assets, Mesh.MeshAssetPath.GetPath(), LeaderSkeleton);
}

// The leader of a LeaderPose, else Entity itself. Nothing when Entity can take the pose of neither.
[[nodiscard]] std::optional<PoseSource> FindPoseSource(
    const RenderExtractContext& Context,
    world::EntityId Entity,
    const world::GlobalTransformComponent& Transform,
    const world::MeshComponent& Mesh,
    const anim::SkinnedMeshComponent& SkeletonMesh
) {
    const PoseSource Own{.Owner = Entity, .Transform = DrawTransformOf(Context, Entity, Transform)};
    const auto* const Follower = Context.ActiveWorld.TryGet<anim::LeaderPoseComponent>(Entity);
    const world::EntityId Leader =
        Follower != nullptr ? Context.ActiveWorld.Resolve(Follower->Leader) : world::EntityId{};
    if (!Context.ActiveWorld.IsAlive(Leader) || Leader == Entity) {
        return Own;
    }
    if (CanUsePoseOf(Context, Mesh, SkeletonMesh, Leader)) {
        const auto* const LeaderTransform = Context.ActiveWorld.TryGet<world::GlobalTransformComponent>(Leader);
        return PoseSource{
            .Owner = Leader,
            .Transform =
                LeaderTransform != nullptr ? DrawTransformOf(Context, Leader, *LeaderTransform) : Own.Transform,
        };
    }
    const auto* const Name = Context.ActiveWorld.TryGet<world::NameComponent>(Entity);
    PLANA_LOG_WARN(
        "Rejected LeaderPose palette sharing for entity '{}' due to incompatible skeleton",
        Name != nullptr ? Name->Name : std::string{}
    );
    return SkeletonMesh.SkeletonAssetPath.IsSet() ? std::optional(Own) : std::nullopt;
}

// Leaves Object without a face frame when the pose has no humanoid head.
void SetFaceFrame(
    const RenderExtractContext& Context,
    const render::ToonShadingParams& Toon,
    const PoseSource& Pose,
    render::RenderObject& Object
) {
    const asset::HumanoidAvatarData* const Avatar = anim::FindEntityAvatar(Context.ActiveWorld, Pose.Owner);
    if (Avatar == nullptr) {
        return;
    }
    const auto& Head = Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)];
    const auto ModelMatrices = anim::FindModelSpaceMatrices(Context.ActiveWorld, Pose.Owner);
    if (Head.JointIndex < 0 || !std::cmp_less(Head.JointIndex, ModelMatrices.size())) {
        return;
    }
    const core::Mat4 EntityMatrix =
        glm::mat4_cast(Pose.Transform.Rotation) * glm::scale(core::Mat4{1.0f}, Pose.Transform.Scale);
    const core::Mat4 HeadMatrix = EntityMatrix * ModelMatrices[static_cast<usize>(Head.JointIndex)];
    core::Mat3 CurrentRotation{HeadMatrix};
    for (i32 Column = 0; Column < 3; ++Column) {
        const f32 ColumnLength = glm::length(CurrentRotation[Column]);
        CurrentRotation[Column] =
            (ColumnLength > 1e-6f) ? (CurrentRotation[Column] / ColumnLength) : core::Mat3{1.0f}[Column];
    }
    const core::Mat3 BindToCurrent = CurrentRotation * glm::transpose(glm::mat3_cast(Head.BindModelRotation));
    const core::Vec3 HeadUp = BindToCurrent * core::Axis::Up;
    const f32 UpLength = glm::length(HeadUp);
    if (UpLength <= 1e-6f) {
        return;
    }
    const f32 ScaleY = std::max(std::abs(Pose.Transform.Scale.y), 1e-4f);
    const core::Vec3 CenterOffset = core::Vec3{HeadMatrix[3]} + (HeadUp / UpLength) * (Toon.FaceCenterHeightM * ScaleY);
    Object.HasFaceFrame = true;
    Object.FaceCenterWorld = Pose.Transform.Position;
    Object.FaceCenterWorld.X += static_cast<f64>(CenterOffset.x);
    Object.FaceCenterWorld.Y += static_cast<f64>(CenterOffset.y);
    Object.FaceCenterWorld.Z += static_cast<f64>(CenterOffset.z);
    Object.FaceForward = BindToCurrent * core::Axis::Forward;
    Object.FaceRight = BindToCurrent * core::Axis::Right;
    Object.FaceRadius = Toon.FaceRadiusM * ScaleY;
}

[[nodiscard]] bool IsSameMorph(const anim::ActiveMorphWeightEntry& Lhs, const render::MotionMorphWeight& Rhs) {
    if (!Lhs.MorphTargetName.empty() || !Rhs.MorphTargetName.empty()) {
        return Lhs.MorphTargetName == Rhs.MorphTargetName;
    }
    return Lhs.MorphTargetIndex == Rhs.MorphTargetIndex;
}

// Previous is null when the last frame recorded no weights; the morphs then count as not moving.
void AppendSkinnedPartMorphs(
    render::RenderScene& Scene,
    std::string_view MeshPath,
    std::span<const anim::ActiveMorphWeightEntry> Current,
    const std::vector<render::MotionMorphWeight>* Previous,
    render::RenderObject& Object
) {
    const auto IsOfMesh = [MeshPath](const auto& Morph) {
        return Morph.MeshLogicalPath.empty() || Morph.MeshLogicalPath == MeshPath;
    };
    const auto FindPreviousWeight = [&](const anim::ActiveMorphWeightEntry& Morph) {
        const auto Found = std::ranges::find_if(*Previous, [&](const render::MotionMorphWeight& Other) {
            return IsOfMesh(Other) && IsSameMorph(Morph, Other);
        });
        return Found != Previous->end() ? Found->Weight : 0.0f;
    };
    const auto FirstChannel = static_cast<u32>(Scene.MorphChannels.size());
    for (const anim::ActiveMorphWeightEntry& Morph : Current) {
        if (IsOfMesh(Morph)) {
            Scene.MorphChannels.push_back(
                render::RenderMorphWeight{
                    .TargetName = Morph.MorphTargetName,
                    .TargetIndex = Morph.MorphTargetIndex,
                    .Weight = Morph.Weight,
                    .PreviousWeight = Previous != nullptr ? FindPreviousWeight(Morph) : Morph.Weight,
                }
            );
        }
    }
    if (Previous != nullptr) {
        for (const render::MotionMorphWeight& Morph : *Previous) {
            const bool StillActive = std::ranges::any_of(Current, [&](const anim::ActiveMorphWeightEntry& Other) {
                return IsOfMesh(Other) && IsSameMorph(Other, Morph);
            });
            if (IsOfMesh(Morph) && std::abs(Morph.Weight) > 1e-4f && !StillActive) {
                Scene.MorphChannels.push_back(
                    render::RenderMorphWeight{
                        .TargetName = Morph.MorphTargetName,
                        .TargetIndex = Morph.MorphTargetIndex,
                        .Weight = 0.0f,
                        .PreviousWeight = Morph.Weight,
                    }
                );
            }
        }
    }
    Object.MorphChannelOffset = FirstChannel;
    Object.MorphChannelCount = static_cast<u32>(Scene.MorphChannels.size()) - FirstChannel;
}

void RecordMorphWeights(
    render::MotionHistoryCache& Motion,
    u64 PoseKey,
    std::span<const anim::ActiveMorphWeightEntry> Morphs
) {
    std::vector<render::MotionMorphWeight> Recorded;
    Recorded.reserve(Morphs.size());
    for (const anim::ActiveMorphWeightEntry& Morph : Morphs) {
        Recorded.push_back(
            render::MotionMorphWeight{
                .MeshLogicalPath = Morph.MeshLogicalPath,
                .MorphTargetName = Morph.MorphTargetName,
                .MorphTargetIndex = Morph.MorphTargetIndex,
                .Weight = Morph.Weight,
            }
        );
    }
    Motion.RecordMorphWeights(PoseKey, std::move(Recorded));
}

struct SkinnedDraw {
    world::EntityId Entity;
    const world::MeshComponent* Mesh = nullptr;
    PoseSource Pose;
};

std::vector<SkinnedDraw> ListSkinnedDraws(const RenderExtractContext& Context) {
    std::vector<SkinnedDraw> Draws;
    Context.ActiveWorld.Each<
        world::GlobalTransformComponent,
        world::MeshComponent,
        anim::SkinnedMeshComponent,
        world::GlobalVisibilityComponent>([&](world::EntityId Entity,
                                              const world::GlobalTransformComponent& Transform,
                                              const world::MeshComponent& Mesh,
                                              const anim::SkinnedMeshComponent& SkeletonMesh,
                                              const world::GlobalVisibilityComponent& Visibility) {
        if (!Visibility.Visible || !Mesh.MeshAssetPath.IsSet()) {
            return;
        }
        const std::optional<PoseSource> Pose = FindPoseSource(Context, Entity, Transform, Mesh, SkeletonMesh);
        if (Pose.has_value() && !anim::FindSkinningPalette(Context.ActiveWorld, Pose->Owner).empty()) {
            Draws.push_back(SkinnedDraw{.Entity = Entity, .Mesh = &Mesh, .Pose = *Pose});
        }
    });
    return Draws;
}

// Several meshes may show one pose; it is listed once.
std::vector<world::EntityId> ListPoseOwners(std::span<const SkinnedDraw> Draws) {
    std::vector<world::EntityId> Owners;
    Owners.reserve(Draws.size());
    for (const SkinnedDraw& Draw : Draws) {
        Owners.push_back(Draw.Pose.Owner);
    }
    std::ranges::sort(Owners, {}, &world::EntityId::Pack64);
    const auto Repeated = std::ranges::unique(Owners);
    Owners.erase(Repeated.begin(), Repeated.end());
    return Owners;
}

void ExtractBonePalettes(
    RenderExtractContext& Context,
    render::MotionHistoryCache& Motion,
    std::span<const world::EntityId> PoseOwners
) {
    PLANA_PROFILE_SCOPE("RenderExtract::ExtractBonePalettes");
    struct Blend {
        std::span<const core::Mat4> From;
        std::span<const core::Mat4> To;
    };
    std::vector<Blend> Blends;
    Blends.reserve(PoseOwners.size());
    const std::shared_ptr<render::BonePaletteList> Palettes = Motion.TakeBonePalettes();
    Palettes->Slices.clear();
    u32 MatrixCount = 0;
    for (const world::EntityId Owner : PoseOwners) {
        const std::span<const core::Mat4> Latest = anim::FindSkinningPalette(Context.ActiveWorld, Owner);
        const auto Count = static_cast<u32>(Latest.size());
        Palettes->Slices.push_back({.PoseKey = Owner.Pack64(), .Offset = MatrixCount, .Count = Count});
        Blends.push_back({.From = FindTickStartMatrices(Context, Owner, Count), .To = Latest});
        MatrixCount += Count;
    }
    Palettes->Matrices.resize(MatrixCount);

    const auto Alpha = static_cast<f32>(std::max(Context.Time.InterpolationAlpha, 0.0));
    const auto WriteRange = [&](u32 Begin, u32 End) {
        for (u32 Pose = Begin; Pose < End; ++Pose) {
            const auto& [From, To] = Blends[Pose];
            const auto Out = std::span(Palettes->Matrices).subspan(Palettes->Slices[Pose].Offset, To.size());
            if (From.empty()) {
                std::ranges::copy(To, Out.begin());
                continue;
            }
            for (usize Joint = 0; Joint < To.size(); ++Joint) {
                Out[Joint] = BlendSkinningMatrix(From[Joint], To[Joint], Alpha);
            }
        }
    };
    constexpr u32 PosesPerJob = 32;
    core::JobSystem& Jobs = Context.ActiveWorld.GetResource<core::JobSystem>();
    const auto PoseCount = static_cast<u32>(Blends.size());
    if (PoseCount > PosesPerJob && Jobs.IsInitialized()) {
        Jobs.Wait(Jobs.ParallelFor(PoseCount, PosesPerJob, WriteRange));
    } else {
        WriteRange(0u, PoseCount);
    }
    Context.Scene.BonePalettes = Palettes;
    Context.Scene.PreviousBonePalettes = Motion.GetPreviousBonePalettes();
}

void SetBonePalette(const render::RenderScene& Scene, u64 PoseKey, render::RenderObject& Object) {
    const render::BonePaletteSlice* const Palette = Scene.BonePalettes->Find(PoseKey);
    if (Palette == nullptr || Palette->Count == 0u) {
        return;
    }
    Object.HasSkinning = true;
    Object.BonePaletteOffset = Palette->Offset;
    Object.BoneCount = Palette->Count;
    const render::BonePaletteSlice* const Previous =
        Scene.PreviousBonePalettes != nullptr ? Scene.PreviousBonePalettes->Find(PoseKey) : nullptr;
    if (Previous != nullptr && Previous->Count == Palette->Count) {
        Object.PreviousBonePaletteOffset = Previous->Offset;
    }
}

// Visits each mesh of the model once; the mesh itself when the path names one mesh.
template <typename Visitor>
void EachMeshPath(const asset::AssetManager& Assets, std::string_view Path, Visitor&& Visit) {
    const asset::CookedModelEntry* const Model = Assets.FindCookedModel(Path);
    if (Model == nullptr || Model->Nodes.empty()) {
        Visit(Path);
        return;
    }
    for (auto Node = Model->Nodes.begin(); Node != Model->Nodes.end(); ++Node) {
        const std::string& Mesh = Node->MeshLogicalPath;
        const auto Same = std::ranges::find(Model->Nodes, Mesh, &asset::CookedModelNodeDescription::MeshLogicalPath);
        if (!Mesh.empty() && Same == Node) {
            Visit(std::string_view(Mesh));
        }
    }
}

void AppendSkinnedMeshObjects(
    RenderExtractContext& Context,
    render::MotionHistoryCache& Motion,
    const ToonComponent& SceneToon,
    const SkinnedDraw& Draw
) {
    const PoseSource& Pose = Draw.Pose;
    const u64 PoseKey = Pose.Owner.Pack64();
    const world::MaterialOverrideComponent& Material = FindMaterialOverride(Context.ActiveWorld, Draw.Entity);
    const auto* const Ragdoll = Context.ActiveWorld.TryGet<physics::RagdollRuntimeComponent>(Pose.Owner);

    render::RenderObject Part{};
    Part.EntityId = Draw.Entity.Pack64();
    Part.MaterialOverridePath = core::StringId::FromText(Material.MaterialAssetPath.GetPath());
    Part.WorldPosition = Pose.Transform.Position;
    Part.Rotation = Pose.Transform.Rotation;
    Part.Scale = Pose.Transform.Scale;
    Part.TintColor = Material.TintColor;
    Part.ShaderParams = Material.ShaderParams;
    Part.UvScale = Material.UvScale;
    Part.CastShadows = Draw.Mesh->CastShadows;
    Part.ShadingOverride = ToRenderShadingOverride(Material.ShadingModel);
    Part.WaitForAssetLoad = Context.WaitForAssets;
    Part.BoundsRadiusOverride = Ragdoll != nullptr ? Ragdoll->GetDrawBoundsRadiusM() : 0.0f;
    Part.LodBias = Context.RenderParams.MeshLodDistanceScale;
    Part.ForcedLodLevel = Context.RenderParams.ForceMeshLod;
    Part.CharacterEntityId = PoseKey;
    Part.FaceRadius = SceneToon.Shading.FaceRadiusM;
    SetFaceFrame(Context, SceneToon.Shading, Pose, Part);
    SetBonePalette(Context.Scene, PoseKey, Part);

    const auto Morphs = anim::FindActiveMorphWeights(Context.ActiveWorld, Pose.Owner);
    const std::vector<render::MotionMorphWeight>* const PreviousMorphs = Motion.FindPreviousMorphWeights(PoseKey);
    u32 PartIndex = 0;
    EachMeshPath(Context.Assets, Draw.Mesh->MeshAssetPath.GetPath(), [&](std::string_view MeshPath) {
        render::RenderObject& Object = Context.Scene.Objects.emplace_back(Part);
        Object.CookedMeshPath = core::StringId::FromText(MeshPath);
        AppendSkinnedPartMorphs(Context.Scene, MeshPath, Morphs, PreviousMorphs, Object);
        Motion.TrackObject(Object, PartIndex++);
    });
}

void ExtractSkinnedMeshes(
    RenderExtractContext& Context,
    render::MotionHistoryCache& Motion,
    const ToonComponent& SceneToon
) {
    PLANA_PROFILE_SCOPE("RenderExtract::ExtractSkinnedMeshes");
    const std::vector<SkinnedDraw> Draws = ListSkinnedDraws(Context);
    if (Draws.empty()) {
        return;
    }
    const std::vector<world::EntityId> PoseOwners = ListPoseOwners(Draws);
    ExtractBonePalettes(Context, Motion, PoseOwners);
    for (const SkinnedDraw& Draw : Draws) {
        AppendSkinnedMeshObjects(Context, Motion, SceneToon, Draw);
    }
    for (const world::EntityId Owner : PoseOwners) {
        RecordMorphWeights(Motion, Owner.Pack64(), anim::FindActiveMorphWeights(Context.ActiveWorld, Owner));
    }
}

// False while the mesh reaches past the view's edges, up to a view inside it. A mesh that is still loading has no size
// yet and does not fit either.
bool FitsInView(RenderExtractContext& Context, const render::RenderObject& Object) {
    // Just under the distance Runtime::FocusViewerCamera backs off to, so a focused mesh always fits.
    constexpr f32 FitDistanceRatio = 0.95f;
    const asset::MeshLease Lease = Object.WaitForAssetLoad
        ? Context.Assets.LoadMeshSync(Object.CookedMeshPath.GetText())
        : Context.Assets.LoadMeshAsync(Object.CookedMeshPath.GetText());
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
    constexpr std::string_view EditorCameraModelPath = "engine://editor/models/editor_camera/editor_camera.gltf";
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
                    Part.CookedMeshPath = core::StringId::FromText(Node.MeshLogicalPath);
                    Part.HasLocalMatrix = true;
                    Part.LocalMatrix = Node.LocalToModel;
                }
            } else {
                Parts.emplace_back(BaseObject).CookedMeshPath =
                    "engine://editor/models/editor_camera/editor_camera.gltf/mesh_0"_id;
            }

            if (!std::ranges::all_of(Parts, [&](const render::RenderObject& Part) {
                    return FitsInView(Context, Part);
                })) {
                return;
            }
            for (u32 PartIndex = 0; render::RenderObject& Part : Parts) {
                Motion.TrackObject(Part, PartIndex++);
                Context.Scene.Objects.push_back(Part);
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

// Look starts as the camera's own values. Volumes are read at the drawn camera, so the Editor's viewer camera shows
// them.
void BlendPostProcessVolumes(const RenderExtractContext& Context, PostProcessComponent& Look) {
    struct ActiveVolume {
        const PostProcessVolumeComponent* Volume = nullptr;
        f32 Weight = 0.0f;
        core::Uuid Id;
    };
    std::vector<ActiveVolume> Active;
    EachVisible<PostProcessVolumeComponent>(
        Context,
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& TickTransform,
            const PostProcessVolumeComponent& Volume) {
            const world::GlobalTransformComponent Transform = DrawTransformOf(Context, Entity, TickTransform);
            const f32 Weight = Volume.WeightAt(Transform, Context.Scene.Camera.WorldOrigin);
            if (Weight > 0.0f) {
                Active.push_back({.Volume = &Volume, .Weight = Weight, .Id = Context.ActiveWorld.GetUuid(Entity)});
            }
        }
    );
    // The Uuid only keeps equal priorities in one order between runs.
    std::ranges::sort(Active, [](const ActiveVolume& Lhs, const ActiveVolume& Rhs) {
        return std::tie(Lhs.Volume->Priority, Lhs.Id) < std::tie(Rhs.Volume->Priority, Rhs.Id);
    });
    for (const ActiveVolume& Entry : Active) {
        Entry.Volume->BlendOver(Look, Entry.Weight);
    }
}

void ExtractWeather(RenderExtractContext& Context) {
    static_assert(
        static_cast<u32>(weather::WeatherRuntimeComponent::TravelPeriodM) == render::interop::WorldPatternPeriodM
    );
    const world::EntityId Entity = Context.ActiveWorld.Find<weather::WeatherRuntimeComponent>();
    if (!Entity.IsValid()) {
        return;
    }
    const auto& Weather = Context.ActiveWorld.Get<weather::WeatherRuntimeComponent>(Entity);
    Context.Scene.Environment.CloudCover = Weather.Now.CloudCoverRatio;
    Context.Scene.Environment.CloudTransmittance = Weather.Now.CloudTransmittanceRatio;
    Context.Scene.Environment.CloudColor = Weather.Now.CloudColor;
    // The picture shows a moment between the last two ticks.
    const f32 BehindSec = Context.Scene.DeltaSec * static_cast<f32>(1.0 - Context.Time.InterpolationAlpha);
    static_assert(
        static_cast<u32>(weather::WeatherRuntimeComponent::CloudTravelPeriodM) % render::interop::CloudPatternPeriodM ==
        0u
    );
    constexpr f32 LightningLuxAtOneKm = 9000.0f;
    const f32 LightningKm = Weather.LightningDistanceM * 0.001f;
    const f32 LightningLux = LightningLuxAtOneKm / (LightningKm * LightningKm) *
        weather::LightningBrightness(Weather.LightningAgeSec - BehindSec, Weather.LightningSeed);
    Context.Scene.Weather = render::RenderWeatherSettings{
        .RainMmPerHour = Weather.Now.RainPerHourMm,
        .SnowMmPerHour = Weather.Now.SnowPerHourMm,
        .RainTravelM = Weather.RainTravelM - (Weather.RainVelocityMps * BehindSec),
        .SnowTravelM = Weather.SnowTravelM - (Weather.SnowVelocityMps * BehindSec),
        .AirTravelM = Weather.AirTravelM - (Weather.WindVelocityMps * BehindSec),
        .CloudTravelM = Weather.CloudTravelM - (Weather.CloudVelocityMps * BehindSec),
        .RainVelocityMps = Weather.RainVelocityMps,
        .SnowVelocityMps = Weather.SnowVelocityMps,
        .WindVelocityMps = Weather.WindVelocityMps,
        .FogDensityPerM = Weather.Now.FogDensityPerM,
        .DustDensityPerM = Weather.Now.DustDensityPerM,
        .GroundWetness = Weather.GroundWetnessRatio,
        .PuddleFill = Weather.PuddleFillRatio,
        .SnowCover = Weather.SnowCoverRatio,
        .LightningIlluminance = LightningLux * Context.Scene.CameraExposure,
        .LightningDirection = glm::angleAxis(Weather.LightningBearingRad, core::Axis::Up) * core::Axis::Forward,
        .LightningDistanceM = Weather.LightningDistanceM,
        .LightningSeed = Weather.LightningSeed,
    };
    Context.Scene.Wind.VelocityMps += core::Vec2{Weather.WindVelocityMps.x, Weather.WindVelocityMps.z};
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
    TargetWorld.RegisterComponent<PostProcessVolumeComponent>();
    TargetWorld.RegisterComponent<FogComponent>();
    TargetWorld.RegisterComponent<SkyAtmosphereComponent>();
    TargetWorld.RegisterComponent<SkyColorsComponent>();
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

[[nodiscard]] std::optional<f32> FindAspectRatio(const RenderExtractor::Sources& From) {
    if (From.RendererLayer != nullptr && From.RendererLayer->GetViewportHeight() > 0) {
        return static_cast<f32>(From.RendererLayer->GetViewportWidth()) /
            static_cast<f32>(From.RendererLayer->GetViewportHeight());
    }
    if (From.PlatformLayer.GetWindowHeight() > 0) {
        return static_cast<f32>(From.PlatformLayer.GetWindowWidth()) /
            static_cast<f32>(From.PlatformLayer.GetWindowHeight());
    }
    return std::nullopt;
}

// The tracked distance to the focus target, or the lens's own distance without a target in view.
[[nodiscard]] f32 FindFocusDistanceM(const RenderExtractContext& Context, const world::DepthOfFieldComponent& Lens) {
    if (!Lens.FocusTarget.IsSet()) {
        return Lens.FocusDistanceM;
    }
    const auto* const Tracked = Context.ActiveWorld.TryGet<world::DepthOfFieldRuntimeComponent>(Context.Camera.Entity);
    if (Tracked != nullptr && Tracked->FocusDistanceM > 0.0f) {
        return Tracked->FocusDistanceM;
    }
    return ComputeCameraFocusTargetDistance(
               Context.ActiveWorld,
               Context.Camera.Pose,
               Lens,
               FindSceneToon(Context.ActiveWorld).Shading.FaceCenterHeightM
    )
        .value_or(Lens.FocusDistanceM);
}

}  // namespace

render::CameraData MakeCameraData(const world::DrawnCamera& Drawn, f32 AspectRatio) {
    const world::ProjectionComponent& Projection = Drawn.Projection;
    return render::CameraData{
        .WorldOrigin = Drawn.Pose.Position,
        .Forward = Drawn.Pose.GetForward(),
        .Up = Drawn.Pose.GetUp(),
        .Orthographic = Projection.Kind == world::ProjectionKind::Orthographic,
        .FovYRadians = core::ToRadians(Projection.FovYDeg).Value,
        .OrthographicHeight = Projection.OrthographicHeightM,
        .AspectRatio = AspectRatio,
        .NearPlane = Projection.NearPlaneM,
        .FarPlane = std::max(Projection.NearPlaneM + 1.0f, Projection.FarPlaneM),
    };
}

namespace {

// Returns the camera's own post-process settings; defaults when there is no camera or it has none.
[[nodiscard]] PostProcessComponent SetUpCamera(RenderExtractContext& Context) {
    render::RenderScene& Scene = Context.Scene;
    const world::EntityId Entity = Context.Camera.Entity;
    Scene.PostProcess.CameraExposureEv100 = world::ExposureComponent{}.Ev100;
    if (Context.ActiveWorld.TryGet<world::CameraComponent>(Entity) == nullptr) {
        return {};
    }
    Scene.CameraCutKey = MakeGameCameraCutKey(Context.Camera.ViewCutSerial);
    Scene.Camera = MakeCameraData(Context.Camera, Scene.Camera.AspectRatio);
    if (const auto* const Lens = Context.ActiveWorld.TryGet<world::DepthOfFieldComponent>(Entity)) {
        Scene.PostProcess.DepthOfField.Enabled = true;
        Scene.PostProcess.DepthOfField.FocusDistanceM = std::max(0.05f, FindFocusDistanceM(Context, *Lens));
        Scene.PostProcess.DepthOfField.ApertureFStop = Lens->ApertureFStop;
        Scene.PostProcess.DepthOfField.SensorHeightMm = Lens->SensorHeightMm;
    }
    if (const auto* const Exposure = Context.ActiveWorld.TryGet<world::ExposureComponent>(Entity)) {
        Scene.PostProcess.CameraExposureEv100 = Exposure->Ev100;
    }
    const auto* const PostProcess = Context.ActiveWorld.TryGet<PostProcessComponent>(Entity);
    return PostProcess != nullptr ? *PostProcess : PostProcessComponent{};
}

render::RenderWind MakeWind(const RenderExtractContext& Context, const world::EnvironmentComponent& Environment) {
    const f64 DrawnTick = std::max(
        static_cast<f64>(Context.Scene.SimTick) - 1.0 + std::clamp(Context.Time.InterpolationAlpha, 0.0, 1.0),
        0.0
    );
    const core::Vec3 Toward =
        glm::angleAxis(core::ToRadians(Environment.WindYawDeg).Value, core::Axis::Up) * core::Axis::Forward;
    return render::RenderWind{
        .VelocityMps = core::Vec2{Toward.x, Toward.z} * std::max(Environment.WindSpeedMps, 0.0f),
        .Gustiness = std::clamp(Environment.WindGustStrength, 0.0f, 1.0f),
        .TimeSec = static_cast<f32>(DrawnTick * static_cast<f64>(Context.Scene.DeltaSec)),
    };
}

// Returns the fog of the environment; defaults when there is none.
[[nodiscard]] FogComponent SetUpEnvironment(RenderExtractContext& Context, f32 Exposure) {
    render::RenderEnvironmentSettings& Drawn = Context.Scene.Environment;
    const world::EntityId Entity = Context.ActiveWorld.Find<world::EnvironmentComponent>();
    if (!Entity.IsValid()) {
        Drawn.IblIntensity = world::EnvironmentComponent{}.SkyLuminanceNits * Exposure;
        Context.Scene.Wind = MakeWind(Context, world::EnvironmentComponent{});
        return {};
    }
    const auto& Environment = Context.ActiveWorld.Get<world::EnvironmentComponent>(Entity);
    Context.Scene.Wind = MakeWind(Context, Environment);
    Drawn.SkyZenithColor = Environment.SkyZenithColor;
    Drawn.SkyHorizonColor = Environment.SkyHorizonColor;
    Drawn.GroundColor = Environment.GroundColor;
    Drawn.IblIntensity = Environment.SkyLuminanceNits * Exposure;
    Drawn.SkyTexturePath = Environment.SkyTexturePath.GetPath();
    Drawn.SkyYawRadians = core::ToRadians(Environment.SkyYawDeg).Value;
    if (const auto* const Atmosphere = Context.ActiveWorld.TryGet<SkyAtmosphereComponent>(Entity)) {
        const auto* const Colors = Context.ActiveWorld.TryGet<SkyColorsComponent>(Entity);
        const core::Degrees SunHeight =
            core::ToDegrees(core::Radians{std::asin(std::clamp(Context.Scene.SunDirection.y, -1.0f, 1.0f))});
        const render::RenderSkyAtmosphereSettings Air{
            .HazeScale = Atmosphere->HazeScale,
            .GroundHeightM = Atmosphere->GroundHeightM,
            .Colors = Colors != nullptr ? Colors->AtSunHeight(SunHeight) : render::RenderSkyColorFactors{},
        };
        Drawn.SkyAtmosphere = Air;
        // The sky is lit by the same sun as the ground, but from above the air.
        Drawn.IblIntensity = Drawn.SunIntensity;
        Drawn.SunColor *= Air.Colors.SunlightFactor *
            render::LightThroughAtmosphere(Air.HazeScale, render::RadiusKmAt(Air, 0.0), Context.Scene.SunDirection.y);
    }
    const auto* const Fog = Context.ActiveWorld.TryGet<FogComponent>(Entity);
    return Fog != nullptr ? *Fog : FogComponent{};
}

render::RenderScene ExtractWorldRenderScene(RenderExtractWorld World, const RenderExtractOptions& Options) {
    PLANA_PROFILE_SCOPE("RenderExtract::ExtractWorldRenderScene");

    RenderExtractor& Extractor = World.GetResource<RenderExtractor>();
    const RenderExtractor::Sources& From = Extractor.GetSources();
    const RenderTuningParams RenderParams = WithGraphicsQuality(
        World.GetResource<RenderTuningParams>(),
        World.GetResource<world::GraphicsSettingsResource>().Quality
    );

    render::RenderScene Scene{};
    Scene.SimTick = From.SimTicksExecuted;
    Scene.DeltaSec = static_cast<f32>(From.Config.FixedTimestepSec);
    Scene.ElapsedSec = static_cast<f32>(static_cast<f64>(Scene.SimTick) * From.Config.FixedTimestepSec);
    RenderParams.ApplyTo(Scene.PostProcess);
    Scene.MaterialOverrides = From.MaterialOverrides;

    if (const std::optional<f32> AspectRatio = FindAspectRatio(From)) {
        Scene.Camera.AspectRatio = *AspectRatio;
    }
    RenderExtractContext Context{
        .ActiveWorld = World,
        .Assets = World.GetResource<asset::AssetManager>(),
        .RenderParams = RenderParams,
        .WaitForAssets = Options.WaitForAssets,
        .Scene = Scene,
        .Time = World.GetResource<world::FrameTime>(),
        .Camera = World.GetResource<world::DrawnCamera>(),
        .ReportedUnskinnedModels = Extractor.ReportedUnskinnedModels,
        .ReportedLightSources = Extractor.ReportedLightSources,
        .LightSourceMeshes = Extractor.LightSourceMeshes,
        .Terrains = Extractor.Terrains,
        .GroundCovers = Extractor.GroundCovers,
    };

    PostProcessComponent Look = SetUpCamera(Context);
    if (From.ViewerCamera.Enabled) {
        DrawFromViewerCamera(Scene, From.ViewerCamera);
    }
    BlendPostProcessVolumes(Context, Look);
    const f32 Exposure = world::light_units::ExposureFromEv100(Scene.PostProcess.CameraExposureEv100);

    Scene.CameraExposure = Exposure;
    ExtractLights(Context, Exposure);
    ExtractParticles(Scene, World.GetResource<particles::ParticleInstances>(), Exposure);
    ExtractWaterContacts(Scene, World.GetResource<water::WaterContacts>());

    const FogComponent Fog = SetUpEnvironment(Context, Exposure);
    ExtractWeather(Context);
    const ToonComponent SceneToon = FindSceneToon(Context.ActiveWorld);
    Scene.Toon = SceneToon.ToRenderSettings();
    Look.ApplyTo(Scene.PostProcess);
    Extractor.LookLutCache.Resolve(From.Vfs, Look, From.HotReloadEventsApplied, Scene.PostProcess.ColorGrading);
    Scene.Volumetrics = Fog.ToRenderSettings();
    Scene.Volumetrics.AmbientRadianceNits *= Exposure;

    render::MotionHistoryCache NoHistory;
    render::MotionHistoryCache& Motion = Options.HoldStill ? NoHistory : Extractor.MotionHistory;
    Motion.BeginExtraction(Options.CommitMotionHistory);
    Scene.Objects.reserve(Motion.PreviousObjectCount());

    ExtractTerrains(Context, Motion);
    ExtractRigidMeshes(Context, Motion);
    ExtractRiverBanks(Context);
    ExtractSea(Context, Motion);
    ExtractSkinnedMeshes(Context, Motion, SceneToon);
    ExtractCameraPreviews(Context, Motion, From.ViewerCamera.Enabled);

    Motion.Commit();
    std::erase_if(Extractor.Terrains, [&World](const auto& Entry) {
        return !World.Has<landscape::TerrainComponent>(world::EntityId::Unpack64(Entry.first));
    });
    std::erase_if(Extractor.GroundCovers, [&World](const auto& Entry) {
        return !World.Has<landscape::GroundCoverComponent>(world::EntityId::Unpack64(Entry.first));
    });

    AppendDebugLines(Context, Options);
    return Scene;
}

}  // namespace

}  // namespace plana::render_extract
