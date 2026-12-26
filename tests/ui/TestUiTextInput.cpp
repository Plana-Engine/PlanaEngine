#include <algorithm>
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
#include "plana/core/Reflection.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct ProfileResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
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
      "Panel": {},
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
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return test::ValueOf(Parsed);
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

    ui::UiInputResult Input(const ui::UiInput& Frame) {
        ui::UiInputResult Used = Ui.HandleInput(Frame);
        for (const ui::UiRequestedAction& Action : Used.Actions) {
            Actions.push_back(Action);
        }
        Update();
        return Used;
    }

    ui::UiInputResult Type(std::string_view Text) {
        return Input(ui::UiInput{.Edits = {ui::UiEdit{.Text = std::string(Text)}}});
    }

    ui::UiInputResult Press(ui::UiEditKey Key, bool Extend = false) {
        return Input(ui::UiInput{.Edits = {ui::UiEdit{.Key = Key, .Extend = Extend}}});
    }

    world::EntityId NameField() {
        return Ui.GetWorld().FindEntityByName("name");
    }

    core::Vec2 Center(std::string_view Name) {
        const auto& Placed = Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Ui.GetWorld().FindEntityByName(Name));
        return Placed.PositionPixels + (Placed.SizePixels * 0.5f);
    }

    void Click(core::Vec2 At) {
        Input(ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerPressed = true, .PointerDown = true});
        Input(ui::UiInput{.PointerPresent = true, .PointerPixels = At, .PointerReleased = true});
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
    CHECK(Test.Ui.GetWorld().Get<ui::TextRuntimeComponent>(Value).Style == core::StringId::FromText("placeholder"));

    Test.Click(Test.Center("name"));
    Test.Type("a");
    Test.Update();
    CHECK(Test.Ui.GetWorld().Get<ui::TextRuntimeComponent>(Value).Style == core::StringId::FromText("body"));
}

TEST_CASE("Clicking a text input starts editing and typing asks for its action with the text", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    CHECK(Test.State().Editing);

    const ui::UiInputResult Used = Test.Type("Mina");
    CHECK(Used.TextEditing);
    CHECK(Used.AllInputUsed);
    CHECK(Test.Text() == "Mina");
    CHECK(Test.Shown() == "Mina");
    CHECK(Test.State().CaretByte == 4u);
    REQUIRE(Test.Actions.size() == 1u);
    CHECK(Test.Actions.back().Action == "profile.name"_id);
    CHECK(Test.Actions.back().Text == "Mina");
    CHECK(Test.Actions.back().Value.TextEdit == core::UiTextEdit::Typed);
    CHECK_FALSE(Test.Actions.back().Item.has_value());

    SECTION("Enter ends editing, asks once more as done, and the game's value shows again") {
        Test.Press(ui::UiEditKey::Submit);
        CHECK_FALSE(Test.State().Editing);
        REQUIRE(Test.Actions.size() == 2u);
        CHECK(Test.Actions.back().Value.TextEdit == core::UiTextEdit::Submitted);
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
        Test.Press(ui::UiEditKey::Cancel);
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
            return Action.Action == "profile.name"_id && Action.Value.TextEdit == core::UiTextEdit::Left;
        }));
        CHECK_FALSE(Test.Type("x").TextEditing);
        CHECK(Test.Text() == "Mina");
    }

    SECTION("moving the pointer away keeps editing, and clicking empty space ends editing as left") {
        Test.Game.TryGetResource<ProfileResource>()->Name = "Mina";
        Test.Input(ui::UiInput{.PointerPresent = true, .PointerPixels = {900.0f, 500.0f}});
        Test.Update();
        CHECK(Test.State().Editing);
        CHECK(Test.Ui.GetWorld().Get<ui::PanelComponent>(Test.NameField()).Style == "text_input_hovered"_id);

        Test.Click({900.0f, 500.0f});
        Test.Update();
        CHECK_FALSE(Test.State().Editing);
        CHECK_FALSE(Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused).IsValid());
        CHECK(Test.Ui.GetWorld().Get<ui::PanelComponent>(Test.NameField()).Style == "text_input"_id);
        CHECK(std::ranges::any_of(Test.Actions, [](const ui::UiRequestedAction& Action) {
            return Action.Action == "profile.name"_id && Action.Value.TextEdit == core::UiTextEdit::Left;
        }));
    }

    SECTION("ending editing on a game screen clears the input focus") {
        REQUIRE(Test.Ui.LoadScreen("game://ui/name_entry.ui.json", Edited(R"("input_mode": "menu",)", "")));
        Test.Update();
        Test.Click(Test.Center("name"));
        CHECK(Test.State().Editing);
        Test.Press(ui::UiEditKey::Cancel);
        Test.Update();
        CHECK_FALSE(Test.State().Editing);
        CHECK_FALSE(Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused).IsValid());
        CHECK(Test.Ui.GetWorld().Get<ui::PanelComponent>(Test.NameField()).Style == "text_input"_id);
    }
}

