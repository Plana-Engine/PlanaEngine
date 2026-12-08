// Capture metadata: the reproduction info saved inside capture PNGs and putting a captured view back (see Runtime.h).

#include <algorithm>
#include <array>
#include <format>
#include "plana/core/Json.h"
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
constexpr std::array<std::string_view, 5>
    CameraViewComponents{"Transform", "Camera", "Projection", "Exposure", "DepthOfField"};

// Frames ApplyCaptureView runs at most while waiting for seeked timeline clips to finish loading.
constexpr u32 MaxClipWaitFrames = 120;

}  // namespace

core::Json Runtime::BuildCaptureMetadata() {
    const core::BuildInfo Build = core::GetBuildInfo();
    world::World& WorldRef = Self->ActiveWorld;

    core::Json CameraJson = nullptr;
    const world::EntityId Camera = UpdateActiveCamera();
    if (Camera.IsValid()) {
        core::Json Components = core::Json::MakeObject();
        for (const std::string_view ComponentName : CameraViewComponents) {
            const world::IComponentPool* Pool = WorldRef.FindPoolByName(ComponentName);
            core::Json ComponentJson;
            if (Pool != nullptr && Pool->SerializeEntityJson(Camera, ComponentJson, core::FieldFlags::Serializable)) {
                Components[std::string{ComponentName}] = std::move(ComponentJson);
            }
        }
        const auto* EntityName = WorldRef.TryGet<world::NameComponent>(Camera);
        CameraJson = core::Json{
            {"uuid", WorldRef.GetUuid(Camera).ToString()},
            {"name", EntityName != nullptr ? EntityName->Name : std::string{}},
            {"components", std::move(Components)},
        };
    }

    core::Json Timelines = core::Json::MakeArray();
    WorldRef.Each<world::TimelineComponent>([&](world::EntityId Entity, const world::TimelineComponent& Timeline) {
        const auto* TimelineRun = WorldRef.TryGet<world::TimelineRuntimeComponent>(Entity);
        Timelines.PushBack({
            {"uuid", WorldRef.GetUuid(Entity).ToString()},
            {"time_sec", TimelineRun != nullptr ? TimelineRun->TimeSec : 0.0f},
            {"playing", Timeline.Playing && (TimelineRun == nullptr || !TimelineRun->AtEnd)},
        });
    });

    const gameplay::IGameModule* Game = Self->Config.GameModule;
    return core::Json{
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
         {
             {std::string{world::EngineTuningParams::DomainKey()},
              world::EngineTuningParams::DescribeType()
                  .SerializeToJson(&Self->EngineTuning.GetParams(), core::FieldFlags::LiveTunable)},
             {std::string{RenderTuningParams::DomainKey()},
              RenderTuningParams::DescribeType()
                  .SerializeToJson(&Self->RenderTuning.GetParams(), core::FieldFlags::LiveTunable)},
         }},
    };
}

bool Runtime::ApplyCaptureView(const core::Json& Metadata, core::Json& OutResult, std::string& OutError) {
    if (!Metadata.IsObject() || !Metadata.Contains("version") || !Metadata["version"].IsInteger()) {
        OutError = "capture metadata must be an object with an integer 'version'";
        return false;
    }
    if (Metadata["version"].AsI64().value_or(0) != CaptureMetadataVersion) {
        OutError = std::format(
            "capture metadata version {} is not supported (this build reads {})",
            Metadata["version"].AsI64().value_or(0),
            CaptureMetadataVersion
        );
        return false;
    }
    world::World& WorldRef = Self->ActiveWorld;
    std::vector<std::string> Warnings;

    // 1. Engine-wide Tuning: "engine" (simulation speed, free camera) and "render" (tone mapper, visualization mode,
    // auto exposure, anti-aliasing, ...).
    if (Metadata.Contains("tuning") && Metadata["tuning"].IsObject()) {
        const auto RestoreDomain = [&](const std::string& Domain, auto& Store) {
            if (!Metadata["tuning"].Contains(Domain)) {
                return;
            }
            // A capture from another commit can name fields this build lacks: report it and keep the rest of the view.
            std::string TuningError;
            if (!Store.PatchFromJson(Metadata["tuning"][Domain], TuningError)) {
                Warnings.push_back(std::format("{} tuning not restored: {}", Domain, TuningError));
            }
        };
        RestoreDomain(std::string{world::EngineTuningParams::DomainKey()}, Self->EngineTuning);
        RestoreDomain(std::string{RenderTuningParams::DomainKey()}, Self->RenderTuning);
    }

    // 2. Timelines: seek to the captured time and hold there (paused), so the pose matches the picture.
    u32 TimelinesSeeked = 0;
    std::vector<world::EntityId> WaitForClips;
    if (Metadata.Contains("timelines") && Metadata["timelines"].IsArray()) {
        for (const core::Json& Entry : Metadata["timelines"].Elements()) {
            core::Uuid Id{};
            if (!Entry.IsObject() || !Entry.Contains("uuid") || !Entry["uuid"].IsString() ||
                !core::Uuid::TryParse(*Entry["uuid"].AsString(), Id) || !Entry.Contains("time_sec") ||
                !Entry["time_sec"].IsNumber()) {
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
                    .TimeSec = std::max(0.0f, Entry["time_sec"].AsF32().value_or(0.0f)),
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
    if (Metadata.Contains("camera") && Metadata["camera"].IsObject()) {
        const core::Json& CameraJson = Metadata["camera"];
        world::EntityId Target{};
        core::Uuid Id{};
        if (CameraJson.Contains("uuid") && CameraJson["uuid"].IsString() &&
            core::Uuid::TryParse(*CameraJson["uuid"].AsString(), Id)) {
            Target = WorldRef.FindEntityByUuid(Id);
        }
        if (!WorldRef.IsAlive(Target) || WorldRef.TryGet<world::CameraComponent>(Target) == nullptr) {
            Target = UpdateActiveCamera();
            Warnings.emplace_back("captured camera is not in the loaded scene; moved the active camera instead");
        }
        if (!WorldRef.IsAlive(Target)) {
            Warnings.emplace_back("the loaded scene has no camera; camera not restored");
        } else if (CameraJson.Contains("components") && CameraJson["components"].IsObject()) {
            // Not recorded in GetSceneEdits(): a restored view is live state that scene_save never writes.
            if (!WorldRef.ValidateEntityComponentsJson(Target, CameraJson["components"], OutError) ||
                !WorldRef.ApplyEntityComponentsJson(Target, CameraJson["components"], OutError)) {
                OutError = "camera: " + OutError;
                return false;
            }
            CameraRestored = true;
            CameraUuid = WorldRef.GetUuid(Target).ToString();
        }
    }

    if (Metadata.Contains("unsaved_scene_edit_entities") && Metadata["unsaved_scene_edit_entities"].IsNumber() &&
        Metadata["unsaved_scene_edit_entities"].AsU64().value_or(0) > 0) {
        Warnings.emplace_back("the capture had unsaved scene edits that the scene file does not hold");
    }
    if (Metadata.Contains("material_overrides") && Metadata["material_overrides"].IsNumber() &&
        Metadata["material_overrides"].AsU64().value_or(0) > 0) {
        Warnings.emplace_back("the capture had live material overrides (material_patch) that are not restored");
    }

    OutResult = core::Json{
        {"camera_restored", CameraRestored},
        {"camera_uuid", CameraUuid},
        {"timelines_seeked", TimelinesSeeked},
        {"frames_stepped", FramesStepped},
        {"warnings", Warnings},
    };
    return true;
}

}  // namespace plana::runtime
