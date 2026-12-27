#pragma once

#include <string>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct LevelVariant {
    std::string TitleKey;
    core::ScenePath Scene;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LevelVariantsComponent {
    core::UiScreenPath Screen;
    std::vector<LevelVariant> Variants;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LevelVariantsResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    bool Opened = false;
    std::vector<LevelVariant> Variants;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterLevelVariantsComponents(gameplay::GameComponentRegistrar& Components);
void RegisterLevelVariantsSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
