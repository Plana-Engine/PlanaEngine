#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/LevelMenu.h"
#include "plana/games/showcase/ShowcaseModule.h"
#include "plana/games/showcase/ui_showcase/Bag.h"
#include "plana/games/showcase/ui_showcase/Report.h"
#include "plana/games/showcase/ui_showcase/Roster.h"
#include "plana/games/showcase/ui_showcase/Scan.h"
#include "plana/games/showcase/ui_showcase/Schedule.h"
#include "plana/games/showcase/ui_showcase/SettingsForm.h"
#include "plana/games/showcase/ui_showcase/Storage.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/games/showcase/ui_showcase/Workbench.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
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

TEST_CASE("Showcase: a menu of twelve levels fits the screen and picks its last one", "[showcase][game_project]") {
    constexpr usize LevelCount = 12;
    ShowcaseGame Game("game://scenes/main.scene.json");
    world::World& World = Game.Engine.GetWorld();
    std::vector<ShowcaseLevel>& Levels = World.Get<LevelMenuComponent>(World.Find<LevelMenuComponent>()).Levels;
    Levels.resize(LevelCount, {.Name = "ui"_id, .Scene = core::ScenePath("game://scenes/main.scene.json")});
    std::swap(Levels.front(), Levels.back());
    *World.TryGetResource<LevelMenuResource>() = {};
    REQUIRE(Game.Engine.StepFrames(3) == 3u);

    world::World& Ui = Game.Engine.TryGetUi()->GetWorld();
    const core::Vec2 Screen = Ui.Get<ui::NodeRuntimeComponent>(Ui.FindEntityByName("level_menu")).SizePixels;
    std::vector<core::Vec2> Centers;
    Ui.Each<ui::ButtonComponent, ui::NodeRuntimeComponent>(
        [&](world::EntityId /*Entity*/, const ui::ButtonComponent& /*Button*/, const ui::NodeRuntimeComponent& Row) {
            const f32 Cos = std::abs(std::cos(Row.DrawRotation.Value));
            const f32 Sin = std::abs(std::sin(Row.DrawRotation.Value));
            const core::Vec2 Half = Row.SizePixels * 0.5f;
            const core::Vec2 Reach{(Half.x * Cos) + (Half.y * Sin), (Half.x * Sin) + (Half.y * Cos)};
            CHECK(Row.DrawCenterPixels.x - Reach.x >= 0.0f);
            CHECK(Row.DrawCenterPixels.y - Reach.y >= 0.0f);
            CHECK(Row.DrawCenterPixels.x + Reach.x <= Screen.x);
            CHECK(Row.DrawCenterPixels.y + Reach.y <= Screen.y);
            Centers.push_back(Row.DrawCenterPixels);
        }
    );
    REQUIRE(Centers.size() == LevelCount);

    const auto Press = [&Game](platform::KeyCode Key, std::optional<core::Vec2> Pointer) {
        for (const bool Down : {false, true, false}) {
            platform::InputFrame Input{};
            Input.PointerPosition = Pointer.value_or(core::Vec2{});
            Input.SetKeyDown(Key, Down);
            Game.Engine.GetPlatform().InjectInput(Input);
            REQUIRE(Game.Engine.StepFrame());
        }
    };
    SECTION("With a gamepad") {
        // The first press selects the first row.
        for (usize Row = 0; Row < LevelCount; ++Row) {
            Press(platform::KeyCode::GamepadDpadDown, std::nullopt);
        }
        Press(platform::KeyCode::GamepadSouth, std::nullopt);
    }
    SECTION("With the mouse") {
        Press(platform::KeyCode::MouseLeft, std::ranges::max(Centers, {}, &core::Vec2::y));
    }
    REQUIRE(Game.Engine.StepFrames(3) == 3u);
    CHECK(World.GetSceneName() == "ui_showcase");
}

