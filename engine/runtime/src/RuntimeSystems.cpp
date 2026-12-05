// Engine systems registered on the SystemScheduler (AGENTS.md rule `scheduled-systems`): one SystemDescription per
// per-tick engine step.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <nlohmann/json.hpp>
#include <thread>
#include <vector>

#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "plana/audio/AudioPacer.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/gameplay/GameModule.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool Runtime::RegisterEngineSystems() {
    (void)Self->Systems.RemoveSystemsWithPrefix("");
#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
    // Builds with asserts verify every system's declared Reads/Writes against the components it
    // actually touches. Violations: Inspect() systems.*.undeclared_access; tests/TestGameProjects.cpp
    // runs every shipped scene with the check on.
    Self->Systems.SetAccessCheckEnabled(true);
#endif
    bool AllAdded = true;
    const auto Add = [&](world::SystemDescription Description) {
        std::string Error;
        if (!Self->Systems.AddSystem(std::move(Description), Error)) {
            PLANA_LOG_ERROR("Runtime", "Engine system registration failed: {}", Error);
            AllAdded = false;
        }
    };
    const auto IsWorldScene = [this]() noexcept {
        return Self->Config.DemoScene == render::DemoSceneKind::WorldScene;
    };
    gameplay::IGameModule* const Module = Self->Config.GameModule;

    // --- Input (per fixed tick) ---
    // Audio first: the tick's frames are mixed and the clock advanced before anything reads the time. A paused
    // tick (EffectiveSimDeltaSec 0) mixes nothing; a single step while paused mixes exactly one tick.
    Add(world::SystemDescription{
        .Name = "audio.update",
        .Stage = world::SystemStage::Input,
        .Before = {"runtime.player_character_input"},
        .Writes = {"AudioClock"},
        .Run = [this](world::SystemContext& /*Context*/) {
            auto* const Clock = Self->ActiveWorld.TryGetResource<world::AudioClock>();
            if (Clock == nullptr || !Self->Audio.IsInitialized()) {
                return;
            }
            // Ticks follow the wall clock, so only a real-time tick mixes audio at the sound card's rate. Any
            // other speed (paused, slow motion, fast forward) would under- or overfill the output ring: it plays
            // silence until real time resumes. The clock and timelines advance the same either way.
            if (Self->Audio.IsDeviceRunning()) {
                Self->Audio.SetOutputSuspended(
                    !Self->CurrentTick.RealTime,
                    audio::AudioPacerConfig{}.TargetBufferedFrames
                );
            }
            u64 Frames = Clock->TakeTickFrames(Self->CurrentTick.EffectiveSimDeltaSec);
            while (Frames > 0u) {
                const auto Chunk = static_cast<u32>(std::min<u64>(Frames, 1u << 16u));
                (void)Self->Audio.ReadFrames(Chunk, {});
                Clock->Frames += Chunk;
                Frames -= Chunk;
            }
        },
    });
    // Timeline right after the clock: performer clip time, camera and sun for this tick, ahead of every anim.* and
    // camera system that reads them.
    Add(world::SystemDescription{
        .Name = "runtime.timeline",
        .Stage = world::SystemStage::Input,
        .After = {"audio.update"},
        .Before = {"runtime.player_character_input"},
        .Reads = {"AudioClock"},
        .Writes = {"Timeline", "Animator", "AnimationRuntime", "Transform", "Camera", "DirectionalLight"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (IsWorldScene()) {
                StepTimelines();
            }
        },
    });
    Add(world::SystemDescription{
        .Name = "runtime.player_character_input",
        .Stage = world::SystemStage::Input,
        .Writes = {"CharacterController"},
        .Run = [this, Module, IsWorldScene](world::SystemContext& /*Context*/) {
            if (!IsWorldScene() || (Module != nullptr && Module->HandlesCharacterInput())) {
                return;
            }
            const platform::ResolvedInputActions& Resolved = Self->CurrentTick.Resolved;
            Self->ActiveWorld.EachDeterministic<physics::CharacterControllerComponent>(
                [&](world::EntityId /*Entity*/, physics::CharacterControllerComponent& Character) {
                    if (!Character.Enabled || !Character.PlayerControlled) {
                        return;
                    }
                    Character.MoveInput = Resolved.MoveVector;
                    Character.SprintHeld = Resolved.IsActionDown("sprint");
                    Character.CrouchHeld = Resolved.IsActionDown("crouch");
                    Character.JumpHeld = Resolved.IsActionDown("jump");
                    if (Resolved.WasActionPressed("jump")) {
                        Character.JumpRequested = true;
                    }
                    if (Resolved.WasActionPressed("interact")) {
                        Character.InteractRequested = true;
                    }
                }
            );
        },
    });

    // --- PrePhysics ---
    Add(world::SystemDescription{
        .Name = "runtime.root_motion_handoff",
        .Stage = world::SystemStage::PrePhysics,
        .Reads = {"Animator"},
        .Writes = {"Transform", "CharacterController", "AnimationRuntime"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (IsWorldScene()) {
                HandOffRootMotionToPhysics(Self->ActiveWorld);
            }
        },
    });
    Add(world::SystemDescription{
        .Name = "runtime.ragdoll_activation",
        .Stage = world::SystemStage::PrePhysics,
        .After = {"runtime.root_motion_handoff"},
        .Reads = {"Transform"},
        .Writes = {"Ragdoll"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (IsWorldScene()) {
                ActivateRequestedRagdolls(Self->ActiveWorld, Self->Physics, Self->Animation);
            }
        },
    });
    // KinematicMotion moves transforms before physics reads them, so a Kinematic RigidBody it drives reaches Jolt
    // (MoveKinematic) in the same tick instead of being snapped back by physics.sync_to_world.
    Add(world::SystemDescription{
        .Name = "world.kinematic_motion",
        .Stage = world::SystemStage::PrePhysics,
        .After = {"runtime.ragdoll_activation"},
        .Reads = {"KinematicMotion"},
        .Writes = {"Transform"},
        .Run = [this](world::SystemContext& /*Context*/) {
            Self->ActiveWorld.StepKinematicMotion(Self->Config.FixedTimestepSec, Self->CurrentTick.SimSpeed);
        },
    });
    Add(world::SystemDescription{
        .Name = "physics.sync_from_world",
        .Stage = world::SystemStage::PrePhysics,
        .After = {"world.kinematic_motion"},
        .Reads = {"Transform", "RigidBody", "Collider", "CharacterController", "Vehicle", "Ragdoll"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (IsWorldScene()) {
                Self->Physics.SyncFromWorld(Self->ActiveWorld, Self->CurrentTick.EffectiveSimDeltaSec);
            }
        },
    });

    // --- Physics ---
    Add(world::SystemDescription{
        .Name = "physics.step",
        .Stage = world::SystemStage::Physics,
        .Reads = {"CharacterController", "Vehicle"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (IsWorldScene() && Self->CurrentTick.EffectiveSimDeltaSec > 0.0) {
                Self->Physics.Step(Self->ActiveWorld, Self->CurrentTick.EffectiveSimDeltaSec);
            }
        },
    });

    // --- TransformSync ---
    Add(world::SystemDescription{
        .Name = "physics.sync_to_world",
        .Stage = world::SystemStage::TransformSync,
        .Writes = {"Transform", "RigidBody", "CharacterController", "Vehicle", "VehicleWheelVisual"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (IsWorldScene()) {
                Self->Physics.SyncToWorld(Self->ActiveWorld);
            }
        },
    });
    Add(world::SystemDescription{
        .Name = "world.sync_transforms",
        .Stage = world::SystemStage::TransformSync,
        .After = {"physics.sync_to_world"},
        .Writes = {"Transform"},
        .Run = [this](world::SystemContext& /*Context*/) {
            Self->ActiveWorld.SyncTransforms();
        },
    });

    // --- PostPhysics ---
    Add(world::SystemDescription{
        .Name = "runtime.humanoid_post_physics",
        .Stage = world::SystemStage::PostPhysics,
        .Reads = {"CharacterController", "Ragdoll", "SkeletalMesh"},
        .Writes = {"Transform", "Animator", "AnimationRuntime", "FootPlacement", "CrouchPose"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (!IsWorldScene()) {
                return;
            }
            SyncPostPhysicsHumanoidState(
                Self->ActiveWorld,
                Self->Physics,
                Self->Animation,
                Self->Assets,
                static_cast<f32>(Self->CurrentTick.EffectiveSimDeltaSec),
                Self->CurrentTick.UseDeterministicDelta,
                Self->Tuning.GetEngineParams().DrawHumanoidSkeleton
            );
        },
    });
    Add(world::SystemDescription{
        .Name = "runtime.camera_rig",
        .Stage = world::SystemStage::PostPhysics,
        .After = {"runtime.humanoid_post_physics"},
        .Reads = {"ThirdPersonCamera", "FirstPersonCamera", "Name", "CharacterController", "RigidBody"},
        .Writes = {"Transform", "Camera"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (!IsWorldScene()) {
                return;
            }
            (void)Self->CameraRig.Step(
                Self->ActiveWorld,
                Self->Physics,
                Self->CurrentTick.Resolved.LookDelta,
                static_cast<f32>(Self->CurrentTick.EffectiveSimDeltaSec)
            );
            Self->ActiveWorld.SyncTransforms();
        },
    });

    // --- Animation ---
    Add(world::SystemDescription{
        .Name = "anim.step",
        .Stage = world::SystemStage::Animation,
        .Reads =
            {"Transform",
             "Camera",
             "SkeletalMesh",
             "SocketAttachment",
             "FootPlacement",
             "FootLock",
             "LocomotionLean",
             "StrideWarping",
             "LandingAbsorption",
             "CrouchPose",
             "LookAtIk",
             "HandIk",
             "Expression"},
        .Writes = {"Animator", "AnimationRuntime", "SpringBone"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (!IsWorldScene()) {
                return;
            }
            core::WorldPosition64 ViewerPosition{0.0, 0.0, 0.0};
            bool FoundViewer = false;
            Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
                [&](world::EntityId /*CameraEntity*/,
                    const world::TransformComponent& CameraTransform,
                    const world::CameraComponent& CameraComponent) {
                    if (!FoundViewer || CameraComponent.Primary) {
                        ViewerPosition = CameraTransform.Position;
                        if (CameraComponent.Primary) {
                            FoundViewer = true;
                        }
                    }
                }
            );
            Self->Animation.SetViewerWorldPosition(ViewerPosition);
            const world::EngineTuningParams& EngParams = Self->Tuning.GetEngineParams();
            Self->Animation.SetLodThrottleConfig(
                anim::AnimationLodThrottleConfig{
                    .Enabled = EngParams.EnableAnimationLodThrottling,
                    .HalfRateDistanceM = std::max(1.0f, EngParams.AnimationLodHalfRateDistanceM),
                    .QuarterRateDistanceM = std::max(
                        EngParams.AnimationLodHalfRateDistanceM + 1.0f,
                        EngParams.AnimationLodQuarterRateDistanceM
                    ),
                }
            );
            Self->Animation.Step(
                Self->ActiveWorld,
                Self->Assets,
                Self->Jobs,
                static_cast<f32>(Self->CurrentTick.EffectiveSimDeltaSec),
                Self->CurrentTick.UseDeterministicDelta
            );
        },
    });

    // Particles last: game systems of this tick have queued their bursts and every emitter transform is final.
    Add(world::SystemDescription{
        .Name = "world.particles",
        .Stage = world::SystemStage::Animation,
        .After = {"anim.step"},
        .Reads = {"Transform"},
        .Writes = {"ParticleEffect"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (IsWorldScene()) {
                Self->Particles.Step(Self->ActiveWorld);
            }
        },
    });

    // --- RenderSync (once per rendered frame) ---
    // Camera focus pull runs every rendered frame (also while the simulation is paused) so the
    // extraction below stays a read-only snapshot of world state.
    Add(world::SystemDescription{
        .Name = "runtime.camera_focus",
        .Stage = world::SystemStage::RenderSync,
        .Reads = {"Transform", "AnimationRuntime"},
        .Writes = {"Camera"},
        .Run = [this, IsWorldScene](world::SystemContext& Context) {
            if (IsWorldScene()) {
                UpdateCameraFocus(static_cast<f32>(Context.DeltaSec));
            }
        },
    });
    // Particles are a visual-only cache (AGENTS.md rule `multiplayer-ready`): they advance per rendered frame in game
    // time, taking the live counts the renderer read back.
    Add(world::SystemDescription{
        .Name = "world.particle_frame",
        .Stage = world::SystemStage::RenderSync,
        .Run = [this, IsWorldScene](world::SystemContext& /*Context*/) {
            if (!IsWorldScene()) {
                return;
            }
            if (IsGraphicsActive()) {
                std::vector<world::ParticleLiveCount> Counts;
                for (const render::RenderParticleLiveCount& Count : Self->RendererLayer->GetParticleLiveCounts()) {
                    Counts.push_back(world::ParticleLiveCount{.RenderKey = Count.Key, .LiveParticles = Count.Live});
                }
                Self->Particles.SetLiveParticleCounts(Counts);
            }
            Self->Particles.AdvanceFrame(static_cast<f32>(Self->ParticleFrameDeltaSec));
        },
    });
    Add(world::SystemDescription{
        .Name = "runtime.render_extract",
        .Stage = world::SystemStage::RenderSync,
        .After = {"runtime.camera_focus", "world.particle_frame"},
        .Reads =
            {"Transform",
             "Camera",
             "StaticMesh",
             "SkeletalMesh",
             "DirectionalLight",
             "Environment",
             "PointLight",
             "SpotLight",
             "ReflectionProbe",
             "Ragdoll",
             "AnimationRuntime",
             "FootPlacement"},
        .Run = [this, IsWorldScene](world::SystemContext& Context) {
            if (IsGraphicsActive()) {
                if (IsWorldScene()) {
                    const bool SyncAssets =
                        Self->Config.DeterministicClock && (Self->Config.Mode == RuntimeMode::Headless);
                    render::RenderScene Built = BuildWorldRenderScene({
                        .CommitMotionHistory = true,
                        .AgeDebugPrimitives = true,
                        .WaitForAssets = SyncAssets,
                    });
                    Built.DeltaSec = static_cast<f32>(Context.DeltaSec);
                    Self->RendererLayer->SetRenderScene(std::move(Built));
                } else {
                    Self->RendererLayer
                        ->SyncDemoScene(Context.FrameIndex, Context.SimTick, Self->Config.FixedTimestepSec);
                }
            } else if (IsWorldScene()) {
                Self->ActiveWorld.SyncTransforms();
                Self->ActiveWorld.GetDebugDraw().EndFrame();
            }
        },
    });

    // Game systems receive the service view and the current tick as World resources (GameSystemRegistrar).
    (void)Self->ActiveWorld.RemoveResource<gameplay::GameStepInfo>();
    if (Module != nullptr) {
        Self->ActiveWorld.SetResource(MakeGameContext());
    } else {
        (void)Self->ActiveWorld.RemoveResource<gameplay::GameModuleContext>();
    }
    if (AllAdded && Module != nullptr) {
        std::string ModuleError;
        const std::string_view ProjectName =
            Module->GetProjectName().empty() ? Module->GetName() : Module->GetProjectName();
        gameplay::GameSystemRegistrar Registrar(Self->Systems, std::format("{}.", ProjectName));
        if (!Module->OnRegisterSystems(Registrar, ModuleError)) {
            PLANA_LOG_ERROR("Runtime", "GameModule '{}' failed OnRegisterSystems: {}", Module->GetName(), ModuleError);
            AllAdded = false;
        }
    }

    std::string BuildError;
    if (!AllAdded || !Self->Systems.Build(BuildError)) {
        PLANA_LOG_ERROR("Runtime", "Engine system schedule is invalid: {}", BuildError);
        return false;
    }
    return true;
}

}  // namespace plana::runtime
