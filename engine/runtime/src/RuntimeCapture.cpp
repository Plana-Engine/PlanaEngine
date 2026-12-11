// Capture metadata: the reproduction info saved inside capture PNGs (see Runtime.h); agent capture_restore puts it
// back.

#include <array>
#include <string>
#include <string_view>

#include "RuntimeImpl.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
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
        {"fixed_tick_hz", Self->Config.Project.FixedTickHz},
        {"sim_paused", Self->SimulationPaused},
        {"camera", std::move(CameraJson)},
        {"timelines", std::move(Timelines)},
        {"tuning",
         {
             {std::string{world::EngineTuningParams::DomainKey()},
              world::EngineTuningParams::DescribeType()
                  .ToJson(&Self->EngineTuning.GetParams(), core::FieldFlags::LiveTunable)},
             {std::string{RenderTuningParams::DomainKey()},
              RenderTuningParams::DescribeType()
                  .ToJson(&Self->RenderTuning.GetParams(), core::FieldFlags::LiveTunable)},
             // The profile of the tier "render" picks, so a capture names the budgets it was drawn with.
             {std::string{RenderQualityTuningParams::DomainKey()},
              RenderQualityTuningParams::DescribeType().ToJson(
                  &Self->RenderQualityTuning
                       .GetProfile(RenderQualityProfileName(Self->RenderTuning.GetParams().Quality)),
                  core::FieldFlags::LiveTunable
              )},
         }},
    };
}

}  // namespace plana::runtime
