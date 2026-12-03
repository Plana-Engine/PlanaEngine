#pragma once

#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/world/SystemScheduler.h"

namespace plana::physics {
class PhysicsWorld;
}

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {
class TuningDomainRegistry;
class World;
}  // namespace plana::world

namespace plana::gameplay {

struct GameStepInfo {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f64 FixedDeltaSeconds = 1.0 / 60.0;
    f64 EffectiveSimDeltaSeconds = 0.0;
    bool SimulationPaused = false;
    bool FreeCameraEnabled = false;
    bool SimulationInputSuppressed = false;
    // Gameplay reads input only as named actions/axes (no raw keys; ARCHITECTURE.md 3.5).
    const platform::ResolvedInputActions* ResolvedInput = nullptr;
};

// Non-owning engine service view exposed to IGameModule without creating a reverse dependency on
// plana::runtime (respects VerifyModuleDag.cmake: gameplay -> core, platform, world, physics).
struct GameModuleContext {
    world::World* ActiveWorld = nullptr;
    physics::PhysicsWorld* Physics = nullptr;
    platform::InputActionMap* InputActions = nullptr;
    platform::VirtualFileSystem* Vfs = nullptr;
    world::TuningDomainRegistry* TuningRegistry = nullptr;
};

// Body of a game system: the module's engine service view and the current fixed tick.
using GameSystemFunction = std::function<void(GameModuleContext&, const GameStepInfo&)>;

// Adapts a game system body to world::SystemDesc::Run. The runtime publishes GameModuleContext and
// GameStepInfo as World resources for every fixed tick of a world scene; the body is skipped when
// either is missing (demo scenes) or the context has no world/physics.
[[nodiscard]] world::SystemFunction MakeGameSystemRun(GameSystemFunction Body);

// Engine systems game systems order against (After/Before), per stage, in their default order:
//   Input:         runtime.player_character_input
//   PrePhysics:    runtime.root_motion_handoff -> runtime.ragdoll_activation -> world.kinematic_motion
//                  -> physics.sync_from_world
//   Physics:       physics.step
//   TransformSync: physics.sync_to_world -> world.sync_transforms
//   PostPhysics:   runtime.humanoid_post_physics -> runtime.camera_rig
//   Anim:          anim.step
//   RenderSync:    runtime.camera_focus -> runtime.render_extract
// A game system without constraints runs after the stage's engine systems.

// Genre-agnostic title/sample gameplay module boundary statically linked by games/*
// and injected into plana::runtime::Runtime via RuntimeConfig::GameModule.
class IGameModule {
public:
    virtual ~IGameModule() = default;

    [[nodiscard]] virtual std::string_view GetName() const noexcept = 0;

    // The games/<name>/ project folder this module belongs to (plana_project.json "name"); its content/
    // folder is mounted as 'game://'. Empty: the module has no content of its own.
    [[nodiscard]] virtual std::string_view GetProjectName() const noexcept {
        return {};
    }

    // When true, Runtime skips its built-in PlayerControlled CharacterController input bridge so
    // the game module owns 100% of character input routing in its Input-stage systems.
    [[nodiscard]] virtual bool HandlesCharacterInput() const noexcept {
        return false;
    }

    // Called during Runtime::Initialize before initial scene deserialization.
    virtual void OnRegisterComponents(world::World& TargetWorld) {
        (void)TargetWorld;
    }

    // Called once after core engine subsystems and TuningDomainRegistry are initialized.
    virtual bool OnInitialize(GameModuleContext& Context) {
        (void)Context;
        return true;
    }

    // Called after a scene finishes loading (initial or runtime LoadScene).
    virtual void OnSceneLoaded(GameModuleContext& Context) {
        (void)Context;
    }

    // Called once during Runtime::Initialize, after the engine systems are registered, to add the
    // module's systems (named "<project_name>.<system>", bodies via MakeGameSystemRun). Returning
    // false or an invalid schedule (unknown After/Before names, cycles) fails Initialize.
    virtual bool OnRegisterSystems(world::SystemScheduler& Systems, std::string& OutError) {
        (void)Systems;
        (void)OutError;
        return true;
    }

    // Game-rule state for agents and tests (subsystem.inspect "game", sim.step observe): what the module
    // knows that components alone do not say, e.g. "player is driving", score, mission step. Called only
    // on request, never per frame. Must not change state. Default: an empty object.
    [[nodiscard]] virtual nlohmann::json Inspect(const GameModuleContext& Context) const;

    // Called during Runtime::Shutdown before engine subsystems tear down.
    virtual void OnShutdown(GameModuleContext& Context) {
        (void)Context;
    }
};

}  // namespace plana::gameplay
