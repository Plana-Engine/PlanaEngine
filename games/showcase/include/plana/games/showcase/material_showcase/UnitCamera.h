#pragma once

// UnitCamera: films the row of units. View 0 stands in the world and shows the whole row; every other view is the same
// for each unit, so that changing the unit compares the same spot.

#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct UnitView {
    core::StringId Name;
    core::Vec3 Eye{0.0f, 0.0f, 0.0f};
    core::Vec3 LookAt{0.0f, 0.0f, 0.0f};
    core::Degrees FovY{35.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UnitCameraComponent {
    core::UiScreenPath Screen;
    std::vector<UnitView> Views;
    f32 FollowPerSec = 3.0f;
    bool Placed = false;
    core::Vec3 Eye{0.0f, 0.0f, 0.0f};
    core::Vec3 LookAt{0.0f, 0.0f, 0.0f};
    core::Degrees FovY{35.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterUnitCameraComponents(gameplay::GameComponentRegistrar& Components);
void RegisterUnitCameraSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
