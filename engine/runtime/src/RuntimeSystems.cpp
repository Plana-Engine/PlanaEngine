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
#include "SequenceSystems.h"
#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationSystems.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/CameraRigSystems.h"
#include "plana/gameplay/CharacterSystems.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/gameplay/UiAction.h"
#include "plana/navigation/Navigation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsSystems.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/render_extract/ParticleSystems.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/Time.h"
#include "plana/world/WorldSystems.h"

namespace plana::runtime {

namespace {

// The order the engine systems run in each tick.
[[nodiscard]] std::vector<std::string> EngineSystemOrder() {
    std::vector<std::string> EngineOrder = {
        "audio.update",
        "world.sync_tick_start_transforms",
        "runtime.record_tick_start_poses",
        "gameplay.end_player_joins",
        "gameplay.ui_actions",
        "runtime.sequences",
        "gameplay.root_motion_handoff",
        "gameplay.ragdoll_activation",
        "gameplay.kinematic_mover",
        "world.apply_commands",
        "navigation.follow_paths",
        "physics.sync_from_world",
        "navigation.build_navmesh",
        "physics.step",
        "physics.sync_to_world",
        "world.sync_transforms",
        "gameplay.humanoid_post_physics",
        "anim.ragdoll_pose",
        "gameplay.camera_rig",
        "world.sync_camera_transforms",
        "gameplay.interaction_candidates",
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
        {"render_extract.particles_step",
         "audio.footsteps",
         "audio.play_sounds",
         "gameplay.state_transition",
         "gameplay.despawn_on_exit",
         "gameplay.apply_state_exit",
         "render_extract.graphics_settings",
         "world.sync_frame_transforms",
         "world.select_active_camera",
         "render_extract.camera_focus",
         "render_extract.particles_frame",
         "gameplay.drawn_camera",
         "render_extract.view",
         "physics.debug_draw",
         "anim.skeleton_debug_draw",
         "gameplay.locomotion_debug_draw",
         "gameplay.player_start_debug_draw",
         "render_extract.extract"}
    );
    return EngineOrder;
}

}  // namespace

core::Result<void> Runtime::RegisterEngineSystems() {
    (void)Self->Systems.RemoveSystemsWithPrefix("");
    std::optional<core::Error> FirstFailure;
    gameplay::IGameModule* const Module = Self->Config.GameModule;

    const auto AddModule = [&](const core::Result<void>& Added) {
        if (!Added) {
            PLANA_LOG_ERROR("Engine system registration failed: {}", Added.error().Message);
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
    AddModule(gameplay::AddCameraRigSystems(Self->Systems));
    AddModule(gameplay::AddGameStateSystems(Self->Systems));
    AddModule(gameplay::AddPlayerJoinSystems(Self->Systems));
    AddModule(gameplay::AddInteractionSystems(Self->Systems));
    AddModule(gameplay::AddUiActionSystems(Self->Systems));
    AddModule(gameplay::AddKinematicMoverSystems(Self->Systems));
    AddModule(navigation::AddNavigationSystems(Self->Systems, Self->ActiveWorld, Self->Navigation));
    AddModule(ai::AddPerceptionSystems(Self->Systems));
    AddModule(ai::AddBehaviorSystems(Self->Systems, Self->ActiveWorld, Self->Behaviors));
    AddModule(anim::AddAnimationSystems(Self->Systems, Self->ActiveWorld, Self->Animation));
    AddModule(gameplay::AddCharacterSystems(Self->Systems));
    AddModule(AddInterpolationSystems(Self->Systems));
    AddModule(render_extract::AddRenderExtractSystems(Self->Systems));
    AddModule(render_extract::AddParticleSystems(Self->Systems, Self->ActiveWorld, Self->Particles));

    Self->Systems.SetEngineOrder(EngineSystemOrder());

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
        Module->OnRegisterSystems(Registrar);
        if (const core::Result<void>& Registered = Registrar.Status(); !Registered) {
            return core::Fail(Registered.error().WithContext(
                std::format("game module '{}' did not register its systems", Module->GetName())
            ));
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
