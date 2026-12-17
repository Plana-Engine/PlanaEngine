#include "plana/editor/EditorApp.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cinttypes>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "AiChatPanel.h"
#include "ContentBrowser.h"
#include "EditorShell.h"
#include "FocusSelection.h"
#include "ImGuiTextureId.h"
#include "PageWindow.h"
#include "PerformancePanel.h"
#include "Shortcuts.h"
#include "ViewMenu.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/UiDrawList.h"
#include "plana/editor/SceneHandoff.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputActionMap.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningFile.h"

namespace plana::editor {

namespace {

constexpr std::string_view EngineLocalScenePrefix = "engine://local/scenes/";
constexpr std::string_view GameLocalScenePrefix = "game://local/scenes/";

[[nodiscard]] bool IsLocalScenePath(std::string_view Path) noexcept {
    return Path.starts_with(EngineLocalScenePrefix) || Path.starts_with(GameLocalScenePrefix);
}

struct ManagedImGuiTexture {
    rhi::TextureHandle GpuTexture{};
    u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
};

// Drag limits and speed from a field's reflected Range/AtLeast and Step; ImGui treats Min == Max as "no clamp".
struct DragLimits {
    f32 Speed = 0.0f;
    f32 Min = 0.0f;
    f32 Max = 0.0f;
};

[[nodiscard]] DragLimits GetDragLimits(const core::FieldDescriptor& Field, f32 DefaultSpeed) {
    DragLimits Limits{.Speed = Field.Step > 0.0 ? static_cast<f32>(Field.Step) : DefaultSpeed};
    if (Field.HasRange()) {
        Limits.Min = Field.Minimum.has_value() ? static_cast<f32>(*Field.Minimum) : -FLT_MAX;
        Limits.Max = Field.Maximum.has_value() ? static_cast<f32>(*Field.Maximum) : FLT_MAX;
    }
    return Limits;
}

[[nodiscard]] std::optional<core::Json> DrawListFieldAsJsonText(
    const core::FieldDescriptor& Field,
    const core::Json& CurrentValue
) {
    const std::string Text = core::ToCompactJsonText(CurrentValue);
    std::array<char, 1024> Buffer{};
    const usize CopyLength = std::min(Text.size(), Buffer.size() - 1u);
    std::memcpy(Buffer.data(), Text.data(), CopyLength);
    if (!ImGui::InputText(Field.CppName.c_str(), Buffer.data(), Buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue)) {
        return std::nullopt;
    }
    return core::Json::Parse(Buffer.data());
}

[[nodiscard]] std::optional<core::Json> DrawEnumFieldCombo(
    const core::FieldDescriptor& Field,
    const core::Json& CurrentValue
) {
    const std::string* const NamePtr = CurrentValue.AsString();
    const std::string CurrentName = NamePtr != nullptr ? *NamePtr : "";
    std::optional<core::Json> Edited;
    if (ImGui::BeginCombo(Field.CppName.c_str(), CurrentName.c_str())) {
        for (const core::EnumEntry& Option : Field.EnumOptions) {
            const bool Selected = (Option.Name == CurrentName);
            if (ImGui::Selectable(Option.Name.c_str(), Selected)) {
                Edited = core::Json(Option.Name);
            }
            if (Selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    return Edited;
}

// Draws Instance's fields and returns the ones the person changed this frame, as a JSON patch of snake_case keys
// (empty when nothing changed). It never writes Instance: the caller sends the patch through the edit command, as an
// agent would (AGENTS.md rule `shared-editor-commands`).
[[nodiscard]] core::Json DrawReflectedStructFields(const core::TypeDescriptor& TypeDescription, const void* Instance) {
    core::Json Changed = core::Json::MakeObject();

    for (const core::FieldDescriptor& Field : TypeDescription.Fields) {
        const bool IsEditable = Field.PassesFilter(core::FieldFilter::Editable);
        ImGui::PushID(Field.JsonKey.c_str());
        ImGui::BeginDisabled(!IsEditable);
        const core::Json CurrentValue = Field.ReadJson(Instance);

        switch (Field.Kind) {
            case core::FieldKind::Bool: {
                bool Value = CurrentValue.IsBool() ? CurrentValue.AsBool().value_or(false) : false;
                if (ImGui::Checkbox(Field.CppName.c_str(), &Value)) {
                    Changed[Field.JsonKey] = Value;
                }
                break;
            }
            case core::FieldKind::Int32:
            case core::FieldKind::Int64: {
                i64 Value = CurrentValue.IsInteger() ? CurrentValue.AsI64().value_or(0) : 0;
                i32 IntValue = static_cast<i32>(Value);
                const DragLimits Limits = GetDragLimits(Field, 1.0f);
                if (ImGui::DragInt(
                        Field.CppName.c_str(),
                        &IntValue,
                        Limits.Speed,
                        static_cast<i32>(std::max(Limits.Min, static_cast<f32>(INT_MIN))),
                        static_cast<i32>(std::min(Limits.Max, static_cast<f32>(INT_MAX)))
                    )) {
                    Changed[Field.JsonKey] = static_cast<i64>(IntValue);
                }
                break;
            }
            case core::FieldKind::UInt32:
            case core::FieldKind::UInt64: {
                u64 Value = CurrentValue.IsInteger() ? CurrentValue.AsU64().value_or(0) : 0ULL;
                if (ImGui::InputScalar(Field.CppName.c_str(), ImGuiDataType_U64, &Value)) {
                    Changed[Field.JsonKey] = Value;
                }
                break;
            }
            case core::FieldKind::Float32: {
                f32 Value = CurrentValue.IsNumber() ? CurrentValue.AsF32().value_or(0.0f) : 0.0f;
                const DragLimits Limits = GetDragLimits(Field, 0.02f);
                if (ImGui::DragFloat(Field.CppName.c_str(), &Value, Limits.Speed, Limits.Min, Limits.Max, "%.4f")) {
                    Changed[Field.JsonKey] = Value;
                }
                break;
            }
            case core::FieldKind::Float64: {
                f64 Value = CurrentValue.IsNumber() ? CurrentValue.AsF64().value_or(0.0) : 0.0;
                if (ImGui::InputDouble(Field.CppName.c_str(), &Value, 0.05, 0.5, "%.4f")) {
                    Changed[Field.JsonKey] = Value;
                }
                break;
            }
            case core::FieldKind::String:
            case core::FieldKind::StringId:
            case core::FieldKind::Uuid: {
                std::string Text = CurrentValue.IsString() ? *CurrentValue.AsString() : "";
                std::array<char, 256> Buffer{};
                const usize CopyLength = std::min(Text.size(), Buffer.size() - 1u);
                std::memcpy(Buffer.data(), Text.data(), CopyLength);
                if (ImGui::InputText(
                        Field.CppName.c_str(),
                        Buffer.data(),
                        Buffer.size(),
                        ImGuiInputTextFlags_EnterReturnsTrue
                    )) {
                    Changed[Field.JsonKey] = std::string(Buffer.data());
                }
                break;
            }
            case core::FieldKind::Vector2: {
                std::array<f32, 2> Vector = {0.0f, 0.0f};
                if (CurrentValue.IsArray() && CurrentValue.Size() == 2) {
                    Vector[0] = CurrentValue[0].AsF32().value_or(0.0f);
                    Vector[1] = CurrentValue[1].AsF32().value_or(0.0f);
                }
                const DragLimits Limits = GetDragLimits(Field, 0.05f);
                if (ImGui::DragFloat2(Field.CppName.c_str(), Vector.data(), Limits.Speed, Limits.Min, Limits.Max)) {
                    Changed[Field.JsonKey] = core::Json{Vector[0], Vector[1]};
                }
                break;
            }
            case core::FieldKind::Vector3: {
                std::array<f32, 3> Vector = {0.0f, 0.0f, 0.0f};
                if (CurrentValue.IsArray() && CurrentValue.Size() == 3) {
                    Vector[0] = CurrentValue[0].AsF32().value_or(0.0f);
                    Vector[1] = CurrentValue[1].AsF32().value_or(0.0f);
                    Vector[2] = CurrentValue[2].AsF32().value_or(0.0f);
                }
                const bool IsColorField = Field.JsonKey.find("color") != std::string::npos ||
                    Field.CppName.find("Color") != std::string::npos;
                const DragLimits Limits = GetDragLimits(Field, 0.05f);
                const bool Edited = IsColorField
                    ? ImGui::ColorEdit3(Field.CppName.c_str(), Vector.data())
                    : ImGui::DragFloat3(Field.CppName.c_str(), Vector.data(), Limits.Speed, Limits.Min, Limits.Max);
                if (Edited) {
                    Changed[Field.JsonKey] = core::Json{Vector[0], Vector[1], Vector[2]};
                }
                break;
            }
            case core::FieldKind::Vector4: {
                std::array<f32, 4> Vector = {1.0f, 1.0f, 1.0f, 1.0f};
                if (CurrentValue.IsArray() && CurrentValue.Size() == 4) {
                    for (usize Index = 0; Index < 4; ++Index) {
                        Vector[Index] = CurrentValue[Index].AsF32().value_or(0.0f);
                    }
                }
                const bool IsColorField = Field.JsonKey.find("color") != std::string::npos ||
                    Field.CppName.find("Color") != std::string::npos;
                const DragLimits Limits = GetDragLimits(Field, 0.05f);
                const bool Edited = IsColorField
                    ? ImGui::ColorEdit4(Field.CppName.c_str(), Vector.data())
                    : ImGui::DragFloat4(Field.CppName.c_str(), Vector.data(), Limits.Speed, Limits.Min, Limits.Max);
                if (Edited) {
                    Changed[Field.JsonKey] = core::Json{Vector[0], Vector[1], Vector[2], Vector[3]};
                }
                break;
            }
            case core::FieldKind::Quaternion: {
                std::array<f32, 3> Degrees = {0.0f, 0.0f, 0.0f};
                if (CurrentValue.IsArray() && CurrentValue.Size() == 3) {
                    Degrees[0] = CurrentValue[0].AsF32().value_or(0.0f);
                    Degrees[1] = CurrentValue[1].AsF32().value_or(0.0f);
                    Degrees[2] = CurrentValue[2].AsF32().value_or(0.0f);
                }
                const std::string Label = Field.CppName + " (pitch, yaw, roll deg)";
                if (ImGui::DragFloat3(Label.c_str(), Degrees.data(), 0.5f)) {
                    Changed[Field.JsonKey] = core::Json{Degrees[0], Degrees[1], Degrees[2]};
                }
                break;
            }
            case core::FieldKind::WorldPosition64: {
                std::array<f64, 3> Coords = {0.0, 0.0, 0.0};
                if (CurrentValue.IsArray() && CurrentValue.Size() == 3) {
                    Coords[0] = CurrentValue[0].AsF64().value_or(0.0);
                    Coords[1] = CurrentValue[1].AsF64().value_or(0.0);
                    Coords[2] = CurrentValue[2].AsF64().value_or(0.0);
                }
                if (ImGui::InputScalarN(
                        Field.CppName.c_str(),
                        ImGuiDataType_Double,
                        Coords.data(),
                        3,
                        nullptr,
                        nullptr,
                        "%.3f"
                    )) {
                    Changed[Field.JsonKey] = core::Json{Coords[0], Coords[1], Coords[2]};
                }
                break;
            }
            case core::FieldKind::Array:
            case core::FieldKind::Object:
                if (std::optional<core::Json> Edited = DrawListFieldAsJsonText(Field, CurrentValue)) {
                    Changed[Field.JsonKey] = std::move(*Edited);
                }
                break;
            case core::FieldKind::Enum:
                if (std::optional<core::Json> Edited = DrawEnumFieldCombo(Field, CurrentValue)) {
                    Changed[Field.JsonKey] = std::move(*Edited);
                }
                break;
        }

        ImGui::EndDisabled();
        if (!Field.Description.empty() &&
            ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", Field.Description.c_str());
        }
        ImGui::PopID();
    }

    return Changed;
}

void ApplyEditorTheme(ImGuiStyle& Style) {
    ImGui::StyleColorsDark(&Style);
    Style.WindowRounding = 5.0f;
    Style.FrameRounding = 3.0f;
    Style.GrabRounding = 3.0f;
    Style.TabRounding = 4.0f;
    Style.WindowBorderSize = 1.0f;
    Style.FrameBorderSize = 0.0f;

    ImVec4* Colors = Style.Colors;
    Colors[ImGuiCol_WindowBg] = ImVec4{0.11f, 0.12f, 0.15f, 0.98f};
    Colors[ImGuiCol_Header] = ImVec4{0.20f, 0.30f, 0.46f, 0.70f};
    Colors[ImGuiCol_HeaderHovered] = ImVec4{0.25f, 0.38f, 0.58f, 0.85f};
    Colors[ImGuiCol_HeaderActive] = ImVec4{0.28f, 0.44f, 0.68f, 1.00f};
    Colors[ImGuiCol_FrameBg] = ImVec4{0.16f, 0.18f, 0.22f, 1.00f};
    Colors[ImGuiCol_FrameBgHovered] = ImVec4{0.21f, 0.25f, 0.32f, 1.00f};
    Colors[ImGuiCol_Button] = ImVec4{0.20f, 0.32f, 0.50f, 0.85f};
    Colors[ImGuiCol_ButtonHovered] = ImVec4{0.26f, 0.41f, 0.64f, 1.00f};
    Colors[ImGuiCol_TitleBgActive] = ImVec4{0.14f, 0.20f, 0.30f, 1.00f};
    Colors[ImGuiCol_TabActive] = ImVec4{0.22f, 0.35f, 0.54f, 1.00f};
}

void MergeGlyphFont(ImGuiIO& Io, const char* FontPath) {
    Io.Fonts->AddFontDefault();
    ImFontConfig Merge;
    Merge.MergeMode = true;
    // Size 0 follows the default font's size. The default font has no explicit size, and ImGui asserts when a font
    // with one is merged into it.
    (void)Io.Fonts->AddFontFromFileTTF(FontPath, 0.0f, &Merge);
}

// The default ImGui font has Latin glyphs only; merge a system font so Korean chat and scene text render. Only
// glyphs missing from the default font come from it, so English UI text looks the same.
void AddGlyphFont(ImGuiIO& Io, const std::string& FontPath) {
    if (!FontPath.empty()) {
        MergeGlyphFont(Io, FontPath.c_str());
        return;
    }
#if defined(_WIN32)
    const std::array<const char*, 1> Candidates{R"(C:\Windows\Fonts\malgun.ttf)"};
#else
    const std::array<const char*, 3> Candidates{
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/nanum/NanumGothic.ttf",
    };
#endif
    std::error_code Error;
    for (const char* Candidate : Candidates) {
        if (std::filesystem::is_regular_file(Candidate, Error)) {
            MergeGlyphFont(Io, Candidate);
            return;
        }
    }
}

}  // namespace

struct EditorSession::ImplState {
    runtime::Runtime* RuntimePtr = nullptr;
    EditorConfig Config{};
    ImGuiContext* Context = nullptr;
    bool Sdl3BackendInitialized = false;
    bool Initialized = false;
    u64 InputCallbackId = 0;
    u64 BeforeRenderCallbackId = 0;

    rhi::SamplerHandle UiLinearSampler{};
    std::unordered_map<i32, ManagedImGuiTexture> ManagedTextures;

    world::EntityId SelectedEntity{};
    bool InitialSelectionDone = false;
    bool PlayedSinceOpen = true;
    bool WasRunning = true;
    world::DebugDrawParams HiddenDebugDraw;
    std::array<char, 256> ScenePathBuffer{};
    std::string StatusBanner = "Ready";
    u64 BuiltFrames = 0;
    u64 SavedOperationsCount = 0;
    std::optional<KeyChord> PendingInjectedKeyRelease;
    bool ShowShortcuts = false;
    bool ViewportFocused = false;
    bool Immersive = false;
    bool WindowFullScreenBeforeImmersive = false;
    bool ViewportImageHovered = false;

    std::unordered_set<std::string> DirtyTuningDomains;
    std::vector<std::string> LoadableScenes;
    std::vector<GameProjectScene> OtherProjectScenes;
    std::string HandoffCandidateScene;
    std::string HandoffCandidateModule;
    bool OpenHandoffPopup = false;
    bool OpenStopPopup = false;
    std::optional<platform::ProcessLaunchRequest> PendingHandoff;
    EditorShell Shell;
    // The shell's menus; each frame's rows answer the next frame's clicks.
    enum class ShellMenu : u8 { Scene, LoadScene, Simulation, Visualization, Show, Panels, Help, Count };
    std::array<std::vector<ShellMenuRow>, static_cast<usize>(ShellMenu::Count)> ShellMenus;
    bool WasShellMenuOpen = false;
    std::vector<ui::UiRequestedAction> PendingShellActions;
    enum class PathPopup : u8 { None, SaveAs, Load };
    PathPopup OpenPathPopup = PathPopup::None;
    PathPopup ShownPathPopup = PathPopup::None;
    std::array<char, 256> PathPopupBuffer{};
    std::unique_ptr<AiChatPanel> ChatPanel;
    // The Editor entrance to the agent edit commands (entity_patch, prefab_spawn). It has no undo journal, so a
    // person's edit never joins the AI chat's undo turn (one undo stack for both is planned).
    std::unique_ptr<agent::AgentDispatcher> EditCommands;
    std::unique_ptr<ContentBrowserPanel> ContentBrowser;
    PerformancePanel Performance;

    [[nodiscard]] std::string_view GetActiveGameName() const noexcept {
        const gameplay::IGameModule* Module = (RuntimePtr != nullptr) ? RuntimePtr->GetGameModule() : nullptr;
        return (Module != nullptr) ? Module->GetName() : std::string_view{};
    }

    [[nodiscard]] std::string ReadSceneRequiredModule(std::string_view ScenePath) const {
        if (RuntimePtr == nullptr) {
            return {};
        }
        const core::Result<std::string> Text = RuntimePtr->GetVfs().ReadText(ScenePath);
        if (!Text) {
            return {};
        }
        const core::Json Root = core::Json::Parse(*Text).value_or(core::Json());
        if (Root.IsObject() && Root.Contains("required_game_module") && Root["required_game_module"].IsString()) {
            return *Root["required_game_module"].AsString();
        }
        return {};
    }

    [[nodiscard]] std::filesystem::path ResolveProjectRegistryPath() const {
        if (!Config.ProjectRegistryPath.empty()) {
            return {Config.ProjectRegistryPath};
        }
        const char* BasePath = SDL_GetBasePath();
        return (BasePath != nullptr) ? std::filesystem::path(BasePath) / "projects.json"
                                     : std::filesystem::path("projects.json");
    }

    [[nodiscard]] core::Result<core::Json> ReadProjectRegistry() const {
        const std::filesystem::path RegistryPath = ResolveProjectRegistryPath();
        std::ifstream Stream(RegistryPath, std::ios::binary);
        if (!Stream.is_open()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("project registry '{}' not found", RegistryPath.string())
            );
        }
        const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
        std::string ParseError;
        std::optional<core::Json> Parsed = core::Json::Parse(Text, &ParseError);
        if (!Parsed.has_value()) {
            return core::Fail(core::ErrorCode::InvalidData, std::move(ParseError));
        }
        return *std::move(Parsed);
    }

    [[nodiscard]] std::vector<GameProjectScene> ListOtherProjectScenes() const {
        return ListRegisteredGameScenes(ReadProjectRegistry().value_or(core::Json()), GetActiveGameName());
    }

    [[nodiscard]] core::Result<std::filesystem::path> FindHandoffExecutable(std::string_view GameModule) const {
        const std::filesystem::path RegistryPath = ResolveProjectRegistryPath();
        core::Result<core::Json> Registry = ReadProjectRegistry();
        if (!Registry) {
            return core::Fail(std::move(Registry).error());
        }
        const std::string Executable = FindProjectExecutable(*Registry, GameModule);
        if (Executable.empty()) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("no registered game project provides game module '{}'", GameModule)
            );
        }
        std::filesystem::path ExePath = RegistryPath.parent_path() / Executable;
        if (!std::filesystem::exists(ExePath)) {
            return core::Fail(core::ErrorCode::NotFound, std::format("'{}' is not built yet", ExePath.string()));
        }
        return ExePath;
    }

