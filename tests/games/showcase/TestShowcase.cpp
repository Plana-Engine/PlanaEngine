#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/LevelVariants.h"
#include "plana/games/showcase/ShowcaseModule.h"
#include "plana/games/showcase/ViewCamera.h"
#include "plana/games/showcase/material_showcase/AgedUnits.h"
#include "plana/games/showcase/toon_showcase/ToonStage.h"
#include "plana/games/showcase/ui_showcase/Bag.h"
#include "plana/games/showcase/ui_showcase/Report.h"
#include "plana/games/showcase/ui_showcase/Roster.h"
#include "plana/games/showcase/ui_showcase/Scan.h"
#include "plana/games/showcase/ui_showcase/Schedule.h"
#include "plana/games/showcase/ui_showcase/SettingsForm.h"
#include "plana/games/showcase/ui_showcase/Storage.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/games/showcase/ui_showcase/Workbench.h"
#include "plana/games/showcase/weather_showcase/WeatherPicker.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/weather/WeatherComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using namespace plana::games::showcase;

namespace {

constexpr const char* UiLevel = "game://scenes/ui.scene.json";
constexpr const char* MaterialLevel = "game://scenes/material.scene.json";
constexpr const char* WeatherLevel = "game://scenes/weather.scene.json";
constexpr const char* WaterLevel = "game://scenes/water.scene.json";

struct ShowcaseGame {
    const test::ScopedConsoleSilence Silence;
    ShowcaseModule Module;
    runtime::Runtime Engine;

