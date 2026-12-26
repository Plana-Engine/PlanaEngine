#pragma once

// UiPages: turns the pages of the level. A page is a camera of the scene with a UiPageComponent, which names the
// screen it opens; the menu lists every page. Adding a page needs no code: put another camera into the scene.

#include <string>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct UiPageItem {
    std::string StyleKey;
    std::string TitleKey;
    std::string Number;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiPageComponent {
    u32 Order = 0;
    core::StringId Style;
    core::StringId Title;
    core::UiScreenPath Screen;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct UiPagesResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    u32 Page = 0;
    bool MenuOpen = true;
    core::StringId Title;
    f32 OpenSec = 0.0f;
    core::UiScreenPath ShownScreen;
    std::string StyleKey;
    std::string TitleKey;
    std::string Number;
    u32 PageCount = 0;
    std::vector<UiPageItem> Pages;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterUiPagesComponents(gameplay::GameComponentRegistrar& Components);
void RegisterUiPagesSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
