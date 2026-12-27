#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "EditorKeymap.h"
#include "EditorPreferences.h"
#include "EditorShell.h"
#include "HelpTopics.h"
#include "Shortcuts.h"
#include "TestGpu.h"
#include "TestKeys.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"

using namespace plana;
using platform::KeyCode;

namespace {

usize RowOf(std::string_view Name) {
    INFO(Name);
    return test::ValueOf(editor::FindShortcutRow(Name));
}

struct PreferencesTestEditor {
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    editor::EditorSession Session;
    bool Started = false;

    // Every frame draws the scene behind the window, seconds each on CI: only a test that saves a picture asks for it.
    explicit PreferencesTestEditor(runtime::GraphicsMode Graphics = runtime::GraphicsMode::Off) {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-editor-preferences-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = Graphics;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
        Config.Window.Width = 1280;
        Config.Window.Height = 720;
        Started = Engine.Initialize(Config).has_value();
    }

    ~PreferencesTestEditor() {
        Session.Shutdown();
        Engine.Shutdown();
    }

    PreferencesTestEditor(const PreferencesTestEditor&) = delete;
    PreferencesTestEditor& operator=(const PreferencesTestEditor&) = delete;

    void Press(KeyCode Key, std::initializer_list<KeyCode> Held = {}) {
        test::PressKey(Engine.GetPlatform(), Key, Held);
        REQUIRE(Engine.StepFrames(3) == 3);
    }

    // Row: which one of equal rows, counted down from the first.
    void Click(std::string_view Node, u32 Row = 0u) {
        INFO(Node);
        const ui::UiNodeRect Rect = test::ValueOf(Session.FindShellNode(Node));
        const core::Vec2 Point = Rect.MinPixels + (Rect.SizePixels * core::Vec2(0.5f, 0.5f + static_cast<f32>(Row)));
        for (const bool Down : {true, false}) {
            platform::InputFrame Frame{};
            Frame.PointerPosition = Point;
            Frame.SetKeyDown(KeyCode::MouseLeft, Down);
            Frame.RecordKeyEvent(KeyCode::MouseLeft, Down);
            Engine.GetPlatform().InjectInput(Frame);
            REQUIRE(Engine.StepFrames(1) == 1);
        }
        REQUIRE(Engine.StepFrames(2) == 2);
    }

    // Shows only the rows that match Text, so the row looked for is the first one.
    void Search(std::string_view Text) {
        Click("preferences_search");
        Engine.GetPlatform().InjectTextInput(Text);
        REQUIRE(Engine.StepFrames(3) == 3);
    }

    // Types over the minutes Shown in the second row, under the language.
    void TypeIdleMinutes(std::string_view Shown, std::string_view Text) {
        Click("value", 1u);
        test::EraseText(Engine.GetPlatform(), Shown);
        REQUIRE(Engine.StepFrames(1) == 1);
        Engine.GetPlatform().InjectTextInput(Text);
        REQUIRE(Engine.StepFrames(1) == 1);
        Engine.GetPlatform().InjectTextEditKey(KeyCode::Enter);
        REQUIRE(Engine.StepFrames(3) == 3);
    }

    void SavePicture(std::string_view Name) {
        render::ImageRgba8 Shot{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Shot, true));
        test::SaveTestImage(Name, Shot);
    }

    void PickLanguage(u32 Option) {
        Click("value");
        Click("option", Option);
    }

    [[nodiscard]] editor::ShortcutInfo Shortcut(std::string_view Name) const {
        const std::vector<editor::ShortcutInfo> Rows = Session.ListShortcuts();
        const auto Found = std::ranges::find(Rows, Name, &editor::ShortcutInfo::Name);
        REQUIRE(Found != Rows.end());
        return *Found;
    }

    [[nodiscard]] std::string KeysOf(std::string_view Name) const {
        return Shortcut(Name).Keys;
    }

    [[nodiscard]] std::string ActionOf(std::string_view Name) const {
        return Shortcut(Name).Action;
    }
};

}  // namespace

