#include "plana/games/showcase/LevelVariants.h"

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId OpenVariantAction = "showcase.open_variant"_id;

using ChooseVariantWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage, LevelVariantsComponent>,
    world::Writes<LevelVariantsResource>,
    world::Sends<gameplay::OpenScreenRequest, gameplay::SceneLoadRequest>>;

void ChooseVariant(ChooseVariantWorld& World) {
    const world::EntityId Entity = World.Find<LevelVariantsComponent>();
    if (!Entity.IsValid()) {
        return;
    }
    const LevelVariantsComponent& Level = World.Get<LevelVariantsComponent>(Entity);
    LevelVariantsResource& Shown = World.GetResource<LevelVariantsResource>();
    if (!Shown.Opened) {
        Shown = {.Opened = true, .Variants = Level.Variants};
        World.SendRequest(gameplay::OpenScreenRequest{.Path = Level.Screen});
    }
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action != OpenVariantAction) {
            continue;
        }
        if (const usize Chosen = Message.Item.value_or(Level.Variants.size()); Chosen < Level.Variants.size()) {
            World.SendRequest(gameplay::SceneLoadRequest{.Path = Level.Variants[Chosen].Scene});
        }
    }
}

}  // namespace

const core::TypeDescriptor& LevelVariant::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LevelVariant>("Showcase: one scene of a level, such as its night")
            .Field("TitleKey", &LevelVariant::TitleKey)
            .Field("Scene", &LevelVariant::Scene)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& LevelVariantsComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LevelVariantsComponent>("Showcase: buttons that switch between the scenes of one level")
            .Field("Screen", &LevelVariantsComponent::Screen)
            .Field("Variants", &LevelVariantsComponent::Variants)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& LevelVariantsResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LevelVariantsResource>("Showcase: the scenes of the open level")
            .Field("Opened", &LevelVariantsResource::Opened)
            .ReadOnlyNotSaved()
            .Field("Variants", &LevelVariantsResource::Variants)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterLevelVariantsComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<LevelVariantsComponent>();
    Components.RegisterGameResource<LevelVariantsResource>();
    Components.RegisterUiAction(OpenVariantAction.GetText());
}

void RegisterLevelVariantsSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.choose_variant", .Stage = world::SystemStage::Gameplay}, ChooseVariant);
}

}  // namespace plana::games::showcase
