#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestUiFiles.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct LanguageResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    u32 Chosen = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<LanguageResource>("Test game language setting")
                                                           .Field("Chosen", &LanguageResource::Chosen)
                                                           .Build();
        return Descriptor;
    }
};

constexpr const char* LanguageMenu = R"({
  "schema_version": 5,
  "screen": "language",
  "input_mode": "menu",
  "cancel_action": "settings.close",
  "entities": [
    {"name": "row", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px",
               "overflow_x": "Clip", "overflow_y": "Clip"}}},
    {"name": "language", "components": {
      "Node": {"width": "400px", "height": "60px"},
      "Panel": {},
      "Button": {"style": "button"},
      "Dropdown": {},
      "UiAction": {"name": "settings.language"},
      "ChildOf": {"parent": "row"}}},
    {"name": "face", "components": {
      "Node": {},
      "Text": {"key": "lang.none", "style": "body"},
      "ChildOf": {"parent": "language"}}},
    {"name": "popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "100%",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"},
      "Popup": {},
      "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "language"}}},
    {"name": "english", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"},
      "ChildOf": {"parent": "popup"}}},
    {"name": "english_text", "components": {
      "Node": {}, "Text": {"key": "lang.en", "style": "body"},
      "ChildOf": {"parent": "english"}}},
    {"name": "korean", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"},
      "ChildOf": {"parent": "popup"}}},
    {"name": "korean_text", "components": {
      "Node": {}, "Text": {"key": "lang.ko", "style": "body", "args": {"region": "KR"}},
      "ChildOf": {"parent": "korean"}}},
    {"name": "japanese", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"},
      "ChildOf": {"parent": "popup"}}},
    {"name": "japanese_text", "components": {
      "Node": {}, "Text": {"key": "lang.ja", "style": "body"},
      "ChildOf": {"parent": "japanese"}}},
    {"name": "apply", "components": {
      "Node": {"position_type": "Absolute", "left": "250px", "top": "200px", "width": "400px", "height": "60px"},
      "Panel": {},
      "Button": {"style": "button"},
      "UiAction": {"name": "settings.apply"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return test::ValueOf(Parsed);
}

core::Json Edited(std::string_view Old, std::string_view New) {
    std::string Text(LanguageMenu);
    const usize At = Text.find(Old);
    REQUIRE(At != std::string::npos);
    Text.replace(At, Old.size(), New);
    return Parse(Text);
}

struct LanguageWorld {
    world::World Game;
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};

    LanguageWorld() {
        Game.RegisterGameResource<LanguageResource>();
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetGameWorld(&Game);
        Ui.SetActionNames({"settings.apply"_id, "settings.close"_id, "settings.language"_id});
        REQUIRE(Ui.LoadScreen("game://ui/language.ui.json", Parse(LanguageMenu)));
        Update();
    }

    world::EntityId Find(std::string_view Name) {
        return Ui.GetWorld().FindEntityByName(Name);
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    ui::UiInputResult Click(core::Vec2 At) {
        return Ui.HandleInput(
            ui::UiInput{
                .PointerPresent = true,
                .PointerPixels = At,
                .PointerPressed = true,
                .PointerDown = false,
                .PointerReleased = true,
            }
        );
    }

    ui::UiInputResult Keys(const ui::UiInput& Input) {
        return Ui.HandleInput(Input);
    }

    bool Open() {
        return Ui.GetWorld().Get<ui::DropdownRuntimeComponent>(Find("language")).Open;
    }

    u32 Selected() {
        return Ui.GetWorld().Get<ui::DropdownComponent>(Find("language")).Selected;
    }

    world::EntityId Focused() {
        return Ui.GetWorld().Resolve(Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused);
    }

    const ui::NodeRuntimeComponent& Placed(std::string_view Name) {
        return Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Find(Name));
    }

    const ui::TextComponent& Face() {
        return Ui.GetWorld().Get<ui::TextComponent>(Find("face"));
    }
};

using Actions = std::vector<ui::UiRequestedAction>;

constexpr core::Vec2 OnDropdown{300.0f, 130.0f};
constexpr core::Vec2 OnKorean{300.0f, 250.0f};
constexpr core::Vec2 OnApplyUncovered{600.0f, 230.0f};

}  // namespace