TEST_CASE("Every Editor key is one its shortcut may have and reads back from its text", "[editor][preferences]") {
    for (const editor::EditorShortcut& Shortcut : editor::EditorShortcuts) {
        INFO(Shortcut.Name);
        CHECK(editor::ExplainRefusedChord(Shortcut, Shortcut.Chord).empty());
        CHECK(editor::ParseKeyChord(editor::KeyChordLabel(Shortcut.Chord)) == Shortcut.Chord);
        CHECK(std::string_view(Shortcut.Action).size() > 2u);
    }
    CHECK(
        editor::ParseKeyChord("Ctrl+Shift+Alt+[") ==
        editor::KeyChord{.Key = KeyCode::LeftBracket, .Ctrl = true, .Shift = true, .Alt = true}
    );
    CHECK_FALSE(editor::ParseKeyChord("").has_value());
    CHECK_FALSE(editor::ParseKeyChord("Ctrl+").has_value());
    CHECK_FALSE(editor::ParseKeyChord("MouseLeft").has_value());
    CHECK_FALSE(editor::ParseKeyChord("LeftShift").has_value());
}

TEST_CASE("A key belongs to one Editor shortcut at most", "[editor][preferences]") {
    editor::EditorKeymap Keys;
    const usize Save = RowOf("save_scene");
    const usize Undo = RowOf("undo");
    const editor::KeyChord UndoKey = Keys.GetChord(Undo);

    const editor::KeyChange Taken = Keys.SetChord(Save, UndoKey);
    CHECK(Taken.Refused.empty());
    CHECK(Taken.LostKey == Undo);
    CHECK(Keys.GetChord(Save) == UndoKey);
    CHECK_FALSE(Keys.GetChord(Undo).IsBound());
    CHECK(Keys.LabelFor(editor::ShortcutCommand::Undo).empty());
    CHECK(Keys.DescribeFor(editor::ShortcutCommand::Undo, "no key") == "no key");

    // Another key of the same command stands in where one is named.
    CHECK(Keys.SetChord(RowOf("reload_all"), editor::KeyChord{}).Refused.empty());
    CHECK(Keys.LabelFor(editor::ShortcutCommand::ReloadAll) == "Ctrl+R");

    Keys.ResetAll();
    CHECK(Keys.GetChord(Undo) == UndoKey);
    CHECK(Keys.ToJson().IsEmpty());
}

TEST_CASE("Resetting a shortcut gives the key it took back to its owner", "[editor][preferences]") {
    editor::EditorKeymap Keys;
    const usize Save = RowOf("save_scene");
    const usize Undo = RowOf("undo");
    const editor::KeyChord UndoKey = Keys.GetChord(Undo);
    CHECK(Keys.SetChord(Save, UndoKey).LostKey == Undo);
    CHECK(Keys.ResetChord(Save).Refused.empty());
    CHECK(Keys.GetChord(Undo) == UndoKey);
    CHECK(Keys.ToJson().IsEmpty());

    // The owner chose another key meanwhile and keeps it.
    const editor::KeyChord Other{.Key = KeyCode::F12, .Ctrl = true};
    CHECK(Keys.SetChord(Save, UndoKey).LostKey == Undo);
    CHECK(Keys.SetChord(Undo, Other).Refused.empty());
    CHECK(Keys.ResetChord(Save).Refused.empty());
    CHECK(Keys.GetChord(Undo) == Other);
}

TEST_CASE("Editor shortcuts refuse keys that would lock a person out or take plain typing", "[editor][preferences]") {
    editor::EditorKeymap Keys;
    const usize Release = RowOf("release_game_input");
    const editor::KeyChord ReleaseKey = Keys.GetChord(Release);
    CHECK_FALSE(Keys.SetChord(Release, editor::KeyChord{}).Refused.empty());
    CHECK_FALSE(Keys.SetChord(Release, editor::KeyChord{.Key = KeyCode::KeyG}).Refused.empty());
    CHECK_FALSE(Keys.SetChord(RowOf("undo"), ReleaseKey).Refused.empty());
    CHECK(Keys.GetChord(Release) == ReleaseKey);

    CHECK_FALSE(Keys.SetChord(RowOf("save_scene"), editor::KeyChord{.Key = KeyCode::KeyS}).Refused.empty());
    CHECK_FALSE(Keys.SetChord(RowOf("undo"), editor::KeyChord{.Key = KeyCode::Escape}).Refused.empty());
    CHECK(Keys.ToJson().IsEmpty());
}

