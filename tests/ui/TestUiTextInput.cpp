// TextInput: a Button a person types one line into: clicks and Confirm start editing, typed text and the IME's
// unfinished Hangul go in at the caret, edit keys move, select, delete, copy and paste, every change asks for the
// field's UiAction with the text, and the field scrolls sideways to its caret.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestUiFiles.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct ProfileResource {
    static constexpr std::string_view ResourceName = "Profile";
    std::string Name;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ProfileResource>("Test player profile").Field("Name", &ProfileResource::Name).Build();
        return Descriptor;
    }
};

constexpr const char* NameScreen = R"({
  "schema_version": 5,
  "screen": "name_entry",
  "input_mode": "menu",
  "entities": [
    {"name": "name", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px",
               "overflow_x": "Scroll"},
      "Panel": {"style": "text_input"},
      "Button": {"style": "text_input"},
      "TextInput": {"style": "text_input", "max_characters": 20},
      "ScrollPosition": {},
      "UiAction": {"name": "profile.name"},
      "UiBind": {"bindings": [{"to": "TextInput.text", "from": "Profile.name"}]}}},
    {"name": "value", "components": {
      "Node": {"flex_shrink_factor": 0},
      "Text": {"key": "profile.name_placeholder", "style": "body"},
      "TextLayout": {"line_break": "NoWrap"},
      "ChildOf": {"parent": "name"}}},
    {"name": "ok", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "60px"},
      "Button": {"style": "button"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return std::move(Parsed).value_or(core::Json());
}

core::Json Edited(std::string_view Old, std::string_view New) {
    std::string Changed(NameScreen);
    const usize At = Changed.find(Old);
    REQUIRE(At != std::string::npos);
    Changed.replace(At, Old.size(), New);
    return Parse(Changed);
}

struct NameWorld {
    world::World Game;
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    std::vector<ui::UiRequestedAction> Actions;

    NameWorld() {
        Game.RegisterGameResource<ProfileResource>();
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetGameWorld(&Game);
        Ui.SetActionNames({"profile.name"_id});
        REQUIRE(Ui.LoadScreen("game://ui/name_entry.ui.json", Parse(NameScreen)));
        Update();
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    ui::UiInputUse Input(const ui::UiInput& Frame) {
        ui::UiInputUse Used = Ui.HandleInput(Frame);
        for (const ui::UiRequestedAction& Action : Used.Actions) {
            Actions.push_back(Action);
        }
        Update();
        return Used;
    }

    ui::UiInputUse Type(std::string_view Text) {
        return Input(ui::UiInput{.TypedText = std::string(Text)});
    }

    ui::UiInputUse Press(ui::UiEditKey Key, bool Extend = false) {
        return Input(ui::UiInput{.EditPresses = {ui::UiEditPress{.Key = Key, .Extend = Extend}}});
    }

    world::EntityId NameField() {
        return Ui.GetWorld().FindEntityByName("name");
    }

    core::Vec2 Center(std::string_view Name) {
        const auto& Placed = Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Ui.GetWorld().FindEntityByName(Name));
        return Placed.PositionPixels + (Placed.SizePixels * 0.5f);
    }

    void Click(core::Vec2 At) {
        (void)Input(
            ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerPressed = true, .PointerDown = true}
        );
        (void)Input(ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerReleased = true});
    }

    const std::string& Text() {
        return Ui.GetWorld().Get<ui::TextInputComponent>(NameField()).Text;
    }

    const ui::TextInputRuntimeComponent& State() {
        return Ui.GetWorld().Get<ui::TextInputRuntimeComponent>(NameField());
    }

    const std::string& Shown() {
        return Ui.GetWorld().Get<ui::TextRuntimeComponent>(Ui.GetWorld().FindEntityByName("value")).String;
    }
};

}  // namespace

TEST_CASE("A text input shows its placeholder until something is typed", "[ui][text_input]") {
    NameWorld Test;
    CHECK(Test.Shown() == "profile.name_placeholder");
    CHECK_FALSE(Test.State().Editing);
    const world::EntityId Value = Test.Ui.GetWorld().FindEntityByName("value");
    CHECK(Test.Ui.GetWorld().Get<ui::TextComponent>(Value).Style == core::StringId::FromText("placeholder"));

    Test.Click(Test.Center("name"));
    (void)Test.Type("a");
    Test.Update();
    CHECK(Test.Ui.GetWorld().Get<ui::TextComponent>(Value).Style == core::StringId::FromText("body"));
}