TEST_CASE("A dropdown opens its list over the screen and asks for the chosen option's index", "[ui][dropdown]") {
    LanguageWorld Test;
    CHECK_FALSE(Test.Placed("popup").Shown);
    CHECK(Test.Face().Key == "lang.en"_id);

    const ui::UiInputResult Opened = Test.Click(OnDropdown);
    CHECK(Opened.Actions.empty());
    CHECK(Test.Open());
    Test.Update();
    CHECK(Test.Placed("popup").Shown);
    CHECK_FALSE(Test.Focused().IsValid());
    CHECK(Test.Placed("korean").PositionPixels == core::Vec2{100.0f, 220.0f});
    CHECK(Test.Placed("popup").ClipMaxPixels == core::Vec2{1920.0f, 1080.0f});
    CHECK(Test.Placed("korean").StackIndex > Test.Placed("apply").StackIndex);

    const ui::UiInputResult Chosen = Test.Click(OnKorean);
    CHECK(Chosen.Actions == Actions{{.Action = "settings.language"_id, .Value = {.Option = 1u}}});
    CHECK_FALSE(Test.Open());
    CHECK(Test.Selected() == 1u);
    CHECK_FALSE(Test.Focused().IsValid());
    Test.Update();
    CHECK_FALSE(Test.Placed("popup").Shown);
    CHECK(Test.Face().Key == "lang.ko"_id);
    CHECK(Test.Face().Args.Find("region") != nullptr);

    CHECK(Test.Click(OnKorean).Actions == Actions{{.Action = "settings.apply"_id}});
}

TEST_CASE("A dropdown's list stays on the screen", "[ui][dropdown]") {
    LanguageWorld Test;
    Test.Ui.GetWorld().Get<ui::NodeComponent>(Test.Find("row")).Top = ui::UiLength::Px(1000.0f);
    Test.Update();
    const ui::NodeRuntimeComponent& Button = Test.Placed("language");
    Test.Click(Button.PositionPixels + (Button.SizePixels * 0.5f));
    Test.Update();
    const ui::NodeRuntimeComponent& List = Test.Placed("popup");
    REQUIRE(List.Shown);
    CHECK(List.PositionPixels.y + List.SizePixels.y <= 1080.0f);
}

TEST_CASE("A second click on an open dropdown closes it", "[ui][dropdown]") {
    LanguageWorld Test;
    Test.Click(OnDropdown);
    Test.Update();
    REQUIRE(Test.Open());
    CHECK(Test.Click(OnDropdown).Actions.empty());
    CHECK_FALSE(Test.Open());
}

TEST_CASE("While a dropdown's list is open only its options take input", "[ui][dropdown][focus]") {
    LanguageWorld Test;

    Test.Click(OnDropdown);
    Test.Update();
    Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("english"));
    const ui::UiInputResult Outside = Test.Click(OnApplyUncovered);
    CHECK(Outside.PointerUsed);
    CHECK(Outside.Actions.empty());
    CHECK_FALSE(Test.Open());
    CHECK_FALSE(Test.Focused().IsValid());

    Test.Keys(ui::UiInput{.DownPressed = true});
    REQUIRE(Test.Focused() == Test.Find("language"));
    Test.Keys(ui::UiInput{.ConfirmPressed = true});
    Test.Update();
    Test.Keys(ui::UiInput{});
    CHECK(Test.Focused() == Test.Find("english"));
    Test.Keys(ui::UiInput{.DownPressed = true});
    Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("japanese"));
    Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("japanese"));

    const ui::UiInputResult Cancelled = Test.Keys(ui::UiInput{.CancelPressed = true});
    CHECK(Cancelled.Actions.empty());
    CHECK_FALSE(Test.Open());
    CHECK(Test.Selected() == 0u);
    CHECK(Test.Focused() == Test.Find("language"));
    CHECK(Test.Keys(ui::UiInput{.CancelPressed = true}).Actions == Actions{{.Action = "settings.close"_id}});

    Test.Keys(ui::UiInput{.ConfirmPressed = true});
    Test.Update();
    Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(
        Test.Keys(ui::UiInput{.ConfirmPressed = true}).Actions ==
        Actions{{.Action = "settings.language"_id, .Value = {.Option = 1u}}}
    );
    CHECK_FALSE(Test.Open());
    CHECK(Test.Focused() == Test.Find("language"));
}