    core::Result<void> RequestSceneHandoff(std::string_view ScenePath) {
        return RequestSceneHandoff(ScenePath, ReadSceneRequiredModule(ScenePath));
    }

    core::Result<void> RequestSceneHandoff(std::string_view ScenePath, std::string_view Module) {
        if (RuntimePtr == nullptr) {
            return core::Fail(core::ErrorCode::Refused, "Editor session is not attached to a Runtime");
        }
        if (Module.empty() || Module == GetActiveGameName()) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("'{}' runs in this executable; no handoff needed", ScenePath)
            );
        }
        core::Result<std::filesystem::path> Found = FindHandoffExecutable(Module);
        if (!Found) {
            StatusBanner = std::format("Cannot reopen '{}': {}", ScenePath, Found.error().Message);
            return core::Fail(std::move(Found).error());
        }
        const std::filesystem::path& ExePath = *Found;
        PendingHandoff = platform::ProcessLaunchRequest{
            .ExecutablePath = ExePath.string(),
            .Arguments = BuildSceneHandoffArguments(RuntimePtr->GetConfig(), ScenePath),
        };
        PLANA_LOG_INFO(
            "Scene '{}' needs game module '{}': reopening Editor in '{}'",
            ScenePath,
            Module,
            ExePath.filename().string()
        );
        StatusBanner = std::format("Reopening in {}...", ExePath.filename().string());
        RuntimePtr->GetPlatform().RequestQuit();
        return {};
    }

    void PickSceneFromMenu(const std::string& ScenePath) {
        std::string Module = ReadSceneRequiredModule(ScenePath);
        if (!Module.empty() && Module != GetActiveGameName()) {
            HandoffCandidateScene = ScenePath;
            HandoffCandidateModule = std::move(Module);
            OpenHandoffPopup = true;
            return;
        }
        (void)LoadSceneAndResetSelection(ScenePath);
    }

    void StopPlay() {
        ViewportFocused = false;
        if (CurrentPlayState() == EditorPlayState::Editing) {
            return;
        }
        if (!RuntimePtr->GetSceneEdits().IsEmpty()) {
            OpenStopPopup = true;
            return;
        }
        ReopenSceneStopped();
    }

    void ReopenSceneStopped() {
        const std::string Path = RuntimePtr->GetLoadedScenePath();
        if (!Path.empty()) {
            (void)LoadSceneAndResetSelection(Path);
        }
        RuntimePtr->SetSimulationPaused(true);
        PlayedSinceOpen = false;
        if (Path.empty()) {
            StatusBanner = "Stopped (this scene has no file to reopen)";
        }
    }

    void DrawStopPopup() {
        constexpr const char* PopupId = "Stop and reopen the scene";
        if (OpenStopPopup) {
            ImGui::OpenPopup(PopupId);
            OpenStopPopup = false;
        }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2{0.5f, 0.5f});
        if (!ImGui::BeginPopupModal(PopupId, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            return;
        }
        ImGui::Text("Stop reopens '%s' from its file.", RuntimePtr->GetLoadedScenePath().c_str());
        ImGui::TextColored(
            ImVec4{1.0f, 0.72f, 0.25f, 1.0f},
            "Unsaved scene edits are lost (Cancel, then %s to keep them).",
            ShortcutLabel(ShortcutCommand::SaveScene).c_str()
        );
        ImGui::Spacing();
        if (ImGui::Button("Stop")) {
            ReopenSceneStopped();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void DrawSceneHandoffPopup() {
        constexpr const char* PopupId = "Open scene in its game";
        if (OpenHandoffPopup) {
            ImGui::OpenPopup(PopupId);
            OpenHandoffPopup = false;
        }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2{0.5f, 0.5f});
        if (!ImGui::BeginPopupModal(PopupId, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            return;
        }
        ImGui::Text("'%s'", HandoffCandidateScene.c_str());
        ImGui::Text("needs game module '%s', which this executable does not provide.", HandoffCandidateModule.c_str());
        const core::Result<std::filesystem::path> ExePath = FindHandoffExecutable(HandoffCandidateModule);
        ImGui::Spacing();
        if (!ExePath) {
            ImGui::TextColored(ImVec4{1.0f, 0.45f, 0.35f, 1.0f}, "Cannot reopen: %s", ExePath.error().Message.c_str());
        } else {
            const std::string ExeName = ExePath->filename().string();
            ImGui::Text("Editor will close and reopen in %s on this scene.", ExeName.c_str());
            if (!DirtyTuningDomains.empty()) {
                ImGui::TextColored(
                    ImVec4{1.0f, 0.72f, 0.25f, 1.0f},
                    "%zu tuning domain(s) have unsaved changes (Cancel, then Ctrl+S to keep them).",
                    DirtyTuningDomains.size()
                );
            }
            ImGui::TextDisabled("Unsaved scene edits are not carried over.");
            ImGui::Spacing();
            if (ImGui::Button("OK") || ImGui::IsKeyPressed(ImGuiKey_Enter, false)) {
                (void)RequestSceneHandoff(HandoffCandidateScene, HandoffCandidateModule);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
        }
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    void SetScenePathText(std::string_view PathText) noexcept {
        ScenePathBuffer.fill('\0');
        const usize CopyLength = std::min(PathText.size(), ScenePathBuffer.size() - 1u);
        if (CopyLength > 0) {
            std::memcpy(ScenePathBuffer.data(), PathText.data(), CopyLength);
        }
    }

    [[nodiscard]] std::vector<std::string> ListLoadableScenes() const {
        if (RuntimePtr == nullptr) {
            return {};
        }
        const platform::VirtualFileSystem& Vfs = RuntimePtr->GetVfs();
        std::vector<std::string> Scenes;
        for (const std::string_view Directory :
             {"engine://scenes", "game://scenes", "engine://local/scenes", "game://local/scenes"}) {
            for (std::string& ScenePath : Vfs.ListFiles(Directory, ".scene.json", true)) {
                Scenes.push_back(std::move(ScenePath));
            }
        }
        return Scenes;
    }

    core::Result<void> LoadSceneAndResetSelection(std::string_view Path) {
        if (RuntimePtr == nullptr) {
            return core::Fail(core::ErrorCode::Refused, "Editor session is not attached to a Runtime");
        }
        const std::string PathCopy(Path);
        if (PathCopy.empty()) {
            StatusBanner = "Load failed: Scene path is empty";
            return core::Fail(core::ErrorCode::InvalidData, "Scene path is empty");
        }
        if (core::Result<void> Loaded = RuntimePtr->LoadScene(PathCopy); !Loaded) {
            StatusBanner = std::format("Load failed: {}", Loaded.error().Message);
            return core::Fail(core::ErrorCode::InvalidData, std::move(Loaded).error().Message);
        }
        PauseIfEditorStart();
        SetScenePathText(PathCopy);
        SelectedEntity = {};
        InitialSelectionDone = false;
        StatusBanner = std::format("Loaded '{}'", PathCopy);
        if (RuntimePtr->IsSceneGameModuleMismatched()) {
            StatusBanner = std::format(
                "Loaded '{}' without its game module '{}': open it from that game's executable (run_plana menu [1])",
                PathCopy,
                RuntimePtr->GetWorld().GetRequiredGameModule()
            );
        }
        return {};
    }

    // Sends the fields the person changed in the Inspector through entity_patch, the edit command agents use, so
    // the edit is checked, saved and followed by physics the same way (AGENTS.md rule `shared-editor-commands`).
    void EditSelectedComponent(const std::string& ComponentName, core::Json Changed) {
        core::Json Params{{"uuid", RuntimePtr->GetWorld().GetUuid(SelectedEntity).ToString()}};
        if (ComponentName == world::NameComponent::DescribeType().Name) {
            Params["set_name"] = std::move(Changed["name"]);
        } else {
            Params["components"] = core::Json{{ComponentName, std::move(Changed)}};
        }
        if (core::Result<core::Json> Patched = EditCommands->InvokeMethod("entity_patch", Params); !Patched) {
            StatusBanner = std::format("{}: {}", ComponentName, Patched.error().Message);
        }
    }

    [[nodiscard]] core::Result<void> SaveSceneOrEdits(bool& OutSceneWritten, std::string& OutPrefabText) {
        OutSceneWritten = false;
        const std::string Path(ScenePathBuffer.data());
        const bool SameFile =
            !Path.empty() && Path == RuntimePtr->GetLoadedScenePath() && RuntimePtr->GetVfs().Exists(Path);
        if (SameFile && RuntimePtr->GetSceneEdits().IsEmpty()) {
            return {};
        }
        std::vector<world::PrefabPatchBack> Prefabs;
        if (core::Result<void> Saved = RuntimePtr->SaveScene(Path, nullptr, &Prefabs); !Saved) {
            return Saved;
        }
        for (const world::PrefabPatchBack& Patch : Prefabs) {
            OutPrefabText += std::format(
                " + prefab '{}' ({} live instance{})",
                Patch.Prefab.GetPath(),
                Patch.InstanceCount,
                Patch.InstanceCount == 1u ? "" : "s"
            );
        }
        OutSceneWritten = true;
        return {};
    }

    static constexpr std::array<f64, 8> PlaySpeedSteps = {0.1, 0.25, 0.5, 1.0, 1.5, 2.0, 3.0, 4.0};

    void ChangePlaySpeed(bool Faster) {
        const f64 Current = RuntimePtr->GetPlaySpeed();
        f64 Next = Current;
        if (Faster) {
            const auto Found = std::ranges::find_if(PlaySpeedSteps, [Current](f64 Step) {
                return Step > Current + 1.0e-6;
            });
            Next = (Found != PlaySpeedSteps.end()) ? *Found : PlaySpeedSteps.back();
        } else {
            const auto Found =
                std::ranges::find_if(PlaySpeedSteps.rbegin(), PlaySpeedSteps.rend(), [Current](f64 Step) {
                    return Step < Current - 1.0e-6;
                });
            Next = (Found != PlaySpeedSteps.rend()) ? *Found : PlaySpeedSteps.front();
        }
        RuntimePtr->SetPlaySpeed(Next);
    }

    void PauseIfEditorStart() {
        if (Config.StartPaused) {
            RuntimePtr->SetSimulationPaused(true);
            PlayedSinceOpen = false;
        }
    }

    [[nodiscard]] EditorPlayState CurrentPlayState() const {
        if (!RuntimePtr->IsSimulationPaused()) {
            return EditorPlayState::Playing;
        }
        return PlayedSinceOpen ? EditorPlayState::Paused : EditorPlayState::Editing;
    }

    void StepOneTick() {
        if (!RuntimePtr->IsSimulationPaused()) {
            RuntimePtr->SetSimulationPaused(true);
            return;
        }
        RuntimePtr->RequestSimulationStep(1);
        PlayedSinceOpen = true;
    }

    bool SaveSceneAndModifiedTuning() {
        if (RuntimePtr == nullptr) {
            return false;
        }
        bool SceneWritten = false;
        std::string PrefabText;
        if (const core::Result<void> Saved = SaveSceneOrEdits(SceneWritten, PrefabText); !Saved) {
            StatusBanner = std::format("Save failed: {}", Saved.error().Message);
            return false;
        }

        std::string TuningWarning;
        u32 SavedTuningCount = 0;
        for (const world::TuningSlot& Slot : RuntimePtr->GetWorld().GetTunings()) {
            const std::string Name(Slot.Name);
            if (!DirtyTuningDomains.contains(Name)) {
                continue;
            }
            core::Result<void> Saved = world::SaveTuningFile(
                RuntimePtr->GetWorld(),
                Slot.Name,
                RuntimePtr->GetVfs(),
                world::TuningConfigPath(Slot)
            );
            if (Saved) {
                DirtyTuningDomains.erase(Name);
                ++SavedTuningCount;
            } else if (TuningWarning.empty()) {
                TuningWarning = std::format("{} ({})", Name, Saved.error().Message);
            }
        }

        ++SavedOperationsCount;
        const std::string SceneText = SceneWritten ? std::format("Saved '{}'{}", ScenePathBuffer.data(), PrefabText)
                                                   : std::format("Scene '{}' unchanged", ScenePathBuffer.data());
        if (!TuningWarning.empty()) {
            StatusBanner = std::format("{} (tuning warning: {})", SceneText, TuningWarning);
        } else if (SavedTuningCount > 0) {
            StatusBanner = std::format("{} + {} tuning file(s)", SceneText, SavedTuningCount);
        } else {
            StatusBanner = SceneText;
        }
        return true;
    }

    void DestroyManagedTexture(ManagedImGuiTexture& Entry) {
        if (RuntimePtr == nullptr || RuntimePtr->GetRenderer() == nullptr) {
            return;
        }
        rhi::Device& Device = RuntimePtr->GetRenderer()->GetDevice();
        if (Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
            Device.UnregisterBindlessTexture(Entry.BindlessIndex);
            Entry.BindlessIndex = rhi::Device::InvalidBindlessIndex;
        }
        if (Entry.GpuTexture.IsValid()) {
            Device.DestroyTexture(Entry.GpuTexture);
            Entry.GpuTexture = {};
        }
    }

    void SyncImGuiTextures(const ImDrawData* DrawData) {
        if (DrawData == nullptr || DrawData->Textures == nullptr || RuntimePtr == nullptr ||
            RuntimePtr->GetRenderer() == nullptr) {
            return;
        }

        rhi::Device& Device = RuntimePtr->GetRenderer()->GetDevice();
        for (ImTextureData* TextureData : *DrawData->Textures) {
            if (TextureData == nullptr || TextureData->Status == ImTextureStatus_OK ||
                TextureData->Status == ImTextureStatus_Destroyed) {
                continue;
            }

            ManagedImGuiTexture& Slot = ManagedTextures[TextureData->UniqueID];
            if (TextureData->Status == ImTextureStatus_WantDestroy) {
                DestroyManagedTexture(Slot);
                ManagedTextures.erase(TextureData->UniqueID);
                TextureData->SetTexID(ImTextureID_Invalid);
                TextureData->SetStatus(ImTextureStatus_Destroyed);
                continue;
            }

            if (TextureData->Status == ImTextureStatus_WantCreate ||
                TextureData->Status == ImTextureStatus_WantUpdates) {
                DestroyManagedTexture(Slot);
                TextureData->SetTexID(ImTextureID_Invalid);

                const auto Width = static_cast<u32>(std::max(1, TextureData->Width));
                const auto Height = static_cast<u32>(std::max(1, TextureData->Height));
                std::vector<u8> RgbaBytes;
                const void* UploadPtr = TextureData->GetPixels();
                auto UploadSize = static_cast<usize>(TextureData->GetSizeInBytes());

                if (TextureData->BytesPerPixel == 1) {
                    const auto* AlphaSource = static_cast<const u8*>(TextureData->GetPixels());
                    const usize Count = static_cast<usize>(Width) * Height;
                    RgbaBytes.resize(Count * 4u);
                    for (usize Index = 0; Index < Count; ++Index) {
                        RgbaBytes[Index * 4u + 0u] = 255u;
                        RgbaBytes[Index * 4u + 1u] = 255u;
                        RgbaBytes[Index * 4u + 2u] = 255u;
                        RgbaBytes[Index * 4u + 3u] = AlphaSource[Index];
                    }
                    UploadPtr = RgbaBytes.data();
                    UploadSize = RgbaBytes.size();
                }

                Slot.GpuTexture = Device.CreateTexture(
                    rhi::TextureDescription{
                        .Width = Width,
                        .Height = Height,
                        .PixelFormat = rhi::Format::RGBA8Unorm,
                        .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
                        .DebugName = "ImGuiDynamicFontAtlas",
                    }
                );
                if (Slot.GpuTexture.IsValid() &&
                    Device.UploadTextureData(Slot.GpuTexture, UploadPtr, UploadSize, rhi::ResourceState::ShaderRead)) {
                    Slot.BindlessIndex = Device.RegisterBindlessTexture(Slot.GpuTexture, UiLinearSampler);
                    TextureData->SetTexID(EncodeBindlessTextureId(Slot.BindlessIndex));
                    TextureData->SetStatus(ImTextureStatus_OK);
                }
            }
        }
    }

    core::UiDrawList BuildUiDrawList(const ImDrawData* DrawData) {
        core::UiDrawList Out{};
        if (DrawData == nullptr || DrawData->CmdListsCount <= 0) {
            return Out;
        }

        const f32 FbScaleX = DrawData->FramebufferScale.x;
        const f32 FbScaleY = DrawData->FramebufferScale.y;
        const i32 FbWidth = static_cast<i32>(DrawData->DisplaySize.x * FbScaleX);
        const i32 FbHeight = static_cast<i32>(DrawData->DisplaySize.y * FbScaleY);
        if (FbWidth <= 0 || FbHeight <= 0) {
            return Out;
        }

        Out.DisplayWidth = static_cast<u32>(std::max(1.0f, DrawData->DisplaySize.x));
        Out.DisplayHeight = static_cast<u32>(std::max(1.0f, DrawData->DisplaySize.y));
        Out.Vertices.reserve(static_cast<usize>(std::max(0, DrawData->TotalVtxCount)));
        Out.Indices.reserve(static_cast<usize>(std::max(0, DrawData->TotalIdxCount)));

        const ImVec2 ClipOffset = DrawData->DisplayPos;
        const ImVec2 ClipScale = DrawData->FramebufferScale;

        for (i32 ListIndex = 0; ListIndex < DrawData->CmdListsCount; ++ListIndex) {
            const ImDrawList* CommandList = DrawData->CmdLists[ListIndex];
            const auto GlobalVertexBase = static_cast<i32>(Out.Vertices.size());
            const auto GlobalIndexBase = static_cast<u32>(Out.Indices.size());

            for (i32 VIndex = 0; VIndex < CommandList->VtxBuffer.Size; ++VIndex) {
                const ImDrawVert& Source = CommandList->VtxBuffer[VIndex];
                Out.Vertices.push_back(
                    core::UiVertex{
                        .Position = core::Vec2{Source.pos.x - ClipOffset.x, Source.pos.y - ClipOffset.y},
                        .Uv = core::Vec2{Source.uv.x, Source.uv.y},
                        .ColorRgba8 = Source.col,
                    }
                );
            }

            for (i32 IIndex = 0; IIndex < CommandList->IdxBuffer.Size; ++IIndex) {
                Out.Indices.push_back(static_cast<u32>(CommandList->IdxBuffer[IIndex]));
            }

            for (i32 CIndex = 0; CIndex < CommandList->CmdBuffer.Size; ++CIndex) {
                const ImDrawCmd& SourceCommand = CommandList->CmdBuffer[CIndex];
                if (SourceCommand.UserCallback != nullptr) {
                    continue;
                }

                const ImVec2 ClipMin{
                    (SourceCommand.ClipRect.x - ClipOffset.x) * ClipScale.x,
                    (SourceCommand.ClipRect.y - ClipOffset.y) * ClipScale.y
                };
                const ImVec2 ClipMax{
                    (SourceCommand.ClipRect.z - ClipOffset.x) * ClipScale.x,
                    (SourceCommand.ClipRect.w - ClipOffset.y) * ClipScale.y
                };

                const i32 ScissorX = std::max(0, static_cast<i32>(std::floor(ClipMin.x)));
                const i32 ScissorY = std::max(0, static_cast<i32>(std::floor(ClipMin.y)));
                const i32 ScissorRight = std::min(FbWidth, static_cast<i32>(std::ceil(ClipMax.x)));
                const i32 ScissorBottom = std::min(FbHeight, static_cast<i32>(std::ceil(ClipMax.y)));

                if (ScissorRight <= ScissorX || ScissorBottom <= ScissorY) {
                    continue;
                }

                Out.Commands.push_back(
                    core::UiDrawCommand{
                        .FirstIndex = GlobalIndexBase + SourceCommand.IdxOffset,
                        .IndexCount = SourceCommand.ElemCount,
                        .VertexOffset = GlobalVertexBase + static_cast<i32>(SourceCommand.VtxOffset),
                        .Scissor =
                            core::UiScissor{
                                .X = ScissorX,
                                .Y = ScissorY,
                                .Width = static_cast<u32>(ScissorRight - ScissorX),
                                .Height = static_cast<u32>(ScissorBottom - ScissorY),
                            },
                        .BindlessTextureIndex = DecodeBindlessTextureId(SourceCommand.GetTexID()),
                    }
                );
            }
        }

        return Out;
    }

    void InjectKeyPress(KeyChord Chord) {
        if (Context == nullptr) {
            return;
        }
        ImGuiContext* PreviousContext = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(Context);
        ImGuiIO& Io = ImGui::GetIO();
        if (Chord.Ctrl) {
            Io.AddKeyEvent(ImGuiMod_Ctrl, true);
        }
        if (Chord.Shift) {
            Io.AddKeyEvent(ImGuiMod_Shift, true);
        }
        if (Chord.Alt) {
            Io.AddKeyEvent(ImGuiMod_Alt, true);
        }
        Io.AddKeyEvent(Chord.Key, true);
        PendingInjectedKeyRelease = Chord;
        if (PreviousContext != nullptr && PreviousContext != Context) {
            ImGui::SetCurrentContext(PreviousContext);
        }
    }

    void RunCommand(ShortcutCommand Command) {
        switch (Command) {
            case ShortcutCommand::ShowShortcuts:
                ShowShortcuts = !ShowShortcuts;
                return;
            case ShortcutCommand::SaveScene:
                (void)SaveSceneAndModifiedTuning();
                return;
            case ShortcutCommand::TogglePause:
                RuntimePtr->SetSimulationPaused(!RuntimePtr->IsSimulationPaused());
                PlayedSinceOpen = true;
                return;
            case ShortcutCommand::StopPlay:
                StopPlay();
                return;
            case ShortcutCommand::ReloadAll:
                RuntimePtr->RequestFullReload();
                StatusBanner = "Reloading every watched file";
                return;
            case ShortcutCommand::StepOneTick:
                StepOneTick();
                return;
            case ShortcutCommand::CycleVisualization:
                CycleVisualizationMode(*RuntimePtr);
                return;
            case ShortcutCommand::ToggleDebugDraw:
                ToggleDebugDrawing(*RuntimePtr, HiddenDebugDraw);
                return;
            case ShortcutCommand::FocusSelection:
                FocusSelection();
                return;
            case ShortcutCommand::StepBackOneTick:
            case ShortcutCommand::RenameSelected:
            case ShortcutCommand::Undo:
            case ShortcutCommand::Redo:
            case ShortcutCommand::DuplicateSelected:
            case ShortcutCommand::DeleteSelected:
                return;
            case ShortcutCommand::PlaySlower:
                ChangePlaySpeed(false);
                return;
            case ShortcutCommand::PlayFaster:
                ChangePlaySpeed(true);
                return;
            case ShortcutCommand::NewAiChat:
                if (ChatPanel != nullptr) {
                    SetImmersive(false);
                    Shell.SelectPage("page_ai_chat");
                    ViewportFocused = false;
                    ChatPanel->StartNewChatAndFocus();
                }
                return;
            case ShortcutCommand::ReleaseViewportFocus:
                ViewportFocused = false;
                return;
            case ShortcutCommand::ToggleImmersive:
                SetImmersive(!Immersive);
                return;
        }
    }

    void FocusSelection() {
        // While playing, F belongs to the game (and the game camera draws the view).
        if (!RuntimePtr->GetViewerCameraInfo().Enabled) {
            return;
        }
        if (!RuntimePtr->GetWorld().IsAlive(SelectedEntity)) {
            StatusBanner = "Focus: select an entity in Scene Hierarchy first";
            return;
        }
        const std::optional<EntityBounds> Bounds = MeasureEntityBounds(*RuntimePtr, SelectedEntity);
        if (!Bounds.has_value()) {
            StatusBanner = "Focus: the selected entity has no position";
            return;
        }
        RuntimePtr->FocusViewerCamera(Bounds->Center, Bounds->RadiusM);
    }

    void SetImmersive(bool On) {
        if (On == Immersive) {
            return;
        }
        platform::Platform& Window = RuntimePtr->GetPlatform();
        if (On) {
            WindowFullScreenBeforeImmersive = Window.IsWindowFullScreen();
            (void)Window.SetWindowFullScreen(true);
        } else {
            (void)Window.SetWindowFullScreen(WindowFullScreenBeforeImmersive);
        }
        Immersive = On;
    }

    struct ShellPage {
        const char* Label;
        const char* Page;
    };
    static constexpr std::array<ShellPage, 8> ShellPages = {{
        {.Label = "editor.panel.viewport", .Page = "page_viewport"},
        {.Label = "editor.panel.hierarchy", .Page = "page_hierarchy"},
        {.Label = "editor.panel.inspector", .Page = "page_inspector"},
        {.Label = "editor.panel.tuning", .Page = "page_tuning"},
        {.Label = "editor.panel.diagnostics", .Page = "page_diagnostics"},
        {.Label = "editor.panel.performance", .Page = "page_performance"},
        {.Label = "editor.panel.content_browser", .Page = "page_content_browser"},
        {.Label = "editor.panel.ai_chat", .Page = "page_ai_chat"},
    }};

    [[nodiscard]] ShellMenuRow CommandRow(const char* Label, ShortcutCommand Command, bool GroupStart = false) {
        return ShellMenuRow{
            .Item = EditorMenuItem{.Label = Label, .Keys = ShortcutLabel(Command), .GroupStart = GroupStart},
            .Run = [this, Command] {
                RunCommand(Command);
            },
        };
    }

    [[nodiscard]] std::vector<ShellMenuRow> ListSceneRows() {
        return {
            ShellMenuRow{
                .Item = EditorMenuItem{.Label = "editor.item.new_scene"},
                .Run =
                    [this] {
                        RuntimePtr->ClearWorldScene("empty");
                        PauseIfEditorStart();
                        SetScenePathText("engine://scenes/untitled.scene.json");
                        StatusBanner = "Created new empty scene";
                        SelectedEntity = {};
                        InitialSelectionDone = false;
                    },
            },
            ShellMenuRow{
                .Item = EditorMenuItem{.Label = "editor.item.load_from_path"},
                .Run =
                    [this] {
                        OpenPathPopup = PathPopup::Load;
                    },
            },
            CommandRow("editor.item.save_scene", ShortcutCommand::SaveScene, true),
            ShellMenuRow{
                .Item = EditorMenuItem{.Label = "editor.item.save_scene_as"},
                .Run =
                    [this] {
                        OpenPathPopup = PathPopup::SaveAs;
                    },
            },
            CommandRow("editor.item.reload_all", ShortcutCommand::ReloadAll, true),
        };
    }

    [[nodiscard]] std::vector<ShellMenuRow> ListLoadSceneRows() {
        std::vector<ShellMenuRow> Rows;
        const std::string_view CurrentPath(ScenePathBuffer.data());
        bool LocalStarted = false;
        for (const std::string& ScenePath : LoadableScenes) {
            const bool Local = IsLocalScenePath(ScenePath);
            Rows.push_back(
                ShellMenuRow{
                    .Item =
                        EditorMenuItem{
                            .Label = "editor.text",
                            .Text = ScenePath,
                            .Checked = ScenePath == CurrentPath,
                            .GroupStart = Local && !LocalStarted,
                        },
                    .Run = [this, ScenePath] {
                        PickSceneFromMenu(ScenePath);
                    },
                }
            );
            LocalStarted = LocalStarted || Local;
        }
        if (Rows.empty()) {
            Rows.push_back(ShellMenuRow{.Item = EditorMenuItem{.Label = "editor.item.no_scenes"}, .Run = [] {}});
        }
        std::string_view ShownProject;
        for (const GameProjectScene& Other : OtherProjectScenes) {
            Rows.push_back(
                ShellMenuRow{
                    .Item =
                        EditorMenuItem{
                            .Label = "editor.text",
                            .Text = std::format("{}: {}", Other.Project, Other.ScenePath),
                            .GroupStart = Other.Project != ShownProject,
                        },
                    .Run = [this, Other] {
                        HandoffCandidateScene = Other.ScenePath;
                        HandoffCandidateModule = Other.Project;
                        OpenHandoffPopup = true;
                    },
                }
            );
            ShownProject = Other.Project;
        }
        return Rows;
    }

    [[nodiscard]] std::vector<ShellMenuRow> ListSimulationRows() {
        return {
            CommandRow(
                RuntimePtr->IsSimulationPaused() ? "editor.item.play" : "editor.item.pause",
                ShortcutCommand::TogglePause
            ),
            CommandRow("editor.item.stop", ShortcutCommand::StopPlay),
            CommandRow("editor.item.step", ShortcutCommand::StepOneTick),
            CommandRow("editor.item.slower", ShortcutCommand::PlaySlower, true),
            CommandRow("editor.item.faster", ShortcutCommand::PlayFaster),
            ShellMenuRow{
                .Item =
                    EditorMenuItem{.Label = "editor.item.normal_speed", .Checked = RuntimePtr->GetPlaySpeed() == 1.0},
                .Run = [this] {
                    RuntimePtr->SetPlaySpeed(1.0);
                },
            },
        };
    }

    [[nodiscard]] std::vector<ShellMenuRow> ListPanelsRows() {
        std::vector<ShellMenuRow> Rows;
        Rows.reserve(ShellPages.size() + 2u);
        for (const ShellPage& Page : ShellPages) {
            Rows.push_back(
                ShellMenuRow{
                    .Item = EditorMenuItem{.Label = Page.Label},
                    .Run = [this, Page] {
                        Shell.SelectPage(Page.Page);
                    },
                }
            );
        }
        Rows.push_back(CommandRow("editor.item.new_ai_chat", ShortcutCommand::NewAiChat, true));
        Rows.push_back(CommandRow("editor.item.immersive", ShortcutCommand::ToggleImmersive));
        return Rows;
    }

    // Rebuilds what the shell shows from the Editor and Runtime state of this frame.
    void UpdateShellState() {
        ShellMenus[static_cast<usize>(ShellMenu::Scene)] = ListSceneRows();
        ShellMenus[static_cast<usize>(ShellMenu::LoadScene)] = ListLoadSceneRows();
        ShellMenus[static_cast<usize>(ShellMenu::Simulation)] = ListSimulationRows();
        ShellMenus[static_cast<usize>(ShellMenu::Visualization)] = ListVisualizationRows(*RuntimePtr);
        ShellMenus[static_cast<usize>(ShellMenu::Show)] = ListShowRows(*RuntimePtr);
        ShellMenus[static_cast<usize>(ShellMenu::Panels)] = ListPanelsRows();
        ShellMenus[static_cast<usize>(ShellMenu::Help)] = {
            CommandRow("editor.item.shortcuts", ShortcutCommand::ShowShortcuts)
        };

        EditorShellResource& State = Shell.GetResource();
        const auto Items = [this](ShellMenu Menu) {
            std::vector<EditorMenuItem> Out;
            for (const ShellMenuRow& Row : ShellMenus[static_cast<usize>(Menu)]) {
                Out.push_back(Row.Item);
            }
            return Out;
        };
        State.SceneMenu = Items(ShellMenu::Scene);
        State.LoadSceneMenu = Items(ShellMenu::LoadScene);
        State.SimulationMenu = Items(ShellMenu::Simulation);
        State.VisualizationMenu = Items(ShellMenu::Visualization);
        State.ShowMenu = Items(ShellMenu::Show);
        State.PanelsMenu = Items(ShellMenu::Panels);
        State.HelpMenu = Items(ShellMenu::Help);

        const EditorPlayState Play = CurrentPlayState();
        const bool Running = Play == EditorPlayState::Playing;
        State.PlayIcon = Running ? "editor.icon.pause" : "editor.icon.play";
        State.PlayTip = Running ? "editor.tip.pause" : "editor.tip.play";
        State.PlayKeys = ShortcutLabel(ShortcutCommand::TogglePause);
        State.StopKeys = ShortcutLabel(ShortcutCommand::StopPlay);
        State.StepKeys = ShortcutLabel(ShortcutCommand::StepOneTick);
        switch (Play) {
            case EditorPlayState::Editing:
                State.PlayState = "editor.state.editing";
                State.PlayStateStyle = "editor_muted";
                break;
            case EditorPlayState::Playing:
                State.PlayState = "editor.state.playing";
                State.PlayStateStyle = "editor_playing";
                break;
            case EditorPlayState::Paused:
                State.PlayState = "editor.state.paused";
                State.PlayStateStyle = "editor_paused";
                break;
        }
        State.Status = std::format("{}  |  Tick {}", StatusBanner, RuntimePtr->GetStats().SimTicksExecuted);
        if (const char* ModeBadge = GetVisualizationModeBadge(*RuntimePtr); ModeBadge[0] != '\0') {
            State.Status += std::format("  |  View: {}", ModeBadge);
        }
        if (RuntimePtr->GetPlaySpeed() != 1.0) {
            State.Status += std::format(
                "  |  Speed {:.2g}x ({}/{})",
                RuntimePtr->GetPlaySpeed(),
                ShortcutLabel(ShortcutCommand::PlaySlower),
                ShortcutLabel(ShortcutCommand::PlayFaster)
            );
        }
        if (RuntimePtr->IsSceneGameModuleMismatched()) {
            State.Status += std::format(
                "  |  Scene needs game module '{}' (interactions inactive in this executable)",
                RuntimePtr->GetWorld().GetRequiredGameModule()
            );
        }
    }

    void RunShellAction(const ui::UiRequestedAction& Action) {
        static constexpr std::array<std::pair<core::StringId, ShellMenu>, 7> MenuActions = {{
            {"editor.scene_menu"_id, ShellMenu::Scene},
            {"editor.load_scene"_id, ShellMenu::LoadScene},
            {"editor.simulation_menu"_id, ShellMenu::Simulation},
            {"editor.visualization"_id, ShellMenu::Visualization},
            {"editor.show"_id, ShellMenu::Show},
            {"editor.panels_menu"_id, ShellMenu::Panels},
            {"editor.help_menu"_id, ShellMenu::Help},
        }};
        if (Action.Action == "editor.play_pause"_id) {
            RunCommand(ShortcutCommand::TogglePause);
        } else if (Action.Action == "editor.stop"_id) {
            RunCommand(ShortcutCommand::StopPlay);
        } else if (Action.Action == "editor.step"_id) {
            RunCommand(ShortcutCommand::StepOneTick);
        }
        for (const auto& [Name, Menu] : MenuActions) {
            const std::vector<ShellMenuRow>& Rows = ShellMenus[static_cast<usize>(Menu)];
            const auto Row = static_cast<usize>(std::max(Action.Input, 0.0f));
            if (Action.Action == Name && Row < Rows.size()) {
                Rows[Row].Run();
            }
        }
    }

    // Places the next ImGui window on a shell page; false while the page's tab is not selected.
    [[nodiscard]] bool PlaceInPage(std::string_view Page) {
        const std::optional<ui::UiNodeRect> Rect = Shell.FindNode(Page);
        if (!Rect.has_value()) {
            return false;
        }
        // The shell lays out in render target pixels, ImGui in window points.
        const ImVec2 Scale = ImGui::GetIO().DisplayFramebufferScale;
        ImGui::SetNextWindowPos(ImVec2{Rect->MinPixels.x / Scale.x, Rect->MinPixels.y / Scale.y});
        ImGui::SetNextWindowSize(ImVec2{Rect->SizePixels.x / Scale.x, Rect->SizePixels.y / Scale.y});
        return true;
    }

    void DrawPathPopup() {
        constexpr const char* PopupId = "Scene path";
        if (OpenPathPopup != PathPopup::None) {
            ShownPathPopup = OpenPathPopup;
            PathPopupBuffer = ShownPathPopup == PathPopup::SaveAs ? ScenePathBuffer : std::array<char, 256>{};
            ImGui::OpenPopup(PopupId);
            OpenPathPopup = PathPopup::None;
        }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2{0.5f, 0.5f});
        if (!ImGui::BeginPopupModal(PopupId, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            return;
        }
        const bool Saving = ShownPathPopup == PathPopup::SaveAs;
        ImGui::TextUnformatted(Saving ? "Save the scene to:" : "Load the scene at:");
        ImGui::SetNextItemWidth(420.0f);
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere();
        }
        const bool Entered = ImGui::InputTextWithHint(
            "##ScenePath",
            "engine://scenes/foo.scene.json",
            PathPopupBuffer.data(),
            PathPopupBuffer.size(),
            ImGuiInputTextFlags_EnterReturnsTrue
        );
        const bool HasPath = PathPopupBuffer[0] != '\0';
        ImGui::BeginDisabled(!HasPath);
        const bool Confirmed = ImGui::Button(Saving ? "Save" : "Load") || (Entered && HasPath);
        ImGui::EndDisabled();
        if (Confirmed && HasPath) {
            if (Saving) {
                SetScenePathText(PathPopupBuffer.data());
                (void)SaveSceneAndModifiedTuning();
            } else {
                PickSceneFromMenu(std::string(PathPopupBuffer.data()));
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    static constexpr ImVec4 PlayingColor{0.25f, 0.70f, 0.30f, 1.0f};
    static constexpr ImVec4 PausedColor{0.90f, 0.62f, 0.15f, 1.0f};

    void DrawViewportStateBorder(ImVec2 ImageMin, ImVec2 ImageMax) const {
        const EditorPlayState State = CurrentPlayState();
        if (State == EditorPlayState::Editing) {
            return;
        }
        const ImVec4 Color = State == EditorPlayState::Playing ? PlayingColor : PausedColor;
        ImGui::GetWindowDrawList()->AddRect(
            ImVec2{ImageMin.x + 1.0f, ImageMin.y + 1.0f},
            ImVec2{ImageMax.x - 1.0f, ImageMax.y - 1.0f},
            ImGui::ColorConvertFloat4ToU32(Color),
            0.0f,
            0,
            3.0f
        );
    }

    void DrawViewportWindow() {
        if (!PlaceInPage("page_viewport")) {
            DrawViewportImage(false);
            return;
        }
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f, 0.0f});
        const bool Open = ImGui::Begin("3D Viewport", nullptr, PageWindowFlags);
        ImGui::PopStyleVar();
        DrawViewportImage(Open);
        ImGui::End();
    }

    void DrawImmersiveViewWindow() {
        const ImGuiViewport* MainVp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(MainVp->WorkPos);
        ImGui::SetNextWindowSize(MainVp->WorkSize);
        ImGui::SetNextWindowViewport(MainVp->ID);
        constexpr ImGuiWindowFlags Flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f, 0.0f});
        const bool Open = ImGui::Begin("Immersive View", nullptr, Flags);
        ImGui::PopStyleVar(3);
        DrawViewportImage(Open);
        ImGui::End();
    }

    void DrawViewportImage(bool Open) {
        if (Open && RuntimePtr->GetRenderer() != nullptr) {
            render::Renderer& TargetRenderer = *RuntimePtr->GetRenderer();
            const ImVec2 Available = ImGui::GetContentRegionAvail();
            const u32 PanelW = static_cast<u32>(std::max(64.0f, Available.x));
            const u32 PanelH = static_cast<u32>(std::max(64.0f, Available.y));
            TargetRenderer.SetViewportSize(PanelW, PanelH);

            const u32 ViewBindless = TargetRenderer.GetViewportBindlessTextureIndex();
            if (ViewBindless != rhi::Device::InvalidBindlessIndex) {
                ImGui::Image(
                    EncodeBindlessTextureId(ViewBindless),
                    ImVec2{static_cast<f32>(PanelW), static_cast<f32>(PanelH)}
                );
                ViewportImageHovered = ImGui::IsItemHovered();
                DrawViewportFocusHint(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                DrawViewportStateBorder(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
                if (ContentBrowser != nullptr) {
                    const ImVec2 ImageMin = ImGui::GetItemRectMin();
                    const ImVec2 ImageSize = ImGui::GetItemRectSize();
                    ContentBrowser->AcceptViewportDrop(ImageMin.x, ImageMin.y, ImageSize.x, ImageSize.y);
                }
            } else {
                ViewportImageHovered = false;
            }
        } else {
            ViewportImageHovered = false;
            ViewportFocused = false;
        }
    }

    [[nodiscard]] std::string ViewportHintText() const {
        if (CurrentPlayState() != EditorPlayState::Playing) {
            return ViewportFocused ? std::format(
                                         "Viewer camera  |  hold right mouse to fly (keys: {})  |  {}: back to Editor",
                                         ShortcutLabel(ShortcutCommand::ShowShortcuts),
                                         ShortcutLabel(ShortcutCommand::ReleaseViewportFocus)
                                     )
                                   : std::string{"Viewer camera  |  hold right mouse here to fly"};
        }
        return ViewportFocused ? std::format(
                                     "Game has input  |  {}: back to Editor  |  {}: stop",
                                     ShortcutLabel(ShortcutCommand::ReleaseViewportFocus),
                                     ShortcutLabel(ShortcutCommand::StopPlay)
                                 )
                               : std::string{"Click to give the game input"};
    }

    void DrawViewportFocusHint(ImVec2 ImageMin, ImVec2 ImageMax) const {
        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        std::string Hint = ViewportHintText();
        if (Immersive) {
            Hint += std::format("  |  {}: show Editor", ShortcutLabel(ShortcutCommand::ToggleImmersive));
        }
        const ImVec2 TextPosition{ImageMin.x + 8.0f, ImageMin.y + 6.0f};
        const ImVec2 TextSize = ImGui::CalcTextSize(Hint.c_str());
        DrawList->AddRectFilled(
            ImVec2{TextPosition.x - 4.0f, TextPosition.y - 2.0f},
            ImVec2{TextPosition.x + TextSize.x + 4.0f, TextPosition.y + TextSize.y + 2.0f},
            IM_COL32(0, 0, 0, 140),
            3.0f
        );
        DrawList->AddText(
            TextPosition,
            ViewportFocused ? IM_COL32(255, 255, 255, 230) : IM_COL32(255, 255, 255, 150),
            Hint.c_str()
        );
        if (ViewportFocused) {
            DrawList->AddRect(ImageMin, ImageMax, ImGui::GetColorU32(ImGuiCol_CheckMark), 0.0f, 0, 2.0f);
        }
    }

    void DrawHierarchyWindow() {
        if (!PlaceInPage("page_hierarchy")) {
            return;
        }
        if (ImGui::Begin("Scene Hierarchy", nullptr, PageWindowFlags)) {
            world::World& WorldRef = RuntimePtr->GetWorld();
            ImGui::BeginDisabled(!WorldRef.IsAlive(SelectedEntity));
            if (ImGui::Button("Deselect")) {
                SelectedEntity = {};
                InitialSelectionDone = true;
            }
            ImGui::EndDisabled();

            ImGui::Separator();
            const std::vector<world::EntityId> Entities = WorldRef.GetAliveEntitiesSorted();
            if (!InitialSelectionDone && !WorldRef.IsAlive(SelectedEntity) && !Entities.empty()) {
                SelectedEntity = Entities.front();
                InitialSelectionDone = true;
            }

            for (const world::EntityId Entity : Entities) {
                const auto* EntityName = WorldRef.TryGet<world::NameComponent>(Entity);
                const std::string Display = (EntityName != nullptr && !EntityName->Name.empty())
                    ? std::format("{} [{}]", EntityName->Name, Entity.Index)
                    : std::format("Entity #{}", Entity.Index);
                const bool IsSelected = (Entity == SelectedEntity);
                if (ImGui::Selectable(Display.c_str(), IsSelected)) {
                    SelectedEntity = IsSelected ? world::EntityId{} : Entity;
                    InitialSelectionDone = true;
                }
            }
        }
        ImGui::End();
    }

    void DrawInspectorWindow() {
        if (!PlaceInPage("page_inspector")) {
            return;
        }
        if (ImGui::Begin("Inspector", nullptr, PageWindowFlags)) {
            world::World& WorldRef = RuntimePtr->GetWorld();
            if (!WorldRef.IsAlive(SelectedEntity)) {
                ImGui::TextDisabled("Select an entity in Scene Hierarchy.");
                ImGui::End();
                return;
            }

            const core::Uuid EntityUuid = WorldRef.GetUuid(SelectedEntity);
            ImGui::Text("Entity #%u (gen %u)", SelectedEntity.Index, SelectedEntity.Generation);
            ImGui::TextDisabled("UUID: %s", EntityUuid.ToString().c_str());
            if (world::PrefabInstanceInfo Instance; world::FindPrefabInstanceOf(WorldRef, SelectedEntity, Instance)) {
                ImGui::TextWrapped(
                    "Prefab instance of '%s'. Save writes edits made here into the prefab, so all %zu live "
                    "instance%s take them (the root's placement and name stay in the scene).",
                    Instance.Prefab.GetPath().c_str(),
                    Instance.LiveInstanceCount,
                    Instance.LiveInstanceCount == 1u ? "" : "s"
                );
            }
            ImGui::Separator();

            const std::vector<const core::TypeDescriptor*> Registered = WorldRef.GetRegisteredComponents();

            for (const core::TypeDescriptor* ComponentDescription : Registered) {
                const world::IComponentPool* Pool = std::as_const(WorldRef).FindPoolByName(ComponentDescription->Name);
                if (Pool == nullptr || !Pool->Contains(SelectedEntity)) {
                    continue;
                }

                ImGui::PushID(ComponentDescription->Name.c_str());
                if (ImGui::CollapsingHeader(ComponentDescription->Name.c_str(), ImGuiTreeNodeFlags_DefaultOpen) &&
                    !Pool->HasWriteOwner()) {
                    core::Json Changed = DrawReflectedStructFields(*ComponentDescription, Pool->GetRaw(SelectedEntity));
                    if (!Changed.IsEmpty()) {
                        EditSelectedComponent(ComponentDescription->Name, std::move(Changed));
                    }
                }
                ImGui::PopID();
            }
            DrawMotionMatchingCosts(WorldRef);
        }
        ImGui::End();
    }

    void DrawMotionMatchingCosts(const world::World& WorldRef) {
        const core::Json Inspect = RuntimePtr->GetAnimationEngine().InspectEntity(WorldRef, SelectedEntity);
        const core::Json& Motion = Inspect["motion_matching"];
        if (!Motion["active"].AsBool().value_or(false) || !Motion.Contains("last_search")) {
            return;
        }
        if (!ImGui::CollapsingHeader("Motion matching search", ImGuiTreeNodeFlags_DefaultOpen)) {
            return;
        }
        ImGui::Text(
            "Jumps %u, database frames %u",
            Motion["jump_count"].AsU32().value_or(0u),
            Motion["database_frames"].AsU32().value_or(0u)
        );
        const core::Json& Search = Motion["last_search"];
        f32 LargestTotal = 1e-6f;
        for (const char* Which : {"current", "best"}) {
            if (Search.Contains(Which) && Search[Which].IsObject()) {
                LargestTotal = std::max(LargestTotal, Search[Which]["total"].AsF32().value_or(0.0f));
            }
        }
        constexpr std::array<std::pair<const char*, const char*>, 8> Parts{{
            {"foot_position", "Foot position"},
            {"foot_velocity", "Foot velocity"},
            {"hips_velocity", "Hips velocity"},
            {"trajectory_position", "Trajectory position"},
            {"trajectory_direction", "Trajectory direction"},
            {"past_trajectory_position", "Past trajectory position"},
            {"past_trajectory_direction", "Past trajectory direction"},
            {"gait_mismatch", "Gait mismatch"},
        }};
        for (const auto& [Which, Label] : std::array<std::pair<const char*, const char*>, 2>{
                 {{"current", "Playing clip"}, {"best", "Best other frame"}}
             }) {
            if (!Search.Contains(Which) || !Search[Which].IsObject()) {
                ImGui::TextDisabled("%s: none", Label);
                continue;
            }
            const core::Json& Costs = Search[Which];
            ImGui::Text("%s: %.3f", Label, Costs["total"].AsF32().value_or(0.0f));
            ImGui::PushID(Which);
            for (const auto& [Key, PartLabel] : Parts) {
                const f32 Value = Costs[Key].AsF32().value_or(0.0f);
                const std::string Overlay = std::format("{} {:.3f}", PartLabel, Value);
                ImGui::ProgressBar(std::clamp(Value / LargestTotal, 0.0f, 1.0f), ImVec2{-1.0f, 0.0f}, Overlay.c_str());
            }
            ImGui::PopID();
        }
    }

    void DrawTuningFields(const world::TuningSlot& Slot) {
        const core::Json Changed = DrawReflectedStructFields(*Slot.Descriptor, Slot.Find(RuntimePtr->GetWorld()));
        if (Changed.IsEmpty()) {
            return;
        }
        if (const core::Result<core::Json> Patched = RuntimePtr->PatchTuning(Slot.Name, Changed)) {
            DirtyTuningDomains.insert(std::string(Slot.Name));
        } else {
            StatusBanner = std::format("{}: {}", Slot.Name, Patched.error().Message);
        }
    }

    void DrawTuningWindow() {
        if (!PlaceInPage("page_tuning")) {
            return;
        }
        if (ImGui::Begin("Tuning & PostFX", nullptr, PageWindowFlags)) {
            for (const world::TuningSlot& Slot : RuntimePtr->GetWorld().GetTunings()) {
                const std::string Name(Slot.Name);
                if (!ImGui::CollapsingHeader(Name.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                    continue;
                }
                ImGui::PushID(Name.c_str());
                DrawTuningFields(Slot);
                const std::string ConfigPath = world::TuningConfigPath(Slot);
                const std::string SaveLabel = std::format("Save {}", ConfigPath);
                if (ImGui::Button(SaveLabel.c_str())) {
                    if (const core::Result<void> Saved = world::SaveTuningFile(
                            RuntimePtr->GetWorld(),
                            Slot.Name,
                            RuntimePtr->GetVfs(),
                            ConfigPath
                        )) {
                        DirtyTuningDomains.erase(Name);
                        StatusBanner = std::format("Saved {}", ConfigPath);
                    } else {
                        StatusBanner = std::format("Save {} failed: {}", ConfigPath, Saved.error().Message);
                    }
                }
                ImGui::PopID();
            }
        }
        ImGui::End();
    }

    void DrawDiagnosticsWindow() {
        if (!PlaceInPage("page_diagnostics")) {
            return;
        }
        if (ImGui::Begin("Diagnostics & RenderGraph", nullptr, PageWindowFlags)) {
            ImGui::Text("Hot-Reloads: %" PRIu64, RuntimePtr->GetStats().HotReloadEventsApplied);

            if (RuntimePtr->GetRenderer() != nullptr) {
                const render::Renderer& TargetRenderer = *RuntimePtr->GetRenderer();
                const render::RenderFrameStats& FStats = TargetRenderer.GetLastFrameStats();
                const rhi::Device& Device = TargetRenderer.GetDevice();
                ImGui::Text(
                    "Draws: %u | Instances: %u | Triangles: %u | CSM Cascades: %u",
                    FStats.DrawCalls,
                    FStats.InstancesSubmitted,
                    FStats.TrianglesSubmitted,
                    FStats.ShadowCascadesRendered
                );
                ImGui::Text(
                    "RHI Pending Deletions: %u | Free Bindless Texture Slots: %u | Async Jobs: %u",
                    Device.GetPendingDeletionCount(),
                    Device.GetFreeBindlessTextureSlotCount(),
                    RuntimePtr->GetAssetManager().GetPendingAsyncCount()
                );

                const physics::PhysicsWorld& PhysicsRef = RuntimePtr->GetPhysicsWorld();
                ImGui::Text(
                    "Input Context: %s | Jolt Bodies: %u active / %u total | Contacts: %zu",
                    std::string(
                        RuntimePtr->GetWorld().GetTuning<platform::InputBindingsParams>().ActiveContext.GetText()
                    )
                        .c_str(),
                    PhysicsRef.GetActiveBodyCount(),
                    PhysicsRef.GetTotalBodyCount(),
                    PhysicsRef.GetLastStepContactCount()
                );

                std::as_const(RuntimePtr->GetWorld())
                    .Each<physics::CharacterControllerRuntimeComponent>(
                        [&](world::EntityId CharacterEntity,
                            const physics::CharacterControllerRuntimeComponent& Character) {
                            const std::string_view StateName = core::EnumName(Character.State);
                            ImGui::Text(
                                "Character #%u : State=%.*s | HorizontalSpeed=%.2f m/s | Grounded=%s",
                                CharacterEntity.Index,
                                static_cast<i32>(StateName.size()),
                                StateName.data(),
                                Character.HorizontalSpeedMps,
                                Character.IsGrounded ? "Yes" : "No"
                            );
                        }
                    );
            }
        }
        ImGui::End();
    }

    void OnBeforeRender(const runtime::FrameContext& FrameContext) {
        PLANA_PROFILE_SCOPE("EditorSession::OnBeforeRender");
        if (!Initialized || RuntimePtr == nullptr || RuntimePtr->GetRenderer() == nullptr) {
            return;
        }

        ImGui::SetCurrentContext(ContextPtr());
        ImGuiIO& Io = ImGui::GetIO();

        if (Sdl3BackendInitialized) {
            ImGui_ImplSDL3_NewFrame();
        } else {
            const u32 TargetW = std::max(1u, RuntimePtr->GetRenderer()->GetTargetWidth());
            const u32 TargetH = std::max(1u, RuntimePtr->GetRenderer()->GetTargetHeight());
            Io.DisplaySize = ImVec2{static_cast<f32>(TargetW), static_cast<f32>(TargetH)};
            Io.DisplayFramebufferScale = ImVec2{1.0f, 1.0f};
            Io.DeltaTime = static_cast<f32>(std::max(1.0 / 240.0, FrameContext.FrameDeltaSec));
        }

        for (const ui::UiRequestedAction& Action : std::exchange(PendingShellActions, {})) {
            RunShellAction(Action);
        }
        if (const bool MenuOpen = Shell.IsMenuOpen(); MenuOpen != WasShellMenuOpen) {
            if (MenuOpen) {
                LoadableScenes = ListLoadableScenes();
                OtherProjectScenes = ListOtherProjectScenes();
            }
            WasShellMenuOpen = MenuOpen;
        }
        UpdateShellState();

        // A locked mouse belongs to the game: SDL keeps moving a hidden virtual cursor, which ImGui would otherwise
        // follow and let hover and click the panels behind the viewport. The shell's menus and splitters take the
        // pointer from the panels under them too.
        constexpr ImGuiConfigFlags GameMouseFlags = ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoMouseCursorChange;
        if (RuntimePtr->GetPlatform().IsMouseLocked() || (!Immersive && Shell.HasPointer())) {
            Io.ConfigFlags |= GameMouseFlags;
        } else {
            Io.ConfigFlags &= ~GameMouseFlags;
        }
        ImGui::NewFrame();

        for (const EditorShortcut& Shortcut : EditorShortcuts) {
            const bool Blocked = Io.WantTextInput || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
            const bool Allowed = !Shortcut.Planned && (!Blocked || Shortcut.InTextInput);
            if (Allowed && WasChordPressed(Shortcut.Chord, Shortcut.Repeat)) {
                RunCommand(Shortcut.Command);
            }
        }
        const bool Running = !RuntimePtr->IsSimulationPaused();
        if (Running) {
            PlayedSinceOpen = true;
        }
        if (Running && !WasRunning) {
            SelectedEntity = {};
            InitialSelectionDone = true;
        }
        WasRunning = Running;
        if (!Io.WantTextInput) {
            HandleViewHotkeys(*RuntimePtr);
        }
        if (PendingInjectedKeyRelease.has_value()) {
            Io.AddKeyEvent(PendingInjectedKeyRelease->Key, false);
            if (PendingInjectedKeyRelease->Ctrl) {
                Io.AddKeyEvent(ImGuiMod_Ctrl, false);
            }
            if (PendingInjectedKeyRelease->Shift) {
                Io.AddKeyEvent(ImGuiMod_Shift, false);
            }
            if (PendingInjectedKeyRelease->Alt) {
                Io.AddKeyEvent(ImGuiMod_Alt, false);
            }
            PendingInjectedKeyRelease.reset();
        }

        DrawSceneHandoffPopup();
        DrawStopPopup();
        DrawPathPopup();

        if (Immersive) {
            DrawImmersiveViewWindow();
            DrawAiChatWindow(false);
        } else {
            DrawEditorWindows();
        }
        DrawShortcutsWindow(ShowShortcuts, RuntimePtr->GetWorld().GetTuning<platform::InputBindingsParams>());

        world::World& WorldRef = RuntimePtr->GetWorld();
        const u64 SelectedPacked = WorldRef.IsAlive(SelectedEntity) ? SelectedEntity.Pack64() : 0ULL;
        RuntimePtr->GetRenderer()->SetSelectedEntityId(SelectedPacked);

        ImGui::Render();
        const ImDrawData* DrawData = ImGui::GetDrawData();
        SyncImGuiTextures(DrawData);
        core::UiDrawList Tools = BuildUiDrawList(DrawData);
        if (!Immersive) {
            // The shell draws over the panels so its menus and tooltips cover them; panels never reach under its
            // menu bar, tab rows or splitters.
            const render::Renderer& Renderer = *RuntimePtr->GetRenderer();
            Shell.Update(FrameContext.FrameDeltaSec, Renderer.GetTargetWidth(), Renderer.GetTargetHeight());
            Tools.Append(Shell.GetDrawList());
        }
        RuntimePtr->GetRenderer()->SetUiDrawList(render::UiDrawLayer::Tools, std::move(Tools));
        ++BuiltFrames;
    }

    void DrawEditorWindows() {
        DrawViewportWindow();
        DrawHierarchyWindow();
        DrawInspectorWindow();
        DrawTuningWindow();
        DrawDiagnosticsWindow();
        if (PlaceInPage("page_performance")) {
            Performance.Draw(*RuntimePtr);
        }
        if (ContentBrowser != nullptr) {
            ContentBrowser->Draw(PlaceInPage("page_content_browser"));
        }
        DrawAiChatWindow(PlaceInPage("page_ai_chat"));
    }

    void DrawAiChatWindow(bool Shown) {
        if (ChatPanel == nullptr) {
            return;
        }
        AiChatContextInfo Info;
        Info.GameProject = std::string(GetActiveGameName());
        Info.ScenePath = RuntimePtr->GetLoadedScenePath();
        Info.SimTick = RuntimePtr->GetStats().SimTicksExecuted;
        Info.SimulationPaused = RuntimePtr->IsSimulationPaused();
        Info.PlaySpeed = RuntimePtr->GetPlaySpeed();
        world::World& WorldRef = RuntimePtr->GetWorld();
        if (WorldRef.IsAlive(SelectedEntity)) {
            Info.SelectedUuid = WorldRef.GetUuid(SelectedEntity).ToString();
            if (const auto* EntityName = WorldRef.TryGet<world::NameComponent>(SelectedEntity); EntityName != nullptr) {
                Info.SelectedName = EntityName->Name;
            }
        }
        ChatPanel->Draw(Shown, Info);
    }

    void UpdateViewportFocus(const platform::InputFrame& Input, const ImGuiIO& Io) {
        if (Input.Injected) {
            return;
        }
        const bool Clicked = Input.WasKeyPressed(platform::KeyCode::MouseLeft) ||
            Input.WasKeyPressed(platform::KeyCode::MouseRight) || Input.WasKeyPressed(platform::KeyCode::MouseMiddle);
        if (Clicked && ViewportImageHovered) {
            ViewportFocused = true;
            return;
        }
        if (Input.WasKeyPressed(platform::KeyCode::Escape)) {
            ViewportFocused = false;
        }
        if (Clicked && !RuntimePtr->GetPlatform().IsMouseLocked()) {
            ViewportFocused = false;
        }
        if (Io.AppFocusLost || Io.WantTextInput) {
            ViewportFocused = false;
        }
    }

    void OnInputStage(const runtime::FrameContext& Frame) {
        if (!Initialized || RuntimePtr == nullptr) {
            return;
        }
        // Before the runtime takes the frame's input from an Editor that does not give it to the game; the buttons
        // run with the ImGui frame (OnBeforeRender).
        if (!Immersive) {
            std::vector<ui::UiRequestedAction> Pressed = Shell.HandleInput(Frame.Input);
            PendingShellActions.insert(PendingShellActions.end(), Pressed.begin(), Pressed.end());
        }
        if (Context != nullptr) {
            ImGui::SetCurrentContext(Context);
            const ImGuiIO& Io = ImGui::GetIO();
            UpdateViewportFocus(Frame.Input, Io);
            const bool ControlSaveChord = Io.KeyCtrl && ImGui::IsKeyDown(ImGuiKey_S);
            const bool SuppressSimInput = !ViewportFocused || Io.WantTextInput || ControlSaveChord;
            RuntimePtr->SetSimulationInputSuppressed(SuppressSimInput);
            RuntimePtr->SetFreeCameraEnabled(!SuppressSimInput);
        }
        RuntimePtr->SetViewerCameraEnabled(CurrentPlayState() != EditorPlayState::Playing);
        world::World& WorldRef = RuntimePtr->GetWorld();
        if (!WorldRef.IsAlive(SelectedEntity)) {
            return;
        }
        const bool HasRenderableMesh = WorldRef.TryGet<world::MeshComponent>(SelectedEntity) != nullptr;
        if (!HasRenderableMesh) {
            if (const auto* Transform = WorldRef.TryGet<world::TransformComponent>(SelectedEntity);
                Transform != nullptr) {
                WorldRef.GetDebugDraw().AddWireBox(
                    Transform->Position,
                    core::Vec3{0.35f, 0.35f, 0.35f},
                    Transform->Rotation,
                    core::Vec4{1.0f, 0.58f, 0.10f, 0.95f},
                    false,
                    1
                );
                WorldRef.GetDebugDraw().AddWorldAxes(Transform->Position, 0.65f, false, 1);
            }
        }
    }

    [[nodiscard]] ImGuiContext* ContextPtr() const noexcept {
        return Context;
    }
};

EditorSession::EditorSession()
    : Impl(std::make_unique<ImplState>()) {}

EditorSession::~EditorSession() {
    Shutdown();
}

bool EditorSession::Initialize(runtime::Runtime& TargetRuntime, const EditorConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }
    if (!TargetRuntime.IsInitialized() || TargetRuntime.GetRenderer() == nullptr) {
        PLANA_LOG_ERROR("EditorSession requires an initialized Runtime with GPU Renderer");
        return false;
    }

    if (const core::Result<void> ShellUp = Impl->Shell.Initialize(TargetRuntime); !ShellUp) {
        PLANA_LOG_ERROR("Editor shell: {}", ShellUp.error().Message);
        Impl->Shell.Shutdown();
        return false;
    }
    Impl->RuntimePtr = &TargetRuntime;
    Impl->Config = Config;
    Impl->PlayedSinceOpen = true;
    Impl->PauseIfEditorStart();
    ShowPlayerStarts(TargetRuntime);
    Impl->BuiltFrames = 0;
    Impl->SavedOperationsCount = 0;
    Impl->PendingInjectedKeyRelease.reset();
    Impl->ShowShortcuts = false;
    Impl->DirtyTuningDomains.clear();

    IMGUI_CHECKVERSION();
    Impl->Context = ImGui::CreateContext();
    ImGui::SetCurrentContext(Impl->Context);

    ImGuiIO& Io = ImGui::GetIO();
    Io.IniFilename = nullptr;
    Io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    Io.BackendRendererName = "plana_overlay2d_bindless";

    ApplyEditorTheme(ImGui::GetStyle());
    AddGlyphFont(Io, Config.GlyphFontPath);
    Impl->ChatPanel = std::make_unique<AiChatPanel>(
        TargetRuntime,
        Config.AiChatStateDirectory.empty() ? GetDefaultAiChatStateDirectory()
                                            : platform::Utf8ToPath(Config.AiChatStateDirectory),
        Config.ConnectAiChatAtStart
    );
    if (Impl->ChatPanel->IsContinuingGame()) {
        Impl->PlayedSinceOpen = true;
    }
    const std::string& LoadedPath = TargetRuntime.GetLoadedScenePath();
    Impl->SetScenePathText(LoadedPath.empty() ? std::string_view("engine://scenes/untitled.scene.json") : LoadedPath);

    rhi::Device& Device = TargetRuntime.GetRenderer()->GetDevice();
    Impl->UiLinearSampler = Device.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .DebugName = "ImGuiLinearClampSampler",
        }
    );
    Impl->EditCommands = std::make_unique<agent::AgentDispatcher>(TargetRuntime);
    Impl->ContentBrowser = std::make_unique<ContentBrowserPanel>(
        TargetRuntime,
        *Impl->EditCommands,
        Impl->UiLinearSampler,
        Config.ThumbnailRendererPath
    );

    void* NativeWindow = TargetRuntime.GetPlatform().GetNativeWindowHandle();
    if (NativeWindow != nullptr) {
        if (!ImGui_ImplSDL3_InitForVulkan(static_cast<SDL_Window*>(NativeWindow))) {
            if (Impl->UiLinearSampler.IsValid()) {
                Device.DestroySampler(Impl->UiLinearSampler);
                Impl->UiLinearSampler = {};
            }
            ImGui::DestroyContext(Impl->Context);
            Impl->Context = nullptr;
            return false;
        }
        Impl->Sdl3BackendInitialized = true;
        TargetRuntime.GetPlatform().SetNativeEventCallback(
            [](const void* RawEvent, void* UserData) {
                const auto* State = static_cast<const ImplState*>(UserData);
                if (State != nullptr && State->Context != nullptr && RawEvent != nullptr) {
                    ImGui::SetCurrentContext(State->Context);
                    ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(RawEvent));
                }
            },
            Impl.get()
        );
    }

    TargetRuntime.GetRenderer()->SetViewportCompositionMode(true);
    Impl->Immersive = false;
    TargetRuntime.GetPlatform().SetFullScreenKeyEnabled(false);
    Impl->InputCallbackId = TargetRuntime.RegisterFrameHook(
        runtime::FrameHookPoint::BeforeTicks,
        [this](const runtime::FrameContext& Frame) {
            Impl->OnInputStage(Frame);
        }
    );
    Impl->BeforeRenderCallbackId = TargetRuntime.RegisterFrameHook(
        runtime::FrameHookPoint::BeforeRender,
        [this](const runtime::FrameContext& Context) {
            Impl->OnBeforeRender(Context);
        }
    );

    Impl->Initialized = true;
    PLANA_LOG_INFO("Initialized Dear ImGui EditorSession (sdl3_window={})", Impl->Sdl3BackendInitialized);
    return true;
}

