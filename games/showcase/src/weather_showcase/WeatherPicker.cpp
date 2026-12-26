#include "plana/games/showcase/weather_showcase/WeatherPicker.h"

#include <format>
#include <string_view>

#include "plana/gameplay/GameLog.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/weather/WeatherComponents.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId ChooseWeatherAction = "weather_showcase.choose_weather"_id;

using ChooseWeatherWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage>,
    world::Writes<WeatherPickerResource, WeatherPickerComponent, weather::WeatherComponent>>;

// The weather in the file "rain" has its name under "weather.rain" in the text files.
[[nodiscard]] std::string NameKeyOf(const core::PrefabPath& Weather) {
    const std::string_view Path = Weather.GetPath();
    const std::string_view File = Path.substr(Path.rfind('/') + 1);
    return std::format("weather.{}", File.substr(0, File.find('.')));
}

void ChooseWeather(ChooseWeatherWorld& World) {
    WeatherPickerResource& Shown = World.GetResource<WeatherPickerResource>();
    World.Each<WeatherPickerComponent, weather::WeatherComponent>(
        [&](world::EntityId /*Entity*/, WeatherPickerComponent& Picker, weather::WeatherComponent& Weather) {
            for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
                if (Message.Action != ChooseWeatherAction || !Message.Item || *Message.Item >= Picker.Weathers.size()) {
                    continue;
                }
                core::Result<weather::WeatherComponent> Picked =
                    World.ReadPrefabRoot<weather::WeatherComponent>(Picker.Weathers[*Message.Item]);
                if (!Picked) {
                    PLANA_GAME_LOG_ERROR("{}", Picked.error().Message);
                    continue;
                }
                Picked->ChangeSec = Weather.ChangeSec;
                Weather = *Picked;
                Picker.Current = *Message.Item;
                ++Shown.Changes;
            }
            Shown.Weathers.clear();
            for (u32 Item = 0; Item < Picker.Weathers.size(); ++Item) {
                Shown.Weathers.push_back(
                    WeatherItem{.NameKey = NameKeyOf(Picker.Weathers[Item]), .Current = Item == Picker.Current}
                );
            }
            if (Picker.Current < Shown.Weathers.size()) {
                Shown.TitleKey = Shown.Weathers[Picker.Current].NameKey;
                Shown.NoteKey = std::format("{}.note", Shown.TitleKey);
            }
        }
    );
}

}  // namespace

const core::TypeDescriptor& WeatherPickerComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WeatherPickerComponent>("Weather showcase: the weather prefabs that the screen offers")
            .Requires<weather::WeatherComponent>()
            .Field("Weathers", &WeatherPickerComponent::Weathers)
            .Field("Current", &WeatherPickerComponent::Current)
            .Describe("Which of Weathers the scene's Weather came from, counted from 0")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& WeatherItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<WeatherItem>("Weather showcase: a weather to pick")
                                                       .Field("NameKey", &WeatherItem::NameKey)
                                                       .Field("Current", &WeatherItem::Current)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& WeatherPickerResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WeatherPickerResource>("Weather showcase: the weathers and the current one")
            .Field("TitleKey", &WeatherPickerResource::TitleKey)
            .ReadOnlyNotSaved()
            .Field("NoteKey", &WeatherPickerResource::NoteKey)
            .ReadOnlyNotSaved()
            .Field("Changes", &WeatherPickerResource::Changes)
            .Describe("How often a weather was picked; plays the title again")
            .ReadOnlyNotSaved()
            .Field("Weathers", &WeatherPickerResource::Weathers)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterWeatherPickerComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameResource<WeatherPickerResource>();
    Components.RegisterComponent<WeatherPickerComponent>();
    Components.RegisterUiAction(ChooseWeatherAction.GetText());
}

void RegisterWeatherPickerSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.choose_weather", .Stage = world::SystemStage::Gameplay}, ChooseWeather);
}

}  // namespace plana::games::showcase
