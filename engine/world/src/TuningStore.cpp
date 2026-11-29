#include "plana/world/TuningStore.h"

#include <format>

#include "plana/platform/FileSystem.h"

namespace plana::world {

const core::TypeDescriptor& EngineTuningParams::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<EngineTuningParams>(
            "EngineTuning", "Live-tunable simulation, camera, and environment parameters")
            .Field("simulation_speed_scale", "SimulationSpeedScale",
                   &EngineTuningParams::SimulationSpeedScale, core::FieldFlags::Default,
                   "Multiplier applied to fixed-timestep kinematic/simulation delta")
            .Field("camera_move_speed", "CameraMoveSpeed", &EngineTuningParams::CameraMoveSpeed,
                   core::FieldFlags::Default, "Free-camera translation speed in m/s")
            .Field("camera_sprint_multiplier", "CameraSprintMultiplier",
                   &EngineTuningParams::CameraSprintMultiplier, core::FieldFlags::Default,
                   "Sprint speed multiplier when Sprint button is held")
            .Field("camera_look_sensitivity", "CameraLookSensitivity",
                   &EngineTuningParams::CameraLookSensitivity, core::FieldFlags::Default,
                   "Mouse/stick look sensitivity in radians/pixel")
            .Field("ambient_intensity", "AmbientIntensity", &EngineTuningParams::AmbientIntensity,
                   core::FieldFlags::Default, "Sky ambient lighting multiplier")
            .Field("draw_world_origin_axes", "DrawWorldOriginAxes",
                   &EngineTuningParams::DrawWorldOriginAxes, core::FieldFlags::Default,
                   "Automatically emit debug RGB axes at world origin (0,0,0)")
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
        if (!EngineTuningParams::DescribeType().PatchFromJson(
                &NextEngine, RootJson["engine"], OutError, core::FieldFlags::LiveTunable)) {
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
        if (!EngineTuningParams::DescribeType().PatchFromJson(
                &Candidate, PatchJson["engine"], OutError, core::FieldFlags::LiveTunable)) {
            return false;
        }
    } else if (!PatchJson.contains("custom")) {
        // Convenience: allow flat patching of EngineTuningParams fields directly.
        if (!EngineTuningParams::DescribeType().PatchFromJson(&Candidate, PatchJson, OutError,
                                                              core::FieldFlags::LiveTunable)) {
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

bool TuningStore::LoadFromFile(const platform::VirtualFileSystem& Vfs,
                               std::string_view LogicalOrPhysicalPath, std::string& OutError) {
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

bool TuningStore::SaveToFile(platform::VirtualFileSystem& Vfs,
                             std::string_view LogicalOrPhysicalPath, std::string& OutError) const {
    const std::string Dumped = ToJson().dump(2) + "\n";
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