void EditorSession::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

    if (Impl->ChatPanel != nullptr) {
        Impl->ChatPanel->Shutdown();
        Impl->ChatPanel.reset();
    }
    Impl->ContentBrowser.reset();
    Impl->EditCommands.reset();

    if (Impl->RuntimePtr != nullptr) {
        Impl->RuntimePtr->UnregisterFrameHook(Impl->InputCallbackId);
        Impl->RuntimePtr->UnregisterFrameHook(Impl->BeforeRenderCallbackId);
        Impl->InputCallbackId = 0;
        Impl->BeforeRenderCallbackId = 0;
        Impl->RuntimePtr->GetPlatform().SetNativeEventCallback(nullptr, nullptr);
        Impl->Shell.Shutdown();
        Impl->SetImmersive(false);
        Impl->RuntimePtr->GetPlatform().SetFullScreenKeyEnabled(true);
        Impl->RuntimePtr->SetFreeCameraEnabled(true);
        Impl->RuntimePtr->SetViewerCameraEnabled(false);
        Impl->RuntimePtr->SetSimulationInputSuppressed(false);
        Impl->RuntimePtr->SetSimulationPaused(false);
        if (Impl->RuntimePtr->GetRenderer() != nullptr && Impl->RuntimePtr->GetRenderer()->IsInitialized()) {
            Impl->RuntimePtr->GetRenderer()->SetSelectedEntityId(0ULL);
            Impl->RuntimePtr->GetRenderer()->SetViewportCompositionMode(false);
            for (auto& [Id, Entry] : Impl->ManagedTextures) {
                Impl->DestroyManagedTexture(Entry);
            }
            if (Impl->UiLinearSampler.IsValid()) {
                Impl->RuntimePtr->GetRenderer()->GetDevice().DestroySampler(Impl->UiLinearSampler);
                Impl->UiLinearSampler = {};
            }
        }
    }
    Impl->ManagedTextures.clear();

    if (Impl->Context != nullptr) {
        ImGuiContext* PreviousContext = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(Impl->Context);
        if (Impl->Sdl3BackendInitialized) {
            ImGui_ImplSDL3_Shutdown();
            Impl->Sdl3BackendInitialized = false;
        }
        ImGui::DestroyContext(Impl->Context);
        if (PreviousContext != nullptr && PreviousContext != Impl->Context) {
            ImGui::SetCurrentContext(PreviousContext);
        }
        Impl->Context = nullptr;
    }

    Impl->RuntimePtr = nullptr;
    Impl->Initialized = false;
}

