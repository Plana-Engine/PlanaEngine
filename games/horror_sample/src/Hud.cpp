#include "plana/games/horror_sample/Hud.h"

#include <algorithm>
#include <format>
#include <string>

#include "plana/core/AssetPath.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/Player.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/games/horror_sample/Memos.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using UpdateHudWorld = gameplay::GameWorld<
    world::Reads<
        gameplay::PlayerComponent,
        gameplay::InteractorRuntimeComponent,
        KeyRingComponent,
        MemoComponent,
        MemoLogComponent,
        world::GlobalTransformComponent,
        physics::ColliderComponent>,
    world::Writes<HorrorHudResource>>;

// Where the prompt of Target shows: the middle of its collider (a door's leaf, not its hinge), else its origin.
core::WorldPosition64 PromptPositionOf(UpdateHudWorld& World, world::EntityId Target) {
    const auto* Place = World.TryGet<world::GlobalTransformComponent>(Target);
    if (Place == nullptr) {
        return {};
    }
    const auto* Collider = World.TryGet<physics::ColliderComponent>(Target);
    if (Collider == nullptr) {
        return Place->Position;
    }
    return Place->TransformPoint(Collider->LocalOffsetM);
}

void UpdateHud(UpdateHudWorld& World) {
    HorrorHudResource& Hud = World.GetResource<HorrorHudResource>();
    Hud = HorrorHudResource{};
    const world::EntityId Character =
        World.Find<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/, const gameplay::PlayerComponent& Player) {
            return World.Resolve(Player.Controlled).IsValid();
        });
    if (!Character.IsValid()) {
        return;
    }
    const world::EntityId Controlled = World.Resolve(World.Get<gameplay::PlayerComponent>(Character).Controlled);
    if (const auto* Ring = World.TryGet<KeyRingComponent>(Controlled)) {
        std::ranges::transform(Ring->Keys, std::back_inserter(Hud.Keys), KeyTextKey);
    }
    const auto* Focus = World.TryGet<gameplay::InteractorRuntimeComponent>(Controlled);
    const world::EntityId Focused = Focus != nullptr ? World.Resolve(Focus->Focused) : world::EntityId{};
    if (!Focused.IsValid()) {
        return;
    }
    const auto* Memo = World.TryGet<MemoComponent>(Focused);
    const auto* Log = World.TryGet<MemoLogComponent>(Controlled);
    if (Memo != nullptr && Log != nullptr && std::ranges::contains(Log->Read, Memo->Memo)) {
        Hud.MemoShown = true;
        Hud.MemoText = MemoTextKey(Memo->Memo);
        return;
    }
    const bool Disabled = Focus->SelectedAvailability == gameplay::InteractionAvailability::Disabled;
    const std::string& ShownKey = (Disabled && !Focus->DisabledReason.empty()) ? Focus->DisabledReason : Focus->Prompt;
    Hud.PromptShown = !ShownKey.empty();
    Hud.PromptDisabled = Disabled;
    Hud.Prompt = ShownKey;
    Hud.PromptPosition = PromptPositionOf(World, Focused);
}

}  // namespace

const core::TypeDescriptor& HorrorHudResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HorrorHudResource>(
            "Horror sample HUD: the focused object's prompt, the memo looked at and the keys carried, as string-table "
            "keys "
            "the screens bind."
        )
            .Field("PromptShown", &HorrorHudResource::PromptShown)
            .ReadOnlyNotSaved()
            .Field("PromptDisabled", &HorrorHudResource::PromptDisabled)
            .ReadOnlyNotSaved()
            .Field("Prompt", &HorrorHudResource::Prompt)
            .ReadOnlyNotSaved()
            .Field("PromptPosition", &HorrorHudResource::PromptPosition)
            .ReadOnlyNotSaved()
            .Field("MemoShown", &HorrorHudResource::MemoShown)
            .ReadOnlyNotSaved()
            .Field("MemoText", &HorrorHudResource::MemoText)
            .ReadOnlyNotSaved()
            .Field("Keys", &HorrorHudResource::Keys)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

std::string KeyTextKey(core::StringId Key) {
    return std::format("item.{}", Key.GetText());
}

void RegisterHudComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameResource<HorrorHudResource>();
    Components.RegisterStateScreen(HorrorState::Title, core::UiScreenPath("game://ui/title.ui.json"));
    Components.RegisterStateScreen(HorrorState::Playing, core::UiScreenPath("game://ui/hud.ui.json"));
    Components.RegisterStateScreen(HorrorState::Caught, core::UiScreenPath("game://ui/caught.ui.json"));
    Components.RegisterStateScreen(HorrorState::Escaped, core::UiScreenPath("game://ui/escaped.ui.json"));
}

void RegisterHudSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.update_hud", .Stage = world::SystemStage::Gameplay},
        UpdateHud
    );
}

}  // namespace plana::games::horror_sample