TEST_CASE("Editor preferences keep changed keys only and survive a broken file", "[editor][preferences]") {
    const test::ScopedTemporaryDirectory Folder("editor_preferences");
    const std::filesystem::path File = Folder.Path / "person" / "editor_preferences.json";
    CHECK(test::ValueOf(editor::ReadEditorPreferences(File)).Keys.ToJson().IsEmpty());

    // Two shortcuts that swapped their keys, and one without a key.
    editor::EditorPreferences Preferences;
    const usize Move = RowOf("gizmo_move");
    const usize Scale = RowOf("gizmo_scale");
    const editor::KeyChord MoveKey = Preferences.Keys.GetChord(Move);
    const editor::KeyChord ScaleKey = Preferences.Keys.GetChord(Scale);
    CHECK(Preferences.Keys.SetChord(Move, ScaleKey).Refused.empty());
    CHECK(Preferences.Keys.SetChord(Scale, MoveKey).Refused.empty());
    CHECK(Preferences.Keys.SetChord(RowOf("rename_selected"), editor::KeyChord{}).Refused.empty());
    REQUIRE(editor::WriteEditorPreferences(File, Preferences).has_value());

    const editor::EditorPreferences Read = test::ValueOf(editor::ReadEditorPreferences(File));
    CHECK(Read.Keys.GetChord(Move) == ScaleKey);
    CHECK(Read.Keys.GetChord(Scale) == MoveKey);
    CHECK_FALSE(Read.Keys.GetChord(RowOf("rename_selected")).IsBound());
    CHECK(Read.Keys.ToJson().Size() == 3u);

    std::ofstream(File) << R"({"shortcuts": {"save_scene": "S", "not_a_shortcut": "F4", "undo": "Hyper+Z",
        "redo": 3, "play_faster": "Ctrl+Z", "release_game_input": ""}})";
    const editor::EditorPreferences Partial = test::ValueOf(editor::ReadEditorPreferences(File));
    CHECK(editor::KeyChordLabel(Partial.Keys.GetChord(RowOf("save_scene"))) == "Ctrl+S");
    CHECK(editor::KeyChordLabel(Partial.Keys.GetChord(RowOf("release_game_input"))) == "Shift+F1");
    // The person's choice wins over the key another shortcut starts with.
    CHECK(editor::KeyChordLabel(Partial.Keys.GetChord(RowOf("play_faster"))) == "Ctrl+Z");
    CHECK_FALSE(Partial.Keys.GetChord(RowOf("undo")).IsBound());

    // Never is null, the starting time is left out, and a value that is no time counts as the starting one.
    CHECK(Partial.IdleEngineExitMinutes == 15u);
    editor::EditorPreferences Idle;
    for (const std::optional<u32> Minutes : {std::optional<u32>(5u), std::optional<u32>(15u), std::optional<u32>()}) {
        Idle.IdleEngineExitMinutes = Minutes;
        REQUIRE(editor::WriteEditorPreferences(File, Idle).has_value());
        CHECK(test::ValueOf(editor::ReadEditorPreferences(File)).IdleEngineExitMinutes == Minutes);
    }
    for (const std::string_view Text : {"0", "-1", "\"15\"", "1.5"}) {
        std::ofstream(File) << R"({"idle_engine_exit_minutes": )" << Text << "}";
        CHECK(test::ValueOf(editor::ReadEditorPreferences(File)).IdleEngineExitMinutes == 15u);
    }

    std::ofstream(File) << "not json";
    CHECK_FALSE(editor::ReadEditorPreferences(File).has_value());
}

TEST_CASE("Help text splits into topics and names the keys a person uses", "[editor][preferences]") {
    const std::vector<editor::HelpTopic> Parsed =
        editor::ParseHelpTopics("ignored\n# One\n\nA line\ngoes on.\n## Head\n- first\n  more\n- second\n# Two\nText");
    REQUIRE(Parsed.size() == 2u);
    REQUIRE(Parsed[0].Lines.size() == 4u);
    CHECK(Parsed[0].Lines[0].Text == "A line goes on.");
    CHECK(Parsed[0].Lines[1].Shape == editor::HelpLine::Kind::Heading);
    CHECK(Parsed[0].Lines[2].Text == "first more");
    CHECK(Parsed[1].Title == "Two");

    editor::EditorKeymap Keys;
    CHECK(editor::FillHelpKeys("Press {keys:save_scene}.", Keys, "no key") == "Press Ctrl+S.");
    REQUIRE(Keys.SetChord(RowOf("save_scene"), editor::KeyChord{.Key = KeyCode::F4}).Refused.empty());
    CHECK(editor::FillHelpKeys("Press {keys:save_scene}.", Keys, "no key") == "Press F4.");
}

