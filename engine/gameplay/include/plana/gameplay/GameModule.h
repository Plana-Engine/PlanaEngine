#pragma once

#include <string_view>

#include "plana/core/Types.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"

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

enum class GameStage : u8 {
    Input = 0,
    PrePhysics = 1,
    PostPhysics = 2,
    PreAnim = 3,
    Count = 4,
};

[[nodiscard]] const char* GameStageToString(GameStage Stage) noexcept;

struct GameStepInfo {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f64 FixedDeltaSeconds = 1.0 / 60.0;
    f64 EffectiveSimDeltaSeconds = 0.0;
    bool SimulationPaused = false;
    bool FreeCameraEnabled = false;
    bool SimulationInputSuppressed = false;
    platform::InputFrame RawInput{};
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

// Genre-agnostic title/sample gameplay module boundary statically linked by games/* or samples/*
// and injected into plana::runtime::Runtime via RuntimeConfig::GameModule.
class IGameModule {
public:
    virtual ~IGameModule() = default;

    [[nodiscard]] virtual std::string_view GetName() const noexcept = 0;

    // When true, Runtime skips its built-in PlayerControlled CharacterController input bridge so
    // the game module owns 100% of character input routing during GameStage::Input.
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

    // Called deterministically during Runtime::StepFrame on each GameStage.
    virtual void OnStage(GameStage Stage, GameModuleContext& Context, const GameStepInfo& Step) {
        (void)Stage;
        (void)Context;
        (void)Step;
    }

    // Called during Runtime::Shutdown before engine subsystems tear down.
    virtual void OnShutdown(GameModuleContext& Context) {
        (void)Context;
    }
};

}  // namespace plana::gameplay
