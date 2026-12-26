#include <array>
#include <string>
#include <string_view>

#include "RuntimeImpl.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/GameModule.h"
#include "plana/platform/BuildInfo.h"
#include "plana/render/CameraData.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"

namespace plana::runtime {

namespace {

constexpr std::array<std::string_view, 5>
    CameraViewComponents{"Transform", "Camera", "Projection", "Exposure", "DepthOfField"};

[[nodiscard]] core::Json ToJson(const render::CameraData& Camera) {
    return core::Json{
        {"position", core::FieldCodec<core::WorldPosition64>::ToJson(Camera.WorldOrigin)},
        {"forward", core::FieldCodec<core::Vec3>::ToJson(Camera.Forward)},
        {"up", core::FieldCodec<core::Vec3>::ToJson(Camera.Up)},
        {"orthographic", Camera.Orthographic},
        {"fov_y_deg", glm::degrees(Camera.FovYRadians)},
        {"orthographic_height_m", Camera.OrthographicHeight},
    };
}

}  // namespace

core::Json Runtime::BuildCaptureMetadata() {
    const platform::BuildInfo Build = platform::GetBuildInfo();
    world::World& WorldRef = Self->ActiveWorld;

    core::Json CameraJson = nullptr;
    const world::EntityId Camera = Self->UpdateActiveCamera();
    if (Camera.IsValid()) {
        core::Json Components = core::Json::MakeObject();
        for (const std::string_view ComponentName : CameraViewComponents) {
            const world::IComponentPool* Pool = WorldRef.FindPoolByName(ComponentName);
            if (Pool == nullptr) {
                continue;
            }
            if (std::optional<core::Json> Fields = Pool->SerializeEntityJson(Camera, core::FieldFilter::Saved)) {
                Components[std::string{ComponentName}] = *std::move(Fields);
            }
        }
        const auto* EntityName = WorldRef.TryGet<world::NameComponent>(Camera);
        CameraJson = core::Json{
            {"uuid", WorldRef.GetUuid(Camera).ToString()},
            {"name", EntityName != nullptr ? EntityName->Name : std::string{}},
            {"components", std::move(Components)},
        };
    }

    core::Json Sequences = core::Json::MakeArray();
    WorldRef.Each<world::SequencePlayerRuntimeComponent>([&](world::EntityId Entity,
                                                             const world::SequencePlayerRuntimeComponent& Run) {
        if (!Run.Started) {
            return;
        }
        Sequences.PushBack({
            {"uuid", WorldRef.GetUuid(Entity).ToString()},
            {"time_sec", Run.TimeSec},
            {"playing", Run.Playing},
        });
    });

    const gameplay::IGameModule* Game = Self->GameModule;
    core::Json Tuning = core::Json::MakeObject();
    for (const world::TuningSlot& Slot : Self->ActiveWorld.GetTunings()) {
        Tuning[std::string(Slot.Name)] = Self->ActiveWorld.TuningToJson(Slot.Name, core::FieldFilter::Editable);
    }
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
        {"unsaved_scene_edit_entities", Self->SceneEdits.GetEntityCount()},
        {"material_overrides", Self->MaterialOverrides ? Self->MaterialOverrides->size() : 0U},
        {"frame", Self->Stats.FramesExecuted},
        {"sim_tick", Self->Stats.SimTicksExecuted},
        {"random_seed", WorldRef.GetDeterministicSeed()},
        {"fixed_tick_hz", Self->Config.Project.FixedTickHz},
        {"sim_paused", Self->SimulationPaused},
        {"time_sec", GetRewindTimeline().CurrentSec},
        {"drawn_camera", IsGraphicsActive() ? ToJson(Self->RendererLayer->GetRenderCamera()) : core::Json(nullptr)},
        {"camera", std::move(CameraJson)},
        {"sequences", std::move(Sequences)},
        {"tuning", std::move(Tuning)},
    };
}

}  // namespace plana::runtime