TEST_CASE("The engine help of every Editor language names only keys the Editor has", "[editor][preferences]") {
    usize TopicCount = 0u;
    for (const auto& [Language, Name] : editor::EditorShell::Languages) {
        INFO(Language);
        const std::string File = editor::GetHelpFile(Language).substr(std::string_view("engine://").size());
        const std::vector<u8> Bytes = test::ValueOf(platform::ReadFileBytes(test::GetContentDirectory() / File));
        const std::string Text(Bytes.begin(), Bytes.end());
        const std::vector<editor::HelpTopic> Topics = editor::ParseHelpTopics(Text);
        CHECK(Topics.size() >= 5u);
        CHECK((TopicCount == 0u || Topics.size() == TopicCount));
        TopicCount = Topics.size();
        for (const editor::HelpTopic& Topic : Topics) {
            INFO(Topic.Title);
            CHECK_FALSE(Topic.Lines.empty());
        }
        constexpr std::string_view Opening = "{keys:";
        for (usize At = Text.find(Opening); At != std::string::npos; At = Text.find(Opening, At + 1u)) {
            const usize Start = At + Opening.size();
            const std::string Shortcut = Text.substr(Start, Text.find('}', Start) - Start);
            INFO(Shortcut);
            CHECK(editor::FindShortcutRow(Shortcut).has_value());
        }
    }
}

TEST_CASE("Editor Preferences changes a key by pressing it and keeps it for the next start", "[editor][shell]") {
    const test::ScopedTemporaryDirectory Folder("editor_preferences_window");
    const editor::EditorConfig Config{
        .StartPaused = true,
        .PreferencesFile = platform::PathToUtf8(Folder.Path / "editor_preferences.json"),
    };
    PreferencesTestEditor Test;
    REQUIRE(Test.Started);
    REQUIRE(Test.Session.Initialize(Test.Commands, Config));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Press(KeyCode::Comma, {KeyCode::LeftControl});
    REQUIRE(Test.Session.IsPreferencesOpen());

    Test.Search("Next visualization");
    Test.Click("change");
    // The key a waiting row takes runs nothing, even one that is a shortcut.
    Test.Press(KeyCode::F1);
    CHECK(Test.KeysOf("next_visualization") == "F1");
    CHECK(Test.KeysOf("show_help").empty());
    CHECK(Test.Session.IsPreferencesOpen());
    // Now F1 is that shortcut's, and opens no help.
    Test.Press(KeyCode::F1);
    CHECK_FALSE(Test.Session.IsHelpOpen());

    Test.Click("change");
    Test.Press(KeyCode::Escape);
    CHECK(Test.KeysOf("next_visualization") == "F1");
    CHECK(Test.Session.IsPreferencesOpen());
    Test.Press(KeyCode::Escape);
    CHECK_FALSE(Test.Session.IsPreferencesOpen());

    Test.Session.Shutdown();
    REQUIRE(Test.Session.Initialize(Test.Commands, Config));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.KeysOf("next_visualization") == "F1");

    Test.Press(KeyCode::Comma, {KeyCode::LeftControl});
    Test.Click("preferences_reset_all");
    CHECK(Test.KeysOf("next_visualization") == "F3");
    CHECK(Test.KeysOf("show_help") == "F1");
}

TEST_CASE("Editor Preferences takes the idle time of agents' engines as typed minutes", "[editor][shell]") {
    const test::ScopedTemporaryDirectory Folder("editor_idle_engine");
    const std::filesystem::path File = Folder.Path / "editor_preferences.json";
    PreferencesTestEditor Test;
    REQUIRE(Test.Started);
    REQUIRE(Test.Session.Initialize(
        Test.Commands,
        editor::EditorConfig{
            .StartPaused = true,
            .PreferencesFile = platform::PathToUtf8(File),
            .OsLanguages = {"ko-KR"},
        }
    ));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Click("deselect");
    Test.Press(KeyCode::Comma, {KeyCode::LeftControl});
    const auto SavedMinutes = [&File] {
        return test::ValueOf(editor::ReadEditorPreferences(File)).IdleEngineExitMinutes;
    };
    Test.TypeIdleMinutes("15", "45");
    CHECK(SavedMinutes() == 45u);
    for (const std::string_view Refused : {"soon", "-5", "1.5", "100000"}) {
        Test.TypeIdleMinutes("45", Refused);
        CHECK(SavedMinutes() == 45u);
    }
    Test.TypeIdleMinutes("45", "0");
    CHECK_FALSE(SavedMinutes().has_value());
}

