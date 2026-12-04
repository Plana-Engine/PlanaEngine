#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/gameplay/GameModule.h"
#include "plana/world/EntityRef.h"

namespace plana::games::first_person_sample {

// Fires physical balls from a first-person camera (an entity with FirstPersonCamera) along its view direction when
// the "primary_action" input is pressed. Only the launcher whose camera rides on a player-controlled character reads
// the local input. Each ball is a dynamic sphere body with continuous collision detection, so a fast ball does not
// pass through thin blocks.
struct ProjectileLauncherComponent {
    bool Enabled = true;
    f32 LaunchSpeedMps = 32.0f;
    f32 ProjectileRadiusM = 0.11f;
    f32 ProjectileMassKg = 3.0f;
    f32 ProjectileLifetimeSec = 6.0f;
    // Shortest time between two shots.
    f32 FireIntervalSec = 0.15f;
    // Distance in front of the camera where a ball appears, so it starts outside the player's own capsule.
    f32 MuzzleDistanceM = 0.7f;
    // The oldest ball is removed when a new one would exceed this count (keeps the Debug build fast).
    u32 MaxLiveProjectiles = 24;
    // Particle effects: a burst of the ParticleEffect entity at the muzzle on every shot, and the effect file played
    // where a ball first hits something, thrown back from the surface. Unset / empty = no effect.
    world::EntityRef MuzzleFlash{};
    std::string ImpactEffectPath;

    // Live telemetry.
    f32 CooldownRemainingSec = 0.0f;
    u32 ShotsFired = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A ball fired by a ProjectileLauncher. Removed when its lifetime runs out.
struct ProjectileComponent {
    world::EntityRef Launcher{};
    f32 RemainingLifetimeSec = 0.0f;
    // Sequence number of the shot (the launcher's ShotsFired at launch), used to pick the oldest ball.
    u32 ShotNumber = 0;

    // Live telemetry: the first body the ball touched (unset until it hits something).
    world::EntityRef FirstHit{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// First-person sample: the player walks with a first-person camera and fires balls that knock over stacks of blocks.
// Movement, camera, block physics and particles are engine features (CharacterController, FirstPersonCamera,
// RigidBody, ParticleEffect); this module only adds the ball launcher (with its muzzle and impact bursts) and
// reports shots and hits to agents.
class FirstPersonSampleModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "FirstPersonSample";
    }
    [[nodiscard]] std::string_view GetProjectName() const noexcept override {
        return "first_person_sample";
    }

    void OnRegisterComponents(world::World& TargetWorld) override;
    [[nodiscard]] bool OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) override;
    // Each launcher (shots fired, live balls) and each live ball (position, first body it hit).
    [[nodiscard]] nlohmann::json Inspect(const gameplay::GameModuleContext& Context) const override;
};

}  // namespace plana::games::first_person_sample
