#include "plana/games/showcase/ShowcaseModule.h"

#include "plana/gameplay/GameModule.h"
#include "plana/games/showcase/LevelMenu.h"
#include "plana/games/showcase/material_showcase/AgedUnits.h"
#include "plana/games/showcase/material_showcase/UnitCamera.h"
#include "plana/games/showcase/ui_showcase/Bag.h"
#include "plana/games/showcase/ui_showcase/Departures.h"
#include "plana/games/showcase/ui_showcase/Report.h"
#include "plana/games/showcase/ui_showcase/Roster.h"
#include "plana/games/showcase/ui_showcase/RosterStage.h"
#include "plana/games/showcase/ui_showcase/Scan.h"
#include "plana/games/showcase/ui_showcase/SettingsForm.h"
#include "plana/games/showcase/ui_showcase/Storage.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/games/showcase/ui_showcase/Workbench.h"

namespace plana::games::showcase {

void ShowcaseModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    RegisterLevelMenuComponents(Components);
    RegisterAgedUnitsComponents(Components);
    RegisterUnitCameraComponents(Components);
    RegisterBagComponents(Components);
    RegisterDeparturesComponents(Components);
    RegisterReportComponents(Components);
    RegisterRosterComponents(Components);
    RegisterRosterStageComponents(Components);
    RegisterScanComponents(Components);
    RegisterSettingsFormComponents(Components);
    RegisterUiPagesComponents(Components);
    RegisterStorageComponents(Components);
    RegisterWorkbenchComponents(Components);
}

void ShowcaseModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    RegisterLevelMenuSystems(Systems);
    RegisterAgedUnitsSystems(Systems);
    RegisterUnitCameraSystems(Systems);
    RegisterBagSystems(Systems);
    RegisterDeparturesSystems(Systems);
    RegisterReportSystems(Systems);
    RegisterRosterSystems(Systems);
    RegisterRosterStageSystems(Systems);
    RegisterScanSystems(Systems);
    RegisterSettingsFormSystems(Systems);
    RegisterUiPagesSystems(Systems);
    RegisterStorageSystems(Systems);
    RegisterWorkbenchSystems(Systems);
}

}  // namespace plana::games::showcase
