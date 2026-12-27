#pragma once

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/cloth/ClothRuntimeComponent.h"
#include "plana/core/JobPool.h"
#include "plana/landscape/LandscapeComponents.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/render_extract/GraphicsSettings.h"
#include "plana/render_extract/PostProcessVolume.h"
#include "plana/render_extract/RenderExtract.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/water/WaterComponents.h"
#include "plana/water/WaterContactComponents.h"
#include "plana/weather/WeatherComponents.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/DrawPose.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::render_extract {

using RenderExtractWorld = world::SystemWorld<
    world::Reads<
        world::NameComponent,
        world::TransformComponent,
        world::ChildOfComponent,
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        world::PreviousGlobalTransformRuntimeComponent,
        world::CameraComponent,
        world::ProjectionComponent,
        world::ExposureComponent,
        world::DepthOfFieldComponent,
        world::DepthOfFieldRuntimeComponent,
        PostProcessComponent,
        PostProcessVolumeComponent,
        world::MeshComponent,
        world::MaterialOverrideComponent,
        landscape::GroundCoverComponent,
        landscape::TerrainComponent,
        anim::SkinnedMeshComponent,
        anim::LeaderPoseComponent,
        anim::ExpressionComponent,
        anim::SkinnedMeshRuntimeComponent,
        cloth::ClothRuntimeComponent,
        world::DirectionalLightComponent,
        world::DirectionalLightRuntimeComponent,
        world::EnvironmentComponent,
        FogComponent,
        SkyAtmosphereComponent,
        SkyColorsComponent,
        ToonComponent,
        world::PointLightComponent,
        world::SpotLightComponent,
        world::LightFlickerComponent,
        world::RectLightComponent,
        world::DecalComponent,
        world::ReflectionProbeComponent,
        world::GiVolumeComponent,
        physics::ColliderComponent,
        physics::RagdollRuntimeComponent,
        world::FrameTime,
        world::ActiveCamera,
        world::DrawnCamera,
        RenderTuningParams,
        world::GraphicsSettingsResource,
        world::DebugDrawParams,
        particles::ParticleInstances,
        water::SeaComponent,
        water::SeaRuntimeComponent,
        water::SeaShoreRuntimeComponent,
        water::RiverRuntimeComponent,
        water::WaterContacts,
        weather::WeatherRuntimeComponent>,
    world::Writes<world::DebugDrawBuffer, asset::AssetManager, core::JobPool, RenderExtractor>>;

}  // namespace plana::render_extract
