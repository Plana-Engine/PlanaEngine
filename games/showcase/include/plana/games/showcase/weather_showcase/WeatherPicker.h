#pragma once

// WeatherPicker: the screen lists weather prefabs, and the scene's weather turns into the one that is picked.

#include <string>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

// Goes on the entity of the scene's Weather.
struct WeatherPickerComponent {
    std::vector<core::PrefabPath> Weathers;
    u32 Current = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WeatherItem {
    std::string NameKey;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WeatherPickerResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    std::string TitleKey;
    std::string NoteKey;
    u32 Changes = 0;
    std::vector<WeatherItem> Weathers;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterWeatherPickerComponents(gameplay::GameComponentRegistrar& Components);
void RegisterWeatherPickerSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
