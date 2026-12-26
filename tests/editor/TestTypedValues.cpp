// What a person types into the Editor: numbers, paths, searches and keys, without a window.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ColorModel.h"
#include "FieldRows.h"
#include "FilePathText.h"
#include "HelpTopics.h"
#include "InputRows.h"
#include "Shortcuts.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputFrame.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"

using namespace plana;

namespace {

[[nodiscard]] ui::UiRequestedAction Type(std::string Text, core::StringId Action = "editor.field_text"_id) {
    return {.Action = Action, .Value = {.TextEdit = core::UiTextEdit::Submitted}, .Text = std::move(Text)};
}

struct Typed {
    std::string_view Notice;
    std::optional<core::Json> Value;
};

[[nodiscard]] Typed TypeInto(const core::FieldDescriptor& Field, core::Json Current, const std::string& Text) {
    const editor::FieldRowSource Row{.Field = &Field, .Current = std::move(Current)};
    return {
        .Notice = editor::CheckTypedValue(Row, Type(Text)).Key,
        .Value = editor::ReadFieldEdit(Row, Type(Text)),
    };
}

}  // namespace

TEST_CASE("A field says why it does not take what was typed", "[editor][fields]") {
    const core::FieldDescriptor Count{.JsonKey = "count", .CppName = "Count", .Kind = core::FieldKind::UInt32};
    const core::FieldDescriptor
        Share{.JsonKey = "share", .CppName = "Share", .Kind = core::FieldKind::Float32, .Minimum = 0.0, .Maximum = 1.0};
    const core::FieldDescriptor List{.JsonKey = "list", .CppName = "List", .Kind = core::FieldKind::Array};

    CHECK(TypeInto(Share, 0.5, "0.25").Notice.empty());
    CHECK(TypeInto(Share, 0.5, "0.25").Value == core::Json(0.25));
    CHECK(TypeInto(Share, 0.5, "half").Notice == "editor.value.not_a_number");
    CHECK(TypeInto(Share, 0.5, "7").Notice == "editor.value.at_most");
    CHECK(TypeInto(Share, 0.5, "-7").Notice == "editor.value.at_least");
    CHECK_FALSE(TypeInto(Share, 0.5, "7").Value.has_value());

    CHECK(TypeInto(Count, 1u, "3.7").Notice == "editor.value.rounded");
    CHECK(TypeInto(Count, 1u, "3.7").Value == core::Json(4u));
    CHECK(TypeInto(Count, 1u, "-1").Notice == "editor.value.at_least");
    CHECK(TypeInto(Count, 1u, "1e30").Notice == "editor.value.at_most");
    CHECK_FALSE(TypeInto(Count, 1u, "1e30").Value.has_value());

    CHECK(TypeInto(List, core::Json::MakeArray(), "[1, 2").Notice == "editor.value.not_json");
    CHECK(TypeInto(List, core::Json::MakeArray(), "[1, 2]").Notice.empty());

    const core::FieldDescriptor Place{.JsonKey = "place", .CppName = "Place", .Kind = core::FieldKind::Vector3};
    const editor::FieldRowSource Row{.Field = &Place, .Current = core::Json::MakeArray({1.0, 2.0, 3.0})};
    CHECK(editor::CheckTypedValue(Row, Type("up", "editor.field_y"_id)).Key == "editor.value.not_a_number");
}

TEST_CASE("Up and Down in a number's field change it by one step", "[editor][fields]") {
    const core::FieldDescriptor Real{.Kind = core::FieldKind::Float32};
    const core::FieldDescriptor Whole{.Kind = core::FieldKind::UInt32};
    const auto Press = [](const core::FieldDescriptor& Field, std::string Text, core::UiTextEdit Edit) {
        const editor::FieldRowSource Row{.Field = &Field, .Current = core::Json(1.0)};
        return editor::ReadFieldEdit(
            Row,
            {.Action = "editor.field_text"_id, .Value = {.TextEdit = Edit}, .Text = std::move(Text)}
        );
    };
    CHECK(test::ValueOf(test::ValueOf(Press(Real, "1.5", core::UiTextEdit::Above)).AsF64()) == Catch::Approx(1.6));
    CHECK(test::ValueOf(test::ValueOf(Press(Real, "0", core::UiTextEdit::Below)).AsF64()) == Catch::Approx(-0.1));
    CHECK(Press(Whole, "3", core::UiTextEdit::Above) == core::Json(4u));
}

