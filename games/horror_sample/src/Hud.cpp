#include "plana/games/horror_sample/Hud.h"

#include <algorithm>
#include <format>
#include <string>

#include "plana/core/EnumNames.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/UiScreen.h"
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
using ScreenWorld = gameplay::
    GameWorld<world::Reads<>, world::Writes<>, world::Sends<gameplay::OpenScreenRequest, gameplay::CloseScreenRequest>>;

// Where the prompt of Target shows: the middle of its collider (a door's leaf, not its hinge), else its origin.
core::WorldPosition64 PromptPositionOf(UpdateHudWorld& WorldRef, world::EntityId Target) {
    const auto* Place = WorldRef.TryGet<world::GlobalTransformComponent>(Target);
    if (Place == nullptr) {
        return {};
    }
    const auto* Collider = WorldRef.TryGet<physics::ColliderComponent>(Target);
    if (Collider == nullptr) {
        return Place->Position;
    }
    return Place->Position.Translated(core::DVec3(Place->Rotation * (Collider->LocalOffset * Place->Scale)));
}

void UpdateHud(UpdateHudWorld& WorldRef) {
    HorrorHudResource& Hud = WorldRef.GetResource<HorrorHudResource>();
    Hud = HorrorHudResource{};
    const world::EntityId Character =
        WorldRef.Find<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/,
                                                     const gameplay::PlayerComponent& Player) {
            return WorldRef.Resolve(Player.Controlled).IsValid();
        });
    if (!Character.IsValid()) {
        return;
    }
    const world::EntityId Controlled = WorldRef.Resolve(WorldRef.Get<gameplay::PlayerComponent>(Character).Controlled);
    if (const auto* Ring = WorldRef.TryGet<KeyRingComponent>(Controlled)) {
        std::ranges::transform(Ring->Keys, std::back_inserter(Hud.Keys), KeyTextKey);
    }
    const auto* Focus = WorldRef.TryGet<gameplay::InteractorRuntimeComponent>(Controlled);
    const world::EntityId Focused = Focus != nullptr ? WorldRef.Resolve(Focus->Focused) : world::EntityId{};
    if (!Focused.IsValid()) {
        return;
    }
    const auto* Memo = WorldRef.TryGet<MemoComponent>(Focused);
    const auto* Log = WorldRef.TryGet<MemoLogComponent>(Controlled);
    if (Memo != nullptr && Log != nullptr && std::ranges::contains(Log->Read, Memo->Memo)) {
        Hud.MemoShown = true;
        Hud.MemoText = MemoTextKey(Memo->Memo);
        return;
    }
    Hud.PromptShown = !Focus->Prompt.empty();
    Hud.Prompt = Focus->Prompt;
    Hud.PromptPosition = PromptPositionOf(WorldRef, Focused);
}

template <HorrorState State>
void OpenScreen(ScreenWorld& WorldRef) {
    WorldRef.SendRequest(gameplay::OpenScreenRequest{.Path = core::UiScreenPath(ScreenOf(State))});
}

template <HorrorState State>
void CloseScreen(ScreenWorld& WorldRef) {
    WorldRef.SendRequest(gameplay::CloseScreenRequest{.Path = core::UiScreenPath(ScreenOf(State))});
}

template <HorrorState State>
core::Result<void> AddScreenSystems(gameplay::GameSystemRegistrar& Systems) {
    const std::string StateName = core::JsonKeyFromCppName(core::EnumName(State));
    if (core::Result<void> Added =
            Systems
                .AddOnEnter(State, {.Name = std::format("horror_sample.open_{}_screen", StateName)}, OpenScreen<State>);
        !Added) {
        return Added;
    }
    return Systems
        .AddOnExit(State, {.Name = std::format("horror_sample.close_{}_screen", StateName)}, CloseScreen<State>);
}

}  // namespace

const core::TypeDescriptor& HorrorHudResource::DescribeType() {
    constexpr core::FieldFlags StateFlags = core::FieldFlags::Transient | core::FieldFlags::ReadOnly;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HorrorHudResource>(
            "HorrorHud",
            "Horror sample HUD: the focused object's prompt, the memo looked at and the keys carried, as string-table "
            "keys "
            "the screens bind."
        )
            .Field("PromptShown", &HorrorHudResource::PromptShown, StateFlags)
            .Field("Prompt", &HorrorHudResource::Prompt, StateFlags)
            .Field("PromptPosition", &HorrorHudResource::PromptPosition, StateFlags)
            .Field("MemoShown", &HorrorHudResource::MemoShown, StateFlags)
            .Field("MemoText", &HorrorHudResource::MemoText, StateFlags)
            .Field("Keys", &HorrorHudResource::Keys, StateFlags)
            .Build();
    return Descriptor;
}

std::string_view ScreenOf(HorrorState State) {
    switch (State) {
        case HorrorState::Title:
            return "game://ui/title.ui.json";
        case HorrorState::Playing:
            return "game://ui/hud.ui.json";
        case HorrorState::Caught:
            return "game://ui/caught.ui.json";
        case HorrorState::Escaped:
            return "game://ui/escaped.ui.json";
    }
    return {};
}

std::string KeyTextKey(core::StringId Key) {
    return std::format("item.{}", Key.GetText());
}

void RegisterHudComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameResource<HorrorHudResource>();
}

core::Result<void> RegisterHudSystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics, after this tick's pickups and reads, so a key taken or a memo read shows on the same tick.
    if (core::Result<void> Added = Systems.AddInState(
            HorrorState::Playing,
            {.Name = "horror_sample.update_hud",
             .Stage = world::SystemStage::PostPhysics,
             .After = {"horror_sample.pick_up_keys", "horror_sample.read_memos"}},
            UpdateHud
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddScreenSystems<HorrorState::Title>(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddScreenSystems<HorrorState::Playing>(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddScreenSystems<HorrorState::Caught>(Systems); !Added) {
        return Added;
    }
    return AddScreenSystems<HorrorState::Escaped>(Systems);
}

}  // namespace plana::games::horror_sample
