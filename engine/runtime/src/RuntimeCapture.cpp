#include <array>
#include <string>
#include <string_view>

#include "RuntimeImpl.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/GameModule.h"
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
        {"Position", core::FieldCodec<core::WorldPosition64>::ToJson(Camera.WorldOrigin)},
        {"Forward", core::FieldCodec<core::Vec3>::ToJson(Camera.Forward)},
        {"Up", core::FieldCodec<core::Vec3>::ToJson(Camera.Up)},
        {"Orthographic", Camera.Orthographic},
        {"FovYDeg", glm::degrees(Camera.FovYRadians)},
        {"OrthographicHeightM", Camera.OrthographicHeight},
    };
}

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
            if (Pool == nullptr) {
                continue;
            }
            if (std::optional<core::Json> Fields = Pool->SerializeEntityJson(Camera, core::FieldFilter::Saved)) {
                Components[std::string{ComponentName}] = *std::move(Fields);
            }
        }
        const auto* EntityName = WorldRef.TryGet<world::NameComponent>(Camera);
        CameraJson = core::Json{
            {"Uuid", WorldRef.GetUuid(Camera).ToString()},
            {"Name", EntityName != nullptr ? EntityName->Name : std::string{}},
            {"Components", std::move(Components)},
        };
    }

    core::Json Sequences = core::Json::MakeArray();
    WorldRef.Each<world::SequencePlayerRuntimeComponent>([&](world::EntityId Entity,
                                                             const world::SequencePlayerRuntimeComponent& Run) {
        if (!Run.Started) {
            return;
        }
        Sequences.PushBack({
            {"Uuid", WorldRef.GetUuid(Entity).ToString()},
            {"TimeSec", Run.TimeSec},
            {"Playing", Run.Playing},
        });
    });

    const gameplay::IGameModule* Game = Self->GameModule;
    core::Json Tuning = core::Json::MakeObject();
    for (const world::TuningSlot& Slot : Self->ActiveWorld.GetTunings()) {
        Tuning[std::string(Slot.Name)] = Self->ActiveWorld.TuningToJson(Slot.Name, core::FieldFilter::Editable);
    }
    return core::Json{
        {"Version", CaptureMetadataVersion},
        {"Build",
         {
             {"Commit", Build.Commit},
             {"Dirty", Build.Dirty},
             {"Config", Build.Config},
         }},
        {"GameModule", Game != nullptr ? std::string{Game->GetName()} : std::string{}},
        {"Scene", GetLoadedScenePath()},
        {"UnsavedSceneEditEntities", Self->SceneEdits.GetEntityCount()},
        {"MaterialOverrides", Self->MaterialOverrides ? Self->MaterialOverrides->size() : 0U},
        {"Frame", Self->Stats.FramesExecuted},
        {"SimTick", Self->Stats.SimTicksExecuted},
        {"RandomSeed", WorldRef.GetDeterministicSeed()},
        {"FixedTickHz", Self->Config.Project.FixedTickHz},
        {"SimPaused", Self->SimulationPaused},
        {"TimeSec", GetRewindTimeline().CurrentSec},
        {"DrawnCamera", IsGraphicsActive() ? ToJson(Self->RendererLayer->GetRenderCamera()) : core::Json(nullptr)},
        {"Camera", std::move(CameraJson)},
        {"Sequences", std::move(Sequences)},
        {"Tuning", std::move(Tuning)},
    };
}

}  // namespace plana::runtime
