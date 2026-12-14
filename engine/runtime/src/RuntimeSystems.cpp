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
#include "TimelineSystems.h"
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
#include "plana/world/TimelineComponent.h"
#include "plana/world/WorldSystems.h"

namespace plana::runtime {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
core::Result<void> Runtime::RegisterEngineSystems() {
    (void)Self->Systems.RemoveSystemsWithPrefix("");
    // Every module still registers after one fails, so the log lists each failure; the first one is returned.
    std::optional<core::Error> FirstFailure;
    gameplay::IGameModule* const Module = Self->Config.GameModule;

    // Module register functions: each adds its systems (with a stage only) and its engine services. The stage table
    // at the end orders every engine system.
    const auto AddModule = [&](const core::Result<void>& Added) {
        if (!Added) {
            PLANA_LOG_ERROR(Runtime, "Engine system registration failed: {}", Added.error().Message);
            if (!FirstFailure) {
                FirstFailure = Added.error().WithContext("engine system registration");
            }
        }
    };
    // Services several modules' systems use.
    Self->ActiveWorld.SetService(Self->Assets);
    Self->ActiveWorld.SetService(Self->Jobs);
    Self->ActiveWorld.SetService(Self->Extractor);
    AddModule(world::AddWorldSystems(Self->Systems));
    AddModule(AddAudioSystems(Self->Systems, Self->ActiveWorld, Self->Audio, Self->Sounds));
    AddModule(AddTimelineSystems(Self->Systems, Self->ActiveWorld, Self->Timelines));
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

    // The stage table: every engine system in run order, stages in SystemStage order (the full schedule, game
    // systems included, is engine_state "systems").
    std::vector<std::string> EngineOrder = {
        // Input: the clock first (audio mixed and time advanced before anything else reads it), then the poses the
        // tick
        // starts from, before anything moves (edits made between ticks included), then the end of the
        // game's AddOnPlayerJoined systems (they run before gameplay.end_player_joins, so a joining player has its
        // character before the game's input systems), then the UI buttons pressed since the last tick (as
        // UiActionMessage for the game's systems), then the timeline (performer clip time, camera and sun for this
        // tick, ahead of every anim.* and camera system that reads them).
        "audio.update",
        "world.sync_tick_start_transforms",
        "runtime.record_tick_start_poses",
        "gameplay.end_player_joins",
        "gameplay.ui_actions",
        "runtime.timeline",
        // PrePhysics: world.apply_commands is the sync point between the game's PrePhysics systems and physics:
        // prefabs a game spawned this tick are in before physics.sync_from_world makes their bodies. Navigation
        // then
        // takes the game's move requests and steers its agents' characters for this tick's physics (on the mesh of
        // last tick's static bodies).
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
        // What NPCs see and hear, once physics has moved everything this tick, then the behavior states it moves:
        // after the interactions, so a game system that sends an ai::NoiseRequest for one (a door used) can run
        // before ai.perceive takes it.
        "ai.perceive",
        "ai.run_behaviors",
    };
    // Animation: one system per AnimationStage, the world poses of bone socket children, then particles and sounds,
    // once game systems have sent their play and burst requests and every emitter transform is final.
    for (const anim::AnimationStageSystem& Stage : anim::AnimationStageOrder) {
        EngineOrder.emplace_back(Stage.SystemName);
    }
    EngineOrder.emplace_back("world.sync_animated_transforms");
    EngineOrder.insert(
        EngineOrder.end(),
        {"particles.step",
         "audio.footsteps",
         "audio.play_sounds",
         // StateTransition: the game state moves, the state left loses its DespawnOnExit entities, and a scene load,
         // a save or load of the game and the UI screens to open and close wait for the end of the tick.
         "gameplay.state_transition",
         "gameplay.despawn_on_exit",
         "gameplay.apply_state_exit",
         "runtime.scene_load",
         "runtime.save_game",
         "runtime.ui_screens",
         "world.sync_frame_transforms",
         "world.select_active_camera",
         "render_extract.camera_focus",
         "particles.frame",
         // Extract: the drawn camera and the frame's view first, then the debug lines that cull around it, then the
         // scene.
         "gameplay.drawn_camera",
         "render_extract.view",
         "physics.debug_draw",
         "anim.skeleton_debug_draw",
         "character.locomotion_debug_draw",
         "gameplay.player_start_debug_draw",
         "render_extract.extract"}
    );
    Self->Systems.SetEngineOrder(std::move(EngineOrder));

    // Game systems reach physics queries through the GamePhysics service (GameSystemRegistrar).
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
