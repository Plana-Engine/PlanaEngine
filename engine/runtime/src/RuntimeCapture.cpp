// Capture metadata: the reproduction info saved inside capture PNGs and putting a captured view back (see Runtime.h).

#include <algorithm>
#include <array>
#include <format>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "RuntimeImpl.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/GameModule.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TimelineComponent.h"

namespace plana::runtime {

namespace {

// Component reflection names whose serialized fields describe the view a camera renders.
constexpr std::array<std::string_view, 2> CameraViewComponents{"Transform", "Camera"};

// Frames ApplyCaptureView runs at most while waiting for seeked timeline clips to finish loading.
constexpr u32 MaxClipWaitFrames = 120;

}  // namespace

world::EntityId Runtime::FindActiveCamera() {
    // Same choice as BuildWorldRenderScene: the first Primary camera, else the first camera at all.
    world::EntityId First{};
    world::EntityId Primary{};
    Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
        [&](world::EntityId Entity,
            const world::TransformComponent& /*Transform*/,
            const world::CameraComponent& Camera) {
            if (!First.IsValid()) {
                First = Entity;
            }
            if (Camera.Primary && !Primary.IsValid()) {
                Primary = Entity;
            }
        }
    );
    return Primary.IsValid() ? Primary : First;
}

nlohmann::json Runtime::BuildCaptureMetadata() {
    const core::BuildInfo Build = core::GetBuildInfo();
    world::World& WorldRef = Self->ActiveWorld;

    nlohmann::json CameraJson = nullptr;
    const world::EntityId Camera = FindActiveCamera();
    if (Camera.IsValid()) {
        nlohmann::json Components = nlohmann::json::object();
        for (const std::string_view ComponentName : CameraViewComponents) {
            const world::IComponentPool* Pool = WorldRef.FindPoolByName(ComponentName);
            nlohmann::json ComponentJson;
            if (Pool != nullptr && Pool->SerializeEntityJson(Camera, ComponentJson, core::FieldFlags::Serializable)) {
                Components[std::string{ComponentName}] = std::move(ComponentJson);
            }
        }
        const auto* EntityName = WorldRef.TryGet<world::NameComponent>(Camera);
        CameraJson = nlohmann::json{
            {"uuid", WorldRef.GetUuid(Camera).ToString()},
            {"name", EntityName != nullptr ? EntityName->Name : std::string{}},
            {"components", std::move(Components)},
        };
    }

    nlohmann::json Timelines = nlohmann::json::array();
    WorldRef.EachDeterministic<world::TimelineComponent>([&](world::EntityId Entity,
                                                             const world::TimelineComponent& Timeline) {
        const auto* TimelineRun = WorldRef.TryGet<world::TimelineRuntimeComponent>(Entity);
        Timelines.push_back({
            {"uuid", WorldRef.GetUuid(Entity).ToString()},
            {"time_sec", TimelineRun != nullptr ? TimelineRun->TimeSec : 0.0f},
            {"playing", Timeline.Playing && (TimelineRun == nullptr || !TimelineRun->AtEnd)},
        });
    });

    const gameplay::IGameModule* Game = Self->Config.GameModule;
    return nlohmann::json{
        {"version", CaptureMetadataVersion},
        {"build",
         {
             {"commit", Build.Commit},
             {"dirty", Build.Dirty},
             {"config", Build.Config},
         }},
        {"game_module", Game != nullptr ? std::string{Game->GetName()} : std::string{}},
        {"scene", GetLoadedScenePath()},
        // Live changes the scene file and the commit do not hold; a restore cannot bring them back.
        {"unsaved_scene_edit_entities", Self->SceneEdits.GetEntityCount()},
        {"material_overrides", Self->MaterialOverrides ? Self->MaterialOverrides->size() : 0U},
        {"frame", Self->Stats.FramesExecuted},
        {"sim_tick", Self->Stats.SimTicksExecuted},
        {"sim_paused", Self->SimulationPaused},
        {"camera", std::move(CameraJson)},
        {"timelines", std::move(Timelines)},
        {"tuning",
         {{"engine",
           world::EngineTuningParams::DescribeType()
               .SerializeToJson(&Self->EngineTuning.GetEngineParams(), core::FieldFlags::LiveTunable)}}},
    };
}