bool EditorSession::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

void EditorSession::SelectEntity(world::EntityId Entity) noexcept {
    if (Impl) {
        Impl->SelectedEntity = Entity;
    }
}

world::EntityId EditorSession::GetSelectedEntity() const noexcept {
    return Impl ? Impl->SelectedEntity : world::EntityId{};
}

void EditorSession::SetScenePath(std::string_view LogicalOrPhysicalPath) noexcept {
    if (Impl) {
        Impl->SetScenePathText(LogicalOrPhysicalPath);
    }
}

std::string EditorSession::GetScenePath() const {
    return Impl ? std::string(Impl->ScenePathBuffer.data()) : std::string{};
}

std::vector<std::string> EditorSession::ListLoadableScenes() const {
    return Impl ? Impl->ListLoadableScenes() : std::vector<std::string>{};
}

core::Result<void> EditorSession::RequestSceneHandoff(std::string_view ScenePath) {
    if (!Impl) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not initialized");
    }
    return Impl->RequestSceneHandoff(ScenePath);
}

std::vector<GameProjectScene> EditorSession::ListOtherProjectScenes() const {
    return Impl ? Impl->ListOtherProjectScenes() : std::vector<GameProjectScene>{};
}

core::Result<void> EditorSession::RequestSceneHandoff(std::string_view ScenePath, std::string_view GameModule) {
    if (!Impl) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not initialized");
    }
    return Impl->RequestSceneHandoff(ScenePath, GameModule);
}

