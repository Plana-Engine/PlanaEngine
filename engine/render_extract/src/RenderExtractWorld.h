#pragma once

// What render_extract.extract reads, through one view (RenderExtract.h).

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/render_extract/RenderExtract.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::render_extract {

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
        PostProcessComponent,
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
        FogComponent,
        ToonComponent,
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

}  // namespace plana::render_extract