TEST_CASE("Leaving a text input that was not typed in asks for nothing", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    // The game changes the value meanwhile; the old one on screen must not go back to it.
    Test.Game.TryGetResource<ProfileResource>()->Name = "Mina";
    Test.Click(Test.Center("ok"));
    CHECK_FALSE(Test.State().Editing);
    CHECK(Test.Actions.empty());
    CHECK(Test.Text() == "Mina");
}

TEST_CASE("Ending the editing a click began gives up the focus in a menu too", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Type("Mina");
    Test.Press(ui::UiEditKey::Submit);
    CHECK_FALSE(Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused).IsValid());
    CHECK(Test.Ui.GetWorld().Get<ui::PanelComponent>(Test.NameField()).Style != "text_input_hovered"_id);
}

TEST_CASE("EditText focuses a text input, sets its text and starts editing at the end", "[ui][text_input]") {
    NameWorld Test;
    REQUIRE(Test.Ui.EditText("name", "Mina"));
    CHECK(Test.State().Editing);
    CHECK(Test.State().CaretByte == 4u);
    CHECK(Test.State().AnchorByte == 4u);
    CHECK(Test.Text() == "Mina");

    const ui::UiInputResult Used = Test.Type("!");
    CHECK(Used.TextEditing);
    CHECK(Test.Text() == "Mina!");

    CHECK_FALSE(Test.Ui.EditText("ok", "x"));
    CHECK_FALSE(Test.Ui.EditText("missing", "x"));
}

TEST_CASE("Hangul being composed shows at the caret until the IME finishes it", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Type("A");
    Test.Press(ui::UiEditKey::Home);
    Test.Input(ui::UiInput{.ComposingText = "ㅎ"});
    CHECK(Test.Shown() == "ㅎA");
    Test.Input(ui::UiInput{.ComposingText = "하"});
    // The IME handles Backspace while it builds the syllable.
    Test.Input(ui::UiInput{.ComposingText = "한", .Edits = {ui::UiEdit{.Key = ui::UiEditKey::Backspace}}});
    CHECK(Test.Shown() == "한A");
    CHECK(Test.Text() == "A");
    CHECK(Test.State().Composition == "한");

    Test.Input(ui::UiInput{.ComposingText = "ㄱ", .Edits = {ui::UiEdit{.Text = "한"}}});
    CHECK(Test.Text() == "한A");
    CHECK(Test.Shown() == "한ㄱA");
    Test.Input(ui::UiInput{.Edits = {ui::UiEdit{.Text = "글"}}});
    CHECK(Test.Text() == "한글A");
    CHECK(Test.State().Composition.empty());
    CHECK(Test.State().CaretByte == 6u);
}

TEST_CASE("An arrow key that ends a syllable also moves the caret", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Input(ui::UiInput{.ComposingText = "가"});
    // The IME finishes the syllable, then passes the key on, all in one frame.
    Test.Input(ui::UiInput{.Edits = {ui::UiEdit{.Text = "가"}, ui::UiEdit{.Key = ui::UiEditKey::Left}}});
    CHECK(Test.Text() == "가");
    CHECK(Test.State().CaretByte == 0u);

    Test.Input(ui::UiInput{.ComposingText = "나"});
    Test.Input(ui::UiInput{.ComposingText = "나", .Edits = {ui::UiEdit{.Key = ui::UiEditKey::End}}});
    CHECK(Test.Shown() == "나가");
}