TEST_CASE("Editor Preferences draws its rows, a changed key and refused minutes", "[editor][shell]") {
    const test::ScopedTemporaryDirectory Folder("editor_preferences_pictures");
    PreferencesTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor Preferences pictures");
    }
    REQUIRE(Test.Session.Initialize(
        Test.Commands,
        editor::EditorConfig{
            .StartPaused = true,
            .PreferencesFile = platform::PathToUtf8(Folder.Path / "editor_preferences.json"),
        }
    ));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Press(KeyCode::Comma, {KeyCode::LeftControl});
    Test.SavePicture("editor_preferences");
    Test.TypeIdleMinutes("15", "100000");
    Test.SavePicture("editor_preferences_idle_time");
    Test.Search("Next visualization");
    Test.Click("change");
    Test.Press(KeyCode::F1);
    Test.SavePicture("editor_preferences_changed");
}

TEST_CASE("Preferences that cannot be read are kept beside the new ones", "[editor][preferences]") {
    const test::ScopedTemporaryDirectory Folder("editor_preferences_broken");
    const std::filesystem::path File = Folder.Path / "editor_preferences.json";
    std::ofstream(File) << R"({"shortcuts": {"save_scene": "F4")";
    PreferencesTestEditor Test;
    REQUIRE(Test.Started);
    REQUIRE(Test.Session.Initialize(
        Test.Commands,
        editor::EditorConfig{.StartPaused = true, .PreferencesFile = platform::PathToUtf8(File)}
    ));
    REQUIRE(Test.Engine.StepFrames(1) == 1u);
    CHECK(Test.Session.GetStatusText().contains("editor_preferences.json.broken"));
    CHECK_FALSE(std::filesystem::exists(File));
    std::filesystem::path Kept = File;
    Kept += ".broken";
    CHECK(test::ValueOf(platform::ReadFileText(Kept)).contains("F4"));
}

TEST_CASE("The Editor follows the system language until a person picks one", "[editor][shell]") {
    const test::ScopedTemporaryDirectory Folder("editor_language");
    const std::filesystem::path File = Folder.Path / "editor_preferences.json";
    const editor::EditorConfig Config{
        .StartPaused = true,
        .PreferencesFile = platform::PathToUtf8(File),
        .OsLanguages = {"ko-KR", "en-US"},
    };
    constexpr std::string_view KoreanUndo = "가장 최근 편집 되돌리기 (내 편집과 AI의 편집 모두)";
    constexpr std::string_view EnglishUndo = "Undo the newest edit, yours or an AI's";
    PreferencesTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor language test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, Config));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.ActionOf("undo") == KoreanUndo);

    Test.Click("deselect");
    Test.Press(KeyCode::Comma, {KeyCode::LeftControl});
    Test.SavePicture("editor_preferences_korean");

    Test.PickLanguage(0u);
    CHECK(Test.ActionOf("undo") == EnglishUndo);
    CHECK(test::ValueOf(editor::ReadEditorPreferences(File)).Language == "en");

    Test.Session.Shutdown();
    REQUIRE(Test.Session.Initialize(Test.Commands, Config));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    CHECK(Test.ActionOf("undo") == EnglishUndo);

    Test.Click("deselect");
    Test.Press(KeyCode::Comma, {KeyCode::LeftControl});
    Test.PickLanguage(1u);
    CHECK(Test.ActionOf("undo") == KoreanUndo);
    CHECK(test::ValueOf(editor::ReadEditorPreferences(File)).Language == "ko");
}

TEST_CASE("F1 shows and hides the engine help", "[editor][shell]") {
    PreferencesTestEditor Test(runtime::GraphicsMode::Required);
    if (!Test.Started) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping engine help test");
    }
    REQUIRE(Test.Session.Initialize(Test.Commands, editor::EditorConfig{.StartPaused = true}));
    REQUIRE(Test.Engine.StepFrames(2) == 2);
    Test.Press(KeyCode::F1);
    REQUIRE(Test.Session.IsHelpOpen());
    CHECK(test::ValueOf(Test.Session.FindShellNode("help_lines")).SizePixels.y > 200.0f);
    Test.SavePicture("editor_help");
    Test.Press(KeyCode::F1);
    CHECK_FALSE(Test.Session.IsHelpOpen());
    CHECK_FALSE(Test.Session.FindShellNode("help_window").has_value());

    Test.Press(KeyCode::F1);
    Test.Click("help_keys");
    CHECK(Test.Session.IsPreferencesOpen());
    CHECK_FALSE(Test.Session.IsHelpOpen());
    Test.Click("preferences_close");
    CHECK_FALSE(Test.Session.IsPreferencesOpen());
}
#endif
