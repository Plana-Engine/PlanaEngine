#pragma once

#include <string>
#include <string_view>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/gameplay/GameModule.h"
#include "plana/world/EntityRef.h"

namespace plana::games::first_person_sample {

struct WeaponHolderComponent {
    world::EntityRef Equipped{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ProjectileLauncherComponent {
    bool Enabled = true;
    f32 LaunchSpeedMps = 32.0f;
    f32 ProjectileRadiusM = 0.11f;
    f32 ProjectileMassKg = 3.0f;
    f32 ProjectileLifetimeSec = 6.0f;
    f32 FireIntervalSec = 0.15f;
    f32 MuzzleDistanceM = 0.7f;
    u32 MaxLiveProjectiles = 24;
    core::PrefabPath FirstPersonModel;
    core::PrefabPath ImpactEffect;

    f32 CooldownRemainingSec = 0.0f;
    u32 ShotsFired = 0;
    core::WorldPosition64 AimPosition{};
    core::Vec3 AimDirection{0.0f, 0.0f, 0.0f};
    u32 ShotsLaunched = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FirstPersonModelComponent {
    world::EntityRef Weapon{};
    world::EntityRef MuzzleFlash{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ProjectileComponent {
    world::EntityRef Launcher{};
    f32 RemainingLifetimeSec = 0.0f;
    u32 ShotNumber = 0;

    world::EntityRef FirstHit{};
    core::WorldPosition64 HitPosition{};
    core::Vec3 HitNormal{0.0f, 0.0f, 0.0f};
    bool ShowedImpact = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class FirstPersonSampleModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "first_person_sample";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override;
    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override;
};

}  // namespace plana::games::first_person_sample
