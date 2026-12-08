#include <array>
#include <nlohmann/json.hpp>
#include <span>
#include <string_view>
#include <utility>

#include "RuntimeImpl.h"
#include "plana/gameplay/GameModule.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"

namespace plana::runtime {

namespace {

constexpr std::array<std::string_view, 15> SubsystemNames = {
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
};

}  // namespace

std::span<const std::string_view> Runtime::GetSubsystemNames() noexcept {
    return SubsystemNames;
}

// NOLINTNEXTLINE(readability-function-size): one flat branch per subsystem name.
bool Runtime::InspectSubsystem(std::string_view Name, nlohmann::json& OutResult) const {
    if (Name == "world") {
        OutResult = Self->ActiveWorld.Inspect();
    } else if (Name == "render") {
        OutResult = Self->RendererLayer != nullptr
            ? Self->RendererLayer->Inspect()
            : nlohmann::json{{"subsystem", "plana::render::Renderer"}, {"initialized", false}};
    } else if (Name == "rhi") {
        OutResult = Self->RendererLayer != nullptr
            ? Self->RendererLayer->GetDevice().Inspect()
            : nlohmann::json{{"subsystem", "plana::rhi::Device"}, {"initialized", false}};
    } else if (Name == "platform") {
        OutResult = Self->PlatformLayer.Inspect();
    } else if (Name == "jobs") {
        OutResult = Self->Jobs.Inspect();
    } else if (Name == "vfs") {
        OutResult = Self->Vfs.Inspect();
    } else if (Name == "watcher") {
        OutResult = Self->Watcher.Inspect();
    } else if (Name == "tuning") {
        OutResult = Self->EngineTuning.Inspect();
    } else if (Name == "asset") {
        OutResult = Self->Assets.Inspect();
    } else if (Name == "physics") {
        OutResult = Self->Physics.Inspect();
    } else if (Name == "anim") {
        OutResult = Self->Animation.Inspect();
    } else if (Name == "input") {
        OutResult = Self->InputActions.Inspect();
    } else if (Name == "camera_rig") {
        OutResult = Self->CameraRig.Inspect();
    } else if (Name == "game") {
        gameplay::IGameModule* const Module = Self->Config.GameModule;
        OutResult = nlohmann::json{
            {"active", Module != nullptr ? std::string(Module->GetName()) : std::string{}},
            {"scene_required", Self->ActiveWorld.GetRequiredGameModule()},
            {"scene_mismatch", Self->SceneGameModuleMismatch},
            {"state", nlohmann::json::object()},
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
    } else {
        return false;
    }
    return true;
}

nlohmann::json Runtime::InspectEntityEngineState(world::EntityId Entity) const {
    return nlohmann::json{
        {"physics", Self->Physics.InspectEntity(Self->ActiveWorld, Entity)},
        {"anim", Self->Animation.InspectEntity(Self->ActiveWorld, Entity)},
    };
}

void Runtime::FollowEditedTransform(world::EntityId Entity) {
    physics::FollowEditedTransform(Self->ActiveWorld, Entity);
}

}  // namespace plana::runtime