TEST_CASE("The caret stays lit while Hangul is composed", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    const f64 Before = Test.State().CaretMovedSec;
    Test.Input(ui::UiInput{.ComposingText = "ㅎ"});
    const f64 First = Test.State().CaretMovedSec;
    CHECK(First > Before);
    Test.Input(ui::UiInput{.ComposingText = "하"});
    const f64 Second = Test.State().CaretMovedSec;
    CHECK(Second > First);
    Test.Input(ui::UiInput{.ComposingText = "하"});
    CHECK(Test.State().CaretMovedSec == Second);
}

TEST_CASE("The IME is told where the caret is, not only where the field is", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    const f32 Empty = Test.Input(ui::UiInput{}).TextCaretOffsetPixels;
    CHECK(Empty >= 0.0f);
    Test.Type("가나");
    const f32 Typed = Test.Input(ui::UiInput{}).TextCaretOffsetPixels;
    CHECK(Typed > Empty);
    Test.Input(ui::UiInput{.ComposingText = "다"});
    const f32 Composed = Test.Input(ui::UiInput{.ComposingText = "다"}).TextCaretOffsetPixels;
    CHECK(Composed > Typed);
}

TEST_CASE("Leaving an unfinished syllable keeps it where it was typed", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Type("나다");
    Test.Press(ui::UiEditKey::Home);
    Test.Input(ui::UiInput{.ComposingText = "가"});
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
        const ui::UiInputResult Used = PressAt(Right);
        CHECK(Used.CompositionCommitted);
        CHECK(Used.TextEditing);
        CHECK(Test.Text() == "가나다");
        CHECK(Test.Shown() == "가나다");
        CHECK(Test.State().CaretByte == 9u);
    }

    SECTION("a click on another button leaves the field with the syllable") {
        const ui::UiInputResult Used = PressAt(Test.Center("ok"));
        CHECK(Used.CompositionCommitted);
        CHECK_FALSE(Used.TextEditing);
        CHECK(std::ranges::any_of(Test.Actions, [](const ui::UiRequestedAction& Action) {
            return Action.Value.TextEdit == core::UiTextEdit::Left && Action.Text == "가나다";
        }));
    }

    SECTION("Enter sends the syllable too") {
        Test.Input(ui::UiInput{.ComposingText = "가", .Edits = {ui::UiEdit{.Key = ui::UiEditKey::Submit}}});
        REQUIRE_FALSE(Test.Actions.empty());
        CHECK(Test.Actions.back().Value.TextEdit == core::UiTextEdit::Submitted);
        CHECK(Test.Actions.back().Text == "가나다");
    }
}

TEST_CASE("Edit keys move the caret, select, delete, copy and paste by character", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Type("한글 abc");

    Test.Press(ui::UiEditKey::Left);
    Test.Press(ui::UiEditKey::Left, true);
    Test.Press(ui::UiEditKey::Left, true);
    CHECK(Test.State().CaretByte == 7u);
    CHECK(Test.State().AnchorByte == 9u);
    const ui::UiInputResult Copied = Test.Press(ui::UiEditKey::Copy);
    CHECK(Copied.CopiedText == std::optional<std::string>("ab"));
    Test.Press(ui::UiEditKey::Backspace);
    CHECK(Test.Text() == "한글 c");

    Test.Press(ui::UiEditKey::Home);
    Test.Press(ui::UiEditKey::Delete);
    CHECK(Test.Text() == "글 c");
    Test.Press(ui::UiEditKey::End);
    Test.Press(ui::UiEditKey::Backspace);
    CHECK(Test.Text() == "글 ");

    Test.Input(
        ui::UiInput{
            .Edits = {ui::UiEdit{.Key = ui::UiEditKey::Paste}},
            .ClipboardText = "x\ny",
        }
    );
    CHECK(Test.Text() == "글 x y");

    Test.Press(ui::UiEditKey::SelectAll);
    const ui::UiInputResult Cut = Test.Press(ui::UiEditKey::Cut);
    CHECK(Cut.CopiedText == std::optional<std::string>("글 x y"));
    CHECK(Test.Text().empty());
    CHECK(Test.Shown() == "profile.name_placeholder");
}