std::optional<platform::ProcessLaunchRequest> EditorSession::TakePendingHandoff() {
    if (!Impl) {
        return std::nullopt;
    }
    return std::exchange(Impl->PendingHandoff, std::nullopt);
}

core::Result<void> EditorSession::LoadScene(std::string_view LogicalOrPhysicalPath) {
    if (!Impl || !Impl->Initialized) {
        return core::Fail(core::ErrorCode::Refused, "Editor session is not initialized");
    }
    return Impl->LoadSceneAndResetSelection(LogicalOrPhysicalPath);
}

void EditorSession::InjectSaveShortcutInput() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(ShortcutCommand::SaveScene).Chord);
    }
}

void EditorSession::InjectShortcutsWindowKey() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(ShortcutCommand::ShowShortcuts).Chord);
    }
}

void EditorSession::InjectStopKey() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(ShortcutCommand::StopPlay).Chord);
    }
}

EditorPlayState EditorSession::GetPlayState() const noexcept {
    if (!Impl || !Impl->Initialized) {
        return EditorPlayState::Editing;
    }
    return Impl->CurrentPlayState();
}

void EditorSession::FocusViewport() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->ViewportFocused = true;
    }
}

bool EditorSession::IsViewportFocused() const noexcept {
    return Impl && Impl->ViewportFocused;
}

