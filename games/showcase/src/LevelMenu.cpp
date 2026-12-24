#include "plana/games/showcase/LevelMenu.h"

#include <format>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId OpenLevelAction = "showcase.open_level"_id;
constexpr core::StringId OpenLevelMenuAction = "showcase.open_level_menu"_id;
constexpr std::string_view MenuScene = "game://scenes/main.scene.json";

using ChooseLevelWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage, LevelMenuComponent>,
    world::Writes<LevelMenuResource>,
    world::Sends<gameplay::OpenScreenRequest, gameplay::SceneLoadRequest>>;

void ShowLevels(ChooseLevelWorld& World, const LevelMenuComponent& Menu) {
    LevelMenuResource& Shown = World.GetResource<LevelMenuResource>();
    if (Shown.Opened) {
        return;
    }
    Shown.Opened = true;
    for (const ShowcaseLevel& Level : Menu.Levels) {
        Shown.Levels.push_back(
            LevelMenuItem{
                .Number = std::format("{:02}", Shown.Levels.size() + 1),
                .TitleKey = std::format("level.{}", Level.Name.GetText()),
                .NoteKey = std::format("level.{}.note", Level.Name.GetText()),
            }
        );
    }
    World.SendRequest(gameplay::OpenScreenRequest{.Path = Menu.Screen});
}

void ChooseLevel(ChooseLevelWorld& World) {
    const world::EntityId Entity = World.Find<LevelMenuComponent>();
    if (Entity.IsValid()) {
        ShowLevels(World, World.Get<LevelMenuComponent>(Entity));
    }
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == OpenLevelMenuAction) {
            World.SendRequest(gameplay::SceneLoadRequest{.Path = core::ScenePath(std::string(MenuScene))});
        } else if (Message.Action == OpenLevelAction && Entity.IsValid()) {
            const std::vector<ShowcaseLevel>& Levels = World.Get<LevelMenuComponent>(Entity).Levels;
            if (const usize Level = Message.Item.value_or(Levels.size()); Level < Levels.size()) {
                World.SendRequest(gameplay::SceneLoadRequest{.Path = Levels[Level].Scene});
            }
        }
    }
}

}  // namespace

const core::TypeDescriptor& ShowcaseLevel::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ShowcaseLevel>("Showcase: a level to pick")
                                                       .Field("Name", &ShowcaseLevel::Name)
                                                       .Describe("Its texts are the keys level.<Name> and .note")
                                                       .Field("Scene", &ShowcaseLevel::Scene)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& LevelMenuComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LevelMenuComponent>("Showcase: the first screen, which picks a level")
            .Field("Screen", &LevelMenuComponent::Screen)
            .Field("Levels", &LevelMenuComponent::Levels)
            .Describe("Add a new level here")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& LevelMenuItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<LevelMenuItem>("Showcase: a menu row")
                                                       .Field("Number", &LevelMenuItem::Number)
                                                       .Field("TitleKey", &LevelMenuItem::TitleKey)
                                                       .Field("NoteKey", &LevelMenuItem::NoteKey)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& LevelMenuResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LevelMenuResource>("Showcase: the rows of the level menu")
            .Field("Opened", &LevelMenuResource::Opened)
            .ReadOnlyNotSaved()
            .Field("Levels", &LevelMenuResource::Levels)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterLevelMenuComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<LevelMenuComponent>();
    Components.RegisterGameResource<LevelMenuResource>();
    Components.RegisterUiAction(OpenLevelAction.GetText());
    Components.RegisterUiAction(OpenLevelMenuAction.GetText());
}

void RegisterLevelMenuSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.choose_level", .Stage = world::SystemStage::Gameplay}, ChooseLevel);
}

}  // namespace plana::games::showcase
