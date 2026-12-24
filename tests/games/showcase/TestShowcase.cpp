#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/LevelMenu.h"
#include "plana/games/showcase/ShowcaseModule.h"
#include "plana/games/showcase/material_showcase/AgedUnits.h"
#include "plana/games/showcase/material_showcase/UnitCamera.h"
#include "plana/games/showcase/ui_showcase/Bag.h"
#include "plana/games/showcase/ui_showcase/Departures.h"
#include "plana/games/showcase/ui_showcase/Report.h"
#include "plana/games/showcase/ui_showcase/Roster.h"
#include "plana/games/showcase/ui_showcase/Scan.h"
#include "plana/games/showcase/ui_showcase/SettingsForm.h"
#include "plana/games/showcase/ui_showcase/Storage.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/games/showcase/ui_showcase/Workbench.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using namespace plana::games::showcase;

namespace {

constexpr const char* UiLevel = "game://scenes/ui_showcase.scene.json";
constexpr const char* MaterialLevel = "game://scenes/material_showcase.scene.json";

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
    REQUIRE(Game.Shown<LevelMenuResource>().Levels.size() == 2u);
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
    const RosterResource& Roster = Game.Shown<RosterResource>();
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
    const RosterResource& Roster = Game.Shown<RosterResource>();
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

TEST_CASE("Showcase: a voice line is read out and moves the face", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.OpenPage("character"_id);
    const RosterResource& Roster = Game.Shown<RosterResource>();
    Game.Send({.Action = "ui_showcase.select_hero_tab"_id, .Item = 3u});
    Game.Send({.Action = "ui_showcase.play_hero_line"_id, .Item = 2u});
    CHECK(Roster.Speaking);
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
    f32 WidestMouth = 0.0f;
    f32 NarrowestMouth = 1.0f;
    for (u32 Frame = 0; Frame < 60u; ++Frame) {
        REQUIRE(Game.Engine.StepFrames(1) == 1u);
        LookAtHero([&](const HeroComponent& /*Hero*/, const anim::ExpressionComponent& Face) {
            WidestMouth = std::max(WidestMouth, Face.AaWeight);
            NarrowestMouth = std::min(NarrowestMouth, Face.AaWeight);
        });
    }
    CHECK(WidestMouth - NarrowestMouth > 0.4f);
    REQUIRE(Game.Engine.StepFrames(180) == 180u);
    CHECK_FALSE(Roster.Speaking);
    LookAtHero([](const HeroComponent& Hero, const anim::ExpressionComponent& Face) {
        const HeroLine& Line = Hero.Lines[2];
        REQUIRE(Line.Relaxed > 0.0f);
        CHECK_THAT(Face.RelaxedWeight, Catch::Matchers::WithinAbs(Line.Relaxed, 0.02));
        CHECK_THAT(Face.HappyWeight, Catch::Matchers::WithinAbs(Line.Happy, 0.02));
        CHECK(Face.AaWeight == 0.0f);
    });
}

TEST_CASE("Showcase: every part built makes the lantern on the bench brighter", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    Game.OpenPage("workbench"_id);
    const WorkbenchResource& Bench = Game.Shown<WorkbenchResource>();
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
    CHECK(Bench.RingRight > core::Degrees{0.0f});
    REQUIRE(Game.Engine.StepFrames(200) == 200u);
    CHECK(Bench.Builds == 1u);
    CHECK(Bench.Built);
    CHECK(Bench.Scrap == Scrap - 35u);
    CHECK(LightNow() > Before * 1.5f);
    Game.Send({.Action = "ui_showcase.build_part"_id});
    REQUIRE(Game.Engine.StepFrames(120) == 120u);
    CHECK(Bench.Builds == 1u);
}

TEST_CASE("Showcase: the first screen opens the material level", "[showcase][game_project]") {
    ShowcaseGame Game("game://scenes/main.scene.json");
    CHECK(Game.Shown<LevelMenuResource>().Levels[1].TitleKey == "level.material");
    Game.Send({.Action = "showcase.open_level"_id, .Item = 1u});
    CHECK(Game.Engine.GetWorld().GetSceneName() == "material_showcase");
    REQUIRE(Game.Shown<AgedUnitsResource>().Units.size() == 5u);
    CHECK(Game.Shown<AgedUnitsResource>().ShowsRow);
}

TEST_CASE("Showcase: a slider ages every part of the chosen unit and of no other", "[showcase][game_project]") {
    ShowcaseGame Game(MaterialLevel);
    Game.Send({.Action = "material_showcase.choose_unit"_id, .Item = 1u});
    CHECK(Game.Shown<AgedUnitsResource>().TitleKey == "aged_unit.wet");
    CHECK(Game.Shown<AgedUnitsResource>().ShowsUnit);
    CHECK(Game.Shown<AgedUnitsResource>().Wetness > 0.0f);
    Game.Send({.Action = "material_showcase.set_wetness"_id, .Input = 0.0f});
    Game.Send({.Action = "material_showcase.set_wear"_id, .Input = 100.0f});
    REQUIRE(Game.Engine.StepFrames(300) == 300u);

    const world::World& World = Game.Engine.GetWorld();
    u32 LayeredParts = 0;
    World.Each<world::ChildOfComponent, world::MaterialOverrideComponent>(
        [&](world::EntityId /*Entity*/,
            const world::ChildOfComponent& ChildOf,
            const world::MaterialOverrideComponent& Material) {
            const auto* Unit = World.TryGet<AgedUnitComponent>(World.Resolve(ChildOf.Parent));
            if (Unit == nullptr) {
                return;
            }
            const core::Vec3 Wanted = Unit->Order == 1u ? core::Vec3{0.0f, Unit->Aging.y, 1.0f} : Unit->Aging;
            CHECK(glm::distance(core::Vec3{Material.ShaderParams}, Wanted) < 1e-3f);
            ++LayeredParts;
        }
    );
    CHECK(LayeredParts == 25u);

    Game.Send({.Action = "material_showcase.reset_unit"_id});
    CHECK(Game.Shown<AgedUnitsResource>().Wear == 0.0f);
}

TEST_CASE("Showcase: changing the unit keeps the view on the same spot", "[showcase][game_project]") {
    ShowcaseGame Game(MaterialLevel);
    const auto EyeOf = [&](u32 Unit) {
        Game.Send({.Action = "material_showcase.choose_view"_id, .Item = 3u});
        Game.Send({.Action = "material_showcase.choose_unit"_id, .Item = Unit});
        REQUIRE(Game.Engine.StepFrames(300) == 300u);
        core::Vec3 Eye{0.0f, 0.0f, 0.0f};
        Game.Engine.GetWorld().Each<UnitCameraComponent>([&](world::EntityId /*Entity*/,
                                                             const UnitCameraComponent& Camera) {
            Eye = Camera.Eye;
        });
        return Eye;
    };
    const core::Vec3 First = EyeOf(0u);
    const core::Vec3 Last = EyeOf(4u);
    CHECK(glm::distance(Last - First, core::Vec3{16.0f, 0.0f, 0.0f}) < 1e-2f);
}

TEST_CASE("Showcase: the material level opens its screen without an error", "[showcase][game_project][ui]") {
    const test::ScopedConsoleSilence Silence;
    ShowcaseModule Module;
    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-showcase-materials", MaterialLevel, 320, 180);
    Config.GameModule = &Module;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the material level test");
    }
    REQUIRE(Engine.StepFrames(3) == 3u);
    REQUIRE(Engine.TryGetUi() != nullptr);
    CHECK(
        Engine.TryGetUi()->GetOpenScreens() ==
        std::vector<std::string>{"game://ui/material_showcase/material_showcase.ui.json"}
    );
}