std::optional<ui::UiNodeRect> EditorSession::FindShellNode(std::string_view Name) const {
    return Impl ? Impl->Shell.FindNode(Name) : std::nullopt;
}

bool EditorSession::IsUiMouseEnabled() const noexcept {
    if (!Impl || !Impl->Initialized) {
        return false;
    }
    // The shell takes the pointer where it is on the shell, the ImGui panels elsewhere.
    ImGui::SetCurrentContext(Impl->ContextPtr());
    return Impl->Shell.HasPointer() || (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_NoMouse) == 0;
}

void EditorSession::InjectReleaseViewportFocusKey() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(ShortcutCommand::ReleaseViewportFocus).Chord);
    }
}

void EditorSession::InjectFocusSelectionKey() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(ShortcutCommand::FocusSelection).Chord);
    }
}

void EditorSession::InjectImmersiveKey() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(ShortcutCommand::ToggleImmersive).Chord);
    }
}

bool EditorSession::IsImmersive() const noexcept {
    return Impl && Impl->Immersive;
}

bool EditorSession::IsShortcutsWindowOpen() const noexcept {
    return Impl && Impl->ShowShortcuts;
}

std::vector<ShortcutInfo> EditorSession::ListShortcuts() const {
    if (!Impl || Impl->RuntimePtr == nullptr) {
        return {};
    }
    return CollectShortcuts(Impl->RuntimePtr->GetWorld().GetTuning<platform::InputBindingsParams>());
}

