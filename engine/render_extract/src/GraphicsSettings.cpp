#include "plana/render_extract/GraphicsSettings.h"

#include <algorithm>
#include <vector>

#include "RenderExtractWriteKey.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::render_extract {

namespace {

struct QualityCaps {
    bool RayTracedSunShadows = false;
    i32 SunShadowMapResolution = 0;
    i32 LocalShadowMaxLights = 0;
    i32 LocalShadowAtlasResolution = 0;
    f32 MeshLodDistanceScale = 0.0f;
    render::ScreenReflectionQuality ScreenReflectionQuality = render::ScreenReflectionQuality::Off;
    u32 GiProbesPerFrame = 0;
};

constexpr QualityCaps LowCaps{
    .RayTracedSunShadows = false,
    .SunShadowMapResolution = 1024,
    .LocalShadowMaxLights = 2,
    .LocalShadowAtlasResolution = 1024,
    .MeshLodDistanceScale = 0.5f,
    .ScreenReflectionQuality = render::ScreenReflectionQuality::Off,
    .GiProbesPerFrame = 512,
};

constexpr QualityCaps MediumCaps{
    .RayTracedSunShadows = true,
    .SunShadowMapResolution = 2048,
    .LocalShadowMaxLights = 4,
    .LocalShadowAtlasResolution = 2048,
    .MeshLodDistanceScale = 0.75f,
    .ScreenReflectionQuality = render::ScreenReflectionQuality::Low,
    .GiProbesPerFrame = 1024,
};

RenderTuningParams Capped(RenderTuningParams Params, const QualityCaps& Caps) {
    Params.RayTracedSunShadows = Params.RayTracedSunShadows && Caps.RayTracedSunShadows;
    Params.SunShadowMapResolution = std::min(Params.SunShadowMapResolution, Caps.SunShadowMapResolution);
    Params.LocalShadowMaxLights = std::min(Params.LocalShadowMaxLights, Caps.LocalShadowMaxLights);
    Params.LocalShadowAtlasResolution = std::min(Params.LocalShadowAtlasResolution, Caps.LocalShadowAtlasResolution);
    Params.MeshLodDistanceScale = std::min(Params.MeshLodDistanceScale, Caps.MeshLodDistanceScale);
    Params.ScreenReflection.Quality = std::min(Params.ScreenReflection.Quality, Caps.ScreenReflectionQuality);
    Params.Gi.ProbesPerFrame = std::min(Params.Gi.ProbesPerFrame, Caps.GiProbesPerFrame);
    return Params;
}

using GraphicsSettingsWorld = world::SystemWorld<
    world::Reads<>,
    world::Writes<world::GraphicsSettingsResource>,
    world::Sends<>,
    world::Takes<world::GraphicsSettingsRequest>>;

void TakeGraphicsSettings(GraphicsSettingsWorld& World) {
    const std::vector<world::GraphicsSettingsRequest> Requests = World.TakeRequests<world::GraphicsSettingsRequest>();
    if (!Requests.empty()) {
        World.GetResource<world::GraphicsSettingsResource>().Quality = Requests.back().Quality;
    }
}

}  // namespace

RenderTuningParams WithGraphicsQuality(RenderTuningParams Developer, world::GraphicsQuality Quality) {
    switch (Quality) {
        case world::GraphicsQuality::Low:
            return Capped(Developer, LowCaps);
        case world::GraphicsQuality::Medium:
            return Capped(Developer, MediumCaps);
        case world::GraphicsQuality::High:
            return Developer;
    }
    return Developer;
}

void RegisterGraphicsSettingsTypes(world::World& TargetWorld) {
    TargetWorld.SetResource(world::GraphicsSettingsResource{});
    TargetWorld.RegisterRequest<world::GraphicsSettingsRequest>();
}

core::Result<void> AddGraphicsSettingsSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "render_extract.graphics_settings",
             .Stage = world::SystemStage::StateTransition,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &TakeGraphicsSettings,
            RenderExtractWrite
        )
    );
}

}  // namespace plana::render_extract