TEST_CASE("Dragging a number's label changes it from where the drag began", "[editor][fields]") {
    const core::FieldDescriptor Position{.Kind = core::FieldKind::Vector3};
    const core::Json Start = core::Json::MakeArray({1.0, 0.0, -5.0});
    const auto Drag = [&](core::StringId Axis, f32 To) {
        return editor::ReadNumberDrag(Position, Start, {.Action = Axis, .Value = {.Slider = To}});
    };
    CHECK(Drag("editor.field_drag_x"_id, 0.5f) == Start);
    CHECK(Drag("editor.field_drag_x"_id, 1.0f) == core::Json::MakeArray({2.0, 0.0, -5.0}));
    CHECK(Drag("editor.field_drag_y"_id, -0.5f) == core::Json::MakeArray({1.0, -2.0, -5.0}));
    CHECK(Drag("editor.field_drag_z"_id, 1.5f) == core::Json::MakeArray({1.0, 0.0, 5.0}));

    core::FieldDescriptor Limited{.Kind = core::FieldKind::Float32};
    Limited.Minimum = 0.0;
    Limited.Maximum = 2.0;
    CHECK(
        editor::ReadNumberDrag(
            Limited,
            core::Json(1.0),
            {.Action = "editor.field_drag"_id, .Value = {.Slider = 9.0f}}
        ) == core::Json(2.0)
    );
}

TEST_CASE("Large round numbers show without an exponent", "[editor][fields]") {
    CHECK(editor::ShowNumber(100000.0f) == "100000");
    CHECK(editor::ShowNumber(200000.0f) == "200000");
    CHECK(editor::ShowNumber(0.05f) == "0.05");
}

TEST_CASE("A search finds its words in any order", "[editor][fields]") {
    CHECK(editor::MatchesSearch("View: Lighting Only", "lighting view"));
    CHECK(editor::MatchesSearch("Rigid Body", "rigid body"));
    CHECK_FALSE(editor::MatchesSearch("Rigid Body", "rigid box"));
    CHECK(editor::MatchesSearch("Rigid Body", ""));
}

TEST_CASE("A search keeps the buttons that save what it found", "[editor][fields]") {
    const core::FieldDescriptor Roughness{
        .JsonKey = "roughness",
        .CppName = "Roughness",
        .Kind = core::FieldKind::Float32
    };
    const core::FieldDescriptor Metal{.JsonKey = "metallic", .CppName = "Metallic", .Kind = core::FieldKind::Float32};
    const auto FieldOf = [](const core::FieldDescriptor& Field) {
        return editor::FieldRowSource{
            .OwnerKind = editor::FieldOwnerKind::Material,
            .Owner = "stone",
            .Field = &Field,
            .Current = 0.5
        };
    };
    editor::FieldRows Rows;
    Rows.AddValue(FieldOf(Roughness));
    Rows.AddValue(FieldOf(Metal));
    Rows.AddButton(editor::FieldOwnerKind::Material, "stone", editor::FieldButton::Save, "Store");
    Rows.AddButton(editor::FieldOwnerKind::Material, "wood", editor::FieldButton::Save, "Store");
    Rows.KeepMatching("rough");
    REQUIRE(Rows.Sources.size() == 2u);
    CHECK(Rows.Sources[0].Field == &Roughness);
    CHECK(Rows.Sources[1].Kind == editor::FieldRowKind::Button);
    CHECK(Rows.Sources[1].Owner == "stone");
}

TEST_CASE("A typed name becomes a whole file path", "[editor][dialog]") {
    const editor::FilePathDefaults Scene{.Mount = "game", .Folder = "scenes", .Suffix = ".scene.json"};
    for (const std::string_view Text :
         {"arena", " arena ", "arena.json", "arena.scene", "scenes/arena", "game://scenes/arena", "scenes\\arena"}) {
        CAPTURE(Text);
        CHECK(editor::CompleteFilePath(Text, Scene) == "game://scenes/arena.scene.json");
    }
    CHECK(editor::CompleteFilePath("caves/deep", Scene) == "game://scenes/caves/deep.scene.json");
    CHECK_FALSE(editor::CompleteFilePath("", Scene).has_value());
    CHECK_FALSE(editor::CompleteFilePath("scenes/", Scene).has_value());
}

