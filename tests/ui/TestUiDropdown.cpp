// Dropdown: a Button that opens its list of options (a Popup child, drawn over the screen with GlobalZIndex),
// shows the chosen option's text and asks for its UiAction with the chosen index.

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestUiFiles.h"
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
    static constexpr std::string_view ResourceName = "Language";
    u32 Chosen = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<LanguageResource>("Language", "Test game language setting")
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
    {"uuid": "d0000000-0000-4000-8000-000000000010", "name": "row", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px",
               "overflow_x": "Clip", "overflow_y": "Clip"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000011", "name": "language", "components": {
      "Node": {"width": "400px", "height": "60px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "Dropdown": {},
      "UiAction": {"name": "settings.language"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000010"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000012", "name": "face", "components": {
      "Node": {},
      "Text": {"key": "lang.none", "style": "body"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000011"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000013", "name": "popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "100%",
               "flex_direction": "Column"},
      "Panel": {"style": "panel"},
      "Popup": {},
      "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000011"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000014", "name": "english", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000013"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000015", "components": {
      "Node": {}, "Text": {"key": "lang.en", "style": "body"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000014"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000016", "name": "korean", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000013"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000017", "components": {
      "Node": {}, "Text": {"key": "lang.ko", "style": "body", "args": {"region": "KR"}},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000016"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000018", "name": "japanese", "components": {
      "Node": {"height": "60px"}, "Button": {"style": "row"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000013"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000019", "components": {
      "Node": {}, "Text": {"key": "lang.ja", "style": "body"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000018"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000020", "name": "apply", "components": {
      "Node": {"position_type": "Absolute", "left": "250px", "top": "200px", "width": "400px", "height": "60px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "UiAction": {"name": "settings.apply"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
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

    ui::UiInputUse Click(core::Vec2 At) {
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

    ui::UiInputUse Keys(const ui::UiInput& Input) {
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

    const ui::UiInputUse Opened = Test.Click(OnDropdown);
    CHECK(Opened.Actions.empty());
    CHECK(Test.Open());
    Test.Update();
    CHECK(Test.Placed("popup").Shown);
    CHECK_FALSE(Test.Focused().IsValid());
    CHECK(Test.Placed("korean").PositionPixels == core::Vec2{100.0f, 220.0f});
    CHECK(Test.Placed("popup").ClipMaxPixels == core::Vec2{1920.0f, 1080.0f});
    CHECK(Test.Placed("korean").StackIndex > Test.Placed("apply").StackIndex);

    const ui::UiInputUse Chosen = Test.Click(OnKorean);
    CHECK(Chosen.Actions == Actions{{.Action = "settings.language"_id, .Input = 1.0f}});
    CHECK_FALSE(Test.Open());
    CHECK(Test.Selected() == 1u);
    CHECK_FALSE(Test.Focused().IsValid());
    Test.Update();
    CHECK_FALSE(Test.Placed("popup").Shown);
    CHECK(Test.Face().Key == "lang.ko"_id);
    CHECK(Test.Face().Args.Find("region") != nullptr);

    CHECK(Test.Click(OnKorean).Actions == Actions{{.Action = "settings.apply"_id}});
}

TEST_CASE("While a dropdown's list is open only its options take input", "[ui][dropdown][focus]") {
    LanguageWorld Test;

    (void)Test.Click(OnDropdown);
    Test.Update();
    (void)Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("english"));
    const ui::UiInputUse Outside = Test.Click(OnApplyUncovered);
    CHECK(Outside.PointerUsed);
    CHECK(Outside.Actions.empty());
    CHECK_FALSE(Test.Open());
    CHECK_FALSE(Test.Focused().IsValid());

    (void)Test.Keys(ui::UiInput{.DownPressed = true});
    REQUIRE(Test.Focused() == Test.Find("language"));
    (void)Test.Keys(ui::UiInput{.ConfirmPressed = true});
    Test.Update();
    (void)Test.Keys(ui::UiInput{});
    CHECK(Test.Focused() == Test.Find("english"));
    (void)Test.Keys(ui::UiInput{.DownPressed = true});
    (void)Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("japanese"));
    (void)Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(Test.Focused() == Test.Find("japanese"));

    const ui::UiInputUse Cancelled = Test.Keys(ui::UiInput{.CancelPressed = true});
    CHECK(Cancelled.Actions.empty());
    CHECK_FALSE(Test.Open());
    CHECK(Test.Selected() == 0u);
    CHECK(Test.Focused() == Test.Find("language"));
    CHECK(Test.Keys(ui::UiInput{.CancelPressed = true}).Actions == Actions{{.Action = "settings.close"_id}});

    (void)Test.Keys(ui::UiInput{.ConfirmPressed = true});
    Test.Update();
    (void)Test.Keys(ui::UiInput{.DownPressed = true});
    CHECK(
        Test.Keys(ui::UiInput{.ConfirmPressed = true}).Actions ==
        Actions{{.Action = "settings.language"_id, .Input = 1.0f}}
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
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000011"})",
            R"("GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000010"})"
        )
    ));
    CHECK(Test.Ui.LoadScreen(Path, Parse(LanguageMenu)));
}

namespace {

// Settings rows, each a dropdown whose options are its own row's: a list in a list row lists its item's array field.
struct SettingRow {
    std::string Name;
    std::vector<std::string> Options;
    u32 Selected = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SettingRow>("SettingRow", "Test setting row")
                                                           .Field("Name", &SettingRow::Name)
                                                           .Field("Options", &SettingRow::Options)
                                                           .Field("Selected", &SettingRow::Selected)
                                                           .Build();
        return Descriptor;
    }
};

struct SettingsResource {
    static constexpr std::string_view ResourceName = "Settings";
    std::vector<SettingRow> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SettingsResource>("Settings", "Test settings")
                                                           .Field("Rows", &SettingsResource::Rows)
                                                           .Build();
        return Descriptor;
    }
};

constexpr const char* SettingsScreen = R"({
  "schema_version": 5,
  "screen": "settings",
  "input_mode": "menu",
  "entities": [
    {"uuid": "d0000000-0000-4000-8000-000000000030", "name": "rows", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "400px", "flex_direction": "Column"},
      "UiList": {"from": "Settings.rows", "template": "game://ui/setting_row.ui.json"}}}
  ]
})";

constexpr const char* SettingRowTemplate = R"({
  "schema_version": 5,
  "screen": "setting_row",
  "entities": [
    {"uuid": "d0000000-0000-4000-8000-000000000031", "name": "setting", "components": {
      "Node": {"width": "400px", "height": "40px"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000032", "name": "choice", "components": {
      "Node": {"width": "400px", "height": "40px"},
      "Panel": {"style": "button"},
      "Button": {"style": "button"},
      "Dropdown": {},
      "UiAction": {"name": "settings.pick"},
      "UiBind": {"bindings": [{"to": "Dropdown.selected", "from": "item.selected"}]},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000031"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000033", "name": "face", "components": {
      "Node": {},
      "Text": {"key": "{name}", "style": "body"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000032"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000034", "name": "popup", "components": {
      "Node": {"position_type": "Absolute", "left": "0px", "top": "100%", "width": "100%", "flex_direction": "Column"},
      "Panel": {"style": "panel"},
      "Popup": {},
      "GlobalZIndex": {"value": 1},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000032"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000035", "name": "options", "components": {
      "Node": {"flex_direction": "Column"},
      "UiList": {"from": "item.options", "template": "game://ui/setting_option.ui.json"},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000034"}}}
  ]
})";

constexpr const char* SettingOptionTemplate = R"({
  "schema_version": 5,
  "screen": "setting_option",
  "entities": [
    {"uuid": "d0000000-0000-4000-8000-000000000036", "name": "option", "components": {
      "Node": {"height": "30px"},
      "Button": {"style": "row"}}},
    {"uuid": "d0000000-0000-4000-8000-000000000037", "components": {
      "Node": {},
      "Text": {"key": "{name}", "style": "body"},
      "UiBind": {"bindings": [{"to": "Text.args.name", "from": "item"}]},
      "ChildOf": {"parent": "d0000000-0000-4000-8000-000000000036"}}}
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

    // The entity named Name under the Index-th row of the settings list.
    world::EntityId InRow(u32 Index, std::string_view Name) {
        const world::World& World = Ui.GetWorld();
        const auto& Rows = World.Get<ui::UiListRuntimeComponent>(World.FindEntityByName("rows"));
        REQUIRE(Index < Rows.Items.size());
        const world::EntityId Row = World.Resolve(Rows.Items[Index]);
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
        return Ui.GetWorld().Get<ui::UiListRuntimeComponent>(InRow(Row, "options")).Items.size();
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

    (void)Test.Ui.HandleInput(
        ui::UiInput{
            .PointerPresent = true,
            .PointerPixels = core::Vec2{200.0f, 20.0f},
            .PointerPressed = true,
            .PointerDown = false,
            .PointerReleased = true,
        }
    );
    Test.Update();
    (void)Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    (void)Test.Ui.HandleInput(ui::UiInput{.DownPressed = true});
    const ui::UiInputUse Chosen = Test.Ui.HandleInput(ui::UiInput{.ConfirmPressed = true});
    CHECK(
        Chosen.Actions ==
        std::vector<ui::UiRequestedAction>{{.Action = "settings.pick"_id, .Input = 1.0f, .Item = 0u, .List = "rows"_id}}
    );

    Test.Game.TryGetResource<SettingsResource>()->Rows[0].Selected = 1;
    Test.Game.TryGetResource<SettingsResource>()->Rows[1].Options.emplace_back("ja");
    Test.Update();
    REQUIRE(Test.FaceName(0) != nullptr);
    CHECK(*Test.FaceName(0) == core::Json("low"));
    CHECK(Test.OptionCount(1) == 3u);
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
