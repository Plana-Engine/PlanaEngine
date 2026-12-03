#include "plana/world/TuningStore.h"

#include <array>
#include <format>

#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileSystem.h"

namespace plana::world {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
const core::TypeDescriptor& EngineTuningParams::DescribeType() {
    static const std::array<core::EnumEntry, 7> ToneMapOptions = {{
        {.Name = "Aces", .Value = static_cast<i64>(TuningToneMapper::Aces)},
        {.Name = "Agx", .Value = static_cast<i64>(TuningToneMapper::Agx)},
        {.Name = "Neutral", .Value = static_cast<i64>(TuningToneMapper::Neutral)},
        {.Name = "Gt", .Value = static_cast<i64>(TuningToneMapper::Gt)},
        {.Name = "AgxPunchy", .Value = static_cast<i64>(TuningToneMapper::AgxPunchy)},
        {.Name = "Gt7", .Value = static_cast<i64>(TuningToneMapper::Gt7)},
        {.Name = "TonyMcMapface", .Value = static_cast<i64>(TuningToneMapper::TonyMcMapface)},
    }};
    static const std::array<core::EnumEntry, 3> AaOptions = {{
        {.Name = "None", .Value = static_cast<i64>(TuningAntiAliasing::None)},
        {.Name = "Fxaa", .Value = static_cast<i64>(TuningAntiAliasing::Fxaa)},
        {.Name = "Taa", .Value = static_cast<i64>(TuningAntiAliasing::Taa)},
    }};
    static const std::array<core::EnumEntry, 9> DebugViewOptions = {{
        {.Name = "Lit", .Value = static_cast<i64>(TuningDebugView::Lit)},
        {.Name = "WorldNormal", .Value = static_cast<i64>(TuningDebugView::WorldNormal)},
        {.Name = "OrmMaterial", .Value = static_cast<i64>(TuningDebugView::OrmMaterial)},
        {.Name = "CsmCascades", .Value = static_cast<i64>(TuningDebugView::CsmCascades)},
        {.Name = "ScreenOcclusion", .Value = static_cast<i64>(TuningDebugView::ScreenOcclusion)},
        {.Name = "ToonRamp", .Value = static_cast<i64>(TuningDebugView::ToonRamp)},
        {.Name = "ToonShadow", .Value = static_cast<i64>(TuningDebugView::ToonShadow)},
        {.Name = "ToonFaceSdf", .Value = static_cast<i64>(TuningDebugView::ToonFaceSdf)},
        {.Name = "PartRole", .Value = static_cast<i64>(TuningDebugView::PartRole)},
    }};

    static const core::TypeDescriptor Desc =
        core::TypeBuilder<EngineTuningParams>(
            "EngineTuning",
            "Live-tunable simulation, camera, PBR, and post-processing parameters"
        )
            .Field(
                "simulation_speed_scale",
                "SimulationSpeedScale",
                &EngineTuningParams::SimulationSpeedScale,
                core::FieldFlags::Default,
                "Multiplier applied to fixed-timestep kinematic/simulation delta"
            )
            .Field(
                "camera_move_speed",
                "CameraMoveSpeed",
                &EngineTuningParams::CameraMoveSpeed,
                core::FieldFlags::Default,
                "Free-camera translation speed in m/s"
            )
            .Field(
                "camera_sprint_multiplier",
                "CameraSprintMultiplier",
                &EngineTuningParams::CameraSprintMultiplier,
                core::FieldFlags::Default,
                "Sprint speed multiplier when Sprint button is held"
            )
            .Field(
                "camera_look_sensitivity",
                "CameraLookSensitivity",
                &EngineTuningParams::CameraLookSensitivity,
                core::FieldFlags::Default,
                "Mouse/stick look sensitivity in radians/pixel"
            )
            .Field(
                "ambient_intensity",
                "AmbientIntensity",
                &EngineTuningParams::AmbientIntensity,
                core::FieldFlags::Default,
                "Sky ambient lighting multiplier"
            )
            .Field(
                "draw_world_origin_axes",
                "DrawWorldOriginAxes",
                &EngineTuningParams::DrawWorldOriginAxes,
                core::FieldFlags::Default,
                "Automatically emit debug RGB axes at world origin (0,0,0)"
            )
            .Field(
                "enable_pbr_pipeline",
                "EnablePbrPipeline",
                &EngineTuningParams::EnablePbrPipeline,
                core::FieldFlags::Default,
                "Force HDR Bindless PBR + CSM + PostProcess pipeline even on primitive scenes"
            )
            .EnumField(
                "tone_mapper",
                "ToneMapper",
                &EngineTuningParams::ToneMapper,
                ToneMapOptions,
                core::FieldFlags::Default,
                "HDR tone mapping operator (Aces, Agx, AgxPunchy, Neutral, Gt, Gt7, TonyMcMapface)"
            )
            .EnumField(
                "anti_aliasing",
                "AntiAliasing",
                &EngineTuningParams::AntiAliasing,
                AaOptions,
                core::FieldFlags::Default,
                "Post-process anti-aliasing mode (None, Fxaa, Taa)"
            )
            .Field(
                "auto_exposure_enabled",
                "AutoExposureEnabled",
                &EngineTuningParams::AutoExposureEnabled,
                core::FieldFlags::Default,
                "Enable GPU luminance histogram auto-exposure"
            )
            .Field(
                "exposure_compensation_ev",
                "ExposureCompensationEv",
                &EngineTuningParams::ExposureCompensationEv,
                core::FieldFlags::Default,
                "Exposure compensation in stops on top of the camera's EV100 (positive = brighter)"
            )
            .Field(
                "auto_exposure_min_compensation_ev",
                "AutoExposureMinCompensationEv",
                &EngineTuningParams::AutoExposureMinCompensationEv,
                core::FieldFlags::Default,
                "Lowest auto-exposure adjustment in stops relative to the camera's EV100 (darkest)"
            )
            .Field(
                "auto_exposure_max_compensation_ev",
                "AutoExposureMaxCompensationEv",
                &EngineTuningParams::AutoExposureMaxCompensationEv,
                core::FieldFlags::Default,
                "Highest auto-exposure adjustment in stops relative to the camera's EV100 (brightest)"
            )
            .Field(
                "exposure_adaptation_speed",
                "ExposureAdaptationSpeed",
                &EngineTuningParams::ExposureAdaptationSpeed,
                core::FieldFlags::Default,
                "Temporal auto-exposure adaptation rate"
            )
            .Field(
                "gpu_culling_enabled",
                "GpuCullingEnabled",
                &EngineTuningParams::GpuCullingEnabled,
                core::FieldFlags::Default,
                "Enable GPU compute frustum culling before indirect draw"
            )
            .EnumField(
                "render_debug_view",
                "RenderDebugView",
                &EngineTuningParams::RenderDebugView,
                DebugViewOptions,
                core::FieldFlags::Default,
                "Debug visualization mode. Lit; WorldNormal; OrmMaterial (r=AO, g=roughness, b=metallic); CsmCascades; "
                "ScreenOcclusion (r=AO, g=contact shadow); ToonRamp (Toon ramp coordinate after face SDF and "
                "shadows, black = not Toon); ToonShadow (black = cast shadow, red = bangs shadow); ToonFaceSdf "
                "(gray = face SDF light, blue = spherical fallback without an SDF texture); PartRole (peach Face, "
                "coral Skin, purple Hair, cyan Eye, yellow Brow, green Cloth, blue Metal, gray None, near-black "
                "not Toon). Every view except Lit and CsmCascades shows raw values: no exposure, bloom, depth of "
                "field, fog or color grading"
            )
            .Field(
                "draw_physics_colliders",
                "DrawPhysicsColliders",
                &EngineTuningParams::DrawPhysicsColliders,
                core::FieldFlags::Default,
                "Emit Jolt collider wireframe debug lines"
            )
            .Field(
                "draw_physics_contacts",
                "DrawPhysicsContacts",
                &EngineTuningParams::DrawPhysicsContacts,
                core::FieldFlags::Default,
                "Emit Jolt collision contact points and normals"
            )
            .Field(
                "draw_physics_velocities",
                "DrawPhysicsVelocities",
                &EngineTuningParams::DrawPhysicsVelocities,
                core::FieldFlags::Default,
                "Emit linear velocity vectors for dynamic bodies and characters"
            )
            .Field(
                "draw_physics_constraints",
                "DrawPhysicsConstraints",
                &EngineTuningParams::DrawPhysicsConstraints,
                core::FieldFlags::Default,
                "Emit physics constraint and wheel suspension debug wireframes"
            )
            .Field(
                "mesh_lod_bias",
                "MeshLodBias",
                &EngineTuningParams::MeshLodBias,
                core::FieldFlags::Default,
                "Distance multiplier for automatic mesh LOD0..LOD3 selection"
            )
            .Field(
                "force_mesh_lod",
                "ForceMeshLod",
                &EngineTuningParams::ForceMeshLod,
                core::FieldFlags::Default,
                "Force mesh LOD level [0..3], or -1 for automatic distance selection"
            )
            .Field(
                "enable_anim_lod_throttling",
                "EnableAnimLodThrottling",
                &EngineTuningParams::EnableAnimLodThrottling,
                core::FieldFlags::Default,
                "Throttle distant non-player character skeletal evaluation rates"
            )
            .Field(
                "anim_lod_half_rate_distance_m",
                "AnimLodHalfRateDistanceM",
                &EngineTuningParams::AnimLodHalfRateDistanceM,
                core::FieldFlags::Default,
                "Viewer distance in meters where crowd animation steps at 1/2 rate"
            )
            .Field(
                "anim_lod_quarter_rate_distance_m",
                "AnimLodQuarterRateDistanceM",
                &EngineTuningParams::AnimLodQuarterRateDistanceM,
                core::FieldFlags::Default,
                "Viewer distance in meters where crowd animation steps at 1/4 rate"
            )
            .Field(
                "draw_humanoid_skeleton",
                "DrawHumanoidSkeleton",
                &EngineTuningParams::DrawHumanoidSkeleton,
                core::FieldFlags::Default,
                "Emit humanoid skeleton joints and bone sockets as debug wireframes"
            )
            .Field(
                "local_shadow_max_lights",
                "LocalShadowMaxLights",
                &EngineTuningParams::LocalShadowMaxLights,
                core::FieldFlags::Default,
                "Most CastShadows spot lights that get a shadow atlas tile per frame (0..8)"
            )
            .Field(
                "local_shadow_atlas_resolution",
                "LocalShadowAtlasResolution",
                &EngineTuningParams::LocalShadowAtlasResolution,
                core::FieldFlags::Default,
                "Square spot light shadow atlas size in texels (512..8192)"
            )
            .Build();
    return Desc;
}

TuningStore::TuningStore() = default;

nlohmann::json TuningStore::ToJson() const {
    return nlohmann::json{
        {"schema_version", 1},
        {"engine", EngineTuningParams::DescribeType().SerializeToJson(&EngineParams)},
        {"custom", CustomParams},
    };
}

bool TuningStore::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = "tuning root must be a JSON object";
        return false;
    }

    EngineTuningParams NextEngine{};
    nlohmann::json NextCustom = nlohmann::json::object();

    if (RootJson.contains("engine")) {
        if (!EngineTuningParams::DescribeType()
                 .PatchFromJson(&NextEngine, RootJson["engine"], OutError, core::FieldFlags::LiveTunable)) {
            return false;
        }
    }
    if (RootJson.contains("custom")) {
        if (!RootJson["custom"].is_object()) {
            OutError = "'custom' tuning section must be a JSON object";
            return false;
        }
        NextCustom = RootJson["custom"];
    }

    EngineParams = NextEngine;
    CustomParams = std::move(NextCustom);
    ++Revision;
    return true;
}

