#pragma once

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"

namespace plana::world {
class World;
}

namespace plana::gameplay {

struct OpenScreenRequest {
    core::UiScreenPath Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CloseScreenRequest {
    core::UiScreenPath Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterUiScreenTypes(world::World& TargetWorld);

}
