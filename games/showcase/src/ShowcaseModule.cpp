#include "plana/games/showcase/ShowcaseModule.h"

#include "plana/gameplay/GameModule.h"
#include "plana/games/showcase/QuitAction.h"
#include "plana/games/showcase/material_showcase/AgedUnits.h"
#include "plana/games/showcase/material_showcase/UnitCamera.h"
#include "plana/games/showcase/toon_showcase/ToonStage.h"
#include "plana/games/showcase/ui_showcase/Bag.h"
#include "plana/games/showcase/ui_showcase/Report.h"
#include "plana/games/showcase/ui_showcase/Roster.h"
#include "plana/games/showcase/ui_showcase/RosterStage.h"
#include "plana/games/showcase/ui_showcase/Scan.h"
#include "plana/games/showcase/ui_showcase/Schedule.h"
#include "plana/games/showcase/ui_showcase/SettingsForm.h"
#include "plana/games/showcase/ui_showcase/Storage.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/games/showcase/ui_showcase/Workbench.h"

namespace plana::games::showcase {

void ShowcaseModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    RegisterQuitActionComponents(Components);
    RegisterAgedUnitsComponents(Components);
    RegisterUnitCameraComponents(Components);
    RegisterToonStageComponents(Components);
    RegisterBagComponents(Components);
    RegisterScheduleComponents(Components);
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
    RegisterQuitActionSystems(Systems);
    RegisterAgedUnitsSystems(Systems);
    RegisterUnitCameraSystems(Systems);
    RegisterToonStageSystems(Systems);
    RegisterBagSystems(Systems);
    RegisterScheduleSystems(Systems);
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
