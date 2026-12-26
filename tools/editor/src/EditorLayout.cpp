#include "EditorLayout.h"

#include <algorithm>
#include <array>
#include <system_error>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"

namespace plana::editor {

namespace {

constexpr usize MaxRecentScenes = 8;

[[nodiscard]] core::Json MakeTextArray(const auto& Texts) {
    core::Json Written = core::Json::MakeArray();
    for (const std::string& Text : Texts) {
        Written.PushBack(Text);
    }
    return Written;
}

[[nodiscard]] std::vector<std::string> ReadTexts(const core::Json& Array) {
    std::vector<std::string> Texts;
    for (const core::Json& Element : Array.Elements()) {
        if (const std::string* const Text = Element.AsString(); Text != nullptr) {
            Texts.push_back(*Text);
        }
    }
    return Texts;
}

[[nodiscard]] core::Json MakeJson(const platform::WindowPlacement& Window) {
    return {
        {"x", Window.X},
        {"y", Window.Y},
        {"width", Window.Width},
        {"height", Window.Height},
        {"maximized", Window.Maximized},
    };
}

[[nodiscard]] std::optional<platform::WindowPlacement> ReadWindow(const core::Json& Written) {
    const std::optional<i32> X = Written["x"].AsI32();
    const std::optional<i32> Y = Written["y"].AsI32();
    const std::optional<i32> Width = Written["width"].AsI32();
    const std::optional<i32> Height = Written["height"].AsI32();
    if (!X.has_value() || !Y.has_value() || !Width.has_value() || !Height.has_value() || *Width <= 0 || *Height <= 0) {
        return std::nullopt;
    }
    return platform::WindowPlacement{
        .X = *X,
        .Y = *Y,
        .Width = *Width,
        .Height = *Height,
        .Maximized = Written["maximized"].AsBool() == true,
    };
}

}  // namespace

void EditorLayout::AddRecentScene(std::string_view Game, const std::string& ScenePath) {
    std::vector<std::string>& Scenes = RecentScenes[std::string(Game)];
    std::erase(Scenes, ScenePath);
    Scenes.insert(Scenes.begin(), ScenePath);
    Scenes.resize(std::min(Scenes.size(), MaxRecentScenes));
}

EditorLayout ReadEditorLayout(const std::filesystem::path& File) {
    EditorLayout Layout;
    std::error_code Error;
    if (!std::filesystem::exists(File, Error)) {
        return Layout;
    }
    const core::Result<std::string> Text = platform::ReadFileText(File);
    const core::Result<core::Json> Written = Text ? core::Json::Parse(*Text) : core::Fail(Text.error());
    if (!Written) {
        PLANA_LOG_WARN("Editor layout is not read: {}", Written.error().Message);
        return Layout;
    }
    for (const auto& [Name, Size] : (*Written)["panel_sizes"].Members()) {
        if (const std::optional<f32> Pixels = Size.AsF32(); Pixels.has_value() && *Pixels > 0.0f) {
            Layout.PanelSizes.emplace(Name, *Pixels);
        }
    }
    for (const auto& [Name, Tab] : (*Written)["selected_tabs"].Members()) {
        if (const std::string* const Selected = Tab.AsString(); Selected != nullptr) {
            Layout.SelectedTabs.emplace(Name, *Selected);
        }
    }
    Layout.BottomPanelShown = (*Written)["bottom_panel_shown"].AsBool().value_or(Layout.BottomPanelShown);
    Layout.EngineContentShown = (*Written)["engine_content_shown"].AsBool().value_or(Layout.EngineContentShown);
    const std::vector<std::string> Sections = ReadTexts((*Written)["flipped_sections"]);
    Layout.FlippedSections.insert(Sections.begin(), Sections.end());
    for (const auto& [Game, Scenes] : (*Written)["recent_scenes"].Members()) {
        Layout.RecentScenes.emplace(Game, ReadTexts(Scenes));
    }
    Layout.Window = ReadWindow((*Written)["window"]);
    return Layout;
}

core::Result<void> WriteEditorLayout(const std::filesystem::path& File, const EditorLayout& Layout) {
    core::Json Written{
        {"panel_sizes", core::Json::MakeObject()},
        {"selected_tabs", core::Json::MakeObject()},
        {"bottom_panel_shown", Layout.BottomPanelShown},
        {"engine_content_shown", Layout.EngineContentShown},
        {"flipped_sections", MakeTextArray(Layout.FlippedSections)},
        {"recent_scenes", core::Json::MakeObject()},
    };
    for (const auto& [Name, Pixels] : Layout.PanelSizes) {
        Written["panel_sizes"][Name] = Pixels;
    }
    for (const auto& [Name, Tab] : Layout.SelectedTabs) {
        Written["selected_tabs"][Name] = Tab;
    }
    for (const auto& [Game, Scenes] : Layout.RecentScenes) {
        Written["recent_scenes"][Game] = MakeTextArray(Scenes);
    }
    if (Layout.Window.has_value()) {
        Written["window"] = MakeJson(*Layout.Window);
    }
    const std::string Text = core::ToCanonicalJsonText(Written);
    std::error_code Error;
    std::filesystem::create_directories(File.parent_path(), Error);
    return platform::WriteFileAtomic(File, std::vector<u8>(Text.begin(), Text.end()));
}

}  // namespace plana::editor
