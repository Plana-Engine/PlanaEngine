#pragma once

#include "plana/core/Result.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/world/GraphicsSettings.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::render_extract {

[[nodiscard]] RenderTuningParams WithGraphicsQuality(RenderTuningParams Developer, world::GraphicsQuality Quality);

void RegisterGraphicsSettingsTypes(world::World& TargetWorld);
[[nodiscard]] core::Result<void> AddGraphicsSettingsSystems(world::SystemScheduler& Systems);

}  // namespace plana::render_extract
