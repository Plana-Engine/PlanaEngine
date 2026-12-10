// Engine systems registered on the SystemScheduler (AGENTS.md rule `scheduled-systems`): one SystemDescription per
// per-tick engine step.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <thread>
#include <vector>

#include "AudioSystems.h"
#include "CameraLensSystems.h"
#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsSystems.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/AudioClock.h"
#include "plana/world/ParticleSimulation.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/Time.h"
#include "plana/world/TimelineComponent.h"

namespace plana::runtime {

namespace {

// The tick's time and input and the frame's time: World resources the runtime sets from initialization on and
// replaces before every tick and frame (plana/world/Time.h).
const world::FixedTime& TickTime(const world::World& ActiveWorld) {
    const auto* const Time = ActiveWorld.TryGetResource<world::FixedTime>();
    PLANA_ASSERT(Time != nullptr, "FixedTime is set at runtime initialization");
    return *Time;
}

const gameplay::PlayerInputs& TickInput(const world::World& ActiveWorld) {
    const auto* const Input = ActiveWorld.TryGetResource<gameplay::PlayerInputs>();
    PLANA_ASSERT(Input != nullptr, "PlayerInputs is set at runtime initialization");
    return *Input;
}

const world::FrameTime& RenderedFrameTime(const world::World& ActiveWorld) {
    const auto* const Time = ActiveWorld.TryGetResource<world::FrameTime>();
    PLANA_ASSERT(Time != nullptr, "FrameTime is set at runtime initialization");
    return *Time;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool Runtime::RegisterEngineSystems() {
    (void)Self->Systems.RemoveSystemsWithPrefix("");
#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
    // Builds with asserts verify every system's declared Reads/Writes against the components it
    // actually touches. Violations: Inspect() systems.*.undeclared_access; tests/games/TestGameProjects.cpp
    // runs every shipped scene with the check on.
    Self->Systems.SetAccessCheckEnabled(true);
#endif
    bool AllAdded = true;
    const auto Add = [&](world::SystemDescription Description) {
        std::string Error;
        if (!Self->Systems.AddSystem(std::move(Description), Error)) {
            PLANA_LOG_ERROR(Runtime, "Engine system registration failed: {}", Error);
            AllAdded = false;
        }
    };
    gameplay::IGameModule* const Module = Self->Config.GameModule;

    // Module register functions: each adds its systems (with a stage only) and its engine services. The stage table
    // at the end orders every engine system.
    const auto AddModule = [&](bool Added, const std::string& Error) {
        if (!Added) {
            PLANA_LOG_ERROR(Runtime, "Engine system registration failed: {}", Error);
            AllAdded = false;
        }
    };
    {
        std::string Error;
        AddModule(AddAudioSystems(Self->Systems, Self->ActiveWorld, Self->Audio, Error), Error);
        AddModule(AddCameraLensSystems(Self->Systems, Error), Error);
        AddModule(physics::AddPhysicsSystems(Self->Systems, Self->ActiveWorld, Self->Physics, Error), Error);
        AddModule(world::AddParticleSystems(Self->Systems, Self->ActiveWorld, Self->Particles, Error), Error);
    }

    // --- Input (per fixed tick) ---
    // Timeline right after the clock: performer clip time, camera and sun for this tick, ahead of every anim.* and
    // camera system that reads them.
    Add(world::SystemDescription{
        .Name = "runtime.timeline",
        .Stage = world::SystemStage::Input,
        .Reads = world::Access<world::AudioClock, world::TimelineComponent, world::DirectionalLightComponent>(),
        .Writes = world::Access<
            world::TimelineRuntimeComponent,
            world::DirectionalLightRuntimeComponent,
            world::TransformComponent,
            world::CameraComponent,
            world::ProjectionComponent>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            StepTimelines();
        },
    });

    // --- PrePhysics ---
    Add(world::SystemDescription{
        .Name = "runtime.root_motion_handoff",
        .Stage = world::SystemStage::PrePhysics,
        .Reads = world::Access<anim::AnimatorComponent, physics::CharacterControllerComponent>(),
        .Writes = world::Access<world::TransformComponent, anim::AnimatorRuntimeComponent>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            HandOffRootMotionToPhysics(Self->ActiveWorld);
        },
    });
    Add(world::SystemDescription{
        .Name = "runtime.ragdoll_activation",
        .Stage = world::SystemStage::PrePhysics,
        .Reads = world::Access<
            world::TransformComponent,
            physics::CharacterControllerComponent,
            anim::SkinnedMeshComponent,
            anim::SkinnedMeshRuntimeComponent,
            anim::LeaderPoseComponent,
            anim::AnimatorRuntimeComponent>(),
        .Writes = world::Access<
            physics::RagdollComponent,
            physics::RagdollRuntimeComponent,
            physics::CharacterControllerRuntimeComponent>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            ActivateRequestedRagdolls(Self->ActiveWorld, Self->Physics);
        },
    });
    // Sync point between the game's PrePhysics systems (GameSystemRegistrar runs them before it) and physics: prefabs a
    // game spawned this tick are in before physics.sync_from_world makes their bodies, so they move this tick.
    Add(world::SystemDescription{
        .Name = "world.apply_commands",
        .Stage = world::SystemStage::PrePhysics,
        .Run = [this](world::SystemContext& /*Context*/) {
            Self->ActiveWorld.ApplyCommands();
        },
    });
    Add(world::SystemDescription{
        .Name = "physics.sync_from_world",
        .Stage = world::SystemStage::PrePhysics,
        .Reads = world::Access<
            world::TransformComponent,
            physics::RigidBodyComponent,
            physics::LockedAxesComponent,
            physics::ColliderComponent,
            physics::CharacterControllerComponent,
            physics::CharacterExternalControlComponent,
            physics::RagdollComponent,
            world::FixedTime>(),
        .Writes = world::Access<
            world::TransformComponent,
            physics::RigidBodyRuntimeComponent,
            physics::CharacterControllerRuntimeComponent,
            physics::RagdollRuntimeComponent>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            Self->Physics.SyncFromWorld(Self->ActiveWorld, TickTime(Self->ActiveWorld).DeltaSec);
        },
    });

    // --- Physics ---
    Add(world::SystemDescription{
        .Name = "physics.step",
        .Stage = world::SystemStage::Physics,
        .Reads = world::Access<
            physics::CharacterControllerComponent,
            physics::CharacterMoveInputComponent,
            physics::CharacterExternalControlComponent,
            physics::RagdollComponent,
            world::FixedTime>(),
        .Writes = world::Access<
            physics::CharacterControllerRuntimeComponent,
            physics::RagdollRuntimeComponent,
            physics::CollisionMessage>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            if (const world::FixedTime& Time = TickTime(Self->ActiveWorld); !Time.IsPaused()) {
                Self->Physics.Step(Self->ActiveWorld, Time.DeltaSec);
            }
        },
    });

    // --- TransformSync ---
    Add(world::SystemDescription{
        .Name = "world.sync_transforms",
        .Stage = world::SystemStage::TransformSync,
        .Reads = world::Access<
            world::TransformComponent,
            world::ChildOfComponent,
            world::BoneSocketRuntimeComponent,
            world::VisibilityComponent>(),
        .Writes = world::Access<world::GlobalTransformComponent, world::GlobalVisibilityComponent>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            Self->ActiveWorld.SyncTransforms();
        },
    });

    // --- PostPhysics ---
    Add(world::SystemDescription{
        .Name = "runtime.humanoid_post_physics",
        .Stage = world::SystemStage::PostPhysics,
        .Reads = world::Access<
            physics::CharacterControllerComponent,
            physics::CharacterMoveInputComponent,
            physics::CharacterExternalControlComponent,
            physics::CharacterControllerRuntimeComponent,
            physics::RagdollComponent,
            physics::RagdollRuntimeComponent,
            anim::SkinnedMeshComponent,
            anim::SkinnedMeshRuntimeComponent,
            anim::LeaderPoseComponent,
            world::GlobalTransformComponent,
            world::GlobalVisibilityComponent,
            anim::AnimatorComponent,
            anim::FootPlacementComponent,
            world::FixedTime>(),
        .Writes = world::Access<
            world::TransformComponent,
            anim::AnimatorRuntimeComponent,
            anim::FootPlacementRuntimeComponent,
            anim::CrouchPoseComponent>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            SyncPostPhysicsHumanoidState(
                Self->ActiveWorld,
                Self->Physics,
                Self->Animation,
                Self->Assets,
                static_cast<f32>(TickTime(Self->ActiveWorld).DeltaSec),
                TickTime(Self->ActiveWorld).Deterministic,
                Self->RenderTuning.GetParams().DrawHumanoidSkeleton
            );
        },
    });
    Add(world::SystemDescription{
        .Name = "runtime.camera_rig",
        .Stage = world::SystemStage::PostPhysics,
        .Reads = world::Access<
            world::ChildOfComponent,
            world::BoneSocketRuntimeComponent,
            world::VisibilityComponent,
            gameplay::ThirdPersonCameraComponent,
            gameplay::FirstPersonCameraComponent,
            world::NameComponent,
            physics::CharacterControllerRuntimeComponent,
            physics::RigidBodyRuntimeComponent,
            gameplay::PlayerComponent,
            world::FixedTime,
            gameplay::PlayerInputs>(),
        .Writes = world::Access<
            world::TransformComponent,
            world::CameraComponent,
            world::ProjectionComponent,
            world::GlobalTransformComponent,
            world::GlobalVisibilityComponent,
            gameplay::ThirdPersonCameraRuntimeComponent,
            gameplay::FirstPersonCameraRuntimeComponent>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            (void)Self->CameraRig.Step(
                Self->ActiveWorld,
                Self->Physics,
                TickInput(Self->ActiveWorld),
                static_cast<f32>(TickTime(Self->ActiveWorld).DeltaSec)
            );
            Self->ActiveWorld.SyncTransforms();
        },
    });

    // --- Animation ---
    // One system per AnimationStage, in AnimationStageOrder (AnimationEngine.h). Every stage after prepare reads the
    // components of the entities prepare picked.
    const world::SystemAccess AnimationItemReads = world::Access<
        anim::SkinnedMeshComponent,
        anim::LeaderPoseComponent,
        world::GlobalVisibilityComponent,
        anim::AnimatorComponent,
        anim::AnimationClipPlayerComponent,
        anim::AnimationGraphPlayerComponent,
        anim::FootPlacementComponent,
        anim::FootPlacementRuntimeComponent,
        anim::FootLockComponent,
        anim::LocomotionLeanComponent,
        anim::StrideWarpingComponent,
        anim::LandingAbsorptionComponent,
        anim::CrouchPoseComponent,
        anim::LookAtIkComponent,
        anim::HandIkComponent,
        anim::ExpressionComponent,
        anim::SpringBoneComponent,
        world::FixedTime>();
    const auto RunAnimationStage = [this](anim::AnimationStage Stage) {
        Self->Animation.RunStage(
            Stage,
            Self->ActiveWorld,
            Self->Assets,
            Self->Jobs,
            static_cast<f32>(TickTime(Self->ActiveWorld).DeltaSec),
            TickTime(Self->ActiveWorld).Deterministic
        );
    };
    for (const anim::AnimationStageSystem& Stage : anim::AnimationStageOrder) {
        world::SystemDescription Description{
            .Name = std::string(Stage.SystemName),
            .Stage = world::SystemStage::Animation,
            .Reads = AnimationItemReads,
            .Writes = world::Access<
                anim::AnimatorRuntimeComponent,
                anim::SkinnedMeshRuntimeComponent,
                anim::SpringBoneRuntimeComponent,
                world::BoneSocketRuntimeComponent>(),
        };
        switch (Stage.Stage) {
            case anim::AnimationStage::Prepare:
                Description.Reads = Description.Reads.With(
                    world::Access<
                        world::TransformComponent,
                        world::GlobalTransformComponent,
                        world::ActiveCamera,
                        world::BoneSocketComponent,
                        world::ChildOfComponent>()
                );
                Description.Run = [this, RunAnimationStage](world::SystemContext& /*Context*/) {
                    core::WorldPosition64 ViewerPosition{0.0, 0.0, 0.0};
                    const world::World& ReadWorld = Self->ActiveWorld;
                    const auto* CameraTransform =
                        ReadWorld.TryGet<world::GlobalTransformComponent>(world::ActiveCameraOf(ReadWorld));
                    if (CameraTransform != nullptr) {
                        ViewerPosition = CameraTransform->Position;
                    }
                    Self->Animation.SetViewerWorldPosition(ViewerPosition);
                    const world::EngineTuningParams& EngParams = Self->EngineTuning.GetParams();
                    Self->Animation.SetLodThrottleConfig(
                        anim::AnimationLodThrottleConfig{
                            .Enabled = EngParams.EnableAnimationLodThrottling,
                            .HalfRateDistanceM = EngParams.AnimationLodHalfRateDistanceM,
                            .QuarterRateDistanceM = std::max(
                                EngParams.AnimationLodHalfRateDistanceM + 1.0f,
                                EngParams.AnimationLodQuarterRateDistanceM
                            ),
                        }
                    );
                    RunAnimationStage(anim::AnimationStage::Prepare);
                };
                break;
            case anim::AnimationStage::Finish:
                // Morphs, the tick's notifies, then where each bone socket's bone is (and the world poses again).
                Description.Reads = Description.Reads.With(
                    world::Access<
                        world::TransformComponent,
                        world::BoneSocketComponent,
                        world::ChildOfComponent,
                        world::VisibilityComponent>()
                );
                Description.Writes = Description.Writes.With(
                    world::Access<
                        world::GlobalTransformComponent,
                        world::GlobalVisibilityComponent,
                        anim::AnimationNotifyMessage>()
                );
                Description.Run = [RunAnimationStage](world::SystemContext& /*Context*/) {
                    RunAnimationStage(anim::AnimationStage::Finish);
                };
                break;
            case anim::AnimationStage::State:
            case anim::AnimationStage::Trajectory:
            case anim::AnimationStage::MotionMatching:
            case anim::AnimationStage::Pose:
            case anim::AnimationStage::Adjust:
            case anim::AnimationStage::SpringBone:
                Description.Run = [RunAnimationStage, Which = Stage.Stage](world::SystemContext& /*Context*/) {
                    RunAnimationStage(Which);
                };
                break;
        }
        Add(std::move(Description));
    }

    // --- RenderSync (once per rendered frame) ---
    // Camera focus pull runs every rendered frame (also while the simulation is paused) so the
    // extraction below stays a read-only snapshot of world state.
    Add(world::SystemDescription{
        .Name = "runtime.camera_focus",
        .Stage = world::SystemStage::RenderSync,
        .Reads = world::Access<
            world::GlobalTransformComponent,
            world::CameraComponent,
            world::DepthOfFieldComponent,
            anim::SkinnedMeshComponent,
            anim::SkinnedMeshRuntimeComponent,
            anim::LeaderPoseComponent,
            anim::AnimatorRuntimeComponent,
            world::FrameTime>(),
        .Writes = world::Access<world::DepthOfFieldRuntimeComponent>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            UpdateCameraFocus(static_cast<f32>(RenderedFrameTime(Self->ActiveWorld).DeltaSec));
        },
    });
    // Particles are a visual-only cache (AGENTS.md rule `multiplayer-ready`): they advance per rendered frame in game
    // time, taking the live counts the renderer read back.
    Add(world::SystemDescription{
        .Name = "world.particle_frame",
        .Stage = world::SystemStage::RenderSync,
        .Reads = world::Access<world::FrameTime>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            if (IsGraphicsActive()) {
                std::vector<world::ParticleLiveCount> Counts;
                for (const render::RenderParticleLiveCount& Count : Self->RendererLayer->GetParticleLiveCounts()) {
                    Counts.push_back(world::ParticleLiveCount{.RenderKey = Count.Key, .LiveParticles = Count.Live});
                }
                Self->Particles.SetLiveParticleCounts(Counts);
            }
            Self->Particles.AdvanceFrame(static_cast<f32>(RenderedFrameTime(Self->ActiveWorld).GameDeltaSec));
        },
    });
    Add(world::SystemDescription{
        .Name = "runtime.render_extract",
        .Stage = world::SystemStage::RenderSync,
        .Reads = world::Access<
            world::TransformComponent,
            world::ChildOfComponent,
            world::BoneSocketRuntimeComponent,
            world::GlobalTransformComponent,
            world::GlobalTransformRuntimeComponent,
            world::CameraComponent,
            world::FreeFlyCameraComponent,
            gameplay::ThirdPersonCameraComponent,
            gameplay::ThirdPersonCameraRuntimeComponent,
            gameplay::FirstPersonCameraComponent,
            gameplay::FirstPersonCameraRuntimeComponent,
            world::ProjectionComponent,
            world::ExposureComponent,
            world::DepthOfFieldComponent,
            world::DepthOfFieldRuntimeComponent,
            world::MeshComponent,
            world::MaterialOverrideComponent,
            world::VisibilityComponent,
            anim::SkinnedMeshComponent,
            anim::LeaderPoseComponent,
            world::DirectionalLightComponent,
            world::DirectionalLightRuntimeComponent,
            world::EnvironmentComponent,
            world::PointLightComponent,
            world::SpotLightComponent,
            world::ReflectionProbeComponent,
            physics::RagdollRuntimeComponent,
            anim::SkinnedMeshRuntimeComponent,
            anim::AnimatorRuntimeComponent,
            anim::FootPlacementRuntimeComponent,
            world::FrameTime>(),
        .Writes =
            world::Access<world::GlobalTransformComponent, world::GlobalVisibilityComponent, world::ActiveCamera>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            if (IsGraphicsActive()) {
                const bool SyncAssets = Self->Config.DeterministicClock && (Self->Config.Mode == RuntimeMode::Headless);
                render::RenderScene Built = BuildWorldRenderScene({
                    .CommitMotionHistory = true,
                    .AgeDebugPrimitives = true,
                    .WaitForAssets = SyncAssets,
                    .InterpolateBetweenTicks = true,
                });
                Built.DeltaSec = static_cast<f32>(RenderedFrameTime(Self->ActiveWorld).DeltaSec);
                Self->RendererLayer->SetRenderScene(std::move(Built));
            } else {
                Self->ActiveWorld.SyncTransforms();
                Self->ActiveWorld.GetDebugDraw().EndFrame();
            }
        },
    });

    // The stage table: every engine system in run order, stages in SystemStage order (the full schedule, game systems
    // included, is subsystem_inspect "systems").
    std::vector<std::string> EngineOrder = {
        // Input: the clock first (audio mixed and time advanced before anything reads it), then the timeline (performer
        // clip time, camera and sun for this tick, ahead of every anim.* and camera system that reads them).
        "audio.update",
        "runtime.timeline",
        "runtime.camera_lens",
        // PrePhysics: world.apply_commands is the sync point between the game's PrePhysics systems and physics:
        // prefabs a game spawned this tick are in before physics.sync_from_world makes their bodies.
        "runtime.root_motion_handoff",
        "runtime.ragdoll_activation",
        "world.apply_commands",
        "physics.sync_from_world",
        "physics.step",
        "physics.sync_to_world",
        "world.sync_transforms",
        "runtime.humanoid_post_physics",
        "runtime.camera_rig",
    };
    // Animation: one system per AnimationStage, then particles, once game systems have sent their play and burst
    // requests and every emitter transform is final.
    for (const anim::AnimationStageSystem& Stage : anim::AnimationStageOrder) {
        EngineOrder.emplace_back(Stage.SystemName);
    }
    EngineOrder.insert(
        EngineOrder.end(),
        {"world.particles", "runtime.camera_focus", "world.particle_frame", "runtime.render_extract"}
    );
    Self->Systems.SetEngineOrder(std::move(EngineOrder));

    // Game systems reach physics queries through the GamePhysics service (GameSystemRegistrar).
    if (Module != nullptr) {
        Self->ActiveWorld.SetService(Self->GamePhysicsService);
    } else {
        (void)Self->ActiveWorld.RemoveResource<gameplay::GamePhysics>();
    }
    if (AllAdded && Module != nullptr) {
        std::string ModuleError;
        gameplay::GameSystemRegistrar Registrar(Self->Systems, std::format("{}.", Module->GetName()));
        if (!Module->OnRegisterSystems(Registrar, ModuleError)) {
            PLANA_LOG_ERROR(Runtime, "GameModule '{}' failed OnRegisterSystems: {}", Module->GetName(), ModuleError);
            AllAdded = false;
        }
    }

    std::string BuildError;
    if (!AllAdded || !Self->Systems.Build(BuildError)) {
        PLANA_LOG_ERROR(Runtime, "Engine system schedule is invalid: {}", BuildError);
        return false;
    }
    return true;
}

}  // namespace plana::runtime