TEST_CASE("Clicking a text input starts editing and typing asks for its action with the text", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    CHECK(Test.State().Editing);

    const ui::UiInputUse Used = Test.Type("Mina");
    CHECK(Used.TextEditing);
    CHECK(Used.AllInputUsed);
    CHECK(Test.Text() == "Mina");
    CHECK(Test.Shown() == "Mina");
    CHECK(Test.State().CaretByte == 4u);
    REQUIRE(Test.Actions.size() == 1u);
    CHECK(Test.Actions.back().Action == "profile.name"_id);
    CHECK(Test.Actions.back().Text == "Mina");
    CHECK(Test.Actions.back().Input == 0.0f);
    CHECK_FALSE(Test.Actions.back().Item.has_value());

    SECTION("Enter ends editing, asks once more as done, and the game's value shows again") {
        (void)Test.Press(ui::UiEditKey::Submit);
        CHECK_FALSE(Test.State().Editing);
        REQUIRE(Test.Actions.size() == 2u);
        CHECK(Test.Actions.back().Input == 1.0f);
        CHECK(Test.Actions.back().Text == "Mina");
        Test.Game.TryGetResource<ProfileResource>()->Name = "Mina";
        Test.Update();
        CHECK(Test.Text() == "Mina");
    }

    SECTION("the game's value does not overwrite the field while it is edited") {
        Test.Game.TryGetResource<ProfileResource>()->Name = "Old";
        Test.Update();
        CHECK(Test.Text() == "Mina");
    }

    SECTION("Escape ends editing without asking as done, and the game's value shows again") {
        (void)Test.Press(ui::UiEditKey::Cancel);
        CHECK_FALSE(Test.State().Editing);
        CHECK(Test.Actions.size() == 1u);
        Test.Game.TryGetResource<ProfileResource>()->Name = "Old name";
        Test.Update();
        CHECK(Test.Text() == "Old name");
    }

    SECTION("clicking another button ends editing as left (Input 2)") {
        Test.Game.TryGetResource<ProfileResource>()->Name = "Mina";
        Test.Click(Test.Center("ok"));
        CHECK_FALSE(Test.State().Editing);
        CHECK(std::ranges::any_of(Test.Actions, [](const ui::UiRequestedAction& Action) {
            return Action.Action == "profile.name"_id && Action.Input == 2.0f;
        }));
        CHECK_FALSE(Test.Type("x").TextEditing);
        CHECK(Test.Text() == "Mina");
    }

    SECTION("moving the pointer away keeps editing, and clicking empty space ends editing as left") {
        Test.Game.TryGetResource<ProfileResource>()->Name = "Mina";
        (void)Test.Input(ui::UiInput{.PointerPresent = true, .PointerPixels = {900.0f, 500.0f}});
        Test.Update();
        CHECK(Test.State().Editing);
        CHECK(Test.Ui.GetWorld().Get<ui::PanelComponent>(Test.NameField()).Style == "text_input_hovered"_id);

        Test.Click({900.0f, 500.0f});
        Test.Update();
        CHECK_FALSE(Test.State().Editing);
        CHECK_FALSE(Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused).IsValid());
        CHECK(Test.Ui.GetWorld().Get<ui::PanelComponent>(Test.NameField()).Style == "text_input"_id);
        CHECK(std::ranges::any_of(Test.Actions, [](const ui::UiRequestedAction& Action) {
            return Action.Action == "profile.name"_id && Action.Input == 2.0f;
        }));
    }

    SECTION("ending editing on a game screen clears the input focus") {
        REQUIRE(Test.Ui.LoadScreen("game://ui/name_entry.ui.json", Edited(R"("input_mode": "menu",)", "")));
        Test.Update();
        Test.Click(Test.Center("name"));
        CHECK(Test.State().Editing);
        (void)Test.Press(ui::UiEditKey::Cancel);
        Test.Update();
        CHECK_FALSE(Test.State().Editing);
        CHECK_FALSE(Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused).IsValid());
        CHECK(Test.Ui.GetWorld().Get<ui::PanelComponent>(Test.NameField()).Style == "text_input"_id);
    }
}

TEST_CASE("EditText focuses a text input, sets its text and starts editing at the end", "[ui][text_input]") {
    NameWorld Test;
    REQUIRE(Test.Ui.EditText("name", "Mina"));
    CHECK(Test.State().Editing);
    CHECK(Test.State().CaretByte == 4u);
    CHECK(Test.State().AnchorByte == 4u);
    CHECK(Test.Text() == "Mina");

    const ui::UiInputUse Used = Test.Type("!");
    CHECK(Used.TextEditing);
    CHECK(Test.Text() == "Mina!");

    CHECK_FALSE(Test.Ui.EditText("ok", "x"));
    CHECK_FALSE(Test.Ui.EditText("missing", "x"));
}

