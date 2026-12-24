#pragma once

// The 3D side of the character window: the camera has a view for each tab, and the face follows the voice line.

#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct RosterView {
    core::StringId Tab;
    core::Vec3 Eye{0.0f, 0.0f, 0.0f};
    core::Vec3 LookAt{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RosterCameraComponent {
    std::vector<RosterView> Views;
    f32 FollowPerSec = 4.0f;
    // A new hero is first seen from a little further away.
    f32 ArriveScale = 1.15f;
    u32 HeroChanges = 0;
    bool Placed = false;
    core::Vec3 Eye{0.0f, 0.0f, 0.0f};
    core::Vec3 LookAt{0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct HeroFaceComponent {
    core::Degrees Yaw{};
    f32 FollowPerSec = 6.0f;
    f32 MouthPerSec = 5.0f;
    f32 MouthOpen = 0.55f;
    f32 Smile = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct HeroGreetingComponent {
    core::StringId StateName;
    bool OnStage = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterRosterStageComponents(gameplay::GameComponentRegistrar& Components);
void RegisterRosterStageSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
