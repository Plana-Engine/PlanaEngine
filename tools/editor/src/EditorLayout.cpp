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
        {"X", Window.X},
        {"Y", Window.Y},
        {"Width", Window.Width},
        {"Height", Window.Height},
        {"Maximized", Window.Maximized},
    };
}

[[nodiscard]] std::optional<platform::WindowPlacement> ReadWindow(const core::Json& Written) {
    const std::optional<i32> X = Written["X"].AsI32();
    const std::optional<i32> Y = Written["Y"].AsI32();
    const std::optional<i32> Width = Written["Width"].AsI32();
    const std::optional<i32> Height = Written["Height"].AsI32();
    if (!X.has_value() || !Y.has_value() || !Width.has_value() || !Height.has_value() || *Width <= 0 || *Height <= 0) {
        return std::nullopt;
    }
    return platform::WindowPlacement{
        .X = *X,
        .Y = *Y,
        .Width = *Width,
        .Height = *Height,
        .Maximized = Written["Maximized"].AsBool() == true,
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
    for (const auto& [Name, Size] : (*Written)["PanelSizes"].Members()) {
        if (const std::optional<f32> Pixels = Size.AsF32(); Pixels.has_value() && *Pixels > 0.0f) {
            Layout.PanelSizes.emplace(Name, *Pixels);
        }
    }
    for (const auto& [Name, Tab] : (*Written)["SelectedTabs"].Members()) {
        if (const std::string* const Selected = Tab.AsString(); Selected != nullptr) {
            Layout.SelectedTabs.emplace(Name, *Selected);
        }
    }
    Layout.BottomPanelShown = (*Written)["BottomPanelShown"].AsBool().value_or(Layout.BottomPanelShown);
    Layout.EngineContentShown = (*Written)["EngineContentShown"].AsBool().value_or(Layout.EngineContentShown);
    const std::vector<std::string> Sections = ReadTexts((*Written)["FlippedSections"]);
    Layout.FlippedSections.insert(Sections.begin(), Sections.end());
    for (const auto& [Game, Scenes] : (*Written)["RecentScenes"].Members()) {
        Layout.RecentScenes.emplace(Game, ReadTexts(Scenes));
    }
    Layout.Window = ReadWindow((*Written)["Window"]);
    return Layout;
}

core::Result<void> WriteEditorLayout(const std::filesystem::path& File, const EditorLayout& Layout) {
    core::Json Written{
        {"PanelSizes", core::Json::MakeObject()},
        {"SelectedTabs", core::Json::MakeObject()},
        {"BottomPanelShown", Layout.BottomPanelShown},
        {"EngineContentShown", Layout.EngineContentShown},
        {"FlippedSections", MakeTextArray(Layout.FlippedSections)},
        {"RecentScenes", core::Json::MakeObject()},
    };
    for (const auto& [Name, Pixels] : Layout.PanelSizes) {
        Written["PanelSizes"][Name] = Pixels;
    }
    for (const auto& [Name, Tab] : Layout.SelectedTabs) {
        Written["SelectedTabs"][Name] = Tab;
    }
    for (const auto& [Game, Scenes] : Layout.RecentScenes) {
        Written["RecentScenes"][Game] = MakeTextArray(Scenes);
    }
    if (Layout.Window.has_value()) {
        Written["Window"] = MakeJson(*Layout.Window);
    }
    const std::string Text = core::ToCanonicalJsonText(Written);
    std::error_code Error;
    std::filesystem::create_directories(File.parent_path(), Error);
    return platform::WriteFileAtomic(File, std::vector<u8>(Text.begin(), Text.end()));
}

}  // namespace plana::editor