TEST_CASE("A file path from the file manager finds its content path", "[editor][dialog]") {
    const test::ScopedTemporaryDirectory Folder("content_path");
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize({.GameContentRoot = platform::PathToUtf8(Folder.Path)});
    const std::string File = platform::PathToUtf8(Folder.Path / "scenes" / "arena.scene.json");
    CHECK(editor::ReadTypedPath(Vfs, File) == "game://scenes/arena.scene.json");
    CHECK(editor::ReadTypedPath(Vfs, "\"" + File + "\"") == "game://scenes/arena.scene.json");
    CHECK(editor::ReadTypedPath(Vfs, "arena") == "arena");
    const std::string Outside = platform::PathToUtf8(Folder.Path.parent_path() / "arena.scene.json");
    CHECK(editor::ReadTypedPath(Vfs, Outside) == Outside);
}

TEST_CASE("A file path through another name of the content folder finds its content path", "[editor][dialog]") {
    const test::ScopedTemporaryDirectory Folder("content_path_link");
    const std::filesystem::path Content = Folder.Path / "content";
    const std::filesystem::path Link = Folder.Path / "link";
    std::filesystem::create_directory(Content);
    std::error_code Error;
    std::filesystem::create_directory_symlink(Content, Link, Error);
    if (Error) {
        SKIP("this account may not create links");
    }
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize({.GameContentRoot = platform::PathToUtf8(Content)});
    const std::string File = platform::PathToUtf8(Link / "scenes" / "arena.scene.json");
    CHECK(editor::ReadTypedPath(Vfs, File) == "game://scenes/arena.scene.json");
}

TEST_CASE("A pasted color may have spaces and three digits", "[editor][color]") {
    CHECK(editor::ToHexText(test::ValueOf(editor::ReadHexText(" #f00 ", {})), false) == "#ff0000");
    CHECK_FALSE(editor::ReadHexText("#f0", {}).has_value());
}

TEST_CASE("Help shows no Markdown quotes", "[editor][help]") {
    const std::vector<editor::HelpTopic> Topics = editor::ParseHelpTopics("# Files\n- `config` holds settings\n");
    REQUIRE(Topics.size() == 1u);
    CHECK(Topics[0].Lines[0].Text == "config holds settings");
}

TEST_CASE("A key that gets a new meaning while it is down does not repeat", "[editor][shortcuts]") {
    const editor::KeyChord Chord{.Key = platform::KeyCode::KeyU, .Ctrl = true};
    platform::InputFrame Held{};
    Held.SetKeyDown(platform::KeyCode::LeftControl, true);
    Held.SetKeyDown(platform::KeyCode::KeyU, true);
    editor::ChordRepeat Repeat;
    for (u32 Frame = 0; Frame < 60u; ++Frame) {
        CHECK_FALSE(Repeat.Fires(Held, Chord, 1.0 / 60.0));
    }
    platform::InputFrame Pressed = Held;
    Pressed.RecordKeyEvent(platform::KeyCode::KeyU, true);
    CHECK(Repeat.Fires(Pressed, Chord, 1.0 / 60.0));
    u32 Fired = 0;
    for (u32 Frame = 0; Frame < 60u; ++Frame) {
        Fired += Repeat.Fires(Held, Chord, 1.0 / 60.0) ? 1u : 0u;
    }
    CHECK(Fired > 1u);
}

