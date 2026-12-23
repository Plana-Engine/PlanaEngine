#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/LevelMenu.h"
#include "plana/games/showcase/ShowcaseModule.h"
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
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using namespace plana::games::showcase;

namespace {

constexpr const char* UiLevel = "game://scenes/ui_showcase.scene.json";

struct ShowcaseGame {
    const test::ScopedConsoleSilence Silence;
    ShowcaseModule Module;
    runtime::Runtime Engine;

    explicit ShowcaseGame(const char* Scene) {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-showcase", Scene);
        Config.GameModule = &Module;
        REQUIRE(Engine.Initialize(Config));
        test::StepJoinTick(Engine);
        REQUIRE(Engine.StepFrame());
    }

    template <typename ResourceType>
    [[nodiscard]] const ResourceType& Shown() {
        const auto* Resource = Engine.GetWorld().TryGetResource<ResourceType>();
        REQUIRE(Resource != nullptr);
        return *Resource;
    }

    void Send(gameplay::UiActionRequest Request) {
        Engine.GetWorld().SendRequest(std::move(Request));
        REQUIRE(Engine.StepFrames(2) == 2u);
    }

    void OpenPage(core::StringId Title) {
        const world::World& World = Engine.GetWorld();
        std::optional<u32> Order;
        World.Each<UiPageComponent>([&](world::EntityId /*Entity*/, const UiPageComponent& Page) {
            Order = Page.Title == Title ? Page.Order : Order;
        });
        REQUIRE(Order.has_value());
        Send({.Action = "ui_showcase.choose_page"_id, .Item = Order});
        REQUIRE(Shown<UiPagesResource>().Title == Title);
    }
};

}  // namespace

TEST_CASE("Showcase: the first screen opens the UI level and the level's menu leads back", "[showcase][game_project]") {
    ShowcaseGame Game("game://scenes/main.scene.json");
    REQUIRE(Game.Shown<LevelMenuResource>().Levels.size() == 1u);
    CHECK(Game.Shown<LevelMenuResource>().Levels[0].TitleKey == "level.ui");

    Game.Send({.Action = "showcase.open_level"_id, .Item = 7u});
    CHECK(Game.Engine.GetWorld().GetSceneName() == "main");
    Game.Send({.Action = "showcase.open_level"_id, .Item = 0u});
    CHECK(Game.Engine.GetWorld().GetSceneName() == "ui_showcase");
    CHECK(Game.Shown<UiPagesResource>().MenuOpen);
    Game.Send({.Action = "showcase.open_level_menu"_id});
    CHECK(Game.Engine.GetWorld().GetSceneName() == "main");
    CHECK(Game.Shown<LevelMenuResource>().Opened);
}

TEST_CASE("Showcase: the pages turn in both directions and one camera films", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    const u32 Count = Game.Shown<UiPagesResource>().PageCount;
    REQUIRE(Count == 13u);
    Game.Send({.Action = "ui_showcase.previous_page"_id});
    CHECK(Game.Shown<UiPagesResource>().Page == Count - 1);
    CHECK_FALSE(Game.Shown<UiPagesResource>().MenuOpen);
    Game.Send({.Action = "ui_showcase.next_page"_id});
    CHECK(Game.Shown<UiPagesResource>().Page == 0u);
    u32 Filming = 0;
    const world::World& World = Game.Engine.GetWorld();
    World.Each<UiPageComponent, world::CameraComponent>(
        [&](world::EntityId /*Entity*/, const UiPageComponent& /*Page*/, const world::CameraComponent& Camera) {
            Filming += Camera.IsActive ? 1u : 0u;
        }
    );
    CHECK(Filming == 1u);
}

