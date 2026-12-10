#include "CameraLensSystems.h"

#include <vector>

#include "LookTuningServices.h"
#include "RuntimeWriteKey.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::runtime {

namespace {

using CameraLensWorld =
    world::SystemWorld<world::Reads<world::DepthOfFieldComponent>, world::Writes<world::DepthOfFieldRuntimeComponent>>;

void MatchCameraLenses(CameraLensWorld& World) {
    World.MatchRuntimeComponents<world::DepthOfFieldRuntimeComponent>();
}

using CameraFocusWorld = world::SystemWorld<
    world::Reads<
        world::GlobalTransformComponent,
        world::CameraComponent,
        world::DepthOfFieldComponent,
        anim::SkinnedMeshRuntimeComponent,
        anim::LeaderPoseComponent,
        world::FrameTime,
        ToonTuningService>,
    world::Writes<world::DepthOfFieldRuntimeComponent>>;

// Runs every rendered frame (also while the simulation is paused), so runtime.render_extract stays a read-only
// snapshot. runtime.camera_lens adds and removes the DepthOfFieldRuntime components in the fixed tick (a per-frame
// stage may not); an entity given DepthOfField since then gets its focus from the next frame after a tick.
void UpdateCameraFocus(CameraFocusWorld& World) {
    const f32 DeltaSec = static_cast<f32>(World.GetResource<world::FrameTime>().DeltaSec);
    const f32 FaceCenterHeightM =
        World.GetResource<ToonTuningService>().Store->GetProfile({}).Shading.FaceCenterHeightM;
    World.Each<world::DepthOfFieldComponent, world::GlobalTransformComponent, world::DepthOfFieldRuntimeComponent>(
        [&](world::EntityId Entity,
            const world::DepthOfFieldComponent& Lens,
            const world::GlobalTransformComponent& Transform,
            world::DepthOfFieldRuntimeComponent& Focus) {
            const auto* Camera = World.TryGet<world::CameraComponent>(Entity);
            const u32 CutSerial = Camera != nullptr ? Camera->CutSerial : 0u;
            f32 Desired = Lens.FocusDistanceM;
            const bool TracksTarget = Lens.FocusTarget.IsSet();
            if (TracksTarget) {
                (void)ComputeCameraFocusTargetDistance(World, Transform, Lens, FaceCenterHeightM, Desired);
            }
            const bool Snap = !TracksTarget || Focus.FocusDistanceM <= 0.0f || Lens.FocusSmoothingPerSec <= 0.0f ||
                !std::isfinite(Focus.FocusDistanceM) || Focus.CutSerial != CutSerial;
            if (Snap) {
                Focus.FocusDistanceM = Desired;
            } else {
                const f32 Blend = 1.0f - std::exp(-Lens.FocusSmoothingPerSec * std::clamp(DeltaSec, 0.0f, 0.25f));
                Focus.FocusDistanceM += (Desired - Focus.FocusDistanceM) * Blend;
            }
            Focus.CutSerial = CutSerial;
        }
    );
}

}  // namespace

bool AddCameraLensSystems(world::SystemScheduler& Systems, std::string& OutError) {
    return Systems.AddSystem(
               world::MakeSystem(
                   {.Name = "runtime.camera_lens", .Stage = world::SystemStage::Input},
                   &MatchCameraLenses,
                   RuntimeWrite
               ),
               OutError
           ) &&
        Systems.AddSystem(
            world::MakeSystem(
                {.Name = "runtime.camera_focus", .Stage = world::SystemStage::RenderSync},
                &UpdateCameraFocus,
                RuntimeWrite
            ),
            OutError
        );
}

}  // namespace plana::runtime
