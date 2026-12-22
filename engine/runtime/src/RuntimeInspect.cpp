#include <array>
#include <span>
#include <string_view>
#include <utility>

#include "RuntimeImpl.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameModule.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

constexpr std::array<std::string_view, 16> EngineStateNames = {
    "world",
    "render",
    "rhi",
    "platform",
    "jobs",
    "vfs",
    "watcher",
    "asset",
    "physics",
    "anim",
    "input",
    "camera_rig",
    "game",
    "audio",
    "systems",
    "ui",
};

}  // namespace

std::span<const std::string_view> Runtime::GetEngineStateNames() noexcept {
    return EngineStateNames;
}

bool Runtime::InspectEngineState(std::string_view Name, core::Json& OutResult) const {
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
        OutResult = core::Json{{"frame", Self->Jobs.Inspect()}, {"background", Self->BackgroundJobs.Inspect()}};
    } else if (Name == "vfs") {
        OutResult = Self->Vfs.Inspect();
    } else if (Name == "watcher") {
        OutResult = Self->Watcher.Inspect();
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
        OutResult = gameplay::InspectCameraRigs(Self->ActiveWorld);
    } else if (Name == "game") {
        gameplay::IGameModule* const Module = Self->Config.GameModule;
        OutResult = core::Json{
            {"active", Module != nullptr ? std::string(Module->GetName()) : std::string{}},
            {"scene_required", Self->ActiveWorld.GetRequiredGameModule()},
            {"scene_mismatch", Self->SceneGameModuleMismatch},
            {"game_state", core::Json{}},
        };
        if (const auto* States = Self->ActiveWorld.TryGetResource<gameplay::GameStateResource>()) {
            OutResult["game_state"] = std::string(States->Current.GetText());
            OutResult["initial_game_state"] = std::string(States->Initial.GetText());
        }
    } else if (Name == "ui") {
        OutResult = Self->Ui != nullptr ? Self->Ui->Inspect()
                                        : core::Json{{"subsystem", "plana::ui::UiWorld"}, {"initialized", false}};
    } else if (Name == "audio") {
        OutResult = Self->Audio.Inspect();
        if (const auto* Clock = Self->ActiveWorld.TryGetResource<world::AudioClock>()) {
            OutResult["clock"] = {
                {"frames", Clock->Frames},
                {"sample_rate", Clock->SampleRate},
                {"seconds", Clock->GetSec()},
            };
        }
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

core::Result<void> Runtime::EditEntityComponents(
    world::EntityId Entity,
    const core::Json& Components,
    core::FieldFilter Filter
) {
    if (core::Result<void> Applied = Self->ActiveWorld.ApplyEntityComponentsJson(Entity, Components, Filter);
        !Applied) {
        return Applied;
    }
    if (Components.Contains(world::TransformComponent::DescribeType().Name)) {
        physics::FollowEditedTransform(Self->ActiveWorld, Entity);
    }
    Self->ActiveWorld.SyncTransforms();
    return {};
}

}  // namespace plana::runtime