TEST_CASE("Showcase: every page opens its screen without an error", "[showcase][game_project][ui]") {
    const test::ScopedConsoleSilence Silence;
    ShowcaseModule Module;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-showcase-pages", UiLevel, 320, 180);
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the showcase page test");
    }
    test::StepJoinTick(Engine);
    REQUIRE(Engine.StepFrames(2) == 2u);
    REQUIRE(Engine.TryGetUi() != nullptr);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/ui_showcase/menu.ui.json"});
    const u32 Count = Engine.GetWorld().TryGetResource<UiPagesResource>()->PageCount;
    for (u32 Page = 0; Page < Count; ++Page) {
        Engine.GetWorld().SendRequest(gameplay::UiActionRequest{.Action = "ui_showcase.choose_page"_id, .Item = Page});
        REQUIRE(Engine.StepFrames(3) == 3u);
        const std::string Screen = Engine.GetWorld().TryGetResource<UiPagesResource>()->ShownScreen;
        CAPTURE(Screen);
        CHECK(
            Engine.TryGetUi()->GetOpenScreens() ==
            std::vector<std::string>{Screen, "game://ui/ui_showcase/page_bar.ui.json"}
        );
    }
}

TEST_CASE("Showcase: choosing a thing of the bag describes it for all three looks", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    CHECK(Game.Shown<BagResource>().NameKey == "item.compass");
    CHECK(Game.Shown<BagResource>().Items.size() == 7u);
    CHECK(Game.Shown<BagResource>().Weight == "4.0");
    CHECK(Game.Shown<BagResource>().Fill == "80.0%");
    Game.Send({.Action = "ui_showcase.select_item"_id, .Item = 1u});
    CHECK(Game.Shown<BagResource>().NoteKey == "item.lantern.note");
    CHECK(Game.Shown<BagResource>().Selections == 1u);
    CHECK(Game.Shown<BagResource>().Items[0].Resting);
}

TEST_CASE("Showcase: the results count up line by line and end in one grade", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.OpenPage("results"_id);
    CHECK(Game.Shown<ReportResource>().Lines.empty());
    REQUIRE(Game.Engine.StepFrames(240) == 240u);
    CHECK(Game.Shown<ReportResource>().Lines.size() == 5u);
    CHECK(Game.Shown<ReportResource>().Lines[3].Amount == "1,840");
    CHECK(Game.Shown<ReportResource>().Score == "128,400");
    CHECK(Game.Shown<ReportResource>().GradePlays == 1u);
    Game.Send({.Action = "ui_showcase.report_again"_id});
    CHECK_FALSE(Game.Shown<ReportResource>().GradeShown);
}

TEST_CASE("Showcase: the departure board flips to the boat that moved up", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.OpenPage("departures"_id);
    REQUIRE(Game.Engine.StepFrames(200) == 200u);
    const std::string First = Game.Shown<DeparturesResource>().Rows.at(0).Place.at(0).Key;
    const std::string Second = Game.Shown<DeparturesResource>().Rows.at(1).Place.at(0).Key;
    CHECK(First == "place.harbour");
    REQUIRE(Game.Engine.StepFrames(420) == 420u);
    CHECK(Game.Shown<DeparturesResource>().Rows.at(0).Place.at(0).Key == Second);
    CHECK(Game.Shown<DeparturesResource>().Rows.at(0).Place.at(0).FlapScale == core::Vec2{1.0f, 1.0f});
}

TEST_CASE("Showcase: the settings form stamps a saved form until a value changes", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.Send({.Action = "ui_showcase.set_music"_id, .Input = 25.0f});
    Game.Send({.Action = "ui_showcase.set_name"_id, .Text = "바다"});
    CHECK(Game.Shown<SettingsFormResource>().MusicText == "25");
    Game.Send({.Action = "ui_showcase.save_settings"_id});
    CHECK(Game.Shown<SettingsFormResource>().Stamped);
    Game.Send({.Action = "ui_showcase.set_subtitles"_id, .Input = 0.0f});
    CHECK_FALSE(Game.Shown<SettingsFormResource>().Stamped);
    Game.Send({.Action = "ui_showcase.reset_settings"_id});
    CHECK(Game.Shown<SettingsFormResource>().MusicText == "60");
    CHECK(Game.Shown<SettingsFormResource>().CarrierName == "하루");
}

