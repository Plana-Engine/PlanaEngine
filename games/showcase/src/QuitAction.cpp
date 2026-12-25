#include "plana/games/showcase/QuitAction.h"

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/UiAction.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId QuitAction = "showcase.quit"_id;

using QuitWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage>,
    world::Writes<>,
    world::Sends<gameplay::GameQuitRequest>>;

void Quit(QuitWorld& World) {
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == QuitAction) {
            World.SendRequest(gameplay::GameQuitRequest{});
        }
    }
}

}  // namespace

void RegisterQuitActionComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterUiAction(QuitAction.GetText());
}

void RegisterQuitActionSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.quit", .Stage = world::SystemStage::Gameplay}, Quit);
}

}  // namespace plana::games::showcase
