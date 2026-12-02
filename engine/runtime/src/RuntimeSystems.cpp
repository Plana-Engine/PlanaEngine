// Engine systems registered on the SystemScheduler (AGENTS.md rule 18): one SystemDesc per per-tick engine step.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <nlohmann/json.hpp>
#include <thread>

#include "HumanoidRuntimeBridge.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

bool Runtime::RegisterEngineSystems() {
    (void)Systems.RemoveSystemsWithPrefix("");
    bool AllAdded = true;
    const auto Add = [&](world::SystemDesc Desc) {
        std::string Error;
        if (!Systems.AddSystem(std::move(Desc), Error)) {
            PLANA_LOG_ERROR("Runtime", "Engine system registration failed: {}", Error);
            AllAdded = false;
        }
    };
    const auto IsWorldScene = [this]() noexcept {
        return Config.DemoScene == render::DemoSceneKind::WorldScene;
    };
    gameplay::IGameModule* const Module = Config.GameModule;

    // --- Input (per fixed tick) ---
    Add(world::SystemDesc{
        .Name = "runtime.player_character_input",
        .Stage = world::SystemStage::Input,
        .Writes = {"CharacterControllerComponent"},
        .Run = [this, Module, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (!IsWorldScene() || (Module != nullptr && Module->HandlesCharacterInput())) {
                return;
            }
            const platform::ResolvedInputActions& Resolved = CurrentTick.Resolved;
            ActiveWorld.EachDeterministic<physics::CharacterControllerComponent>(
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
        .Reads = {"AnimatorComponent"},
        .Writes = {"CharacterControllerComponent"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene()) {
                HandOffRootMotionToPhysics(ActiveWorld, Anim);
            }
        },
    });
    Add(world::SystemDesc{
        .Name = "runtime.ragdoll_impact_triggers",
        .Stage = world::SystemStage::PrePhysics,
        .After = {"runtime.root_motion_handoff"},
        .Writes = {"RagdollComponent"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene()) {
                EvaluateHighImpactRagdollTriggers(ActiveWorld, Physics, Anim);
            }
        },
    });
    Add(world::SystemDesc{
        .Name = "physics.sync_from_world",
        .Stage = world::SystemStage::PrePhysics,
        .After = {"runtime.ragdoll_impact_triggers"},
        .Reads = {"TransformComponent", "RigidBodyComponent", "CharacterControllerComponent", "VehicleComponent"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene()) {
                Physics.SyncFromWorld(ActiveWorld, CurrentTick.EffectiveSimDt);
            }
        },
    });

    // --- Physics ---
    Add(world::SystemDesc{
        .Name = "world.step_simulation",
        .Stage = world::SystemStage::Physics,
        .Reads = {"KinematicMotionComponent"},
        .Writes = {"TransformComponent"},
        .Run = [this](world::SystemContext& /*Ctx*/) {
            ActiveWorld.StepSimulation(Config.FixedTimestepSeconds, CurrentTick.SimSpeed);
        },
    });
    Add(world::SystemDesc{
        .Name = "physics.step",
        .Stage = world::SystemStage::Physics,
        .After = {"world.step_simulation"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene() && CurrentTick.EffectiveSimDt > 0.0) {
                Physics.Step(ActiveWorld, CurrentTick.EffectiveSimDt);
            }
        },
    });

    // --- TransformSync ---
    Add(world::SystemDesc{
        .Name = "physics.sync_to_world",
        .Stage = world::SystemStage::TransformSync,
        .Writes = {"TransformComponent", "CharacterControllerComponent", "VehicleComponent"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (IsWorldScene()) {
                Physics.SyncToWorld(ActiveWorld);
            }
        },
    });
    Add(world::SystemDesc{
        .Name = "world.sync_transforms",
        .Stage = world::SystemStage::TransformSync,
        .After = {"physics.sync_to_world"},
        .Writes = {"TransformComponent"},
        .Run = [this](world::SystemContext& /*Ctx*/) {
            ActiveWorld.SyncTransforms();
        },
    });

    // --- PostPhysics ---
    Add(world::SystemDesc{
        .Name = "runtime.humanoid_post_physics",
        .Stage = world::SystemStage::PostPhysics,
        .Writes = {"TransformComponent", "AnimatorComponent"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (!IsWorldScene()) {
                return;
            }
            SyncPostPhysicsHumanoidState(
                ActiveWorld,
                Physics,
                Anim,
                Assets,
                static_cast<f32>(CurrentTick.EffectiveSimDt),
                CurrentTick.UseDeterministicDt,
                Tuning.GetEngineParams().DrawHumanoidSkeleton
            );
        },
    });
    Add(world::SystemDesc{
        .Name = "runtime.camera_rig",
        .Stage = world::SystemStage::PostPhysics,
        .After = {"runtime.humanoid_post_physics"},
        .Reads = {"ThirdPersonCameraComponent"},
        .Writes = {"TransformComponent", "CameraComponent"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (!IsWorldScene()) {
                return;
            }
            (void)CameraRig.Step(
                ActiveWorld,
                Physics,
                CurrentTick.Resolved.LookDelta,
                static_cast<f32>(CurrentTick.EffectiveSimDt)
            );
            ActiveWorld.SyncTransforms();
        },
    });

    // --- Anim ---
    Add(world::SystemDesc{
        .Name = "anim.step",
        .Stage = world::SystemStage::Anim,
        .Reads = {"TransformComponent", "CameraComponent"},
        .Writes = {"AnimatorComponent"},
        .Run = [this, IsWorldScene](world::SystemContext& /*Ctx*/) {
            if (!IsWorldScene()) {
                return;
            }
            core::WorldPos64 ViewerPos{0.0, 0.0, 0.0};
            bool FoundViewer = false;
            ActiveWorld.EachDeterministic<world::TransformComponent, world::CameraComponent>(
                [&](world::EntityId /*CamEnt*/,
                    const world::TransformComponent& CamTrans,
                    const world::CameraComponent& CamComp) {
                    if (!FoundViewer || CamComp.Primary) {
                        ViewerPos = CamTrans.Position;
                        if (CamComp.Primary) {
                            FoundViewer = true;
                        }
                    }
                }
            );
            Anim.SetViewerWorldPosition(ViewerPos);
            const world::EngineTuningParams& EngParams = Tuning.GetEngineParams();
            Anim.SetLodThrottleConfig(
                anim::AnimLodThrottleConfig{
                    .Enabled = EngParams.EnableAnimLodThrottling,
                    .HalfRateDistanceM = std::max(1.0f, EngParams.AnimLodHalfRateDistanceM),
                    .QuarterRateDistanceM =
                        std::max(EngParams.AnimLodHalfRateDistanceM + 1.0f, EngParams.AnimLodQuarterRateDistanceM),
                }
            );
            Anim.Step(
                ActiveWorld,
                Assets,
                Jobs,
                static_cast<f32>(CurrentTick.EffectiveSimDt),
                CurrentTick.UseDeterministicDt
            );
        },
    });

    // --- RenderSync (once per rendered frame) ---
    // Camera focus pull runs every rendered frame (also while the simulation is paused) so the
    // extraction below stays a read-only snapshot of world state.
    Add(world::SystemDesc{
        .Name = "runtime.camera_focus",
        .Stage = world::SystemStage::RenderSync,
        .Writes = {"CameraComponent"},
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
        .Reads = {"TransformComponent", "CameraComponent", "StaticMeshComponent", "SkeletalMeshComponent"},
        .Run = [this, IsWorldScene](world::SystemContext& Ctx) {
            if (IsGraphicsActive()) {
                if (IsWorldScene()) {
                    const bool SyncAssets = Config.DeterministicClock && (Config.Mode == RuntimeMode::Headless);
                    render::RenderScene Built = BuildWorldRenderScene(true, SyncAssets);
                    Built.DeltaSeconds = static_cast<f32>(Ctx.DeltaSeconds);
                    RendererLayer->SetRenderScene(std::move(Built));
                } else {
                    RendererLayer->SyncDemoScene(Ctx.FrameIndex, Ctx.SimTick, Config.FixedTimestepSeconds);
                }
            } else if (IsWorldScene()) {
                ActiveWorld.SyncTransforms();
                ActiveWorld.GetDebugDraw().EndFrame();
            }
        },
    });

    // Game systems receive the service view and the current tick as World resources (MakeGameSystemRun).
    (void)ActiveWorld.RemoveResource<gameplay::GameStepInfo>();
    if (Module != nullptr) {
        ActiveWorld.SetResource(MakeGameContext());
    } else {
        (void)ActiveWorld.RemoveResource<gameplay::GameModuleContext>();
    }
    if (AllAdded && Module != nullptr) {
        std::string ModuleError;
        if (!Module->OnRegisterSystems(Systems, ModuleError)) {
            PLANA_LOG_ERROR("Runtime", "GameModule '{}' failed OnRegisterSystems: {}", Module->GetName(), ModuleError);
            AllAdded = false;
        }
    }

    std::string BuildError;
    if (!AllAdded || !Systems.Build(BuildError)) {
        PLANA_LOG_ERROR("Runtime", "Engine system schedule is invalid: {}", BuildError);
        return false;
    }
    return true;
}

}  // namespace plana::runtime
