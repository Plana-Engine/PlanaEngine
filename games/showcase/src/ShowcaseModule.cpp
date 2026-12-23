#include "plana/games/showcase/ShowcaseModule.h"

#include "plana/gameplay/GameModule.h"
#include "plana/games/showcase/LevelMenu.h"
#include "plana/games/showcase/ui_showcase/Bag.h"
#include "plana/games/showcase/ui_showcase/Departures.h"
#include "plana/games/showcase/ui_showcase/Dialogue.h"
#include "plana/games/showcase/ui_showcase/Report.h"
#include "plana/games/showcase/ui_showcase/Scan.h"
#include "plana/games/showcase/ui_showcase/SettingsForm.h"
#include "plana/games/showcase/ui_showcase/Shop.h"
#include "plana/games/showcase/ui_showcase/Storage.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/games/showcase/ui_showcase/Upgrade.h"

namespace plana::games::showcase {

void ShowcaseModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    RegisterLevelMenuComponents(Components);
    RegisterBagComponents(Components);
    RegisterDeparturesComponents(Components);
    RegisterDialogueComponents(Components);
    RegisterReportComponents(Components);
    RegisterScanComponents(Components);
    RegisterSettingsFormComponents(Components);
    RegisterShopComponents(Components);
    RegisterUiPagesComponents(Components);
    RegisterStorageComponents(Components);
    RegisterUpgradeComponents(Components);
}

void ShowcaseModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    RegisterLevelMenuSystems(Systems);
    RegisterBagSystems(Systems);
    RegisterDeparturesSystems(Systems);
    RegisterDialogueSystems(Systems);
    RegisterReportSystems(Systems);
    RegisterScanSystems(Systems);
    RegisterSettingsFormSystems(Systems);
    RegisterShopSystems(Systems);
    RegisterUiPagesSystems(Systems);
    RegisterStorageSystems(Systems);
    RegisterUpgradeSystems(Systems);
}

}  // namespace plana::games::showcase