TEST_CASE("A bound dropdown shows the game's choice", "[ui][dropdown][bind]") {
    LanguageWorld Test;
    REQUIRE(Test.Ui.LoadScreen(
        "game://ui/language.ui.json",
        Edited(
            R"("Dropdown": {},)",
            R"("Dropdown": {}, "UiBind": {"bindings": [{"to": "Dropdown.selected", "from": "Language.chosen"}]},)"
        )
    ));
    Test.Game.TryGetResource<LanguageResource>()->Chosen = 2;
    Test.Update();
    CHECK(Test.Selected() == 2u);
    CHECK(Test.Face().Key == "lang.ja"_id);
}

TEST_CASE("A dropdown loads only with one list child, and a list only under a dropdown", "[ui][dropdown]") {
    LanguageWorld Test;
    constexpr std::string_view Path = "game://ui/language.ui.json";
    CHECK_FALSE(Test.Ui.LoadScreen(Path, Edited(R"("GlobalZIndex": {"value": 1},)", "")));
    CHECK_FALSE(Test.Ui.LoadScreen(Path, Edited(R"("Popup": {},)", "")));
    CHECK_FALSE(Test.Ui.LoadScreen(
        Path,
        Edited(
            R"("GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "language"})",
            R"("GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "row"})"
        )
    ));
    CHECK(Test.Ui.LoadScreen(Path, Parse(LanguageMenu)));
}

namespace {

struct SettingRow {
    std::string Name;
    std::vector<std::string> Options;
    u32 Selected = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SettingRow>("Test setting row")
                                                           .Field("Name", &SettingRow::Name)
                                                           .Field("Options", &SettingRow::Options)
                                                           .Field("Selected", &SettingRow::Selected)
                                                           .Build();
        return Descriptor;
    }
};

struct SettingsResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    std::vector<SettingRow> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<SettingsResource>("Test settings").Field("Rows", &SettingsResource::Rows).Build();
        return Descriptor;
    }
};

constexpr const char* SettingsScreen = R"({
  "schema_version": 5,
  "screen": "settings",
  "input_mode": "menu",
  "entities": [
    {"name": "rows", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "400px", "flex_direction": "Column"},
      "UiList": {"from": "Settings.rows", "template": "game://ui/setting_row.ui.json"}}}
  ]
})";

constexpr const char* SettingRowTemplate = R"({
  "schema_version": 5,
  "screen": "setting_row",
  "entities": [
    {"name": "setting", "components": {
      "Node": {"width": "400px", "height": "40px"}}},
    {"name": "choice", "components": {
      "Node": {"width": "400px", "height": "40px"},
      "Panel": {},
      "Button": {"style": "button"},
      "Dropdown": {},
      "UiAction": {"name": "settings.pick"},
      "UiBind": {"bindings": [{"to": "Dropdown.selected", "from": "item.selected"}]},
      "ChildOf": {"parent": "setting"}}},
    {"name": "face", "components": {
      "Node": {},
      "Text": {"key": "{name}", "style": "body"},
      "ChildOf": {"parent": "choice"}}},
    {"name": "popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "100%", "flex_direction": "Column"},
      "Panel": {"style": "panel"},
      "Popup": {},
      "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "choice"}}},
    {"name": "options", "components": {
      "Node": {"flex_direction": "Column"},
      "UiList": {"from": "item.options", "template": "game://ui/setting_option.ui.json"},
      "ChildOf": {"parent": "popup"}}}
  ]
})";

