#include <array>
#include <span>
#include <string_view>
#include <utility>

#include "RuntimeImpl.h"
#include "plana/core/Json.h"
#include "plana/gameplay/GameModule.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/TimelineComponent.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

constexpr std::array<std::string_view, 17> SubsystemNames = {
    "world",
    "render",
    "rhi",
    "platform",
    "jobs",
    "vfs",
    "watcher",
    "tuning",
    "asset",
    "physics",
    "anim",
    "input",
    "camera_rig",
    "game",
    "audio",
    "timeline",
    "systems",
};

// One Timeline's state; before its first tick there is no runtime state yet: zero time, nothing loaded.
core::Json InspectTimeline(
    const world::World& SourceWorld,
    world::EntityId Entity,
    const world::TimelineComponent& Timeline
) {
    const auto RefJson = [&SourceWorld](const world::EntityRef& Ref) {
        const world::EntityId Resolved = SourceWorld.Resolve(Ref);
        const auto* NameEntry = SourceWorld.TryGet<world::NameComponent>(Resolved);
        return core::Json{
            {"uuid", Ref.IsSet() ? Ref.Id.ToString() : std::string{}},
            {"resolved", Resolved.IsValid()},
            {"name", NameEntry != nullptr ? NameEntry->Name : std::string{}},
        };
    };
    const world::TimelineRuntimeComponent NotStepped{};
    const auto* TimelineRunPtr = SourceWorld.TryGet<world::TimelineRuntimeComponent>(Entity);
    const world::TimelineRuntimeComponent& TimelineRun = (TimelineRunPtr != nullptr) ? *TimelineRunPtr : NotStepped;
    const auto* NameEntry = SourceWorld.TryGet<world::NameComponent>(Entity);
    return core::Json{
        {"uuid", SourceWorld.GetUuid(Entity).ToString()},
        {"name", NameEntry != nullptr ? NameEntry->Name : std::string{}},
        {"playing", Timeline.Playing && !TimelineRun.AtEnd},
        {"time_sec", TimelineRun.TimeSec},
        {"duration_sec", TimelineRun.DurationSec},
        {"clip_path", Timeline.ClipPath.GetPath()},
        {"camera_clip_path", Timeline.CameraClipPath.GetPath()},
        {"audio_path", Timeline.AudioPath.GetPath()},
        {"clip_ready", TimelineRun.ClipReady},
        {"audio_ready", TimelineRun.AudioReady},
        {"cut_count", TimelineRun.CutCount},
        {"seek_count", TimelineRun.SeekCount},
        {"bindings",
         {
             {"performer", RefJson(Timeline.Performer)},
             {"camera", RefJson(Timeline.Camera)},
             {"light", RefJson(Timeline.Light)},
         }},
    };
}

}  // namespace

std::span<const std::string_view> Runtime::GetSubsystemNames() noexcept {
    return SubsystemNames;
}

bool Runtime::InspectSubsystem(std::string_view Name, core::Json& OutResult) const {
    if (Name == "world") {
        OutResult = Self->ActiveWorld.Inspect();
    } else if (Name == "render") {
        OutResult = Self->RendererLayer != nullptr
            ? Self->RendererLayer->Inspect()
            : core::Json{{"subsystem", "plana::render::Renderer"}, {"initialized", false}};
    } else if (Name == "rhi") {
        OutResult = Self->RendererLayer != nullptr
            ? Self->RendererLayer->GetDevice().Inspect()
            : core::Json{{"subsystem", "plana::rhi::Device"}, {"initialized", false}};
    } else if (Name == "platform") {
        OutResult = Self->PlatformLayer.Inspect();
    } else if (Name == "jobs") {
        OutResult = Self->Jobs.Inspect();
    } else if (Name == "vfs") {
        OutResult = Self->Vfs.Inspect();
    } else if (Name == "watcher") {
        OutResult = Self->Watcher.Inspect();
    } else if (Name == "tuning") {
        OutResult = world::InspectTunings(Self->ActiveWorld);
    } else if (Name == "asset") {
        OutResult = Self->Assets.Inspect();
    } else if (Name == "physics") {
        OutResult = Self->Physics.Inspect();
    } else if (Name == "anim") {
        OutResult = Self->Animation.Inspect();
    } else if (Name == "input") {
        OutResult = Self->InputActions.InspectLastResolved();
    } else if (Name == "systems") {
        OutResult = Self->Systems.Inspect();
    } else if (Name == "camera_rig") {
        OutResult = Self->CameraRig.Inspect();
    } else if (Name == "game") {
        gameplay::IGameModule* const Module = Self->Config.GameModule;
        OutResult = core::Json{
            {"active", Module != nullptr ? std::string(Module->GetName()) : std::string{}},
            {"scene_required", Self->ActiveWorld.GetRequiredGameModule()},
            {"scene_mismatch", Self->SceneGameModuleMismatch},
            {"state", core::Json::MakeObject()},
            {"resources", Self->ActiveWorld.SerializeGameResources()},
        };
        if (Module != nullptr && Self->Initialized) {
            OutResult["state"] = Module->Inspect(std::as_const(Self->ActiveWorld));
        }
    } else if (Name == "audio") {
        OutResult = Self->Audio.Inspect();
        if (const auto* Clock = Self->ActiveWorld.TryGetResource<world::AudioClock>()) {
            OutResult["clock"] = {
                {"frames", Clock->Frames},
                {"sample_rate", Clock->SampleRate},
                {"seconds", Clock->GetSec()},
            };
        }
    } else if (Name == "timeline") {
        const auto* Clock = Self->ActiveWorld.TryGetResource<world::AudioClock>();
        core::Json Timelines = core::Json::MakeArray();
        Self->ActiveWorld.Each<world::TimelineComponent>([&](world::EntityId Entity,
                                                             const world::TimelineComponent& Timeline) {
            Timelines.PushBack(InspectTimeline(Self->ActiveWorld, Entity, Timeline));
        });
        OutResult = core::Json{
            {"timelines", std::move(Timelines)},
            {"audio_clock",
             {
                 {"frames", (Clock != nullptr) ? Clock->Frames : 0u},
                 {"seconds", (Clock != nullptr) ? Clock->GetSec() : 0.0},
                 {"sample_rate", (Clock != nullptr) ? Clock->SampleRate : 0u},
             }},
        };
    } else {
        return false;
    }
    return true;
}

core::Json Runtime::InspectEntityEngineState(world::EntityId Entity) const {
    return core::Json{
        {"physics", Self->Physics.InspectEntity(Self->ActiveWorld, Entity)},
        {"anim", Self->Animation.InspectEntity(Self->ActiveWorld, Entity)},
    };
}

void Runtime::FollowEditedTransform(world::EntityId Entity) {
    physics::FollowEditedTransform(Self->ActiveWorld, Entity);
}

}  // namespace plana::runtime