TEST_CASE("Hangul being composed shows at the caret until the IME finishes it", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    (void)Test.Type("A");
    (void)Test.Press(ui::UiEditKey::Home);
    (void)Test.Input(ui::UiInput{.ComposingText = "ㅎ"});
    CHECK(Test.Shown() == "ㅎA");
    (void)Test.Input(ui::UiInput{.ComposingText = "하"});
    // The IME handles Backspace while it builds the syllable.
    (void)Test.Input(
        ui::UiInput{.ComposingText = "한", .EditPresses = {ui::UiEditPress{.Key = ui::UiEditKey::Backspace}}}
    );
    CHECK(Test.Shown() == "한A");
    CHECK(Test.Text() == "A");
    CHECK(Test.State().Composition == "한");

    (void)Test.Input(ui::UiInput{.TypedText = "한", .ComposingText = "ㄱ"});
    CHECK(Test.Text() == "한A");
    CHECK(Test.Shown() == "한ㄱA");
    (void)Test.Input(ui::UiInput{.TypedText = "글"});
    CHECK(Test.Text() == "한글A");
    CHECK(Test.State().Composition.empty());
    CHECK(Test.State().CaretByte == 6u);
}

TEST_CASE("An arrow key that ends a syllable also moves the caret", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    (void)Test.Input(ui::UiInput{.ComposingText = "가"});
    // The IME finishes the syllable, then passes the key on, all in one frame.
    (void)Test.Input(ui::UiInput{.TypedText = "가", .EditPresses = {ui::UiEditPress{.Key = ui::UiEditKey::Left}}});
    CHECK(Test.Text() == "가");
    CHECK(Test.State().CaretByte == 0u);

    (void)Test.Input(ui::UiInput{.ComposingText = "나"});
    (void)Test.Input(ui::UiInput{.ComposingText = "나", .EditPresses = {ui::UiEditPress{.Key = ui::UiEditKey::End}}});
    CHECK(Test.Shown() == "나가");
}

TEST_CASE("The caret stays lit while Hangul is composed", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    const f64 Before = Test.State().CaretMovedSec;
    (void)Test.Input(ui::UiInput{.ComposingText = "ㅎ"});
    const f64 First = Test.State().CaretMovedSec;
    CHECK(First > Before);
    (void)Test.Input(ui::UiInput{.ComposingText = "하"});
    const f64 Second = Test.State().CaretMovedSec;
    CHECK(Second > First);
    (void)Test.Input(ui::UiInput{.ComposingText = "하"});
    CHECK(Test.State().CaretMovedSec == Second);
}

TEST_CASE("The IME is told where the caret is, not only where the field is", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    const f32 Empty = Test.Input(ui::UiInput{}).TextCaretOffsetPixels;
    CHECK(Empty >= 0.0f);
    (void)Test.Type("가나");
    const f32 Typed = Test.Input(ui::UiInput{}).TextCaretOffsetPixels;
    CHECK(Typed > Empty);
    (void)Test.Input(ui::UiInput{.ComposingText = "다"});
    const f32 Composed = Test.Input(ui::UiInput{.ComposingText = "다"}).TextCaretOffsetPixels;
    CHECK(Composed > Typed);
}

TEST_CASE("Leaving an unfinished syllable keeps it where it was typed", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    (void)Test.Type("나다");
    (void)Test.Press(ui::UiEditKey::Home);
    (void)Test.Input(ui::UiInput{.ComposingText = "가"});
    Test.Actions.clear();
    const auto PressAt = [&](core::Vec2 At) {
        return Test.Input(
            ui::UiInput{
                .PointerPresent = true,
                .PointerPixels = At,
                .PointerPressed = true,
                .PointerDown = true,
                .ComposingText = "가",
            }
        );
    };

    SECTION("a click in the field moves only the caret") {
        const core::Vec2 Right = Test.Center("name") + core::Vec2{150.0f, 0.0f};
        const ui::UiInputUse Used = PressAt(Right);
        CHECK(Used.CompositionKept);
        CHECK(Used.TextEditing);
        CHECK(Test.Text() == "가나다");
        CHECK(Test.Shown() == "가나다");
        CHECK(Test.State().CaretByte == 9u);
    }

    SECTION("a click on another button leaves the field with the syllable") {
        const ui::UiInputUse Used = PressAt(Test.Center("ok"));
        CHECK(Used.CompositionKept);
        CHECK_FALSE(Used.TextEditing);
        CHECK(std::ranges::any_of(Test.Actions, [](const ui::UiRequestedAction& Action) {
            return Action.Input == 2.0f && Action.Text == "가나다";
        }));
    }

    SECTION("Enter sends the syllable too") {
        (void)Test.Input(
            ui::UiInput{.ComposingText = "가", .EditPresses = {ui::UiEditPress{.Key = ui::UiEditKey::Submit}}}
        );
        REQUIRE_FALSE(Test.Actions.empty());
        CHECK(Test.Actions.back().Input == 1.0f);
        CHECK(Test.Actions.back().Text == "가나다");
    }
}