TEST_CASE("Typed angles stay as typed while the rotation is still theirs", "[editor][fields]") {
    const core::FieldDescriptor Turn{.JsonKey = "rotation", .CppName = "Rotation", .Kind = core::FieldKind::Quaternion};
    const auto Reads = [](const core::Json& Angles) {
        return core::FieldCodec<core::Quat>::ToJson(*core::FieldCodec<core::Quat>::FromJson(Angles));
    };
    const core::Json Angles = core::Json::MakeArray({100.0, 0.0, 0.0});
    editor::TypedAngles Typed;
    editor::FieldRowSource Row{.Owner = "Transform", .Field = &Turn, .Path = {"rotation"}, .Current = Reads(Angles)};
    CHECK(Row.Current != Angles);
    Typed.Remember(Row, Angles);
    Typed.Show(Row);
    CHECK(Row.Current == Angles);

    const core::Json Moved = Reads(core::Json::MakeArray({10.0, 20.0, 30.0}));
    Row.Current = Moved;
    Typed.Show(Row);
    CHECK(Row.Current == Moved);
}

TEST_CASE("One wrong name in a key list keeps the other keys", "[editor][input]") {
    const editor::FieldRowSource Jump{
        .Kind = editor::FieldRowKind::Keys,
        .Current = core::Json::MakeArray({"Space", "GamepadSouth"}),
    };
    const auto TypeKeys = [&Jump](const char* Text) {
        return editor::ReadFieldEdit(Jump, Type(Text, "editor.field_x"_id));
    };
    CHECK(TypeKeys("W, Jmp, J") == core::Json::MakeArray({"KeyW", "KeyJ", "GamepadSouth"}));
    const editor::ValueNotice Notice = editor::CheckTypedValue(Jump, Type("W, Jmp, J", "editor.field_x"_id));
    CHECK(Notice.Key == "editor.value.unknown_keys");
    CHECK(Notice.Names == "Jmp");
    // Nothing known was typed: the keys stay. An empty field takes them off.
    CHECK(TypeKeys("Jmp") == Jump.Current);
    CHECK(TypeKeys("") == core::Json::MakeArray({"GamepadSouth"}));
    CHECK(editor::CheckTypedValue(Jump, Type("W", "editor.field_x"_id)).Key.empty());
}

TEST_CASE("A quick shortcut counts with the modifiers held when its key went down", "[editor][input]") {
    using platform::KeyCode;
    constexpr editor::KeyChord Save{.Key = KeyCode::KeyS, .Ctrl = true};
    platform::InputFrame Frame{};
    Frame.RecordKeyEvent(KeyCode::KeyS, true);
    CHECK_FALSE(editor::WasChordPressed(Frame, Save));
    // Within one slow frame Ctrl and S went down and up again.
    Frame.KeysDownAtPress.emplace();
    Frame.KeysDownAtPress->Add(KeyCode::LeftControl);
    Frame.KeysDownAtPress->Add(KeyCode::KeyS);
    CHECK(editor::WasChordPressed(Frame, Save));
}

TEST_CASE("A field offers the way back only while it holds another value", "[editor][fields]") {
    const core::FieldDescriptor Radius{.JsonKey = "radius_m", .CppName = "RadiusM", .Kind = core::FieldKind::Float32};
    editor::FieldRows Rows;
    Rows.AddValue(editor::FieldRowSource{.Field = &Radius, .Path = {"radius_m"}, .Current = 0.5});
    Rows.OfferReset(0u, core::Json{{"radius_m", 0.5}});
    CHECK_FALSE(Rows.Items[0].CanReset);
    Rows.OfferReset(0u, core::Json{{"radius_m", 2}});
    CHECK(Rows.Items[0].CanReset);
    CHECK(Rows.Sources[0].StartValue == core::Json(2));
}

TEST_CASE("A key given to one input action names the others of its context that it works", "[editor][input]") {
    const core::Json Crouches = core::Json::MakeArray({"KeyC"});
    const core::Json Jumps = core::Json::MakeArray({"Space", "GamepadSouth"});
    const core::Json Bindings{
        {"contexts",
         {{"game", {{"actions", {{"crouch", Crouches}, {"jump", Jumps}}}}},
          {"menu", {{"actions", {{"accept", Jumps}}}}}}},
    };
    const std::vector<std::string> Crouch{"contexts", "game", "actions", "crouch"};
    CHECK(editor::ListKeyUses(Bindings, Crouch, core::Json("Space")) == "jump");
    CHECK(editor::ListKeyUses(Bindings, Crouch, core::Json("KeyC")).empty());
}

#endif