bool Runtime::ApplyCaptureView(const nlohmann::json& Metadata, nlohmann::json& OutResult, std::string& OutError) {
    if (!Metadata.is_object() || !Metadata.contains("version") || !Metadata["version"].is_number_integer()) {
        OutError = "capture metadata must be an object with an integer 'version'";
        return false;
    }
    if (Metadata["version"].get<i64>() != CaptureMetadataVersion) {
        OutError = std::format(
            "capture metadata version {} is not supported (this build reads {})",
            Metadata["version"].get<i64>(),
            CaptureMetadataVersion
        );
        return false;
    }
    world::World& WorldRef = Self->ActiveWorld;
    std::vector<std::string> Warnings;

    // 1. Engine Tuning (tone mapper, visualization mode, exposure, anti-aliasing, ...).
    if (Metadata.contains("tuning") && Metadata["tuning"].is_object() && Metadata["tuning"].contains("engine")) {
        // A capture from another commit can name fields this build lacks: report it and keep the rest of the view.
        std::string TuningError;
        if (!Self->EngineTuning.PatchFromJson(Metadata["tuning"]["engine"], TuningError)) {
            Warnings.push_back("tuning not restored: " + TuningError);
        }
    }

    // 2. Timelines: seek to the captured time and hold there (paused), so the pose matches the picture.
    u32 TimelinesSeeked = 0;
    std::vector<world::EntityId> WaitForClips;
    if (Metadata.contains("timelines") && Metadata["timelines"].is_array()) {
        for (const nlohmann::json& Entry : Metadata["timelines"]) {
            core::Uuid Id{};
            if (!Entry.is_object() || !Entry.contains("uuid") || !Entry["uuid"].is_string() ||
                !core::Uuid::TryParse(Entry["uuid"].get<std::string>(), Id) || !Entry.contains("time_sec") ||
                !Entry["time_sec"].is_number()) {
                Warnings.emplace_back("skipped a malformed timelines entry");
                continue;
            }
            const world::EntityId Entity = WorldRef.FindEntityByUuid(Id);
            auto* Timeline = WorldRef.TryGet<world::TimelineComponent>(Entity);
            if (Timeline == nullptr) {
                Warnings.push_back(std::format("timeline {} is not in the loaded scene", Id.ToString()));
                continue;
            }
            WorldRef.SendRequest(
                world::TimelineSeekRequest{
                    .Target = WorldRef.MakeRef(Entity),
                    .TimeSec = std::max(0.0f, Entry["time_sec"].get<f32>()),
                }
            );
            Timeline->Playing = false;
            ++TimelinesSeeked;
            if (!Timeline->ClipPath.empty() || !Timeline->CameraClipPath.empty()) {
                WaitForClips.push_back(Entity);
            }
        }
    }
    u32 FramesStepped = 0;
    if (TimelinesSeeked > 0) {
        // A seek applies on the next tick (a paused simulation still runs it, with zero dt). Keep stepping (bounded)
        // until the clips that pose the scene have loaded.
        while (FramesStepped < MaxClipWaitFrames && StepFrame()) {
            ++FramesStepped;
            bool AllReady = true;
            for (const world::EntityId Entity : WaitForClips) {
                const auto* TimelineRun = WorldRef.TryGet<world::TimelineRuntimeComponent>(Entity);
                AllReady = AllReady && (TimelineRun == nullptr || TimelineRun->ClipReady);
            }
            if (AllReady) {
                break;
            }
        }
    }

    // 3. Camera last, so a timeline camera clip cannot move it again before the next capture.
    bool CameraRestored = false;
    std::string CameraUuid;
    if (Metadata.contains("camera") && Metadata["camera"].is_object()) {
        const nlohmann::json& CameraJson = Metadata["camera"];
        world::EntityId Target{};
        core::Uuid Id{};
        if (CameraJson.contains("uuid") && CameraJson["uuid"].is_string() &&
            core::Uuid::TryParse(CameraJson["uuid"].get<std::string>(), Id)) {
            Target = WorldRef.FindEntityByUuid(Id);
        }
        if (!WorldRef.IsAlive(Target) || WorldRef.TryGet<world::CameraComponent>(Target) == nullptr) {
            Target = FindActiveCamera();
            Warnings.emplace_back("captured camera is not in the loaded scene; moved the active camera instead");
        }
        if (!WorldRef.IsAlive(Target)) {
            Warnings.emplace_back("the loaded scene has no camera; camera not restored");
        } else if (CameraJson.contains("components") && CameraJson["components"].is_object()) {
            // Not recorded in GetSceneEdits(): a restored view is live state that scene.save never writes.
            if (!WorldRef.ValidateEntityComponentsJson(Target, CameraJson["components"], OutError) ||
                !WorldRef.ApplyEntityComponentsJson(Target, CameraJson["components"], OutError)) {
                OutError = "camera: " + OutError;
                return false;
            }
            CameraRestored = true;
            CameraUuid = WorldRef.GetUuid(Target).ToString();
        }
    }

    if (Metadata.contains("unsaved_scene_edit_entities") && Metadata["unsaved_scene_edit_entities"].is_number() &&
        Metadata["unsaved_scene_edit_entities"].get<u64>() > 0) {
        Warnings.emplace_back("the capture had unsaved scene edits that the scene file does not hold");
    }
    if (Metadata.contains("material_overrides") && Metadata["material_overrides"].is_number() &&
        Metadata["material_overrides"].get<u64>() > 0) {
        Warnings.emplace_back("the capture had live material overrides (material.patch) that are not restored");
    }

    OutResult = nlohmann::json{
        {"camera_restored", CameraRestored},
        {"camera_uuid", CameraUuid},
        {"timelines_seeked", TimelinesSeeked},
        {"frames_stepped", FramesStepped},
        {"warnings", Warnings},
    };
    return true;
}

}  // namespace plana::runtime
