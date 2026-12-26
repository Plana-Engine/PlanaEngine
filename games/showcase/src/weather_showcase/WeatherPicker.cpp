#include "plana/games/showcase/weather_showcase/WeatherPicker.h"

#include <format>

#include "plana/core/EnumNames.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/weather/WeatherComponents.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId ChooseWeatherAction = "weather_showcase.choose_weather"_id;

using ChooseWeatherWorld = gameplay::
    GameWorld<world::Reads<gameplay::UiActionMessage>, world::Writes<WeatherPickerResource, weather::WeatherComponent>>;

void ChooseWeather(ChooseWeatherWorld& World) {
    const world::EntityId Entity = World.Find<weather::WeatherComponent>();
    if (!Entity.IsValid()) {
        return;
    }
    weather::WeatherComponent& Weather = World.Get<weather::WeatherComponent>(Entity);
    WeatherPickerResource& Shown = World.GetResource<WeatherPickerResource>();
    constexpr auto& Kinds = core::EnumNames<weather::WeatherKind>;
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == ChooseWeatherAction && Message.Item && *Message.Item < Kinds.size()) {
            Weather.Kind = static_cast<weather::WeatherKind>(*Message.Item);
            ++Shown.Changes;
        }
    }
    Shown.Weathers.clear();
    for (const std::string_view Kind : Kinds) {
        Shown.Weathers.push_back(
            WeatherItem{
                .NameKey = std::format("weather.{}", Kind),
                .Current = Kind == core::EnumName(Weather.Kind),
            }
        );
    }
    Shown.TitleKey = std::format("weather.{}", core::EnumName(Weather.Kind));
    Shown.NoteKey = std::format("{}.note", Shown.TitleKey);
}

}  // namespace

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
    Components.RegisterUiAction(ChooseWeatherAction.GetText());
}

void RegisterWeatherPickerSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.choose_weather", .Stage = world::SystemStage::Gameplay}, ChooseWeather);
}

}  // namespace plana::games::showcase
