#include "plana/games/horror_sample/HorrorSampleModule.h"

#include <string>

#include "plana/core/Json.h"
#include "plana/gameplay/GameState.h"
#include "plana/games/horror_sample/Chaser.h"
#include "plana/games/horror_sample/Checkpoints.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Drawers.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Hiding.h"
#include "plana/games/horror_sample/Hud.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/games/horror_sample/Memos.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/games/horror_sample/Noises.h"
#include "plana/games/horror_sample/Players.h"
#include "plana/games/horror_sample/Settings.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

void HorrorSampleModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    RegisterFlowComponents(Components);
    RegisterMessages(Components);
    RegisterKeyComponents(Components);
    RegisterDoorComponents(Components);
    RegisterDrawerComponents(Components);
    RegisterMemoComponents(Components);
    RegisterChaserComponents(Components);
    RegisterNoiseComponents(Components);
    RegisterHidingComponents(Components);
    RegisterHudComponents(Components);
    RegisterCheckpointComponents(Components);
    RegisterSettingsComponents(Components);
}

void HorrorSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    RegisterPlayerSystems(Systems);
    RegisterFlowSystems(Systems);
    RegisterKeySystems(Systems);
    RegisterDoorSystems(Systems);
    RegisterDrawerSystems(Systems);
    RegisterMemoSystems(Systems);
    RegisterChaserSystems(Systems);
    RegisterNoiseSystems(Systems);
    RegisterHidingSystems(Systems);
    RegisterHudSystems(Systems);
    RegisterCheckpointSystems(Systems);
    RegisterSettingsSystems(Systems);
}

}  // namespace plana::games::horror_sample
