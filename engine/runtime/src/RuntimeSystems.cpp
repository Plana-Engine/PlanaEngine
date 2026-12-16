// Engine systems registered on the SystemScheduler (AGENTS.md rule `scheduled-systems`): every module's register
// function, then the stage table that orders them.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <optional>
#include <thread>
#include <vector>

#include "AudioSystems.h"
#include "InterpolationSystems.h"
#include "RuntimeImpl.h"
#include "SceneLoadSystems.h"
#include "SequenceSystems.h"
#include "UiScreenSystems.h"
#include "plana/ai/Behavior.h"
#include "plana/ai/Navigation.h"
#include "plana/ai/Perception.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationSystems.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/character/CharacterSystems.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/CameraRigSystems.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/gameplay/UiAction.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsSystems.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/Time.h"
#include "plana/world/WorldSystems.h"

namespace plana::runtime {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
core::Result<void> Runtime::RegisterEngineSystems() {
    (void)Self->Systems.RemoveSystemsWithPrefix("");
    std::optional<core::Error> FirstFailure;
    gameplay::IGameModule* const Module = Self->Config.GameModule;

    const auto AddModule = [&](const core::Result<void>& Added) {
        if (!Added) {
            PLANA_LOG_ERROR(Runtime, "Engine system registration failed: {}", Added.error().Message);
            if (!FirstFailure) {
                FirstFailure = Added.error().WithContext("engine system registration");
            }
        }
    };
    Self->ActiveWorld.SetService(Self->Assets);
    Self->ActiveWorld.SetService(Self->Jobs);
    Self->ActiveWorld.SetService(Self->Extractor);
    AddModule(world::AddWorldSystems(Self->Systems));
    AddModule(AddAudioSystems(Self->Systems, Self->ActiveWorld, Self->Audio, Self->Sounds));
    AddModule(AddSequenceSystems(Self->Systems, Self->ActiveWorld, Self->Sequences));
    AddModule(physics::AddPhysicsSystems(Self->Systems, Self->ActiveWorld, Self->Physics));
    AddModule(gameplay::AddCameraRigSystems(Self->Systems, Self->ActiveWorld, Self->CameraRig));
    AddModule(gameplay::AddGameStateSystems(Self->Systems));
    AddModule(gameplay::AddPlayerJoinSystems(Self->Systems));
    AddModule(gameplay::AddInteractionSystems(Self->Systems));
    AddModule(gameplay::AddUiActionSystems(Self->Systems));
    AddModule(gameplay::AddKinematicMoverSystems(Self->Systems));
    AddModule(ai::AddNavigationSystems(Self->Systems, Self->ActiveWorld, Self->Navigation));
    AddModule(ai::AddPerceptionSystems(Self->Systems));
    AddModule(ai::AddBehaviorSystems(Self->Systems, Self->ActiveWorld, Self->Behaviors));
    AddModule(AddSceneLoadSystems(Self->Systems, Self->ActiveWorld, Self->SceneLoad, Self->SaveGame));
    AddModule(AddUiScreenSystems(Self->Systems, Self->ActiveWorld, Self->UiScreenChanges));
    AddModule(anim::AddAnimationSystems(Self->Systems, Self->ActiveWorld, Self->Animation));
    AddModule(character::AddCharacterSystems(Self->Systems));
    AddModule(AddInterpolationSystems(Self->Systems));
    AddModule(render_extract::AddRenderExtractSystems(Self->Systems));
    AddModule(particles::AddParticleSystems(Self->Systems, Self->ActiveWorld, Self->Particles));

    std::vector<std::string> EngineOrder = {
        "audio.update",
        "world.sync_tick_start_transforms",
        "runtime.record_tick_start_poses",
        "gameplay.end_player_joins",
        "gameplay.ui_actions",
        "runtime.sequences",
        "character.root_motion_handoff",
        "character.ragdoll_activation",
        "gameplay.kinematic_mover",
        "world.apply_commands",
        "ai.update_navmesh",
        "ai.follow_paths",
        "physics.sync_from_world",
        "physics.step",
        "physics.sync_to_world",
        "world.sync_transforms",
        "character.humanoid_post_physics",
        "anim.ragdoll_pose",
        "gameplay.camera_rig",
        "world.sync_camera_transforms",
        "gameplay.interaction",
        "ai.perceive",
        "ai.run_behaviors",
    };
    for (const anim::AnimationStageSystem& Stage : anim::AnimationStageOrder) {
        EngineOrder.emplace_back(Stage.SystemName);
    }
    EngineOrder.emplace_back("world.sync_animated_transforms");
    EngineOrder.insert(
        EngineOrder.end(),
        {"particles.step",
         "audio.footsteps",
         "audio.play_sounds",
         "gameplay.state_transition",
         "gameplay.despawn_on_exit",
         "gameplay.apply_state_exit",
         "runtime.scene_load",
         "runtime.save_game",
         "runtime.ui_screens",
         "render_extract.graphics_settings",
         "world.sync_frame_transforms",
         "world.select_active_camera",
         "render_extract.camera_focus",
         "particles.frame",
         "gameplay.drawn_camera",
         "render_extract.view",
         "physics.debug_draw",
         "anim.skeleton_debug_draw",
         "character.locomotion_debug_draw",
         "gameplay.player_start_debug_draw",
         "render_extract.extract"}
    );
    Self->Systems.SetEngineOrder(std::move(EngineOrder));

    if (Module != nullptr) {
        Self->ActiveWorld.SetService(Self->GamePhysicsService);
    } else {
        (void)Self->ActiveWorld.RemoveResource<gameplay::GamePhysics>();
    }
    if (!FirstFailure && Module != nullptr) {
        gameplay::GameSystemRegistrar Registrar(
            Self->Systems,
            std::format("{}.", Module->GetName()),
            std::as_const(Self->ActiveWorld).TryGetResource<gameplay::GameStateResource>()
        );
        if (core::Result<void> Registered = Module->OnRegisterSystems(Registrar); !Registered) {
            return core::Fail(
                std::move(Registered)
                    .error()
                    .WithContext(std::format("game module '{}' did not register its systems", Module->GetName()))
            );
        }
    }

    if (FirstFailure) {
        return core::Fail(std::move(*FirstFailure));
    }
    if (core::Result<void> Built = Self->Systems.Build(); !Built) {
        return core::Fail(std::move(Built).error().WithContext("the system schedule is invalid"));
    }
    return {};
}

}  // namespace plana::runtime