    explicit ShowcaseGame(const char* Scene) {
        const runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-showcase", Scene);
        REQUIRE(Engine.Initialize(Config, &Module));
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

TEST_CASE("Showcase: leaving the list of pages ends the game", "[showcase][game_project]") {
    ShowcaseGame Game(UiLevel);
    CHECK(Game.Shown<UiPagesResource>().MenuOpen);
    CHECK_FALSE(Game.Engine.GetPlatform().ShouldQuit());
    Game.Engine.GetWorld().SendRequest(gameplay::UiActionRequest{.Action = "showcase.quit"_id});
    REQUIRE(Game.Engine.StepFrame());
    CHECK(Game.Engine.GetPlatform().ShouldQuit());
}

TEST_CASE("Showcase: the toon level lights and films the character as chosen", "[showcase][game_project]") {
    ShowcaseGame Game("game://scenes/toon.scene.json");
    const world::World& World = Game.Engine.GetWorld();
    const world::EntityId Camera = World.Find<ToonStageComponent>();
    const world::EntityId Sun = World.Find<world::DirectionalLightComponent>();
    REQUIRE(Camera.IsValid());
    REQUIRE(Sun.IsValid());
    const ToonStageComponent Stage = World.Get<ToonStageComponent>(Camera);

    for (u32 Light = 0; Light < Stage.Lights.size(); ++Light) {
        Game.Send({.Action = "toon_showcase.choose_light"_id, .Item = Light});
        CHECK(Game.Shown<ToonStageResource>().Lights[Light].Current);
        CHECK(World.Get<world::DirectionalLightComponent>(Sun).IlluminanceLux == Stage.Lights[Light].IlluminanceLux);
        CHECK(World.Get<world::EnvironmentComponent>(Sun).SkyTexturePath == Stage.Lights[Light].SkyTexturePath);
        CHECK(World.Get<world::ExposureComponent>(Camera).Ev100 == Stage.Lights[Light].Ev100);
    }

    const core::Quat Before = World.Get<world::TransformComponent>(Sun).Rotation;
    Game.Send({.Action = "toon_showcase.turn_light"_id, .Value = {.Slider = 90.0f}});
    const core::Quat After = World.Get<world::TransformComponent>(Sun).Rotation;
    CHECK(glm::degrees(glm::angle(After * glm::inverse(Before))) == Catch::Approx(90.0f).margin(0.1f));
    Game.Send({.Action = "toon_showcase.choose_light"_id, .Item = 0u});
    CHECK(Game.Shown<ToonStageResource>().LightTurn == 0.0f);

    const u32 Last = static_cast<u32>(Stage.Views.size()) - 1;
    Game.Send({.Action = "toon_showcase.choose_view"_id, .Item = Last});
    REQUIRE(Game.Engine.StepFrames(180) == 180u);
    const ToonStageComponent& Filming = World.Get<ToonStageComponent>(Camera);
    CHECK(glm::distance(Filming.Eye, Stage.Views[Last].Eye * Filming.ViewScale) < 0.01f);

    for (u32 Mood = 0; Mood < Stage.Moods.size(); ++Mood) {
        Game.Send({.Action = "toon_showcase.choose_mood"_id, .Item = Mood});
        REQUIRE(Game.Engine.StepFrames(180) == 180u);
        const render::RenderScene Scene = Game.Engine.BuildWorldRenderScene({.WaitForAssets = true});
        const auto Face = std::ranges::find_if(Scene.Objects, &render::RenderObject::HasFaceFrame);
        REQUIRE(Face != Scene.Objects.end());
        CHECK(Face->EyeLook.PupilScale == Catch::Approx(Stage.Moods[Mood].PupilScale).margin(0.01f));
        CHECK(Face->EyeLook.Catchlight == Catch::Approx(Stage.Moods[Mood].EyeCatchlightStrength).margin(0.01f));
        CHECK(Face->EyeLook.Tremble == Catch::Approx(Stage.Moods[Mood].EyeTrembleStrength).margin(0.01f));
    }

    const world::EntityId Character = World.Find<anim::SkinnedMeshRuntimeComponent>();
    std::vector<core::Mat4> LastPose;
    for (u32 Pose = 0; Pose < Stage.Poses.size(); ++Pose) {
        INFO(Stage.Poses[Pose].Name.GetText());
        Game.Send({.Action = "toon_showcase.choose_pose"_id, .Item = Pose});
        REQUIRE(Game.Engine.StepFrames(60) == 60u);
        const std::vector<core::Mat4>& Now = World.Get<anim::SkinnedMeshRuntimeComponent>(Character).ModelSpaceMatrices;
        CHECK(Now != LastPose);
        LastPose = Now;
    }
}

TEST_CASE("Showcase: every cooked character can stand in the toon level", "[showcase][game_project]") {
    ShowcaseGame Game("game://scenes/toon.scene.json");
    const world::World& World = Game.Engine.GetWorld();
    REQUIRE(Game.Engine.StepFrames(2) == 2u);
    const std::vector<ToonCharacterItem> Characters = Game.Shown<ToonStageResource>().Characters;
    const auto Shown = [&] {
        const world::EntityId Entity = World.Find<anim::SkinnedMeshComponent, world::MeshComponent>();
        REQUIRE(Entity.IsValid());
        return World.Get<world::MeshComponent>(Entity).MeshAssetPath.GetPath();
    };
    CHECK(Shown().contains("/toon_2a7."));
    for (const char* Name : {"avatar_flora", "toon_2a7"}) {
        const auto Item = std::ranges::find(Characters, Name, &ToonCharacterItem::Name);
        REQUIRE(Item != Characters.end());
        const auto Index = static_cast<u32>(Item - Characters.begin());
        Game.Send({.Action = "toon_showcase.choose_character"_id, .Item = Index});
        REQUIRE(Game.Engine.StepFrames(5) == 5u);
        CHECK(Shown().contains(std::format("/{}.", Name)));
        CHECK(Game.Shown<ToonStageResource>().Characters[Index].Current);
        const world::EntityId Camera = World.Find<ToonStageComponent>();
        const f32 Scale = World.Get<ToonStageComponent>(Camera).ViewScale;
        INFO(Name << " " << Scale);
        CHECK((std::string_view(Name) == "toon_2a7" ? std::abs(Scale - 1.0f) < 0.02f : Scale > 1.03f));
    }
}

TEST_CASE("Showcase: a level with a day and a night scene switches between them", "[showcase][game_project]") {
    const std::string Level = GENERATE("smoke", "explosion");
    CAPTURE(Level);
    const std::string Scene = "game://scenes/" + Level + ".scene.json";
    ShowcaseGame Game(Scene.c_str());
    REQUIRE(Game.Shown<LevelVariantsResource>().Variants.size() == 2u);

    Game.Send({.Action = "showcase.open_variant"_id, .Item = 7u});
    CHECK(Game.Engine.GetWorld().GetSceneName() == Level);
    Game.Send({.Action = "showcase.open_variant"_id, .Item = 1u});
    CHECK(Game.Engine.GetWorld().GetSceneName() == Level + "_night");
    CHECK(Game.Shown<LevelVariantsResource>().Opened);
    Game.Send({.Action = "showcase.open_variant"_id, .Item = 0u});
    CHECK(Game.Engine.GetWorld().GetSceneName() == Level);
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
    const runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-showcase-pages", UiLevel, 320, 180);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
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
        const std::string Screen = Engine.GetWorld().TryGetResource<UiPagesResource>()->ShownScreen.GetPath();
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
    Game.Send({.Action = "ui_showcase.set_music"_id, .Value = {.Slider = 25.0f}});
    Game.Send({.Action = "ui_showcase.set_name"_id, .Text = "바다"});
    CHECK(Game.Shown<SettingsFormResource>().MusicText == "25");
    Game.Send({.Action = "ui_showcase.save_settings"_id});
    CHECK(Game.Shown<SettingsFormResource>().Stamped);
    Game.Send({.Action = "ui_showcase.set_subtitles"_id, .Value = {.Checked = false}});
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

TEST_CASE("Showcase: the material level starts with all five units in view", "[showcase][game_project]") {
    ShowcaseGame Game(MaterialLevel);
    REQUIRE(Game.Shown<AgedUnitsResource>().Units.size() == 5u);
    CHECK(Game.Shown<AgedUnitsResource>().ShowsRow);
}

TEST_CASE("Showcase: a slider ages every part of the chosen unit and of no other", "[showcase][game_project]") {
    ShowcaseGame Game(MaterialLevel);
    Game.Send({.Action = "material_showcase.choose_unit"_id, .Item = 1u});
    CHECK(Game.Shown<AgedUnitsResource>().TitleKey == "aged_unit.wet");
    CHECK(Game.Shown<AgedUnitsResource>().ShowsUnit);
    CHECK(Game.Shown<AgedUnitsResource>().Wetness > 0.0f);
    Game.Send({.Action = "material_showcase.set_wetness"_id, .Value = {.Slider = 0.0f}});
    Game.Send({.Action = "material_showcase.set_wear"_id, .Value = {.Slider = 100.0f}});
    REQUIRE(Game.Engine.StepFrames(300) == 300u);

    const world::World& World = Game.Engine.GetWorld();
    std::set<u32> CheckedUnits;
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
            CheckedUnits.insert(Unit->Order);
        }
    );
    CHECK(CheckedUnits.size() == 5u);

    Game.Send({.Action = "material_showcase.reset_unit"_id});
    CHECK(Game.Shown<AgedUnitsResource>().Wear == 0.0f);
}

TEST_CASE("Showcase: changing the unit keeps the view on the same spot", "[showcase][game_project]") {
    ShowcaseGame Game(MaterialLevel);
    const auto EyeOf = [&](u32 Unit) {
        Game.Send({.Action = "showcase.choose_view"_id, .Item = 3u});
        Game.Send({.Action = "material_showcase.choose_unit"_id, .Item = Unit});
        REQUIRE(Game.Engine.StepFrames(300) == 300u);
        core::Vec3 Eye{0.0f, 0.0f, 0.0f};
        Game.Engine.GetWorld().Each<ViewCameraComponent>([&](world::EntityId /*Entity*/,
                                                             const ViewCameraComponent& Camera) {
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
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the material level test");
    }
    REQUIRE(Engine.StepFrames(3) == 3u);
    REQUIRE(Engine.TryGetUi() != nullptr);
    CHECK(
        Engine.TryGetUi()->GetOpenScreens() ==
        std::vector<std::string>{"game://ui/material_showcase/material_showcase.ui.json"}
    );
}

TEST_CASE(
    "Showcase: the weather level offers every weather and turns the sky to the chosen one",
    "[showcase][weather]"
) {
    ShowcaseGame Game(WeatherLevel);
    const std::vector<WeatherItem>& Weathers = Game.Shown<WeatherPickerResource>().Weathers;
    REQUIRE(Weathers.size() == 9u);
    CHECK(Game.Shown<ViewCameraResource>().Views.size() == 6u);
    for (u32 Item = 0; Item < Weathers.size(); ++Item) {
        Game.Send({.Action = "weather_showcase.choose_weather"_id, .Item = Item});
        CHECK(std::ranges::count(Weathers, true, &WeatherItem::Current) == 1);
        CHECK(Weathers[Item].Current);
        CHECK(Game.Shown<WeatherPickerResource>().TitleKey == Weathers[Item].NameKey);
    }
    const auto Snow = std::ranges::find(Weathers, "weather.snow", &WeatherItem::NameKey);
    REQUIRE(Snow != Weathers.end());
    Game.Send(
        {.Action = "weather_showcase.choose_weather"_id,
         .Item = static_cast<u32>(std::distance(Weathers.begin(), Snow))}
    );
    REQUIRE(Game.Engine.StepFrames(600) == 600u);
    Game.Engine.GetWorld().Each<weather::WeatherRuntimeComponent>([](world::EntityId /*Entity*/,
                                                                     const weather::WeatherRuntimeComponent& Now) {
        CHECK(Now.Now.SnowPerHourMm > 0.0f);
        CHECK(Now.SnowCoverRatio > 0.0f);
    });
}

TEST_CASE("Showcase: the weather level opens its screen without an error", "[showcase][weather][ui]") {
    const test::ScopedConsoleSilence Silence;
    ShowcaseModule Module;
    const runtime::RuntimeConfig Config = test::MakeGpuSceneConfig("plana-showcase-weather", WeatherLevel, 320, 180);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config, &Module)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the weather screen test");
    }
    test::StepJoinTick(Engine);
    REQUIRE(Engine.StepFrames(3) == 3u);
    REQUIRE(Engine.TryGetUi() != nullptr);
    CHECK(
        Engine.TryGetUi()->GetOpenScreens() ==
        std::vector<std::string>{"game://ui/weather_showcase/weather_showcase.ui.json"}
    );
}

TEST_CASE("Showcase: the stream carries the driftwood away and the stone sinks", "[showcase][game_project]") {
    ShowcaseGame Game(WaterLevel);
    const auto PlaceOf = [&](std::string_view Name) {
        std::optional<core::WorldPosition64> Place;
        Game.Engine.GetWorld().Each<world::NameComponent, world::TransformComponent>(
            [&](world::EntityId /*Entity*/, const world::NameComponent& Entity, const world::TransformComponent& At) {
                Place = Entity.Name == Name ? At.Position : Place;
            }
        );
        REQUIRE(Place.has_value());
        return *Place;
    };
    const core::WorldPosition64 RapidsStart = PlaceOf("LogRapids");
    const core::WorldPosition64 StreamStart = PlaceOf("LogStream");
    REQUIRE(Game.Engine.StepFrames(600) == 600u);
    // How far they get differs, because a log can catch on a stone.
    CHECK(PlaceOf("LogRapids").Z < RapidsStart.Z - 1.0);
    CHECK(PlaceOf("LogStream").Z < StreamStart.Z - 1.0);
    CHECK(PlaceOf("LogPool").Y == Catch::Approx(0.0).margin(0.1));
    CHECK(PlaceOf("RiverStone").Y < -0.3);
}
