// Engine systems registered on the SystemScheduler (AGENTS.md rule `scheduled-systems`): one SystemDesc per per-tick
// engine step.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <nlohmann/json.hpp>
#include <thread>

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
    const auto Add = [&](world::SystemDesc Desc) {
        std::string Error;
        if (!Self->Systems.AddSystem(std::move(Desc), Error)) {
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
    // tick (EffectiveSimDt 0) mixes nothing; a single step while paused mixes exactly one tick.
    Add(world::SystemDesc{
        .Name = "audio.update",
        .Stage = world::SystemStage::Input,
        .Before = {"runtime.player_character_input"},
        .Writes = {"AudioClock"},
        .Run = [this](world::SystemContext& /*Ctx*/) {
            auto* const Clock = Self->ActiveWorld.TryGetResource<world::AudioClock>();
            if (Clock == nullptr || !Self->Audio.IsInitialized()) {
                return;
            }
            // Ticks follow the wall clock, so only a real-time tick mixes audio at the sound card's rate. Any
            // other speed (paused, slow motion, fast forward) would under- or overfill the output ring: it plays
            // silence until real time resumes. The clock and timelines advance the same either way.
            if (Self->Audio.IsDeviceRunning()) {
                const bool RealTime = std::abs(Self->CurrentTick.SimSpeed - 1.0) < 1.0e-6;
                Self->Audio.SetOutputSuspended(!RealTime, audio::AudioPacerConfig{}.TargetBufferedFrames);
            }
            u64 Frames = Clock->TakeTickFrames(Self->CurrentTick.EffectiveSimDt);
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
    Add(world::SystemDesc{
        .Name = "runtime.timeline",
        .Stage = world::SystemStage::Input,
        .After = {"audio.update"},
        .Before = {"runtime.player_character_input"},
        .Reads = {"AudioClock"},
        .Writes = {"Timeline", "Animator", "AnimRuntime", "Transform", "Camera", "DirectionalLight"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene()) {
                StepTimelines();
            }
        },
    });
    Add(world::SystemDesc{
        .Name = "runtime.player_character_input",
        .Stage = world::SystemStage::Input,
        .Writes = {"CharacterController"},
        .Run = [this, Module, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (!IsWorldScene() || (Module != nullptr && Module->HandlesCharacterInput())) {
                return;
            }
            const platform::ResolvedInputActions& Resolved = Self->CurrentTick.Resolved;
            Self->ActiveWorld.EachDeterministic<physics::CharacterControllerComponent>(
                [&](world::EntityId /*Ent*/, physics::CharacterControllerComponent& Char) {
                    if (!Char.Enabled || !Char.PlayerControlled) {
                        return;
                    }
                    Char.MoveInput = Resolved.MoveVector;
                    Char.SprintHeld = Resolved.SprintHeld;
                    Char.CrouchHeld = Resolved.CrouchHeld;
                    Char.JumpHeld = Resolved.JumpHeld;
                    if (Resolved.JumpPressed) {
                        Char.JumpRequested = true;
                    }
                    if (Resolved.InteractPressed) {
                        Char.InteractRequested = true;
                    }
                }
            );
        },
    });

    // --- PrePhysics ---
    Add(world::SystemDesc{
        .Name = "runtime.root_motion_handoff",
        .Stage = world::SystemStage::PrePhysics,
        .Reads = {"Animator"},
        .Writes = {"Transform", "CharacterController", "AnimRuntime"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene()) {
                HandOffRootMotionToPhysics(Self->ActiveWorld);
            }
        },
    });
    Add(world::SystemDesc{
        .Name = "runtime.ragdoll_activation",
        .Stage = world::SystemStage::PrePhysics,
        .After = {"runtime.root_motion_handoff"},
        .Reads = {"Transform"},
        .Writes = {"Ragdoll"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene()) {
                ActivateRequestedRagdolls(Self->ActiveWorld, Self->Physics, Self->Anim);
            }
        },
    });
    // KinematicMotion moves transforms before physics reads them, so a Kinematic RigidBody it drives reaches Jolt
    // (MoveKinematic) in the same tick instead of being snapped back by physics.sync_to_world.
    Add(world::SystemDesc{
        .Name = "world.kinematic_motion",
        .Stage = world::SystemStage::PrePhysics,
        .After = {"runtime.ragdoll_activation"},
        .Reads = {"KinematicMotion"},
        .Writes = {"Transform"},
        .Run = [this](world::SystemContext& /*Ctx*/) {
            Self->ActiveWorld.StepKinematicMotion(Self->Config.FixedTimestepSeconds, Self->CurrentTick.SimSpeed);
        },
    });
    Add(world::SystemDesc{
        .Name = "physics.sync_from_world",
        .Stage = world::SystemStage::PrePhysics,
        .After = {"world.kinematic_motion"},
        .Reads = {"Transform", "RigidBody", "Collider", "CharacterController", "Vehicle", "Ragdoll"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene()) {
                Self->Physics.SyncFromWorld(Self->ActiveWorld, Self->CurrentTick.EffectiveSimDt);
            }
        },
    });

    // --- Physics ---
    Add(world::SystemDesc{
        .Name = "physics.step",
        .Stage = world::SystemStage::Physics,
        .Reads = {"CharacterController", "Vehicle"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene() && Self->CurrentTick.EffectiveSimDt > 0.0) {
                Self->Physics.Step(Self->ActiveWorld, Self->CurrentTick.EffectiveSimDt);
            }
        },
    });

    // --- TransformSync ---
    Add(world::SystemDesc{
        .Name = "physics.sync_to_world",
        .Stage = world::SystemStage::TransformSync,
        .Writes = {"Transform", "RigidBody", "CharacterController", "Vehicle", "VehicleWheelVisual"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene()) {
                Self->Physics.SyncToWorld(Self->ActiveWorld);
            }
        },
    });
    Add(world::SystemDesc{
        .Name = "world.sync_transforms",
        .Stage = world::SystemStage::TransformSync,
        .After = {"physics.sync_to_world"},
        .Writes = {"Transform"},
        .Run = [this](world::SystemContext& /*Ctx*/) {
            Self->ActiveWorld.SyncTransforms();
        },
    });

    // --- PostPhysics ---
    Add(world::SystemDesc{
        .Name = "runtime.humanoid_post_physics",
        .Stage = world::SystemStage::PostPhysics,
        .Reads = {"CharacterController", "Ragdoll", "SkeletalMesh"},
        .Writes = {"Transform", "Animator", "AnimRuntime", "FootPlacement"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (!IsWorldScene()) {
                return;
            }
            SyncPostPhysicsHumanoidState(
                Self->ActiveWorld,
                Self->Physics,
                Self->Anim,
                Self->Assets,
                static_cast<f32>(Self->CurrentTick.EffectiveSimDt),
                Self->CurrentTick.UseDeterministicDt,
                Self->Tuning.GetEngineParams().DrawHumanoidSkeleton
            );
        },
    });
    Add(world::SystemDesc{
        .Name = "runtime.camera_rig",
        .Stage = world::SystemStage::PostPhysics,
        .After = {"runtime.humanoid_post_physics"},
        .Reads = {"ThirdPersonCamera", "Name", "CharacterController", "RigidBody"},
        .Writes = {"Transform", "Camera"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (!IsWorldScene()) {
                return;
            }
            (void)Self->CameraRig.Step(
                Self->ActiveWorld,
                Self->Physics,
                Self->CurrentTick.Resolved.LookDelta,
                static_cast<f32>(Self->CurrentTick.EffectiveSimDt)
            );
            Self->ActiveWorld.SyncTransforms();
        },
    });

    // --- Anim ---
    Add(world::SystemDesc{
        .Name = "anim.step",
        .Stage = world::SystemStage::Anim,
        .Reads =
            {"Transform",
             "Camera",
             "SkeletalMesh",
             "SocketAttachment",
             "FootPlacement",
             "LookAtIk",
             "HandIk",
             "Expression"},
        .Writes = {"Animator", "AnimRuntime", "SpringBone"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (!IsWorldScene()) {
                return;
            }
            core::WorldPos64 ViewerPos{0.0, 0.0, 0.0};
            bool FoundViewer = false;
            Self->ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
                [&](world::EntityId /*CamEnt*/,
                    const world::TransformComponent& CamTransform,
                    const world::CameraComponent& CamComp) {
                    if (!FoundViewer || CamComp.Primary) {
                        ViewerPos = CamTransform.Position;
                        if (CamComp.Primary) {
                            FoundViewer = true;
                        }
                    }
                }
            );
            Self->Anim.SetViewerWorldPosition(ViewerPos);
            const world::EngineTuningParams& EngParams = Self->Tuning.GetEngineParams();
            Self->Anim.SetLodThrottleConfig(
                anim::AnimLodThrottleConfig{
                    .Enabled = EngParams.EnableAnimLodThrottling,
                    .HalfRateDistanceM = std::max(1.0f, EngParams.AnimLodHalfRateDistanceM),
                    .QuarterRateDistanceM =
                        std::max(EngParams.AnimLodHalfRateDistanceM + 1.0f, EngParams.AnimLodQuarterRateDistanceM),
                }
            );
            Self->Anim.Step(
                Self->ActiveWorld,
                Self->Assets,
                Self->Jobs,
                static_cast<f32>(Self->CurrentTick.EffectiveSimDt),
                Self->CurrentTick.UseDeterministicDt
            );
        },
    });

    // --- RenderSync (once per rendered frame) ---
    // Camera focus pull runs every rendered frame (also while the simulation is paused) so the
    // extraction below stays a read-only snapshot of world state.
    Add(world::SystemDesc{
        .Name = "runtime.camera_focus",
        .Stage = world::SystemStage::RenderSync,
        .Reads = {"Transform", "AnimRuntime"},
        .Writes = {"Camera"},
        .Run = [this, IsWorldScene](world::SystemContext& Ctx) {
            if (IsWorldScene()) {
                UpdateCameraFocus(static_cast<f32>(Ctx.DeltaSeconds));
            }
        },
    });
    Add(world::SystemDesc{
        .Name = "runtime.render_extract",
        .Stage = world::SystemStage::RenderSync,
        .After = {"runtime.camera_focus"},
        .Reads =
            {"Transform",
             "Camera",
             "StaticMesh",
             "SkeletalMesh",
             "DirectionalLight",
             "Environment",
             "PointLight",
             "SpotLight",
             "Ragdoll",
             "AnimRuntime",
             "FootPlacement"},
        .Run = [this, IsWorldScene](world::SystemContext& Ctx) {
            if (IsGraphicsActive()) {
                if (IsWorldScene()) {
                    const bool SyncAssets =
                        Self->Config.DeterministicClock && (Self->Config.Mode == RuntimeMode::Headless);
                    render::RenderScene Built = BuildWorldRenderScene({
                        .CommitMotionHistory = true,
                        .AgeDebugPrimitives = true,
                        .WaitForAssets = SyncAssets,
                    });
                    Built.DeltaSeconds = static_cast<f32>(Ctx.DeltaSeconds);
                    Self->RendererLayer->SetRenderScene(std::move(Built));
                } else {
                    Self->RendererLayer->SyncDemoScene(Ctx.FrameIndex, Ctx.SimTick, Self->Config.FixedTimestepSeconds);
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