bool TuningStore::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "tuning patch must be a JSON object";
        return false;
    }

    EngineTuningParams Candidate = EngineParams;
    if (PatchJson.contains("engine")) {
        if (!EngineTuningParams::DescribeType()
                 .PatchFromJson(&Candidate, PatchJson["engine"], OutError, core::FieldFlags::LiveTunable)) {
            return false;
        }
    } else if (!PatchJson.contains("custom")) {
        if (!EngineTuningParams::DescribeType()
                 .PatchFromJson(&Candidate, PatchJson, OutError, core::FieldFlags::LiveTunable)) {
            return false;
        }
    }

    if (PatchJson.contains("custom")) {
        if (!PatchJson["custom"].is_object()) {
            OutError = "'custom' tuning patch must be a JSON object";
            return false;
        }
        for (const auto& [Key, Val] : PatchJson["custom"].items()) {
            CustomParams[Key] = Val;
        }
    }

    EngineParams = Candidate;
    ++Revision;
    return true;
}

bool TuningStore::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("tuning file not found: '{}'", LogicalOrPhysicalPath);
        return false;
    }
    const nlohmann::json Parsed = nlohmann::json::parse(RawText, nullptr, false);
    if (Parsed.is_discarded()) {
        OutError = std::format("invalid JSON in tuning file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return LoadFromJson(Parsed, OutError);
}

bool TuningStore::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) const {
    const std::string Dumped = core::ToCanonicalJsonText(ToJson());
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Dumped)) {
        OutError = std::format("failed to save tuning file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

nlohmann::json TuningStore::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::world::TuningStore"},
        {"revision", Revision},
        {"engine", EngineTuningParams::DescribeType().SerializeToJson(&EngineParams)},
        {"custom", CustomParams},
    };
}

}  // namespace plana::world