TEST_CASE("A text input takes edits back one after another and brings them again", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Type("a");
    Test.Type("b");
    Test.Press(ui::UiEditKey::Left);
    Test.Type("c");
    Test.Press(ui::UiEditKey::SelectAll);
    Test.Press(ui::UiEditKey::Delete);
    REQUIRE(Test.Text().empty());

    Test.Actions.clear();
    Test.Press(ui::UiEditKey::Undo);
    CHECK(Test.Text() == "acb");
    REQUIRE(Test.Actions.size() == 1u);
    CHECK(Test.Actions[0].Text == "acb");
    Test.Press(ui::UiEditKey::Undo);
    CHECK(Test.Text() == "ab");
    CHECK(Test.State().CaretByte == 1u);
    // Letters typed in one go come back together.
    Test.Press(ui::UiEditKey::Undo);
    CHECK(Test.Text().empty());
    Test.Press(ui::UiEditKey::Undo);
    CHECK(Test.Text().empty());

    Test.Press(ui::UiEditKey::Redo);
    Test.Press(ui::UiEditKey::Redo);
    CHECK(Test.Text() == "acb");
    Test.Type("d");
    Test.Press(ui::UiEditKey::Redo);
    CHECK(Test.Text() == "acbd");

    REQUIRE(Test.Ui.EditText("name", "new"));
    Test.Press(ui::UiEditKey::Undo);
    CHECK(Test.Text() == "new");
}

TEST_CASE("A text input that empties on submit goes on typing", "[ui][text_input]") {
    NameWorld Test;
    Test.Ui.GetWorld().Get<ui::TextInputComponent>(Test.NameField()).ClearOnSubmit = true;
    Test.Click(Test.Center("name"));
    Test.Type("hello");
    Test.Actions.clear();
    const ui::UiInputResult Sent = Test.Press(ui::UiEditKey::Submit);
    CHECK(Sent.TextEditing);
    REQUIRE(Test.Actions.size() == 1u);
    CHECK(Test.Actions[0].Value.TextEdit == core::UiTextEdit::Submitted);
    CHECK(Test.Actions[0].Text == "hello");
    CHECK(Test.Text().empty());
    CHECK(Test.State().Editing);
    Test.Type("w");
    CHECK(Test.Text() == "w");
}

TEST_CASE("Edit keys and double click go by word, Shift and a click select up to it", "[ui][text_input]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Type("red lamp_2, on");
    const auto ByWord = [&Test](ui::UiEditKey Key, bool Extend = false) {
        Test.Input(ui::UiInput{.Edits = {ui::UiEdit{.Key = Key, .Extend = Extend, .ByWord = true}}});
    };
    ByWord(ui::UiEditKey::Left);
    CHECK(Test.State().CaretByte == 12u);
    ByWord(ui::UiEditKey::Left, true);
    CHECK(Test.State().CaretByte == 4u);
    CHECK(Test.State().AnchorByte == 12u);
    ByWord(ui::UiEditKey::Right);
    ByWord(ui::UiEditKey::Backspace);
    CHECK_FALSE(Test.Text().contains("lamp_2"));

    Test.Press(ui::UiEditKey::End);
    const u32 End = Test.State().CaretByte;
    const auto& Placed = Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Test.NameField());
    const core::Vec2 Start = Placed.PositionPixels + core::Vec2{2.0f, 0.5f * Placed.SizePixels.y};
    Test.Input(
        ui::UiInput{
            .PointerPresent = true,
            .PointerPixels = Start,
            .PointerPressed = true,
            .PointerDown = true,
            .PointerExtends = true,
        }
    );
    Test.Input(ui::UiInput{.PointerPresent = true, .PointerPixels = Start, .PointerReleased = true});
    CHECK(Test.State().CaretByte == 0u);
    CHECK(Test.State().AnchorByte == End);
}

TEST_CASE("A text input that selects on a click takes a new value without erasing the old one", "[ui][text_input]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    NameWorld Test;
    Test.Ui.GetWorld().Get<ui::TextInputComponent>(Test.NameField()).SelectOnClick = true;
    Test.Game.TryGetResource<ProfileResource>()->Name = "10";
    Test.Update();
    REQUIRE(Test.Text() == "10");
    Test.Click(Test.Center("name"));
    CHECK(Test.State().AnchorByte == 0u);
    CHECK(Test.State().CaretByte == static_cast<u32>(Test.Text().size()));
    Test.Type("25");
    CHECK(Test.Text() == "25");
}

