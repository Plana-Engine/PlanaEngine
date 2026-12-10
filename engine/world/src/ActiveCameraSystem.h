#pragma once

#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"

namespace plana::world {

using ActiveCameraWorld =
    SystemWorld<Reads<TransformComponent, CameraComponent, NameComponent>, Writes<ActiveCamera>>;

// world.select_active_camera: UpdateActiveCamera through a view (the ActiveCamera resource must exist).
void SelectActiveCameraSystem(ActiveCameraWorld& TargetWorld);

}  // namespace plana::world
