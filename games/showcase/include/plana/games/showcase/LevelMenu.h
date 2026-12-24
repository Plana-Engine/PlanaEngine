#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct ShowcaseLevel {
    core::StringId Name;
    core::ScenePath Scene;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LevelMenuComponent {
    core::UiScreenPath Screen;
    std::vector<ShowcaseLevel> Levels;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LevelMenuItem {
    std::string Number;
    std::string TitleKey;
    std::string NoteKey;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LevelMenuResource {
    static constexpr std::string_view ResourceName = "LevelMenu";

    bool Opened = false;
    std::vector<LevelMenuItem> Levels;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterLevelMenuComponents(gameplay::GameComponentRegistrar& Components);
void RegisterLevelMenuSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