TEST_CASE("A text input takes at most its max characters", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Type("가나다라마바사아자차카타파하 one two three");
    CHECK(Test.Text() == "가나다라마바사아자차카타파하 one t");
}

TEST_CASE("Confirm starts editing a focused text input and navigation waits while it is edited", "[ui][text_input]") {
    NameWorld Test;
    Test.Input(ui::UiInput{.UpPressed = true});
    const world::EntityId Focused =
        Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused);
    REQUIRE(Focused == Test.NameField());
    Test.Input(ui::UiInput{.ConfirmPressed = true});
    CHECK(Test.State().Editing);
    CHECK(Test.Actions.empty());

    Test.Input(ui::UiInput{.DownPressed = true});
    CHECK(Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld().TryGetResource<ui::InputFocus>()->Focused) == Test.NameField());

    // Enter ends editing; the same frame's Confirm does not start it again.
    Test.Input(ui::UiInput{.ConfirmPressed = true, .Edits = {ui::UiEdit{.Key = ui::UiEditKey::Submit}}});
    CHECK_FALSE(Test.State().Editing);
}

TEST_CASE("A long text scrolls the field to keep the caret in view", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Type("WWWWWWWWWWWWWWWWWWWW");
    Test.Update();
    const f32 Scrolled = Test.Ui.GetWorld().Get<ui::ScrollPositionComponent>(Test.NameField()).OffsetPixels.x;
    CHECK(Scrolled > 0.0f);
    Test.Update();
    const auto& Value = Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Test.Ui.GetWorld().FindEntityByName("value"));
    const auto& Box = Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Test.NameField());
    CHECK(Value.PositionPixels.x < Box.PositionPixels.x);
    Test.Press(ui::UiEditKey::Home);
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

