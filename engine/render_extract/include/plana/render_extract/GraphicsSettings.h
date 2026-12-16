#pragma once

// The render tuning a player's graphics quality (world::GraphicsSettingsResource) leaves the renderer.

#include "plana/core/Result.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/world/GraphicsSettings.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::render_extract {

// Developer itself at High; below that its costly values capped (shadow maps, local shadows, mesh LOD distance,
// screen reflections, GI probe updates).
[[nodiscard]] RenderTuningParams WithGraphicsQuality(RenderTuningParams Developer, world::GraphicsQuality Quality);

void RegisterGraphicsSettingsTypes(world::World& TargetWorld);
[[nodiscard]] core::Result<void> AddGraphicsSettingsSystems(world::SystemScheduler& Systems);

}  // namespace plana::render_extract
