#pragma once

// WeatherPicker: the screen lists every weather the engine has and changes the one of the scene.

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Reflection.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::showcase {

struct WeatherItem {
    std::string NameKey;
    bool Current = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WeatherPickerResource {
    static constexpr std::string_view ResourceName = "WeatherPicker";

    std::string TitleKey;
    std::string NoteKey;
    u32 Changes = 0;
    std::vector<WeatherItem> Weathers;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterWeatherPickerComponents(gameplay::GameComponentRegistrar& Components);
void RegisterWeatherPickerSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::showcase
