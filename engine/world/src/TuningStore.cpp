#include "plana/world/TuningStore.h"

#include <array>
#include <format>

#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileSystem.h"

namespace plana::world {

namespace {

// Simulation speed, free camera and world-origin fields.
void AddSimulationAndCameraFields(core::TypeBuilder<EngineTuningParams>& Builder) {
    Builder
        .Field(
            "SimulationSpeedScale",
            &EngineTuningParams::SimulationSpeedScale,
            core::FieldFlags::Default,
            "Multiplier applied to fixed-timestep kinematic/simulation delta"
        )
        .Field(
            "CameraMoveSpeed",
            &EngineTuningParams::CameraMoveSpeed,
            core::FieldFlags::Default,
            "Free-camera translation speed in m/s"
        )
        .Field(
            "CameraSprintMultiplier",
            &EngineTuningParams::CameraSprintMultiplier,
            core::FieldFlags::Default,
            "Sprint speed multiplier when Sprint button is held"
        )
        .Field(
            "CameraLookSensitivity",
            &EngineTuningParams::CameraLookSensitivity,
            core::FieldFlags::Default,
            "Mouse/stick look sensitivity in radians/pixel"
        )
        .Field(
            "AmbientIntensity",
            &EngineTuningParams::AmbientIntensity,
            core::FieldFlags::Default,
            "Sky ambient lighting multiplier"
        )
        .Field(
            "DrawWorldOriginAxes",
            &EngineTuningParams::DrawWorldOriginAxes,
            core::FieldFlags::Default,
            "Automatically emit debug RGB axes at world origin (0,0,0)"
        );
}

// Rendering & post-processing fields.
void AddRenderFields(core::TypeBuilder<EngineTuningParams>& Builder) {
    static const std::array<core::EnumEntry, 7> ToneMapOptions = {{
        {.Name = "Aces", .Value = static_cast<i64>(TuningToneMapOperator::Aces)},
        {.Name = "Agx", .Value = static_cast<i64>(TuningToneMapOperator::Agx)},
        {.Name = "Neutral", .Value = static_cast<i64>(TuningToneMapOperator::Neutral)},
        {.Name = "Gt", .Value = static_cast<i64>(TuningToneMapOperator::Gt)},
        {.Name = "AgxPunchy", .Value = static_cast<i64>(TuningToneMapOperator::AgxPunchy)},
        {.Name = "Gt7", .Value = static_cast<i64>(TuningToneMapOperator::Gt7)},
        {.Name = "TonyMcMapface", .Value = static_cast<i64>(TuningToneMapOperator::TonyMcMapface)},
    }};
    static const std::array<core::EnumEntry, 3> AaOptions = {{
        {.Name = "None", .Value = static_cast<i64>(TuningAntiAliasingMode::None)},
        {.Name = "Fxaa", .Value = static_cast<i64>(TuningAntiAliasingMode::Fxaa)},
        {.Name = "Taa", .Value = static_cast<i64>(TuningAntiAliasingMode::Taa)},
    }};
    static const std::array<core::EnumEntry, 21> VisualizationModeOptions = {{
        {.Name = "Lit", .Value = static_cast<i64>(TuningVisualizationMode::Lit)},
        {.Name = "WorldNormal", .Value = static_cast<i64>(TuningVisualizationMode::WorldNormal)},
        {.Name = "OrmMaterial", .Value = static_cast<i64>(TuningVisualizationMode::OrmMaterial)},
        {.Name = "CsmCascades", .Value = static_cast<i64>(TuningVisualizationMode::CsmCascades)},
        {.Name = "ScreenOcclusion", .Value = static_cast<i64>(TuningVisualizationMode::ScreenOcclusion)},
        {.Name = "ToonRamp", .Value = static_cast<i64>(TuningVisualizationMode::ToonRamp)},
        {.Name = "ToonShadow", .Value = static_cast<i64>(TuningVisualizationMode::ToonShadow)},
        {.Name = "ToonFaceSdf", .Value = static_cast<i64>(TuningVisualizationMode::ToonFaceSdf)},
        {.Name = "PartRole", .Value = static_cast<i64>(TuningVisualizationMode::PartRole)},
        {.Name = "Unlit", .Value = static_cast<i64>(TuningVisualizationMode::Unlit)},
        {.Name = "BaseColor", .Value = static_cast<i64>(TuningVisualizationMode::BaseColor)},
        {.Name = "LightingOnly", .Value = static_cast<i64>(TuningVisualizationMode::LightingOnly)},
        {.Name = "DetailLighting", .Value = static_cast<i64>(TuningVisualizationMode::DetailLighting)},
        {.Name = "Roughness", .Value = static_cast<i64>(TuningVisualizationMode::Roughness)},
        {.Name = "Metallic", .Value = static_cast<i64>(TuningVisualizationMode::Metallic)},
        {.Name = "ShadingModel", .Value = static_cast<i64>(TuningVisualizationMode::ShadingModel)},
        {.Name = "Wireframe", .Value = static_cast<i64>(TuningVisualizationMode::Wireframe)},
        {.Name = "MeshLod", .Value = static_cast<i64>(TuningVisualizationMode::MeshLod)},
        {.Name = "SceneDepth", .Value = static_cast<i64>(TuningVisualizationMode::SceneDepth)},
        {.Name = "MotionVectors", .Value = static_cast<i64>(TuningVisualizationMode::MotionVectors)},
        {.Name = "LightComplexity", .Value = static_cast<i64>(TuningVisualizationMode::LightComplexity)},
    }};

    Builder
        .Field(
            "EnablePbrPipeline",
            &EngineTuningParams::EnablePbrPipeline,
            core::FieldFlags::Default,
            "Force HDR Bindless PBR + CSM + PostProcess pipeline even on primitive scenes"
        )
        .EnumField(
            "ToneMapper",
            &EngineTuningParams::ToneMapper,
            ToneMapOptions,
            core::FieldFlags::Default,
            "HDR tone mapping operator (Aces, Agx, AgxPunchy, Neutral, Gt, Gt7, TonyMcMapface)"
        )
        .EnumField(
            "AntiAliasing",
            &EngineTuningParams::AntiAliasing,
            AaOptions,
            core::FieldFlags::Default,
            "Post-process anti-aliasing mode (None, Fxaa, Taa)"
        )
        .Field(
            "AutoExposureEnabled",
            &EngineTuningParams::AutoExposureEnabled,
            core::FieldFlags::Default,
            "Enable GPU luminance histogram auto-exposure"
        )
        .Field(
            "ExposureCompensationEv",
            &EngineTuningParams::ExposureCompensationEv,
            core::FieldFlags::Default,
            "Exposure compensation in stops on top of the camera's EV100 (positive = brighter)"
        )
        .Field(
            "AutoExposureMinCompensationEv",
            &EngineTuningParams::AutoExposureMinCompensationEv,
            core::FieldFlags::Default,
            "Lowest auto-exposure adjustment in stops relative to the camera's EV100 (darkest)"
        )
        .Field(
            "AutoExposureMaxCompensationEv",
            &EngineTuningParams::AutoExposureMaxCompensationEv,
            core::FieldFlags::Default,
            "Highest auto-exposure adjustment in stops relative to the camera's EV100 (brightest)"
        )
        .Field(
            "ExposureAdaptationSpeed",
            &EngineTuningParams::ExposureAdaptationSpeed,
            core::FieldFlags::Default,
            "Temporal auto-exposure adaptation rate"
        )
        .Field(
            "GpuCullingEnabled",
            &EngineTuningParams::GpuCullingEnabled,
            core::FieldFlags::Default,
            "Enable GPU compute frustum culling before indirect draw"
        )
        .Field(
            "OcclusionCullingEnabled",
            &EngineTuningParams::OcclusionCullingEnabled,
            core::FieldFlags::Default,
            "Skip main view objects hidden behind nearer geometry (two-phase depth pyramid test; needs GPU culling "
            "and adds a depth prepass)"
        )
        .EnumField(
            "VisualizationMode",
            &EngineTuningParams::VisualizationMode,
            VisualizationModeOptions,
            core::FieldFlags::Default,
            "What the viewport shows. Lit: final image. CsmCascades: lit, tinted per sun shadow cascade. "
            "LightingOnly: lighting on gray surfaces without normal maps; DetailLighting: the same with normal maps. "
            "Raw data modes (no exposure, bloom, depth of field, fog or color grading): Unlit (base color + "
            "emissive); BaseColor; WorldNormal; OrmMaterial (r=AO, g=roughness, b=metallic); Roughness; Metallic; "
            "ShadingModel (gray Lit PBR, orange Toon, cyan Unlit); ScreenOcclusion (r=AO, g=contact shadow); "
            "ToonRamp (Toon ramp coordinate after face SDF and shadows, black = not Toon); ToonShadow (black = "
            "cast shadow, red = bangs shadow); ToonFaceSdf (gray = face SDF light, blue = spherical fallback "
            "without an SDF texture); PartRole (peach Face, coral Skin, purple Hair, cyan Eye, yellow Brow, green "
            "Cloth, blue Metal, gray None, near-black not Toon); Wireframe (triangle edges over dark surfaces); "
            "MeshLod (white LOD0, green LOD1, yellow LOD2, red LOD3); SceneDepth (view distance, log scale: "
            "white near, black at 1 km); MotionVectors (screen motion since last frame, hue = direction); "
            "LightComplexity (local lights in the pixel's cluster: black 0, blue 1, green 2-3, yellow 4-7, red "
            "8+)"
        );
}

// Physics / skeleton debug drawing, mesh and animation LOD, local light shadow budget fields.
void AddDebugDrawAndLodFields(core::TypeBuilder<EngineTuningParams>& Builder) {
    Builder
        .Field(
            "DrawPhysicsColliders",
            &EngineTuningParams::DrawPhysicsColliders,
            core::FieldFlags::Default,
            "Emit Jolt collider wireframe debug lines"
        )
        .Field(
            "DrawPhysicsContacts",
            &EngineTuningParams::DrawPhysicsContacts,
            core::FieldFlags::Default,
            "Emit Jolt collision contact points and normals"
        )
        .Field(
            "DrawPhysicsVelocities",
            &EngineTuningParams::DrawPhysicsVelocities,
            core::FieldFlags::Default,
            "Emit linear velocity vectors for dynamic bodies and characters"
        )
        .Field(
            "DrawPhysicsConstraints",
            &EngineTuningParams::DrawPhysicsConstraints,
            core::FieldFlags::Default,
            "Emit physics constraint and wheel suspension debug wireframes"
        )
        .Field(
            "MeshLodBias",
            &EngineTuningParams::MeshLodBias,
            core::FieldFlags::Default,
            "Distance multiplier for automatic mesh LOD0..LOD3 selection"
        )
        .Field(
            "ForceMeshLod",
            &EngineTuningParams::ForceMeshLod,
            core::FieldFlags::Default,
            "Force mesh LOD level [0..3], or -1 for automatic distance selection"
        )
        .Field(
            "EnableAnimationLodThrottling",
            &EngineTuningParams::EnableAnimationLodThrottling,
            core::FieldFlags::Default,
            "Throttle distant non-player character skeletal evaluation rates"
        )
        .Field(
            "AnimationLodHalfRateDistanceM",
            &EngineTuningParams::AnimationLodHalfRateDistanceM,
            core::FieldFlags::Default,
            "Viewer distance in meters where crowd animation steps at 1/2 rate"
        )
        .Field(
            "AnimationLodQuarterRateDistanceM",
            &EngineTuningParams::AnimationLodQuarterRateDistanceM,
            core::FieldFlags::Default,
            "Viewer distance in meters where crowd animation steps at 1/4 rate"
        )
        .Field(
            "DrawHumanoidSkeleton",
            &EngineTuningParams::DrawHumanoidSkeleton,
            core::FieldFlags::Default,
            "Emit humanoid skeleton joints and bone sockets as debug wireframes"
        )
        .Field(
            "LocalShadowMaxLights",
            &EngineTuningParams::LocalShadowMaxLights,
            core::FieldFlags::Default,
            "Most CastShadows spot lights that get a shadow atlas tile per frame (0..8)"
        )
        .Field(
            "LocalShadowAtlasResolution",
            &EngineTuningParams::LocalShadowAtlasResolution,
            core::FieldFlags::Default,
            "Square spot light shadow atlas size in texels (512..8192)"
        );
}

}  // namespace

const core::TypeDescriptor& EngineTuningParams::DescribeType() {
    static const core::TypeDescriptor Description = [] {
        core::TypeBuilder<EngineTuningParams> Builder(
            "EngineTuning",
            "Live-tunable simulation, camera, PBR, and post-processing parameters"
        );
        AddSimulationAndCameraFields(Builder);
        AddRenderFields(Builder);
        AddDebugDrawAndLodFields(Builder);
        return Builder.Build();
    }();
    return Description;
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
        for (const auto& [Key, Value] : PatchJson["custom"].items()) {
            CustomParams[Key] = Value;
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