constexpr const char* SettingOptionTemplate = R"({
  "schema_version": 5,
  "screen": "setting_option",
  "entities": [
    {"name": "option", "components": {
      "Node": {"height": "30px"},
      "Button": {"style": "row"}}},
    {"name": "option_text", "components": {
      "Node": {},
      "Text": {"key": "{name}", "style": "body"},
      "UiBind": {"bindings": [{"to": "Text.args.name", "from": "item"}]},
      "ChildOf": {"parent": "option"}}}
  ]
})";

struct SettingsWorld {
    world::World Game;
    std::string RowTemplate = SettingRowTemplate;
    std::string OptionTemplate = SettingOptionTemplate;
    ui::UiWorld Ui{ui::UiWorldConfig{
        .ReadFile = [this](std::string_view Path) -> core::Result<std::vector<u8>> {
            const std::string* Text = Path == "game://ui/setting_row.ui.json" ? &RowTemplate
                : Path == "game://ui/setting_option.ui.json"                  ? &OptionTemplate
                                                                              : nullptr;
            if (Text == nullptr) {
                return test::MakeContentFileReader()(Path);
            }
            return std::vector<u8>(Text->begin(), Text->end());
        },
    }};

    SettingsWorld() {
        Game.RegisterGameResource<SettingsResource>();
        Game.TryGetResource<SettingsResource>()->Rows = {
            SettingRow{.Name = "shadows", .Options = {"off", "low", "high"}},
            SettingRow{.Name = "language", .Options = {"en", "ko"}, .Selected = 1},
        };
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetGameWorld(&Game);
        Ui.SetActionNames({"settings.pick"_id});
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    world::EntityId InRow(u32 Index, std::string_view Name) {
        const world::World& World = Ui.GetWorld();
        const auto& Rows = World.Get<ui::UiListRuntimeComponent>(World.FindEntityByName("rows"));
        REQUIRE(Index < Rows.RowEntities.size());
        const world::EntityId Row = World.Resolve(Rows.RowEntities[Index]);
        world::EntityId Found{};
        World.Each<world::NameComponent>([&](world::EntityId Entity, const world::NameComponent& Named) {
            world::EntityId At = Entity;
            while (At.IsValid() && At != Row) {
                const auto* Parent = World.TryGet<world::ChildOfComponent>(At);
                At = Parent != nullptr ? World.Resolve(Parent->Parent) : world::EntityId{};
            }
            if (At == Row && Named.Name == Name) {
                Found = Entity;
            }
        });
        REQUIRE(Found.IsValid());
        return Found;
    }

    usize OptionCount(u32 Row) {
        return Ui.GetWorld().Get<ui::UiListRuntimeComponent>(InRow(Row, "options")).RowEntities.size();
    }

    const core::Json* FaceName(u32 Row) {
        return Ui.GetWorld().Get<ui::TextComponent>(InRow(Row, "face")).Args.Find("name");
    }
};

}  // namespace

TEST_CASE("A dropdown in a list row lists its own row's options", "[ui][dropdown][bind]") {
    SettingsWorld Test;
    REQUIRE(Test.Ui.LoadScreen("game://ui/settings.ui.json", Parse(SettingsScreen)));
    Test.Update();
    CHECK(Test.OptionCount(0) == 3u);
    CHECK(Test.OptionCount(1) == 2u);
    REQUIRE(Test.FaceName(1) != nullptr);
    CHECK(*Test.FaceName(1) == core::Json("ko"));

    Test.Ui.HandleInput(
        ui::UiInput{
            .PointerPresent = true,
            .PointerPixels = core::Vec2{200.0f, 20.0f},
            .PointerPressed = true,
            .PointerDown = false,
            .PointerReleased = true,
        }
    );
    Test.Update();
    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    const ui::UiInputResult Chosen = Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true});
    CHECK(
        Chosen.Actions ==
        std::vector<ui::UiRequestedAction>{
            {.Action = "settings.pick"_id, .Value = {.Option = 1u}, .Item = 0u, .List = "rows"_id}
        }
    );

    Test.Game.TryGetResource<SettingsResource>()->Rows[0].Selected = 1;
    Test.Game.TryGetResource<SettingsResource>()->Rows[1].Options.emplace_back("ja");
    Test.Update();
    REQUIRE(Test.FaceName(0) != nullptr);
    CHECK(*Test.FaceName(0) == core::Json("low"));
    CHECK(Test.OptionCount(1) == 3u);
}

