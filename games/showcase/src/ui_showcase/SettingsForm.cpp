#include "plana/games/showcase/ui_showcase/SettingsForm.h"

#include <algorithm>
#include <array>
#include <format>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/world/GraphicsSettings.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId MusicAction = "ui_showcase.set_music"_id;
constexpr core::StringId EffectsAction = "ui_showcase.set_effects"_id;
constexpr core::StringId SubtitlesAction = "ui_showcase.set_subtitles"_id;
constexpr core::StringId InvertAction = "ui_showcase.set_invert_look"_id;
constexpr core::StringId QualityAction = "ui_showcase.set_quality"_id;
constexpr core::StringId NameAction = "ui_showcase.set_name"_id;
constexpr core::StringId SaveAction = "ui_showcase.save_settings"_id;
constexpr core::StringId ResetAction = "ui_showcase.reset_settings"_id;

constexpr std::array Qualities{
    world::GraphicsQuality::High,
    world::GraphicsQuality::Medium,
    world::GraphicsQuality::Low,
};

using UpdateSettingsWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage, SettingsFormComponent, world::GraphicsSettingsResource>,
    world::Writes<SettingsFormResource>,
    world::Sends<world::GraphicsSettingsRequest>>;

void Reset(SettingsFormResource& Form, const SettingsFormComponent& Start) {
    Form.Music = Start.Music;
    Form.Effects = Start.Effects;
    Form.Subtitles = Start.Subtitles;
    Form.InvertLook = Start.InvertLook;
    Form.PlayerName = Start.PlayerName.GetText();
}

// Returns whether the message changed a value of the form.
bool ApplyChange(UpdateSettingsWorld& World, SettingsFormResource& Form, const gameplay::UiActionMessage& Message) {
    const core::UiControlValue& Value = Message.Value;
    if (Message.Action == MusicAction && Value.Slider) {
        Form.Music = *Value.Slider;
    } else if (Message.Action == EffectsAction && Value.Slider) {
        Form.Effects = *Value.Slider;
    } else if (Message.Action == SubtitlesAction && Value.Checked) {
        Form.Subtitles = *Value.Checked;
    } else if (Message.Action == InvertAction && Value.Checked) {
        Form.InvertLook = *Value.Checked;
    } else if (Message.Action == NameAction) {
        Form.PlayerName = Message.Text;
    } else if (Message.Action == QualityAction && Value.Option && *Value.Option < Qualities.size()) {
        World.SendRequest(world::GraphicsSettingsRequest{.Quality = Qualities[*Value.Option]});
    } else {
        return false;
    }
    return true;
}

void UpdateSettings(UpdateSettingsWorld& World) {
    SettingsFormResource& Form = World.GetResource<SettingsFormResource>();
    const world::EntityId Start = World.Find<SettingsFormComponent>();
    if (!Form.Started && Start.IsValid()) {
        Reset(Form, World.Get<SettingsFormComponent>(Start));
        Form.Started = true;
    }
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (ApplyChange(World, Form, Message)) {
            Form.Stamped = false;
        } else if (Message.Action == SaveAction) {
            Form.Stamped = true;
            ++Form.StampPlays;
        } else if (Message.Action == ResetAction && Start.IsValid()) {
            Reset(Form, World.Get<SettingsFormComponent>(Start));
            Form.Stamped = false;
        }
    }
    Form.MusicText = std::format("{:.0f}", Form.Music);
    Form.EffectsText = std::format("{:.0f}", Form.Effects);
    const auto Quality = std::ranges::find(Qualities, World.GetResource<world::GraphicsSettingsResource>().Quality);
    Form.GraphicsQuality = static_cast<u32>(Quality - Qualities.begin());
}

}  // namespace

const core::TypeDescriptor& SettingsFormResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SettingsFormResource>("UI showcase: the values of the settings form")
            .Field("Started", &SettingsFormResource::Started)
            .ReadOnlyNotSaved()
            .Field("Music", &SettingsFormResource::Music)
            .Describe("0 to 100")
            .ReadOnlyNotSaved()
            .Field("Effects", &SettingsFormResource::Effects)
            .Describe("0 to 100")
            .ReadOnlyNotSaved()
            .Field("MusicText", &SettingsFormResource::MusicText)
            .ReadOnlyNotSaved()
            .Field("EffectsText", &SettingsFormResource::EffectsText)
            .ReadOnlyNotSaved()
            .Field("Subtitles", &SettingsFormResource::Subtitles)
            .ReadOnlyNotSaved()
            .Field("InvertLook", &SettingsFormResource::InvertLook)
            .ReadOnlyNotSaved()
            .Field("GraphicsQuality", &SettingsFormResource::GraphicsQuality)
            .Describe("Row of the dropdown: high, medium, low")
            .ReadOnlyNotSaved()
            .Field("PlayerName", &SettingsFormResource::PlayerName)
            .ReadOnlyNotSaved()
            .Field("Stamped", &SettingsFormResource::Stamped)
            .ReadOnlyNotSaved()
            .Field("StampPlays", &SettingsFormResource::StampPlays)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SettingsFormComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SettingsFormComponent>("UI showcase: what the settings form starts with")
            .Field("Music", &SettingsFormComponent::Music)
            .Field("Effects", &SettingsFormComponent::Effects)
            .Field("Subtitles", &SettingsFormComponent::Subtitles)
            .Field("InvertLook", &SettingsFormComponent::InvertLook)
            .Field("PlayerName", &SettingsFormComponent::PlayerName)
            .Build();
    return Descriptor;
}

void RegisterSettingsFormComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameResource<SettingsFormResource>();
    Components.RegisterComponent<SettingsFormComponent>();
    Components.RegisterUiAction(MusicAction.GetText());
    Components.RegisterUiAction(EffectsAction.GetText());
    Components.RegisterUiAction(SubtitlesAction.GetText());
    Components.RegisterUiAction(InvertAction.GetText());
    Components.RegisterUiAction(QualityAction.GetText());
    Components.RegisterUiAction(NameAction.GetText());
    Components.RegisterUiAction(SaveAction.GetText());
    Components.RegisterUiAction(ResetAction.GetText());
}

void RegisterSettingsFormSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.update_settings", .Stage = world::SystemStage::Gameplay}, UpdateSettings);
}

}  // namespace plana::games::showcase
