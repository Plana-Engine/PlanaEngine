#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <string>
#include <vector>

#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationSystems.h"
#include "plana/character/CharacterSystems.h"
#include "plana/core/Result.h"
#include "plana/gameplay/GameState.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/physics/PhysicsSystems.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/render_extract/RenderExtract.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"
#include "plana/world/WorldSystems.h"

namespace {

using RegisterFunction = std::function<plana::core::Result<void>(plana::world::SystemScheduler&)>;

// For each name the module registers, a scheduler that already holds a system of that name refuses the module, and
// the module's register function passes that failure up.
void CheckEveryNameTaken(const RegisterFunction& Register, const std::vector<std::string>& Names) {
    for (const std::string& Name : Names) {
        INFO(Name);
        plana::world::SystemScheduler Systems;
        REQUIRE(Systems.AddSystem({
            .Name = Name,
            .Stage = plana::world::SystemStage::Input,
            .Run = [](plana::world::SystemContext& /*Context*/) {},
        }));
        const plana::core::Result<void> Registered = Register(Systems);
        REQUIRE_FALSE(Registered);
        CHECK(Registered.error().Code == plana::core::ErrorCode::Refused);
        CHECK(Registered.error().Message.find(Name) != std::string::npos);
    }
}

}  // namespace

TEST_CASE("Engine module register functions pass a refused system up", "[runtime][scheduler]") {
    using namespace plana;
    world::World TargetWorld;

    CheckEveryNameTaken(
        &world::AddWorldSystems,
        {"world.apply_commands",
         "world.sync_transforms",
         "world.sync_camera_transforms",
         "world.sync_frame_transforms",
         "world.select_active_camera",
         "world.sync_animated_transforms"}
    );

    CheckEveryNameTaken(
        &gameplay::AddGameStateSystems,
        {"gameplay.state_transition", "gameplay.despawn_on_exit", "gameplay.apply_state_exit"}
    );

    anim::AnimationEngine Animation;
    std::vector<std::string> AnimationNames = {"anim.ragdoll_pose"};
    for (const anim::AnimationStageSystem& Stage : anim::AnimationStageOrder) {
        AnimationNames.emplace_back(Stage.SystemName);
    }
    AnimationNames.emplace_back("anim.skeleton_debug_draw");
    CheckEveryNameTaken(
        [&](world::SystemScheduler& Systems) {
            return anim::AddAnimationSystems(Systems, TargetWorld, Animation);
        },
        AnimationNames
    );

    physics::PhysicsWorld Physics;
    CheckEveryNameTaken(
        [&](world::SystemScheduler& Systems) {
            return physics::AddPhysicsSystems(Systems, TargetWorld, Physics);
        },
        {"physics.sync_from_world", "physics.step", "physics.sync_to_world", "physics.debug_draw"}
    );

    particles::ParticleSimulation Particles;
    CheckEveryNameTaken(
        [&](world::SystemScheduler& Systems) {
            return particles::AddParticleSystems(Systems, TargetWorld, Particles);
        },
        {"particles.step", "particles.frame"}
    );

    CheckEveryNameTaken(
        &render_extract::AddRenderExtractSystems,
        {"render_extract.camera_focus", "render_extract.view", "render_extract.extract"}
    );
    CheckEveryNameTaken(
        &character::AddCharacterSystems,
        {"character.root_motion_handoff",
         "character.ragdoll_activation",
         "character.humanoid_post_physics",
         "character.locomotion_debug_draw"}
    );
}