TEST_CASE("Showcase: the pages turn in both directions and one camera films", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    const u32 Count = Game.Shown<UiPagesResource>().PageCount;
    REQUIRE(Count == 12u);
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

TEST_CASE("Showcase: the schedule board flips to the event that moved up", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.OpenPage("schedule"_id);
    REQUIRE(Game.Engine.StepFrames(200) == 200u);
    const std::string First = Game.Shown<ScheduleResource>().Rows.at(0).Event.at(0).Key;
    const std::string Second = Game.Shown<ScheduleResource>().Rows.at(1).Event.at(0).Key;
    CHECK(First == "event.world_boss");
    REQUIRE(Game.Engine.StepFrames(420) == 420u);
    CHECK(Game.Shown<ScheduleResource>().Rows.at(0).Event.at(0).Key == Second);
    CHECK(Game.Shown<ScheduleResource>().Rows.at(0).Event.at(0).FlapScale == core::Vec2{1.0f, 1.0f});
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
    CHECK(Game.Shown<SettingsFormResource>().PlayerName == "하루");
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

TEST_CASE("Showcase: a hero levels up while the materials last", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    REQUIRE(Game.Shown<RosterResource>().Level == 63u);
    CHECK(Game.Shown<RosterResource>().ShowsStats);
    for (u32 Press = 0; Press < 20; ++Press) {
        Game.Send({.Action = "ui_showcase.level_hero_up"_id});
    }
    REQUIRE(Game.Engine.StepFrames(300) == 300u);
    CHECK(Game.Shown<RosterResource>().Materials == 2u);
    CHECK(Game.Shown<RosterResource>().LevelUpRefused);
    CHECK(Game.Shown<RosterResource>().LevelUps == 4u);
    CHECK(Game.Shown<RosterResource>().Level == 67u);
}

TEST_CASE("Showcase: two heroes trade gear when one takes what the other holds", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    const auto& Roster = Game.Shown<RosterResource>();
    REQUIRE(Roster.Gears.size() == 4u);
    CHECK(Roster.GearEquipped);
    const std::string Mora = Roster.Gears[0].Holder;
    const std::string Lumen = Roster.Gears[1].Holder;
    Game.Send({.Action = "ui_showcase.select_hero_gear"_id, .Item = 1u});
    CHECK(Roster.GearTakenFromOther);
    Game.Send({.Action = "ui_showcase.equip_hero_gear"_id});
    CHECK(Roster.GearEquipped);
    CHECK(Roster.Gears[1].Holder == Mora);
    CHECK(Roster.Gears[0].Holder == Lumen);
    Game.Send({.Action = "ui_showcase.select_hero_gear"_id, .Item = 3u});
    Game.Send({.Action = "ui_showcase.equip_hero_gear"_id});
    CHECK(Roster.Gears[3].Holder == Mora);
    CHECK_FALSE(Roster.Gears[1].Held);
}

TEST_CASE("Showcase: a skill opens after the one before it is learned", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    const auto& Roster = Game.Shown<RosterResource>();
    REQUIRE(Roster.Skills.size() == 8u);
    REQUIRE(Roster.Links.size() == 7u);
    const u32 Points = Roster.SkillPoints;
    Game.Send({.Action = "ui_showcase.select_hero_skill"_id, .Item = 6u});
    CHECK_FALSE(Roster.Skills[6].Open);
    Game.Send({.Action = "ui_showcase.learn_hero_skill"_id});
    CHECK(Roster.SkillPoints == Points);
    Game.Send({.Action = "ui_showcase.select_hero_skill"_id, .Item = 4u});
    Game.Send({.Action = "ui_showcase.learn_hero_skill"_id});
    CHECK(Roster.SkillPoints == Points - 1);
    CHECK(Roster.Skills[4].Known);
    CHECK(Roster.Skills[6].Open);
}

TEST_CASE("Showcase: a voice line is read out and changes the face", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.OpenPage("character"_id);
    const auto& Roster = Game.Shown<RosterResource>();
    Game.Send({.Action = "ui_showcase.select_hero_tab"_id, .Item = 3u});
    Game.Send({.Action = "ui_showcase.play_hero_line"_id, .Item = 2u});
    CHECK(Roster.LineRatio < 0.5f);
    const auto LookAtHero = [&Game, &Roster](const auto& Look) {
        Game.Engine.GetWorld().Each<HeroComponent, anim::ExpressionComponent>(
            [&](world::EntityId /*Entity*/, const HeroComponent& Hero, const anim::ExpressionComponent& Face) {
                if (Hero.Order == Roster.Hero) {
                    Look(Hero, Face);
                }
            }
        );
    };
    REQUIRE(Game.Engine.StepFrames(240) == 240u);
    CHECK(Roster.LineRatio == 1.0f);
    LookAtHero([](const HeroComponent& Hero, const anim::ExpressionComponent& Face) {
        const HeroLine& Line = Hero.Lines[2];
        REQUIRE(Line.Relaxed > 0.0f);
        CHECK(Face.RelaxedWeight == Catch::Approx(Line.Relaxed).margin(0.02));
        CHECK(Face.HappyWeight == Catch::Approx(Line.Happy).margin(0.02));
    });
}

TEST_CASE("Showcase: a hero greets once when it steps into view", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    const auto StateOf = [&Game](u32 Order) {
        core::StringId State;
        Game.Engine.GetWorld().Each<HeroComponent, anim::AnimatorRuntimeComponent>(
            [&](world::EntityId /*Entity*/, const HeroComponent& Hero, const anim::AnimatorRuntimeComponent& Animator) {
                State = Hero.Order == Order ? Animator.ActiveCustomStateName : State;
            }
        );
        return State;
    };
    CHECK(StateOf(0u) != "Greeting"_id);
    Game.OpenPage("character"_id);
    REQUIRE(Game.Engine.StepFrames(10) == 10u);
    CHECK(StateOf(0u) == "Greeting"_id);
    CHECK(StateOf(1u) != "Greeting"_id);
    Game.Send({.Action = "ui_showcase.select_hero"_id, .Item = 1u});
    REQUIRE(Game.Engine.StepFrames(10) == 10u);
    CHECK(StateOf(1u) == "Greeting"_id);
    REQUIRE(Game.Engine.StepFrames(300) == 300u);
    CHECK(StateOf(1u) != "Greeting"_id);
}

TEST_CASE("Showcase: every part built makes the lantern on the bench brighter", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.OpenPage("workbench"_id);
    const auto& Bench = Game.Shown<WorkbenchResource>();
    const auto LightNow = [&Game] {
        f32 Lumens = 0.0f;
        Game.Engine.GetWorld().Each<BenchLightComponent, world::PointLightComponent>(
            [&](world::EntityId /*Entity*/,
                const BenchLightComponent& /*Light*/,
                const world::PointLightComponent& Point) {
                Lumens = Point.IntensityLm;
            }
        );
        return Lumens;
    };
    const f32 Before = LightNow();
    const u32 Scrap = Bench.Scrap;
    Game.Send({.Action = "ui_showcase.build_part"_id});
    CHECK(Bench.Builds == 0u);
    CHECK(Bench.HeldRatio > 0.0f);
    REQUIRE(Game.Engine.StepFrames(200) == 200u);
    CHECK(Bench.Builds == 1u);
    CHECK(Bench.Built);
    CHECK(Bench.Scrap == Scrap - 35u);
    CHECK(LightNow() > Before * 1.5f);
    Game.Send({.Action = "ui_showcase.build_part"_id});
    REQUIRE(Game.Engine.StepFrames(120) == 120u);
    CHECK(Bench.Builds == 1u);
}