TEST_CASE("Showcase: dropping a thing on a drawer swaps the two drawers", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    const std::string Lantern = Game.Shown<StorageResource>().Drawers.at(0).Picture;
    const std::string Compass = Game.Shown<StorageResource>().Drawers.at(1).Picture;
    Game.Send({.Action = "ui_showcase.drop_in_drawer"_id, .Text = "0", .Item = 1u});
    CHECK(Game.Shown<StorageResource>().Drawers.at(1).Picture == Lantern);
    CHECK(Game.Shown<StorageResource>().Drawers.at(0).Picture == Compass);
    Game.Send({.Action = "ui_showcase.drop_in_drawer"_id, .Text = "no drawer", .Item = 1u});
    CHECK(Game.Shown<StorageResource>().Drawers.at(1).Picture == Lantern);
    Game.Send({.Action = "ui_showcase.sort_drawers"_id});
    const std::vector<DrawerItem>& Drawers = Game.Shown<StorageResource>().Drawers;
    const u32 Used = Game.Shown<StorageResource>().Used;
    for (u32 Drawer = 0; Drawer < Drawers.size(); ++Drawer) {
        CHECK(Drawers[Drawer].Filled == (Drawer < Used));
    }
}

TEST_CASE("Showcase: the scan locks what is in view and a hit takes shield", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.OpenPage("scan"_id);
    REQUIRE(Game.Engine.StepFrames(90) == 90u);
    CHECK(Game.Shown<ScanResource>().Known);
    CHECK(std::ranges::count(Game.Shown<ScanResource>().Targets, true, &ScanTargetItem::Locked) == 1);
    Game.Send({.Action = "ui_showcase.take_hit"_id});
    CHECK(Game.Shown<ScanResource>().Hits == 1u);
    CHECK(Game.Shown<ScanResource>().Shield < 1.0f);
}

TEST_CASE("Showcase: the gear levels up while its materials last", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    const u32 Level = Game.Shown<UpgradeResource>().Level;
    for (u32 Press = 0; Press < 5; ++Press) {
        Game.Send({.Action = "ui_showcase.upgrade_gear"_id});
    }
    REQUIRE(Game.Engine.StepFrames(120) == 120u);
    CHECK(Game.Shown<UpgradeResource>().Upgrades == 3u);
    CHECK(Game.Shown<UpgradeResource>().Refused);
    CHECK(Game.Shown<UpgradeResource>().Level == Level + 1);
}

TEST_CASE("Showcase: the shop sells only what the coins pay for", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.Send({.Action = "ui_showcase.buy"_id, .Item = 5u});
    CHECK(Game.Shown<ShopResource>().Offers.at(5).Owned == 0u);
    CHECK(Game.Shown<ShopResource>().Offers.at(5).TooDear);
    Game.Send({.Action = "ui_showcase.buy"_id, .Item = 0u});
    REQUIRE(Game.Engine.StepFrames(60) == 60u);
    CHECK(Game.Shown<ShopResource>().Coins == "1,130");
    CHECK(Game.Shown<ShopResource>().Offers.at(0).Owned == 3u);
}

TEST_CASE("Showcase: a line of the dialogue is read out before its answers appear", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.OpenPage("dialogue"_id);
    CHECK(Game.Shown<DialogueResource>().VisibleRatio < 1.0f);
    Game.Send({.Action = "ui_showcase.continue_dialogue"_id});
    CHECK(Game.Shown<DialogueResource>().Waiting);
    Game.Send({.Action = "ui_showcase.continue_dialogue"_id});
    CHECK(Game.Shown<DialogueResource>().TextKey == "dialogue.cargo");
    CHECK(Game.Shown<DialogueResource>().Choices.empty());
    Game.Send({.Action = "ui_showcase.continue_dialogue"_id});
    REQUIRE(Game.Shown<DialogueResource>().Choices.size() == 2u);
    Game.Send({.Action = "ui_showcase.answer"_id, .Item = 0u});
    CHECK(Game.Shown<DialogueResource>().SpeakerKey == "speaker.keeper");
}