TEST_CASE("A dropdown counts its list's options in the list's order after rows came and went", "[ui][dropdown][bind]") {
    SettingsWorld Test;
    std::vector<SettingRow>& Rows = Test.Game.TryGetResource<SettingsResource>()->Rows;
    REQUIRE(Test.Ui.LoadScreen("game://ui/settings.ui.json", Parse(SettingsScreen)));
    Test.Update();
    Rows[0].Options = {"off"};
    Rows[1].Options = {"en"};
    Test.Update();
    Rows[1].Options = {"en", "ko", "ja"};
    Rows[0].Options = {"off", "low", "medium", "high"};
    Test.Update();

    for (u32 Option = 0; Option < Rows[0].Options.size(); ++Option) {
        Rows[0].Selected = Option;
        Test.Update();
        Test.Update();
        REQUIRE(Test.FaceName(0) != nullptr);
        CHECK(*Test.FaceName(0) == core::Json(Rows[0].Options[Option]));
    }
}

TEST_CASE("A list in a list row lists an array field of its row's item, one level deep", "[ui][dropdown][bind]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    SettingsWorld Test;
    const std::string Fine = Test.RowTemplate;
    const auto Replaced = [&Fine](std::string_view Old, std::string_view New) {
        std::string Text = Fine;
        const usize At = Text.find(Old);
        REQUIRE(At != std::string::npos);
        Text.replace(At, Old.size(), New);
        return Text;
    };
    Test.RowTemplate = Replaced(R"("from": "item.options")", R"("from": "item")");
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/settings.ui.json", Parse(SettingsScreen)));
    Test.RowTemplate = Replaced(R"("from": "item.options")", R"("from": "Settings.rows")");
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/settings.ui.json", Parse(SettingsScreen)));
    Test.RowTemplate = Fine;
    Test.OptionTemplate = Fine;
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/settings.ui.json", Parse(SettingsScreen)));
    Test.OptionTemplate = SettingOptionTemplate;
    CHECK(Test.Ui.LoadScreen("game://ui/settings.ui.json", Parse(SettingsScreen)));
}

TEST_CASE(
    "Options swapped in the file while the screen is open are chosen by the place they show at",
    "[ui][dropdown]"
) {
    LanguageWorld Test;
    core::Json Swapped = Parse(LanguageMenu);
    core::Json& Entities = Swapped["entities"];
    const auto IndexOf = [&Entities](std::string_view Name) {
        usize Index = 0;
        while (Entities[Index]["name"] != core::Json(std::string(Name))) {
            ++Index;
        }
        return Index;
    };
    std::swap(Entities[IndexOf("korean")], Entities[IndexOf("japanese")]);
    REQUIRE(Test.Ui.ReloadScreen("game://ui/language.ui.json", Swapped));
    Test.Update();
    Test.Click(OnDropdown);
    Test.Update();
    REQUIRE(Test.Placed("japanese").PositionPixels.y < Test.Placed("korean").PositionPixels.y);

    Test.Click(Test.Placed("japanese").PositionPixels + core::Vec2{10.0f, 10.0f});
    CHECK(Test.Selected() == 1u);
    Test.Update();
    CHECK(Test.Face().Key == "lang.ja"_id);
}
