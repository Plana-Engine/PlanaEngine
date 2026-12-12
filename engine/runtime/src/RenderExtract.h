#pragma once

// runtime.render_extract: the world as the renderer draws it this frame (render::RenderScene), read through one view.

#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/render/MotionHistory.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemSchedulerFwd.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::runtime {

// The viewer camera (Runtime::SetViewerCameraEnabled): a free-fly view the runtime keeps apart from the world, so the
// scene file, the simulation, its hash and replays never see it. Runtime::Impl owns it.
struct ViewerCameraState {
    bool Enabled = false;
    // Pose taken from the drawn active camera since the scene opened. runtime.render_extract places it on the first
    // frame it is drawn; opening another scene clears it, reopening the same one (DevTools Stop) keeps it.
    bool Placed = false;
    std::string ScenePath;
    world::TransformComponent Pose;
    // How the free-fly controls move it (Runtime::ApplyFreeCameraInput).
    world::FreeFlyCameraComponent Controls;
    // Bumped each time it is placed, so the jump is a camera cut (render::RenderScene::CameraCutKey).
    u32 CutSerial = 0;
};

// The render extraction's engine service (plana/world/EngineService.h): what it reads that is not world state (the
// runtime's look stores, config, frame count, the renderer it hands the scene to) and the caches it keeps between
// frames (TAA motion history, color LUTs, models already reported). Runtime::Impl owns it; the references point into
// Runtime::Impl.
class RenderExtractor {
public:
    static constexpr std::string_view ServiceName = "RenderExtractor";

    struct Sources {
        const RuntimeConfig& Config;
        const platform::VirtualFileSystem& Vfs;
        const RuntimeStats& Stats;
        const platform::Platform& PlatformLayer;
        const std::unique_ptr<render::Renderer>& RendererLayer;
        const ToonTuningStore& ToonTuning;
        const PostProcessTuningStore& PostProcessTuning;
        const EnvironmentTuningStore& EnvironmentTuning;
        // Runtime::SetMaterialOverrides; replaced, never mutated in place.
        const std::shared_ptr<const render::MaterialOverrideMap>& MaterialOverrides;
        const bool& FreeCameraEnabled;
        // Placed (and only placed) by the extraction; flown by Runtime::ApplyFreeCameraInput.
        ViewerCameraState& ViewerCamera;
        // Look input the next tick will take (Runtime::Impl::PendingRigLook): the camera drawn between ticks turns by
        // it.
        const core::Vec2& PendingRigLook;
    };

    explicit RenderExtractor(const Sources& InSources)
        : From(InSources) {}

    [[nodiscard]] const Sources& GetSources() const noexcept {
        return From;
    }
    // The renderer is up: runtime.render_extract hands it a scene every frame.
    [[nodiscard]] bool IsGraphicsActive() const noexcept {
        return From.RendererLayer != nullptr && From.RendererLayer->IsInitialized();
    }
    // Frames on the deterministic headless clock wait for their assets, so every run draws the same.
    [[nodiscard]] bool WaitsForAssets() const noexcept {
        return From.Config.DeterministicClock && From.Config.Mode == RuntimeMode::Headless;
    }
    void SubmitToRenderer(render::RenderScene Scene) const {
        From.RendererLayer->SetRenderScene(std::move(Scene));
    }

    // Previous presented frame's transforms / palettes / morph weights for TAA motion vectors.
    render::MotionHistoryCache MotionHistory;
    RenderLookLutCache LookLutCache;
    // Skinned models already reported as drawn by a Mesh without a SkinnedMesh, so the error is logged once per model,
    // not every frame.
    std::unordered_set<std::string> ReportedUnskinnedModels;

private:
    Sources From;
};

// What the render extraction reads, and the debug draw buffer and asset loads it changes.
using RenderExtractWorld = world::SystemWorld<
    world::Reads<
        world::NameComponent,
        world::TransformComponent,
        world::ChildOfComponent,
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        world::GlobalTransformRuntimeComponent,
        world::CameraComponent,
        world::FreeFlyCameraComponent,
        gameplay::ThirdPersonCameraComponent,
        gameplay::ThirdPersonCameraRuntimeComponent,
        gameplay::FirstPersonCameraComponent,
        gameplay::FirstPersonCameraRuntimeComponent,
        gameplay::PlayerComponent,
        world::ProjectionComponent,
        world::ExposureComponent,
        world::DepthOfFieldComponent,
        world::DepthOfFieldRuntimeComponent,
        world::MeshComponent,
        world::MaterialOverrideComponent,
        anim::SkinnedMeshComponent,
        anim::LeaderPoseComponent,
        anim::SkinnedMeshRuntimeComponent,
        anim::AnimatorRuntimeComponent,
        anim::FootPlacementRuntimeComponent,
        world::DirectionalLightComponent,
        world::DirectionalLightRuntimeComponent,
        world::EnvironmentComponent,
        world::PointLightComponent,
        world::SpotLightComponent,
        world::DecalComponent,
        world::ReflectionProbeComponent,
        physics::ColliderComponent,
        physics::RigidBodyComponent,
        physics::RigidBodyRuntimeComponent,
        physics::CharacterControllerComponent,
        physics::CharacterControllerRuntimeComponent,
        physics::CharacterExternalControlComponent,
        physics::CharacterMoveInputComponent,
        physics::RagdollRuntimeComponent,
        world::FrameTime,
        world::ActiveCamera,
        RenderTuningParams,
        physics::PhysicsWorld,
        gameplay::CameraRigEngine,
        particles::ParticleSimulation>,
    world::Writes<world::DebugDrawBuffer, asset::AssetManager, RenderExtractor>>;

// The RenderScene of the world poses and active camera as they are (camera-relative): what runtime.render_extract
// hands the renderer, and Runtime::BuildWorldRenderScene for tools and tests.
[[nodiscard]] render::RenderScene ExtractRenderScene(RenderExtractWorld World, const RenderExtractOptions& Options);

// runtime.render_extract (RenderSync, last): the scene of this frame to the renderer; without a renderer only the
// debug draw ages.
[[nodiscard]] core::Result<void> AddRenderExtractSystems(world::SystemScheduler& Systems);

}  // namespace plana::runtime