u64 EditorSession::GetBuiltFrames() const noexcept {
    return Impl ? Impl->BuiltFrames : 0ULL;
}

usize EditorSession::CountShownPrefabThumbnails() const noexcept {
    return (Impl && Impl->ContentBrowser != nullptr) ? Impl->ContentBrowser->CountShownThumbnails() : 0u;
}

void EditorSession::BringContentBrowserToFront() noexcept {
    if (Impl) {
        Impl->Shell.SelectPage("page_content_browser");
    }
}

bool EditorSession::IsContentBrowserShown() const noexcept {
    return Impl && Impl->ContentBrowser != nullptr && Impl->ContentBrowser->IsShowingContents();
}

bool EditorSession::IsAiChatConnected() const noexcept {
    return Impl && Impl->ChatPanel != nullptr && Impl->ChatPanel->IsConnected();
}

std::shared_ptr<agent::RebuildRestartSwitch> EditorSession::GetRebuildRestartSwitch() const {
    return (Impl && Impl->ChatPanel != nullptr) ? Impl->ChatPanel->GetRebuildRestartSwitch() : nullptr;
}

u64 EditorSession::GetSavedOperationsCount() const noexcept {
    return Impl ? Impl->SavedOperationsCount : 0ULL;
}

}  // namespace plana::editor