TEST_CASE("Tab goes on in the next text field beside it and Shift+Tab back", "[ui][text_input]") {
    constexpr std::string_view Path = "game://ui/size.ui.json";
    core::Json Screen = Parse(R"({"schema_version": 5, "screen": "size", "entities": [
        {"name": "row", "components": {
          "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "600px", "height": "60px"}}}]})");
    for (const std::string_view Name : {"x", "y", "z", "elsewhere"}) {
        core::Json Field = Parse(NameScreen)["entities"][0u];
        Field["name"] = Name;
        core::Json& Components = Field["components"];
        Components["Node"] = core::Json{{"width", "100px"}, {"height", "60px"}, {"overflow_x", "Scroll"}};
        Components.Erase("UiBind");
        if (Name == "elsewhere") {
            Components["Node"]["margin_top"] = "200px";
        } else {
            Components["ChildOf"] = core::Json{{"parent", "row"}};
        }
        Screen["entities"].PushBack(std::move(Field));
        core::Json Value = Parse(NameScreen)["entities"][1u];
        Value["name"] = std::string(Name) + "_value";
        Value["components"]["ChildOf"] = core::Json{{"parent", Name}};
        Screen["entities"].PushBack(std::move(Value));
    }
    NameWorld Test;
    Test.Ui.ClearScreens();
    REQUIRE(Test.Ui.LoadScreen(Path, Screen));
    Test.Update();
    const auto TextOf = [&Test](std::string_view Name) {
        return Test.Ui.GetWorld().Get<ui::TextInputComponent>(Test.Ui.GetWorld().FindEntityByName(Name)).Text;
    };
    const auto IsEdited = [&Test](std::string_view Name) {
        return Test.Ui.GetWorld().Get<ui::TextInputRuntimeComponent>(Test.Ui.GetWorld().FindEntityByName(Name)).Editing;
    };
    REQUIRE(Test.Ui.EditText("y", "old"));
    Test.Update();
    Test.Click(Test.Center("x"));
    // Typed in the frame Tab comes in, as on a slow frame.
    const ui::UiInputResult Tabbed =
        Test.Input({.Edits = {ui::UiEdit{.Text = "1"}, ui::UiEdit{.Key = ui::UiEditKey::NextField}}});
    CHECK(Tabbed.TextEditing);
    CHECK(Test.Actions.back().Text == "1");
    CHECK(Test.Actions.back().Value.TextEdit == core::UiTextEdit::Left);
    CHECK_FALSE(IsEdited("x"));
    CHECK(IsEdited("y"));

    Test.Type("2");
    CHECK(TextOf("x") == "1");
    CHECK(TextOf("y") == "2");
    Test.Press(ui::UiEditKey::NextField, /*Extend=*/true);
    CHECK(IsEdited("x"));
    Test.Press(ui::UiEditKey::NextField);
    Test.Press(ui::UiEditKey::NextField);
    Test.Type("3");
    CHECK(TextOf("z") == "3");

    CHECK_FALSE(Test.Press(ui::UiEditKey::NextField).TextEditing);
    CHECK_FALSE(IsEdited("elsewhere"));
    CHECK(Test.Actions.back().Text == "3");
}

namespace {

void MakeFieldTall(NameWorld& Test) {
    world::World& Ui = Test.Ui.GetWorld();
    Ui.Get<ui::TextInputComponent>(Test.NameField()).MultiLine = true;
    Ui.Get<ui::NodeComponent>(Test.NameField()).Height = ui::UiLength::Px(300.0f);
}

}  // namespace

TEST_CASE("Letters and keys of one frame edit in the order they came", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Input(
        {.Edits = {
             ui::UiEdit{.Text = "a"},
             ui::UiEdit{.Key = ui::UiEditKey::Backspace},
             ui::UiEdit{.Text = "bc"},
             ui::UiEdit{.Key = ui::UiEditKey::Left},
             ui::UiEdit{.Text = "x"},
         }}
    );
    CHECK(Test.Text() == "bxc");
}

TEST_CASE("A multi-line text input starts new lines and moves between them", "[ui][text_input]") {
    NameWorld Test;
    Test.Click(Test.Center("name"));
    Test.Type("one");
    Test.Press(ui::UiEditKey::NewLine);
    CHECK(Test.Text() == "one");

    MakeFieldTall(Test);
    Test.Press(ui::UiEditKey::NewLine);
    Test.Type("two");
    Test.Press(ui::UiEditKey::NewLine);
    CHECK(Test.Text() == "one\ntwo\n");
    CHECK(Test.State().CaretByte == 8u);

    Test.Press(ui::UiEditKey::Up);
    CHECK(Test.State().CaretByte == 4u);
    Test.Press(ui::UiEditKey::End);
    CHECK(Test.State().CaretByte == 7u);
    Test.Press(ui::UiEditKey::Up, true);
    CHECK(Test.State().CaretByte == 3u);
    CHECK(Test.State().AnchorByte == 7u);
    Test.Press(ui::UiEditKey::Home);
    CHECK(Test.State().CaretByte == 0u);

    Test.Actions.clear();
    Test.Press(ui::UiEditKey::Up);
    REQUIRE(Test.Actions.size() == 1u);
    CHECK(Test.Actions.back().Value.TextEdit == core::UiTextEdit::Above);
    Test.Press(ui::UiEditKey::Down);
    CHECK(Test.State().CaretByte == 4u);
    Test.Press(ui::UiEditKey::Down);
    Test.Press(ui::UiEditKey::Down);
    CHECK(Test.Actions.back().Value.TextEdit == core::UiTextEdit::Below);
}

TEST_CASE("A read-only text input lets its text be selected and copied only", "[ui][text_input]") {
    NameWorld Test;
    Test.Game.TryGetResource<ProfileResource>()->Name = "Mina";
    Test.Ui.GetWorld().Get<ui::TextInputComponent>(Test.NameField()).ReadOnly = true;
    Test.Update();
    Test.Click(Test.Center("name"));
    Test.Press(ui::UiEditKey::SelectAll);
    CHECK(Test.Press(ui::UiEditKey::Copy).CopiedText == "Mina");
    Test.Type("x");
    CHECK(Test.Press(ui::UiEditKey::Cut).CopiedText == "Mina");
    Test.Press(ui::UiEditKey::Backspace);
    CHECK(Test.Text() == "Mina");
    CHECK(Test.Actions.empty());
}