TEST_CASE("Edit keys move the caret, select, delete, copy and paste by character", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    (void)Test.Type("한글 abc");

    (void)Test.Press(ui::UiEditKey::Left);
    (void)Test.Press(ui::UiEditKey::Left, true);
    (void)Test.Press(ui::UiEditKey::Left, true);
    CHECK(Test.State().CaretByte == 7u);
    CHECK(Test.State().AnchorByte == 9u);
    const ui::UiInputUse Copied = Test.Press(ui::UiEditKey::Copy);
    CHECK(Copied.CopiedText == std::optional<std::string>("ab"));
    (void)Test.Press(ui::UiEditKey::Backspace);
    CHECK(Test.Text() == "한글 c");

    (void)Test.Press(ui::UiEditKey::Home);
    (void)Test.Press(ui::UiEditKey::Delete);
    CHECK(Test.Text() == "글 c");
    (void)Test.Press(ui::UiEditKey::End);
    (void)Test.Press(ui::UiEditKey::Backspace);
    CHECK(Test.Text() == "글 ");

    (void)Test.Input(
        ui::UiInput{
            .EditPresses = {ui::UiEditPress{.Key = ui::UiEditKey::Paste}},
            .ClipboardText = "x\ny",
        }
    );
    CHECK(Test.Text() == "글 xy");

    (void)Test.Press(ui::UiEditKey::SelectAll);
    const ui::UiInputUse Cut = Test.Press(ui::UiEditKey::Cut);
    CHECK(Cut.CopiedText == std::optional<std::string>("글 xy"));
    CHECK(Test.Text().empty());
    CHECK(Test.Shown() == "profile.name_placeholder");
}

TEST_CASE("A text input takes at most its max characters", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    (void)Test.Type("가나다라마바사아자차카타파하 one two three");
    CHECK(Test.Text() == "가나다라마바사아자차카타파하 one t");
}

TEST_CASE("Confirm starts editing a focused text input and navigation waits while it is edited", "[ui][text_input]") {
    NameWorld Test;
    (void)Test.Input(ui::UiInput{.UpPressed = true});
    const world::EntityId Focused =
        Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused);
    REQUIRE(Focused == Test.NameField());
    (void)Test.Input(ui::UiInput{.ConfirmPressed = true});
    CHECK(Test.State().Editing);
    CHECK(Test.Actions.empty());

    (void)Test.Input(ui::UiInput{.DownPressed = true});
    CHECK(Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused) == Test.NameField());

    // Enter ends editing; the same frame's Confirm does not start it again.
    (void)Test.Input(
        ui::UiInput{.ConfirmPressed = true, .EditPresses = {ui::UiEditPress{.Key = ui::UiEditKey::Submit}}}
    );
    CHECK_FALSE(Test.State().Editing);
}

TEST_CASE("A long text scrolls the field to keep the caret in view", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    (void)Test.Type("WWWWWWWWWWWWWWWWWWWW");
    Test.Update();
    const f32 Scrolled = Test.Ui.GetWorld().Get<ui::ScrollPositionComponent>(Test.NameField()).OffsetPixels.x;
    CHECK(Scrolled > 0.0f);
    Test.Update();
    const auto& Value = Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Test.Ui.GetWorld().FindEntityByName("value"));
    const auto& Box = Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Test.NameField());
    CHECK(Value.PositionPixels.x < Box.PositionPixels.x);
    (void)Test.Press(ui::UiEditKey::Home);
    Test.Update();
    CHECK(Test.Ui.GetWorld().Get<ui::ScrollPositionComponent>(Test.NameField()).OffsetPixels.x < 0.01f);
}

TEST_CASE("A broken text input is refused when its screen loads", "[ui][text_input]") {
    test::ScopedConsoleSilence Quiet;
    NameWorld Test;
    const auto Refused = [&](const core::Json& Screen) {
        return !Test.Ui.LoadScreen("game://ui/name_entry.ui.json", Screen);
    };
    CHECK(Refused(Edited(
        R"(,
               "overflow_x": "Scroll"})",
        "}"
    )));
    CHECK(Refused(Edited(R"("TextLayout": {"line_break": "NoWrap"},)", "")));
    CHECK(Refused(
        Edited(R"("TextInput": {"style": "text_input", "max_characters": 20},)", R"("TextInput": {"style": "nope"},)")
    ));
    CHECK(Refused(Edited(R"("ScrollPosition": {},)", "")));
    CHECK(Refused(Edited(R"("Node": {"flex_shrink_factor": 0},)", R"("Node": {},)")));
}
