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
#include "TimelineSystems.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationSystems.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/CameraRigSystems.h"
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
#include "plana/world/Components.h"
#include "plana/world/ParticleSimulation.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/Time.h"
#include "plana/world/TimelineComponent.h"
#include "plana/world/WorldSystems.h"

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
    // Services several modules' systems use.
    Self->ActiveWorld.SetService(Self->Assets);
    Self->ActiveWorld.SetService(Self->Jobs);
    Self->ActiveWorld.SetService(Self->EngineTuningService);
    Self->ActiveWorld.SetService(Self->RenderTuningService);
    Self->ActiveWorld.SetService(Self->ToonTuningService);
    {
        std::string Error;
        AddModule(world::AddWorldSystems(Self->Systems, Error), Error);
        AddModule(AddAudioSystems(Self->Systems, Self->ActiveWorld, Self->Audio, Error), Error);
        AddModule(AddCameraLensSystems(Self->Systems, Error), Error);
        AddModule(AddTimelineSystems(Self->Systems, Self->ActiveWorld, Self->Timelines, Error), Error);
        AddModule(physics::AddPhysicsSystems(Self->Systems, Self->ActiveWorld, Self->Physics, Error), Error);
        AddModule(gameplay::AddCameraRigSystems(Self->Systems, Self->ActiveWorld, Self->CameraRig, Error), Error);
        AddModule(anim::AddAnimationSystems(Self->Systems, Self->ActiveWorld, Self->Animation, Error), Error);
        AddModule(AddHumanoidSystems(Self->Systems, Error), Error);
        AddModule(world::AddParticleSystems(Self->Systems, Self->ActiveWorld, Self->Particles, Error), Error);
    }

    // --- RenderSync (once per rendered frame) ---
    // Camera focus pull runs every rendered frame (also while the simulation is paused) so the
    // extraction below stays a read-only snapshot of world state.
    Add(world::SystemDescription{
        .Name = "runtime.render_extract",
        .Stage = world::SystemStage::RenderSync,
        .Reads = world::Access<
            world::TransformComponent,
            world::ChildOfComponent,
            world::BoneSocketRuntimeComponent,
            world::GlobalTransformComponent,
            world::GlobalVisibilityComponent,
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
            world::FrameTime,
            world::ActiveCamera>(),
        .Run = [this](world::SystemContext& /*Context*/) {
            if (IsGraphicsActive()) {
                const bool SyncAssets = Self->Config.DeterministicClock && (Self->Config.Mode == RuntimeMode::Headless);
                render::RenderScene Built = ExtractWorldRenderScene({
                    .CommitMotionHistory = true,
                    .AgeDebugPrimitives = true,
                    .WaitForAssets = SyncAssets,
                    .InterpolateBetweenTicks = true,
                });
                Built.DeltaSec = static_cast<f32>(RenderedFrameTime(Self->ActiveWorld).DeltaSec);
                Self->RendererLayer->SetRenderScene(std::move(Built));
            } else {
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
        "anim.ragdoll_pose",
        "gameplay.camera_rig",
        "world.sync_camera_transforms",
    };
    // Animation: one system per AnimationStage, the world poses of bone socket children, then particles, once game
    // systems have sent their play and burst requests and every emitter transform is final.
    for (const anim::AnimationStageSystem& Stage : anim::AnimationStageOrder) {
        EngineOrder.emplace_back(Stage.SystemName);
    }
    EngineOrder.emplace_back("world.sync_animated_transforms");
    EngineOrder.insert(
        EngineOrder.end(),
        {"world.particles",
         "world.sync_frame_transforms",
         "world.select_active_camera",
         "runtime.camera_focus",
         "world.particle_frame",
         "runtime.render_extract"}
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
