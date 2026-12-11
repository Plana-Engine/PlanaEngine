#include "plana/devtools/DevToolsApp.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>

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
#include "ImGuiTextureId.h"
#include "Shortcuts.h"
#include "ViewMenu.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/UiDrawList.h"
#include "plana/devtools/SceneHandoff.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/InputActionMap.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningDomainRegistry.h"

namespace plana::devtools {

namespace {

// Gitignored folders for local-only scenes that use non-redistributable assets (engine and game content roots).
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

// A list field is edited as its JSON text; Enter applies it (WriteJson checks every element). True when it changed.
[[nodiscard]] bool DrawListFieldAsJsonText(
    const core::FieldDescriptor& Field,
    void* RawInstance,
    const core::Json& CurrentValue
) {
    const std::string Text = core::ToCompactJsonText(CurrentValue);
    std::array<char, 1024> Buffer{};
    const usize CopyLength = std::min(Text.size(), Buffer.size() - 1u);
    std::memcpy(Buffer.data(), Text.data(), CopyLength);
    if (!ImGui::InputText(Field.CppName.c_str(), Buffer.data(), Buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue)) {
        return false;
    }
    const std::optional<core::Json> Parsed = core::Json::Parse(Buffer.data());
    return Parsed.has_value() && Field.WriteJson(RawInstance, *Parsed).has_value();
}

// An enum field as a combo of its enumerator names. True when it changed.
[[nodiscard]] bool DrawEnumFieldCombo(
    const core::FieldDescriptor& Field,
    void* RawInstance,
    const core::Json& CurrentValue
) {
    const std::string* const NamePtr = CurrentValue.AsString();
    const std::string CurrentName = NamePtr != nullptr ? *NamePtr : "";
    bool Edited = false;
    if (ImGui::BeginCombo(Field.CppName.c_str(), CurrentName.c_str())) {
        for (const core::EnumEntry& Option : Field.EnumOptions) {
            const bool Selected = (Option.Name == CurrentName);
            if (ImGui::Selectable(Option.Name.c_str(), Selected)) {
                Edited |= Field.WriteJson(RawInstance, Option.Name).has_value();
            }
            if (Selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    return Edited;
}

bool DrawReflectedStructFields(const core::TypeDescriptor& TypeDescription, void* RawInstance) {
    bool AnyEdited = false;

    for (const core::FieldDescriptor& Field : TypeDescription.Fields) {
        if (!core::HasFieldFlag(Field.Flags, core::FieldFlags::Inspectable)) {
            continue;
        }

        const bool IsEditable = core::HasFieldFlag(Field.Flags, core::FieldFlags::LiveTunable);
        ImGui::PushID(Field.JsonKey.c_str());
        ImGui::BeginDisabled(!IsEditable);
        const core::Json CurrentValue = Field.ReadJson(RawInstance);

        switch (Field.Kind) {
            case core::FieldKind::Bool: {
                bool Value = CurrentValue.IsBool() ? CurrentValue.AsBool().value_or(false) : false;
                if (ImGui::Checkbox(Field.CppName.c_str(), &Value)) {
                    AnyEdited |= Field.WriteJson(RawInstance, Value).has_value();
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
                    AnyEdited |= Field.WriteJson(RawInstance, static_cast<i64>(IntValue)).has_value();
                }
                break;
            }
            case core::FieldKind::UInt32:
            case core::FieldKind::UInt64: {
                u64 Value = CurrentValue.IsInteger() ? CurrentValue.AsU64().value_or(0) : 0ULL;
                if (ImGui::InputScalar(Field.CppName.c_str(), ImGuiDataType_U64, &Value)) {
                    AnyEdited |= Field.WriteJson(RawInstance, Value).has_value();
                }
                break;
            }
            case core::FieldKind::Float32: {
                f32 Value = CurrentValue.IsNumber() ? CurrentValue.AsF32().value_or(0.0f) : 0.0f;
                const DragLimits Limits = GetDragLimits(Field, 0.02f);
                if (ImGui::DragFloat(Field.CppName.c_str(), &Value, Limits.Speed, Limits.Min, Limits.Max, "%.4f")) {
                    AnyEdited |= Field.WriteJson(RawInstance, Value).has_value();
                }
                break;
            }
            case core::FieldKind::Float64: {
                f64 Value = CurrentValue.IsNumber() ? CurrentValue.AsF64().value_or(0.0) : 0.0;
                if (ImGui::InputDouble(Field.CppName.c_str(), &Value, 0.05, 0.5, "%.4f")) {
                    AnyEdited |= Field.WriteJson(RawInstance, Value).has_value();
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
                    AnyEdited |= Field.WriteJson(RawInstance, std::string(Buffer.data())).has_value();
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
                    AnyEdited |= Field.WriteJson(RawInstance, core::Json{Vector[0], Vector[1]}).has_value();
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
                const bool Changed = IsColorField
                    ? ImGui::ColorEdit3(Field.CppName.c_str(), Vector.data())
                    : ImGui::DragFloat3(Field.CppName.c_str(), Vector.data(), Limits.Speed, Limits.Min, Limits.Max);
                if (Changed) {
                    AnyEdited |= Field.WriteJson(RawInstance, core::Json{Vector[0], Vector[1], Vector[2]}).has_value();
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
                const bool Changed = IsColorField
                    ? ImGui::ColorEdit4(Field.CppName.c_str(), Vector.data())
                    : ImGui::DragFloat4(Field.CppName.c_str(), Vector.data(), Limits.Speed, Limits.Min, Limits.Max);
                if (Changed) {
                    AnyEdited |= Field.WriteJson(RawInstance, core::Json{Vector[0], Vector[1], Vector[2], Vector[3]})
                                     .has_value();
                }
                break;
            }
            case core::FieldKind::Quaternion: {
                core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
                if (CurrentValue.IsArray() && CurrentValue.Size() == 4) {
                    Rotation.w = CurrentValue[0].AsF32().value_or(0.0f);
                    Rotation.x = CurrentValue[1].AsF32().value_or(0.0f);
                    Rotation.y = CurrentValue[2].AsF32().value_or(0.0f);
                    Rotation.z = CurrentValue[3].AsF32().value_or(0.0f);
                }
                core::Vec3 EulerDeg = glm::degrees(glm::eulerAngles(glm::normalize(Rotation)));
                std::array<f32, 3> RawEuler = {EulerDeg.x, EulerDeg.y, EulerDeg.z};
                const std::string Label = Field.CppName + " (Deg)";
                if (ImGui::DragFloat3(Label.c_str(), RawEuler.data(), 0.5f)) {
                    const core::Quat Updated =
                        glm::quat(glm::radians(core::Vec3{RawEuler[0], RawEuler[1], RawEuler[2]}));
                    AnyEdited |= Field.WriteJson(RawInstance, core::Json{Updated.w, Updated.x, Updated.y, Updated.z})
                                     .has_value();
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
                    AnyEdited |= Field.WriteJson(RawInstance, core::Json{Coords[0], Coords[1], Coords[2]}).has_value();
                }
                break;
            }
            case core::FieldKind::Array:
            case core::FieldKind::Object:
                AnyEdited |= DrawListFieldAsJsonText(Field, RawInstance, CurrentValue);
                break;
            case core::FieldKind::Enum:
                AnyEdited |= DrawEnumFieldCombo(Field, RawInstance, CurrentValue);
                break;
        }

        ImGui::EndDisabled();
        if (!Field.Description.empty() &&
            ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", Field.Description.c_str());
        }
        ImGui::PopID();
    }

    return AnyEdited;
}

void ApplyDevToolsTheme(ImGuiStyle& Style) {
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

struct DevToolsSession::ImplState {
    runtime::Runtime* RuntimePtr = nullptr;
    DevToolsConfig Config{};
    ImGuiContext* Context = nullptr;
    bool Sdl3BackendInitialized = false;
    bool Initialized = false;
    bool DockLayoutBuilt = false;
    u64 InputCallbackId = 0;
    u64 RenderSyncCallbackId = 0;

    rhi::SamplerHandle UiLinearSampler{};
    std::unordered_map<i32, ManagedImGuiTexture> ManagedTextures;

    world::EntityId SelectedEntity{};
    bool InitialSelectionDone = false;
    // The scene has run since it was opened or stopped (Editing vs Paused, DevToolsPlayState).
    bool PlayedSinceOpen = true;
    // The View > Show flags F7 turned off, turned back on by the next F7.
    DebugDrawFlags HiddenDebugDraw;
    std::array<char, 256> ScenePathBuffer{};
    std::string StatusBanner = "Ready";
    u64 BuiltFrames = 0;
    u64 SavedOperationsCount = 0;
    // Key a test pressed through Inject*; released on the next frame.
    std::optional<KeyChord> PendingInjectedKeyRelease;
    // Shortcuts window (F1, Help > Shortcuts).
    bool ShowShortcuts = false;
    // Viewport focus, as in Unreal's Play In Editor and Unity's Game view: only while the 3D Viewport has focus do
    // the person's keyboard and mouse reach the game (and the free camera), and the mouse may lock for mouse-look.
    // A click on the viewport image gives it focus; Esc, a click on another DevTools window, a text box taking
    // the keyboard or the app losing OS focus take it back. Starts without focus. Injected input ignores it.
    bool ViewportFocused = false;
    // Immersive mode (F11, Unreal's term): only the game view is drawn, filling the full-screen window; the menu bar
    // and every panel hide until F11 again. WindowFullScreenBeforeImmersive is what leaving it puts back.
    bool Immersive = false;
    bool WindowFullScreenBeforeImmersive = false;
    // The viewport image was under the pointer in the last DevTools frame (no menu or window over it). The input
    // stage runs before this frame's UI, so a click is routed by where the pointer was in the frame the person saw.
    bool ViewportImageHovered = false;

    std::unordered_set<std::string> DirtyTuningDomains;
    // Scene list shown by "Scene > Load Scene"; refreshed each time the submenu opens instead of every frame.
    std::vector<std::string> LoadableScenes;
    // Scenes of other registered game projects (opened through handoff), refreshed with LoadableScenes.
    std::vector<GameProjectScene> OtherProjectScenes;
    // Scene picked while it needs another game module: shown in the "Open in its game" confirmation popup.
    std::string HandoffCandidateScene;
    std::string HandoffCandidateModule;
    bool OpenHandoffPopup = false;
    // Stop asked to confirm because the scene has unsaved edits that reopening the file would drop.
    bool OpenStopPopup = false;
    std::optional<platform::ProcessLaunchRequest> PendingHandoff;
    std::array<char, 256> LoadPathBuffer{};
    std::unique_ptr<AiChatPanel> ChatPanel;
    std::unique_ptr<ContentBrowserPanel> ContentBrowser;

    [[nodiscard]] std::string_view GetActiveGameName() const noexcept {
        const gameplay::IGameModule* Module = (RuntimePtr != nullptr) ? RuntimePtr->GetGameModule() : nullptr;
        return (Module != nullptr) ? Module->GetName() : std::string_view{};
    }

    [[nodiscard]] std::string ReadSceneRequiredModule(std::string_view ScenePath) const {
        std::string Text;
        if (RuntimePtr == nullptr || !RuntimePtr->GetVfs().ReadText(ScenePath, Text)) {
            return {};
        }
        const core::Json Root = core::Json::Parse(Text).value_or(core::Json());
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

    // Parsed project registry; NotFound when it cannot be read, InvalidData when it is not JSON.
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

    // Scenes in other registered game projects' own content roots (this executable's project excluded).
    [[nodiscard]] std::vector<GameProjectScene> ListOtherProjectScenes() const {
        return ListRegisteredGameScenes(ReadProjectRegistry().value_or(core::Json()), GetActiveGameName());
    }

    // Executable path of the registered project providing GameModule.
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
            return core::Fail(core::ErrorCode::Refused, "DevTools session is not attached to a Runtime");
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
            DevTools,
            "Scene '{}' needs game module '{}': reopening DevTools in '{}'",
            ScenePath,
            Module,
            ExePath.filename().string()
        );
        StatusBanner = std::format("Reopening in {}...", ExePath.filename().string());
        RuntimePtr->GetPlatform().RequestQuit();
        return {};
    }

    // Picking a scene: same-project scenes load in place; scenes needing another game module ask first.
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

    // Shift+F5 / Stop: back to the scene as its file has it, paused. Until the planned edit/play separation keeps
    // a copy of the world from Play, this reopens the file, so unsaved scene edits ask first.
    void StopPlay() {
        ViewportFocused = false;
        if (CurrentPlayState() == DevToolsPlayState::Editing) {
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
            ShortcutLabel(DevToolsCommand::SaveScene).c_str()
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
            ImGui::Text("DevTools will close and reopen in %s on this scene.", ExeName.c_str());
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
        // Committed scenes (engine://scenes/, then this game's game://scenes/), followed by the gitignored
        // local-only ones (engine://local/scenes/, then game://local/scenes/); each list sorted, subdirectories
        // included. game:// lists are empty when no game content root is mounted.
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
            return core::Fail(core::ErrorCode::Refused, "DevTools session is not attached to a Runtime");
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

    // Records the reflected fields the user just changed, with their values right now, in the same change set the
    // agent's edits go to (Runtime::GetSceneEdits), so Save writes only authored values, never values the simulation
    // moves later (AGENTS.md rule `shared-editor-commands`).
    void RecordInspectorEdit(
        world::EntityId Entity,
        const std::string& ComponentName,
        const core::Json& Before,
        const core::Json& After
    ) {
        if (RuntimePtr == nullptr || !After.IsObject()) {
            return;
        }
        world::World& WorldRef = RuntimePtr->GetWorld();
        if (ComponentName == "Name") {
            RuntimePtr->GetSceneEdits().RecordName(WorldRef, Entity);
            return;
        }
        std::vector<std::string> ChangedFields;
        for (const auto& [FieldName, Value] : After.Members()) {
            const core::Json* const Previous = Before.Find(FieldName);
            if (Previous == nullptr || *Previous != Value) {
                ChangedFields.push_back(FieldName);
            }
        }
        if (!ChangedFields.empty()) {
            RuntimePtr->GetSceneEdits().RecordFields(WorldRef, Entity, ComponentName, ChangedFields);
        }
    }

    // Writes the loaded scene file with the recorded changes (a copy of it for Save As to another path). Nothing is
    // written when the loaded file has no changes.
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

    // Ctrl+- / Ctrl+= (Simulation > Slower / Faster): steps the play speed through PlaySpeedSteps.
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

    // DevToolsConfig::StartPaused: a scene opened in DevTools waits for Play, as in an editor.
    void PauseIfEditorStart() {
        if (Config.StartPaused) {
            RuntimePtr->SetSimulationPaused(true);
            PlayedSinceOpen = false;
        }
    }

    [[nodiscard]] DevToolsPlayState CurrentPlayState() const {
        if (!RuntimePtr->IsSimulationPaused()) {
            return DevToolsPlayState::Playing;
        }
        return PlayedSinceOpen ? DevToolsPlayState::Paused : DevToolsPlayState::Editing;
    }

    // F6 / Simulation > Step 1 Tick: freezes a running simulation, then advances one fixed tick per press.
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
        for (const world::TuningDomainEntry& Entry : RuntimePtr->GetTuningDomainRegistry().GetEntries()) {
            if (!DirtyTuningDomains.contains(Entry.Name) || Entry.ConfigPath.empty()) {
                continue;
            }
            std::string TuningError;
            bool SavedOk = false;
            if (Entry.Name == "engine" || Entry.SaveToFileFunction) {
                core::Result<void> Saved = Entry.Name == "engine"
                    ? RuntimePtr->SaveTuning(Entry.ConfigPath)
                    : Entry.SaveToFileFunction(RuntimePtr->GetVfs(), Entry.ConfigPath);
                SavedOk = Saved.has_value();
                if (!Saved) {
                    TuningError = std::move(Saved).error().Message;
                }
            }
            if (SavedOk) {
                DirtyTuningDomains.erase(Entry.Name);
                ++SavedTuningCount;
            } else if (TuningWarning.empty()) {
                TuningWarning = std::format("{} ({})", Entry.Name, TuningError);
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

    void DrawLoadSceneMenu() {
        if (!ImGui::BeginMenu("Load Scene")) {
            return;
        }
        if (ImGui::IsWindowAppearing()) {
            LoadableScenes = ListLoadableScenes();
            OtherProjectScenes = ListOtherProjectScenes();
        }

        // ListLoadableScenes() returns committed scenes first, then the local-only ones.
        const auto LocalBegin = std::ranges::find_if(LoadableScenes, [](const std::string& Path) {
            return IsLocalScenePath(Path);
        });
        const std::span<const std::string> AllScenes(LoadableScenes);
        const auto LocalOffset = static_cast<usize>(std::distance(LoadableScenes.begin(), LocalBegin));
        const std::span<const std::string> ProjectScenes = AllScenes.first(LocalOffset);
        const std::span<const std::string> LocalScenes = AllScenes.subspan(LocalOffset);
        const std::string_view CurrentPath(ScenePathBuffer.data());
        const auto DrawSceneItems = [&](std::span<const std::string> Scenes) {
            for (const std::string& ScenePath : Scenes) {
                ImGui::PushID(ScenePath.c_str());
                if (ImGui::MenuItem(ScenePath.c_str(), nullptr, ScenePath == CurrentPath)) {
                    // Scenes needing another game module ask for confirmation in the handoff popup.
                    PickSceneFromMenu(ScenePath);
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", ScenePath.c_str());
                }
                ImGui::PopID();
            }
        };

        ImGui::SeparatorText("Project scenes");
        if (ProjectScenes.empty()) {
            ImGui::MenuItem("(No .scene.json files under engine://scenes/)", nullptr, false, false);
        } else {
            DrawSceneItems(ProjectScenes);
        }

        // Shown only when local-only scenes exist (content/local/ is gitignored, so fresh clones have none).
        if (!LocalScenes.empty()) {
            ImGui::SeparatorText("Local only (not committed)");
            DrawSceneItems(LocalScenes);
        }

        // Other game projects' own scenes: they only load in that project's executable, so picking one always
        // asks to hand off (game:// there means that project's content root).
        std::string_view ShownProject;
        for (const GameProjectScene& Other : OtherProjectScenes) {
            if (Other.Project != ShownProject) {
                ShownProject = Other.Project;
                ImGui::SeparatorText(std::format("Game: {} (reopens in its executable)", Other.Project).c_str());
            }
            ImGui::PushID(Other.Project.c_str());
            ImGui::PushID(Other.ScenePath.c_str());
            if (ImGui::MenuItem(Other.ScenePath.c_str())) {
                HandoffCandidateScene = Other.ScenePath;
                HandoffCandidateModule = Other.Project;
                OpenHandoffPopup = true;
            }
            ImGui::PopID();
            ImGui::PopID();
        }

        ImGui::Separator();
        ImGui::SetNextItemWidth(320.0f);
        const bool EnterPressed = ImGui::InputTextWithHint(
            "##LoadScenePath",
            "Other path (e.g. engine://scenes/foo.scene.json)",
            LoadPathBuffer.data(),
            LoadPathBuffer.size(),
            ImGuiInputTextFlags_EnterReturnsTrue
        );
        const bool HasPath = LoadPathBuffer[0] != '\0';
        if (ImGui::MenuItem("Load From Path", nullptr, false, HasPath) || (EnterPressed && HasPath)) {
            PickSceneFromMenu(std::string(LoadPathBuffer.data()));
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndMenu();
    }

    // Presses Chord as a user would; OnRenderSyncStage releases it on the next frame.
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

    void RunCommand(DevToolsCommand Command) {
        switch (Command) {
            case DevToolsCommand::ShowShortcuts:
                ShowShortcuts = !ShowShortcuts;
                return;
            case DevToolsCommand::SaveScene:
                (void)SaveSceneAndModifiedTuning();
                return;
            case DevToolsCommand::TogglePause:
                RuntimePtr->SetSimulationPaused(!RuntimePtr->IsSimulationPaused());
                PlayedSinceOpen = true;
                return;
            case DevToolsCommand::StopPlay:
                StopPlay();
                return;
            case DevToolsCommand::ReloadAll:
                RuntimePtr->RequestFullReload();
                StatusBanner = "Reloading every watched file";
                return;
            case DevToolsCommand::StepOneTick:
                StepOneTick();
                return;
            case DevToolsCommand::CycleVisualization:
                CycleVisualizationMode(RuntimePtr->GetRenderTuning());
                return;
            case DevToolsCommand::ToggleDebugDraw:
                ToggleDebugDrawing(RuntimePtr->GetRenderTuning(), HiddenDebugDraw);
                return;
            case DevToolsCommand::StepBackOneTick:
            case DevToolsCommand::RenameSelected:
            case DevToolsCommand::ToggleEject:
            case DevToolsCommand::FocusSelection:
            case DevToolsCommand::Undo:
            case DevToolsCommand::Redo:
            case DevToolsCommand::DuplicateSelected:
            case DevToolsCommand::DeleteSelected:
                // Planned keys: held in the shortcut table, nothing to run yet.
                return;
            case DevToolsCommand::PlaySlower:
                ChangePlaySpeed(false);
                return;
            case DevToolsCommand::PlayFaster:
                ChangePlaySpeed(true);
                return;
            case DevToolsCommand::NewAiChat:
                if (ChatPanel != nullptr) {
                    SetImmersive(false);
                    Config.ShowAiChat = true;
                    ViewportFocused = false;
                    ChatPanel->StartNewChatAndFocus();
                }
                return;
            case DevToolsCommand::ReleaseViewportFocus:
                ViewportFocused = false;
                return;
            case DevToolsCommand::ToggleImmersive:
                SetImmersive(!Immersive);
                return;
        }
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

    // A menu item that runs Command, labelled with its key from the shortcut table.
    void CommandMenuItem(const char* Label, DevToolsCommand Command) {
        const DevToolsShortcut& Shortcut = FindShortcut(Command);
        if (ImGui::MenuItem(Label, KeyChordLabel(Shortcut.Chord).c_str(), false, !Shortcut.Planned)) {
            RunCommand(Command);
        }
    }

    enum class TransportIcon : u8 { Play, Pause, Stop, Step };

    // A Menu Bar button showing a standard media icon (the UI font has no such glyphs, so it is drawn).
    static bool TransportButton(const char* Id, TransportIcon Icon, const ImVec4& Color, const std::string& Tooltip) {
        const f32 Size = ImGui::GetFrameHeight();
        ImGui::PushStyleColor(ImGuiCol_Button, Color);
        const bool Pressed = ImGui::Button(Id, ImVec2{Size * 1.4f, Size});
        ImGui::PopStyleColor();
        const ImVec2 Min = ImGui::GetItemRectMin();
        const ImVec2 Max = ImGui::GetItemRectMax();
        const ImVec2 Center{(Min.x + Max.x) * 0.5f, (Min.y + Max.y) * 0.5f};
        const f32 Half = Size * 0.25f;
        const ImU32 Ink = IM_COL32(240, 240, 240, 255);
        ImDrawList* Draw = ImGui::GetWindowDrawList();
        switch (Icon) {
            case TransportIcon::Play:
                Draw->AddTriangleFilled(
                    ImVec2{Center.x - Half * 0.8f, Center.y - Half},
                    ImVec2{Center.x - Half * 0.8f, Center.y + Half},
                    ImVec2{Center.x + Half, Center.y},
                    Ink
                );
                break;
            case TransportIcon::Pause:
                Draw->AddRectFilled(
                    ImVec2{Center.x - Half, Center.y - Half},
                    ImVec2{Center.x - Half * 0.3f, Center.y + Half},
                    Ink
                );
                Draw->AddRectFilled(
                    ImVec2{Center.x + Half * 0.3f, Center.y - Half},
                    ImVec2{Center.x + Half, Center.y + Half},
                    Ink
                );
                break;
            case TransportIcon::Stop:
                Draw->AddRectFilled(
                    ImVec2{Center.x - Half, Center.y - Half},
                    ImVec2{Center.x + Half, Center.y + Half},
                    Ink
                );
                break;
            case TransportIcon::Step:
                Draw->AddTriangleFilled(
                    ImVec2{Center.x - Half, Center.y - Half},
                    ImVec2{Center.x - Half, Center.y + Half},
                    ImVec2{Center.x + Half * 0.4f, Center.y},
                    Ink
                );
                Draw->AddRectFilled(
                    ImVec2{Center.x + Half * 0.55f, Center.y - Half},
                    ImVec2{Center.x + Half, Center.y + Half},
                    Ink
                );
                break;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", Tooltip.c_str());
        }
        return Pressed;
    }

    // Viewport border and state label colors: Playing green, Paused amber; Editing has no border.
    static constexpr ImVec4 PlayingColor{0.25f, 0.70f, 0.30f, 1.0f};
    static constexpr ImVec4 PausedColor{0.90f, 0.62f, 0.15f, 1.0f};

    // Play / Pause, Stop and Step buttons with the current state in the Menu Bar, as on an editor's toolbar. They run
    // the same commands as their keys (F5, Shift+F5, F6).
    void DrawPlayControls() {
        ImGui::Separator();
        const DevToolsPlayState State = CurrentPlayState();
        const bool Running = State == DevToolsPlayState::Playing;
        const ImVec4 Neutral = ImGui::GetStyleColorVec4(ImGuiCol_Button);
        const std::string PlayKey = ShortcutLabel(DevToolsCommand::TogglePause);
        if (TransportButton(
                "##PlayPause",
                Running ? TransportIcon::Pause : TransportIcon::Play,
                Running ? Neutral : ImVec4{0.20f, 0.55f, 0.25f, 1.0f},
                Running ? std::format("Pause: freeze the game where it is ({})", PlayKey)
                        : std::format("Play: run the game from here ({})", PlayKey)
            )) {
            RunCommand(DevToolsCommand::TogglePause);
        }
        if (TransportButton(
                "##Stop",
                TransportIcon::Stop,
                Neutral,
                std::format(
                    "Stop: end play and reopen the scene as its file has it, paused ({} or Shift+F5)",
                    ShortcutLabel(DevToolsCommand::StopPlay)
                )
            )) {
            RunCommand(DevToolsCommand::StopPlay);
        }
        if (TransportButton(
                "##Step",
                TransportIcon::Step,
                Neutral,
                std::format("Step 1 tick, then stay paused ({})", ShortcutLabel(DevToolsCommand::StepOneTick))
            )) {
            RunCommand(DevToolsCommand::StepOneTick);
        }
        switch (State) {
            case DevToolsPlayState::Editing:
                ImGui::TextDisabled("Editing");
                break;
            case DevToolsPlayState::Playing:
                ImGui::TextColored(PlayingColor, "Playing");
                break;
            case DevToolsPlayState::Paused:
                ImGui::TextColored(PausedColor, "Paused");
                break;
        }
    }

    // A border around the game view while the game is playing or paused, so the state shows where the person looks.
    void DrawViewportStateBorder(ImVec2 ImageMin, ImVec2 ImageMax) const {
        const DevToolsPlayState State = CurrentPlayState();
        if (State == DevToolsPlayState::Editing) {
            return;
        }
        const ImVec4 Color = State == DevToolsPlayState::Playing ? PlayingColor : PausedColor;
        ImGui::GetWindowDrawList()->AddRect(
            ImVec2{ImageMin.x + 1.0f, ImageMin.y + 1.0f},
            ImVec2{ImageMax.x - 1.0f, ImageMax.y - 1.0f},
            ImGui::ColorConvertFloat4ToU32(Color),
            0.0f,
            0,
            3.0f
        );
    }

    void DrawMainMenuBar() {
        if (!ImGui::BeginMainMenuBar()) {
            return;
        }

        if (ImGui::BeginMenu("Scene")) {
            if (ImGui::MenuItem("New Empty Scene")) {
                RuntimePtr->ClearWorldScene("empty");
                PauseIfEditorStart();
                SetScenePathText("engine://scenes/untitled.scene.json");
                StatusBanner = "Created new empty scene";
                SelectedEntity = {};
                InitialSelectionDone = false;
            }
            DrawLoadSceneMenu();
            ImGui::Separator();
            ImGui::InputText("Save Path", ScenePathBuffer.data(), ScenePathBuffer.size());
            CommandMenuItem("Save Scene", DevToolsCommand::SaveScene);
            ImGui::Separator();
            CommandMenuItem("Reload All", DevToolsCommand::ReloadAll);
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Simulation")) {
            CommandMenuItem(RuntimePtr->IsSimulationPaused() ? "Play" : "Pause", DevToolsCommand::TogglePause);
            CommandMenuItem("Stop", DevToolsCommand::StopPlay);
            // Pauses first when running, so the first press freezes the frame and later presses advance it.
            CommandMenuItem("Step 1 Tick", DevToolsCommand::StepOneTick);
            CommandMenuItem("Step Back 1 Tick", DevToolsCommand::StepBackOneTick);
            CommandMenuItem("Eject / Possess", DevToolsCommand::ToggleEject);
            ImGui::Separator();
            CommandMenuItem("Slower", DevToolsCommand::PlaySlower);
            CommandMenuItem("Faster", DevToolsCommand::PlayFaster);
            if (ImGui::MenuItem("Normal Speed", nullptr, false, RuntimePtr->GetPlaySpeed() != 1.0)) {
                RuntimePtr->SetPlaySpeed(1.0);
            }
            ImGui::EndMenu();
        }

        DrawViewMenu(RuntimePtr->GetRenderTuning());

        if (ImGui::BeginMenu("Panels")) {
            ImGui::MenuItem("Scene Hierarchy", nullptr, &Config.ShowSceneHierarchy);
            ImGui::MenuItem("Inspector", nullptr, &Config.ShowInspector);
            ImGui::MenuItem("Tuning & PostFX", nullptr, &Config.ShowTuning);
            ImGui::MenuItem("Diagnostics & RenderGraph", nullptr, &Config.ShowDiagnostics);
            ImGui::MenuItem("AI Chat", nullptr, &Config.ShowAiChat);
            ImGui::MenuItem("Content Browser", nullptr, &Config.ShowContentBrowser);
            ImGui::Separator();
            CommandMenuItem("New AI Chat", DevToolsCommand::NewAiChat);
            CommandMenuItem("Immersive: Game View Only", DevToolsCommand::ToggleImmersive);
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Help")) {
            CommandMenuItem("Shortcuts", DevToolsCommand::ShowShortcuts);
            ImGui::EndMenu();
        }

        DrawPlayControls();

        ImGui::Separator();
        ImGui::TextDisabled("%s | Tick %" PRIu64, StatusBanner.c_str(), RuntimePtr->GetStats().SimTicksExecuted);
        if (const char* ModeBadge = GetVisualizationModeBadge(RuntimePtr->GetRenderTuning()); ModeBadge[0] != '\0') {
            ImGui::Separator();
            ImGui::TextColored(ImVec4{0.45f, 0.85f, 1.0f, 1.0f}, "View: %s", ModeBadge);
        }
        if (RuntimePtr->GetPlaySpeed() != 1.0) {
            ImGui::Separator();
            ImGui::TextColored(
                ImVec4{0.55f, 0.85f, 1.0f, 1.0f},
                "Speed %.2gx (%s/%s)",
                RuntimePtr->GetPlaySpeed(),
                ShortcutLabel(DevToolsCommand::PlaySlower).c_str(),
                ShortcutLabel(DevToolsCommand::PlayFaster).c_str()
            );
        }
        if (RuntimePtr->IsSceneGameModuleMismatched()) {
            ImGui::Separator();
            ImGui::TextColored(
                ImVec4{1.0f, 0.72f, 0.25f, 1.0f},
                "Scene needs game module '%s' (interactions inactive in this executable)",
                RuntimePtr->GetWorld().GetRequiredGameModule().c_str()
            );
        }
        ImGui::EndMainMenuBar();
    }

    void SetupInitialDockLayout(ImGuiID DockspaceId, ImVec2 WorkSize) {
        ImGui::DockBuilderRemoveNode(DockspaceId);
        ImGui::DockBuilderAddNode(DockspaceId, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(DockspaceId, WorkSize);

        ImGuiID MainId = DockspaceId;
        ImGuiID LeftId = ImGui::DockBuilderSplitNode(MainId, ImGuiDir_Left, 0.19f, nullptr, &MainId);
        ImGuiID RightId = ImGui::DockBuilderSplitNode(MainId, ImGuiDir_Right, 0.27f, nullptr, &MainId);
        ImGuiID BottomId = ImGui::DockBuilderSplitNode(MainId, ImGuiDir_Down, 0.30f, nullptr, &MainId);
        ImGuiID RightBottomId = ImGui::DockBuilderSplitNode(RightId, ImGuiDir_Down, 0.46f, nullptr, &RightId);
        // The AI chat has its own area next to Diagnostics so it is in view from the start, not behind a tab.
        ImGuiID ChatId = ImGui::DockBuilderSplitNode(BottomId, ImGuiDir_Right, 0.60f, nullptr, &BottomId);

        ImGui::DockBuilderDockWindow("Scene Hierarchy", LeftId);
        ImGui::DockBuilderDockWindow("3D Viewport", MainId);
        ImGui::DockBuilderDockWindow("Inspector", RightId);
        ImGui::DockBuilderDockWindow("Tuning & PostFX", RightBottomId);
        ImGui::DockBuilderDockWindow("Diagnostics & RenderGraph", BottomId);
        ImGui::DockBuilderDockWindow("Content Browser", BottomId);
        ImGui::DockBuilderDockWindow("AI Chat", ChatId);
        ImGui::DockBuilderFinish(DockspaceId);
    }

    void DrawViewportWindow() {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f, 0.0f});
        const bool Open = ImGui::Begin("3D Viewport");
        ImGui::PopStyleVar();
        DrawViewportImage(Open);
        ImGui::End();
    }

    // Immersive mode's one window: the game view over the whole window, under any popup or the Shortcuts window.
    void DrawImmersiveViewWindow() {
        const ImGuiViewport* MainVp = ImGui::GetMainViewport();
        // With no menu bar the work area is the whole window.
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

    // The game view image filling the current window, with its focus hint and play state border.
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
            // A hidden viewport (another tab in front, collapsed) cannot keep the game's input.
            ViewportImageHovered = false;
            ViewportFocused = false;
        }
    }

    // While not playing the input flies the viewer camera (Runtime::SetViewerCameraEnabled), never the game.
    [[nodiscard]] std::string ViewportHintText() const {
        if (CurrentPlayState() != DevToolsPlayState::Playing) {
            return ViewportFocused
                ? std::format(
                      "Viewer camera  |  hold right mouse to fly (keys: {})  |  {}: back to DevTools",
                      ShortcutLabel(DevToolsCommand::ShowShortcuts),
                      ShortcutLabel(DevToolsCommand::ReleaseViewportFocus)
                  )
                : std::string{"Viewer camera  |  hold right mouse here to fly"};
        }
        return ViewportFocused ? std::format(
                                     "Game has input  |  {}: back to DevTools  |  {}: stop",
                                     ShortcutLabel(DevToolsCommand::ReleaseViewportFocus),
                                     ShortcutLabel(DevToolsCommand::StopPlay)
                                 )
                               : std::string{"Click to give the game input"};
    }

    // One line in the viewport's top left corner saying where the input goes, and a thin frame while the game has it.
    void DrawViewportFocusHint(ImVec2 ImageMin, ImVec2 ImageMax) const {
        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        std::string Hint = ViewportHintText();
        if (Immersive) {
            Hint += std::format("  |  {}: show DevTools", ShortcutLabel(DevToolsCommand::ToggleImmersive));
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
        if (!Config.ShowSceneHierarchy) {
            return;
        }
        if (ImGui::Begin("Scene Hierarchy", &Config.ShowSceneHierarchy)) {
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
        if (!Config.ShowInspector) {
            return;
        }
        if (ImGui::Begin("Inspector", &Config.ShowInspector)) {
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
                // Before Save: edits here go into the prefab file, and so into every live instance.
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
                world::IComponentPool* Pool = WorldRef.FindPoolByName(ComponentDescription->Name);
                if (Pool == nullptr || !Pool->Contains(SelectedEntity)) {
                    continue;
                }

                ImGui::PushID(ComponentDescription->Name.c_str());
                if (ImGui::CollapsingHeader(ComponentDescription->Name.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                    // Engine state of one module (an OwnedComponent) is shown by Inspect, not edited here.
                    void* RawComponent = Pool->HasWriteOwner() ? nullptr : Pool->GetRaw(SelectedEntity);
                    if (RawComponent != nullptr) {
                        core::Json Before;
                        const bool HasBefore = Pool->SerializeEntityJson(SelectedEntity, Before);
                        if (DrawReflectedStructFields(*ComponentDescription, RawComponent) && HasBefore) {
                            core::Json After;
                            if (Pool->SerializeEntityJson(SelectedEntity, After)) {
                                RecordInspectorEdit(SelectedEntity, ComponentDescription->Name, Before, After);
                            }
                        }
                    }
                }
                ImGui::PopID();
            }
            DrawMotionMatchingCosts(WorldRef);
        }
        ImGui::End();
    }

    // Last motion matching search of the selected entity: cost parts of the clip that kept playing and of the best
    // other frame, so the feature that decided a jump (or kept the clip) is visible while tuning weights.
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

    void DrawTuningWindow() {
        if (!Config.ShowTuning) {
            return;
        }
        if (ImGui::Begin("Tuning & PostFX", &Config.ShowTuning)) {
            for (const world::TuningDomainEntry& Entry : RuntimePtr->GetTuningDomainRegistry().GetEntries()) {
                if (Entry.ProfileTypeDescriptor == nullptr || !Entry.EditProfileFunction) {
                    continue;
                }
                const char* HeaderLabel = Entry.Name.c_str();
                const ImGuiTreeNodeFlags Flags =
                    Entry.DefaultExpanded ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None;
                if (!ImGui::CollapsingHeader(HeaderLabel, Flags)) {
                    continue;
                }
                ImGui::PushID(Entry.Name.c_str());
                if (Entry.ListProfileNamesFunction) {
                    const std::vector<std::string> ProfileNames = Entry.ListProfileNamesFunction();
                    for (const std::string& ProfileName : ProfileNames) {
                        if (ImGui::TreeNode(ProfileName.c_str())) {
                            if (Entry.EditProfileFunction(ProfileName, [&](void* MutablePtr) {
                                    return DrawReflectedStructFields(*Entry.ProfileTypeDescriptor, MutablePtr);
                                })) {
                                DirtyTuningDomains.insert(Entry.Name);
                            }
                            ImGui::TreePop();
                        }
                    }
                } else {
                    if (Entry.EditProfileFunction("", [&](void* MutablePtr) {
                            return DrawReflectedStructFields(*Entry.ProfileTypeDescriptor, MutablePtr);
                        })) {
                        DirtyTuningDomains.insert(Entry.Name);
                    }
                }
                if (!Entry.ConfigPath.empty() && (Entry.Name == "engine" || Entry.SaveToFileFunction)) {
                    const std::string SaveLabel = std::format("Save {}", Entry.ConfigPath);
                    if (ImGui::Button(SaveLabel.c_str())) {
                        core::Result<void> Saved = Entry.Name == "engine"
                            ? RuntimePtr->SaveTuning(Entry.ConfigPath)
                            : Entry.SaveToFileFunction(RuntimePtr->GetVfs(), Entry.ConfigPath);
                        const bool SavedOk = Saved.has_value();
                        const std::string Error = SavedOk ? std::string() : std::move(Saved).error().Message;
                        if (SavedOk) {
                            DirtyTuningDomains.erase(Entry.Name);
                            StatusBanner = std::format("Saved {}", Entry.ConfigPath);
                        } else {
                            StatusBanner = std::format("Save {} failed: {}", Entry.ConfigPath, Error);
                        }
                    }
                }
                ImGui::PopID();
            }
        }
        ImGui::End();
    }

    void DrawDiagnosticsWindow() {
        if (!Config.ShowDiagnostics) {
            return;
        }
        if (ImGui::Begin("Diagnostics & RenderGraph", &Config.ShowDiagnostics)) {
            const runtime::RuntimeStats& RStats = RuntimePtr->GetStats();
            const f64 Fps = (RStats.LastFrameTimeMs > 0.001) ? (1000.0 / RStats.LastFrameTimeMs) : 0.0;
            ImGui::Text(
                "CPU Wall: %.2f ms (%.1f FPS) | Average: %.2f ms | Hot-Reloads: %" PRIu64,
                RStats.LastFrameTimeMs,
                Fps,
                RStats.AverageFrameTimeMs,
                RStats.HotReloadEventsApplied
            );

            if (RuntimePtr->GetRenderer() != nullptr) {
                const render::Renderer& TargetRenderer = *RuntimePtr->GetRenderer();
                const render::RenderFrameStats& FStats = TargetRenderer.GetLastFrameStats();
                const rhi::Device& Device = TargetRenderer.GetDevice();
                ImGui::Text(
                    "GPU Frame: %.2f ms | Draws: %u | Instances: %u | Triangles: %u | CSM Cascades: %u",
                    FStats.GpuFrameTimeMs,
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
                    std::string(RuntimePtr->GetInputActionMap().GetActiveContext().GetText()).c_str(),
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

                if (ImGui::CollapsingHeader(
                        "GPU Pass Timings (Vulkan 1.3 Timestamps)",
                        ImGuiTreeNodeFlags_DefaultOpen
                    )) {
                    for (const rhi::GpuPassTiming& Pass : Device.GetLastGpuPassTimings()) {
                        ImGui::BulletText("%-28s : %.3f ms", Pass.Name.c_str(), Pass.DurationMs);
                    }
                }
            }
        }
        ImGui::End();
    }

    void OnRenderSyncStage(const runtime::FrameContext& FrameContext) {
        PLANA_PROFILE_SCOPE("DevToolsSession::OnRenderSyncStage");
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

        // A locked mouse belongs to the game: SDL keeps moving a hidden virtual cursor, which ImGui would otherwise
        // follow and let hover and click the panels behind the viewport.
        constexpr ImGuiConfigFlags GameMouseFlags = ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoMouseCursorChange;
        if (RuntimePtr->GetPlatform().IsMouseLocked()) {
            Io.ConfigFlags |= GameMouseFlags;
        } else {
            Io.ConfigFlags &= ~GameMouseFlags;
        }
        ImGui::NewFrame();

        for (const DevToolsShortcut& Shortcut : DevToolsShortcuts) {
            // An open popup (Stop or scene handoff question) answers its own keys, Esc included.
            const bool Blocked = Io.WantTextInput || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
            const bool Allowed = !Shortcut.Planned && (!Blocked || Shortcut.InTextInput);
            if (Allowed && WasChordPressed(Shortcut.Chord, Shortcut.Repeat)) {
                RunCommand(Shortcut.Command);
            }
        }
        // Running counts as played however it started (Play, the AI's sim tools, a test), so a later pause shows
        // Paused.
        if (!RuntimePtr->IsSimulationPaused()) {
            PlayedSinceOpen = true;
        }
        if (!Io.WantTextInput) {
            HandleViewHotkeys(RuntimePtr->GetRenderTuning());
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

        if (!Immersive) {
            DrawMainMenuBar();
        }
        DrawSceneHandoffPopup();
        DrawStopPopup();

        if (Immersive) {
            DrawImmersiveViewWindow();
            // The chat keeps polling its agent while hidden; Ctrl+N leaves Immersive mode before it shows.
            bool ChatHidden = false;
            DrawAiChatWindow(ChatHidden);
        } else {
            DrawDevToolsWindows();
        }
        DrawShortcutsWindow(ShowShortcuts, RuntimePtr->GetInputActionMap());

        world::World& WorldRef = RuntimePtr->GetWorld();
        const u64 SelectedPacked = WorldRef.IsAlive(SelectedEntity) ? SelectedEntity.Pack64() : 0ULL;
        RuntimePtr->GetRenderer()->SetSelectedEntityId(SelectedPacked);

        ImGui::Render();
        const ImDrawData* DrawData = ImGui::GetDrawData();
        SyncImGuiTextures(DrawData);
        RuntimePtr->GetRenderer()->SetUiDrawList(render::UiDrawLayer::Tools, BuildUiDrawList(DrawData));
        ++BuiltFrames;
    }

    // The workspace below the menu bar: the dock space and every DevTools window docked in it.
    void DrawDevToolsWindows() {
        if (Config.EnableDocking) {
            const ImGuiViewport* MainVp = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(MainVp->WorkPos);
            ImGui::SetNextWindowSize(MainVp->WorkSize);
            ImGui::SetNextWindowViewport(MainVp->ID);

            constexpr ImGuiWindowFlags HostFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
                ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBackground;

            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f, 0.0f});
            (void)ImGui::Begin("PlanaDevToolsDockHost", nullptr, HostFlags);
            ImGui::PopStyleVar(3);

            const ImGuiID DockspaceId = ImGui::GetID("PlanaDevToolsMainDockSpace");
            if (!DockLayoutBuilt && MainVp->WorkSize.x > 64.0f && MainVp->WorkSize.y > 64.0f) {
                SetupInitialDockLayout(DockspaceId, MainVp->WorkSize);
                DockLayoutBuilt = true;
            }
            ImGui::DockSpace(DockspaceId, ImVec2{0.0f, 0.0f}, ImGuiDockNodeFlags_None);
            ImGui::End();
        }

        DrawViewportWindow();
        DrawHierarchyWindow();
        DrawInspectorWindow();
        DrawTuningWindow();
        DrawDiagnosticsWindow();
        if (ContentBrowser != nullptr) {
            ContentBrowser->Draw(&Config.ShowContentBrowser);
        }
        DrawAiChatWindow(Config.ShowAiChat);
    }

    void DrawAiChatWindow(bool& Visible) {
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
        ChatPanel->Draw(Visible, Info);
    }

    // Runs before this frame's simulation: decides from the person's clicks whether the game gets their input.
    void UpdateViewportFocus(const platform::InputFrame& Input, const ImGuiIO& Io) {
        if (Input.Injected) {
            return;
        }
        const bool Clicked = Input.WasKeyPressed(platform::KeyCode::MouseLeft) ||
            Input.WasKeyPressed(platform::KeyCode::MouseRight) || Input.WasKeyPressed(platform::KeyCode::MouseMiddle);
        if (Clicked && ViewportImageHovered) {
            // The click goes on to the game (or locks the mouse, Runtime::UpdateMouseLock). A text box that had the
            // keyboard lets go of it in this frame's UI, so it does not take the focus back here.
            ViewportFocused = true;
            return;
        }
        // Esc (Stop) is also handled by the shortcut table in the UI frame; checking it here as well takes the focus
        // away before this frame's input goes to the game, so the game never sees that Esc. Its ui_cancel still has
        // Backspace and the gamepad.
        if (Input.WasKeyPressed(platform::KeyCode::Escape)) {
            ViewportFocused = false;
        }
        if (Clicked && !RuntimePtr->GetPlatform().IsMouseLocked()) {
            // With the mouse locked the pointer is hidden and stays in the viewport, so a click is the game's.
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
        if (Context != nullptr) {
            ImGui::SetCurrentContext(Context);
            const ImGuiIO& Io = ImGui::GetIO();
            UpdateViewportFocus(Frame.Input, Io);
            const bool ControlSaveChord = Io.KeyCtrl && ImGui::IsKeyDown(ImGuiKey_S);
            const bool SuppressSimInput = !ViewportFocused || Io.WantTextInput || ControlSaveChord;
            RuntimePtr->SetSimulationInputSuppressed(SuppressSimInput);
            RuntimePtr->SetFreeCameraEnabled(!SuppressSimInput);
        }
        // As an editor's scene view: until Play the view is the viewer camera's, kept apart from the scene.
        RuntimePtr->SetViewerCameraEnabled(CurrentPlayState() != DevToolsPlayState::Playing);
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

DevToolsSession::DevToolsSession()
    : Impl(std::make_unique<ImplState>()) {}

DevToolsSession::~DevToolsSession() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][DevTools] Exception during destructor Shutdown\n", stderr);
    }
}

bool DevToolsSession::Initialize(runtime::Runtime& TargetRuntime, const DevToolsConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }
    if (!TargetRuntime.IsInitialized() || TargetRuntime.GetRenderer() == nullptr) {
        PLANA_LOG_ERROR(DevTools, "DevToolsSession requires an initialized Runtime with GPU Renderer");
        return false;
    }

    Impl->RuntimePtr = &TargetRuntime;
    Impl->Config = Config;
    Impl->PlayedSinceOpen = true;
    Impl->PauseIfEditorStart();
    Impl->BuiltFrames = 0;
    Impl->SavedOperationsCount = 0;
    Impl->PendingInjectedKeyRelease.reset();
    Impl->ShowShortcuts = false;
    Impl->DirtyTuningDomains.clear();
    Impl->DockLayoutBuilt = false;

    const std::string DefaultPath = TargetRuntime.GetConfig().InitialScenePath.empty()
        ? "engine://scenes/untitled.scene.json"
        : TargetRuntime.GetConfig().InitialScenePath;
    Impl->SetScenePathText(DefaultPath);

    IMGUI_CHECKVERSION();
    Impl->Context = ImGui::CreateContext();
    ImGui::SetCurrentContext(Impl->Context);

    ImGuiIO& Io = ImGui::GetIO();
    Io.IniFilename = nullptr;
    if (Config.EnableDocking) {
        Io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    }
    Io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    Io.BackendRendererName = "plana_overlay2d_bindless";

    ApplyDevToolsTheme(ImGui::GetStyle());
    AddGlyphFont(Io, Config.GlyphFontPath);
    Impl->ChatPanel = std::make_unique<AiChatPanel>(
        TargetRuntime,
        Config.AiChatStateDirectory.empty() ? GetDefaultAiChatStateDirectory()
                                            : platform::Utf8ToPath(Config.AiChatStateDirectory),
        Config.ConnectAiChatAtStart
    );

    rhi::Device& Device = TargetRuntime.GetRenderer()->GetDevice();
    Impl->UiLinearSampler = Device.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .DebugName = "ImGuiLinearClampSampler",
        }
    );
    Impl->ContentBrowser =
        std::make_unique<ContentBrowserPanel>(TargetRuntime, Impl->UiLinearSampler, Config.ThumbnailRendererPath);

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
    // F11 is DevTools' Immersive key (ToggleImmersive), which sets full screen itself.
    Impl->Immersive = false;
    TargetRuntime.GetPlatform().SetFullScreenKeyEnabled(false);
    Impl->InputCallbackId = TargetRuntime.RegisterFrameHook(
        runtime::FrameHookPoint::BeforeTicks,
        [this](const runtime::FrameContext& Frame) {
            Impl->OnInputStage(Frame);
        }
    );
    Impl->RenderSyncCallbackId = TargetRuntime.RegisterFrameHook(
        runtime::FrameHookPoint::BeforeRender,
        [this](const runtime::FrameContext& Context) {
            Impl->OnRenderSyncStage(Context);
        }
    );

    Impl->Initialized = true;
    PLANA_LOG_INFO(DevTools, "Initialized Dear ImGui DevToolsSession (sdl3_window={})", Impl->Sdl3BackendInitialized);
    return true;
}

void DevToolsSession::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

    if (Impl->ChatPanel != nullptr) {
        Impl->ChatPanel->Shutdown();
        Impl->ChatPanel.reset();
    }
    Impl->ContentBrowser.reset();

    if (Impl->RuntimePtr != nullptr) {
        Impl->RuntimePtr->UnregisterFrameHook(Impl->InputCallbackId);
        Impl->RuntimePtr->UnregisterFrameHook(Impl->RenderSyncCallbackId);
        Impl->InputCallbackId = 0;
        Impl->RenderSyncCallbackId = 0;
        Impl->RuntimePtr->GetPlatform().SetNativeEventCallback(nullptr, nullptr);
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

bool DevToolsSession::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

void DevToolsSession::SelectEntity(world::EntityId Entity) noexcept {
    if (Impl) {
        Impl->SelectedEntity = Entity;
    }
}

world::EntityId DevToolsSession::GetSelectedEntity() const noexcept {
    return Impl ? Impl->SelectedEntity : world::EntityId{};
}

void DevToolsSession::SetScenePath(std::string_view LogicalOrPhysicalPath) noexcept {
    if (Impl) {
        Impl->SetScenePathText(LogicalOrPhysicalPath);
    }
}

std::string DevToolsSession::GetScenePath() const {
    return Impl ? std::string(Impl->ScenePathBuffer.data()) : std::string{};
}

std::vector<std::string> DevToolsSession::ListLoadableScenes() const {
    return Impl ? Impl->ListLoadableScenes() : std::vector<std::string>{};
}

core::Result<void> DevToolsSession::RequestSceneHandoff(std::string_view ScenePath) {
    if (!Impl) {
        return core::Fail(core::ErrorCode::Refused, "DevTools session is not initialized");
    }
    return Impl->RequestSceneHandoff(ScenePath);
}

std::vector<GameProjectScene> DevToolsSession::ListOtherProjectScenes() const {
    return Impl ? Impl->ListOtherProjectScenes() : std::vector<GameProjectScene>{};
}

core::Result<void> DevToolsSession::RequestSceneHandoff(std::string_view ScenePath, std::string_view GameModule) {
    if (!Impl) {
        return core::Fail(core::ErrorCode::Refused, "DevTools session is not initialized");
    }
    return Impl->RequestSceneHandoff(ScenePath, GameModule);
}

std::optional<platform::ProcessLaunchRequest> DevToolsSession::TakePendingHandoff() {
    if (!Impl) {
        return std::nullopt;
    }
    return std::exchange(Impl->PendingHandoff, std::nullopt);
}

core::Result<void> DevToolsSession::LoadScene(std::string_view LogicalOrPhysicalPath) {
    if (!Impl || !Impl->Initialized) {
        return core::Fail(core::ErrorCode::Refused, "DevTools session is not initialized");
    }
    return Impl->LoadSceneAndResetSelection(LogicalOrPhysicalPath);
}

void DevToolsSession::InjectSaveShortcutInput() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(DevToolsCommand::SaveScene).Chord);
    }
}

void DevToolsSession::InjectShortcutsWindowKey() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(DevToolsCommand::ShowShortcuts).Chord);
    }
}

void DevToolsSession::InjectStopKey() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(DevToolsCommand::StopPlay).Chord);
    }
}

DevToolsPlayState DevToolsSession::GetPlayState() const noexcept {
    if (!Impl || !Impl->Initialized) {
        return DevToolsPlayState::Editing;
    }
    return Impl->CurrentPlayState();
}

void DevToolsSession::FocusViewport() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->ViewportFocused = true;
    }
}

bool DevToolsSession::IsViewportFocused() const noexcept {
    return Impl && Impl->ViewportFocused;
}

bool DevToolsSession::IsUiMouseEnabled() const noexcept {
    if (!Impl || !Impl->Initialized) {
        return false;
    }
    ImGui::SetCurrentContext(Impl->ContextPtr());
    return (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_NoMouse) == 0;
}

void DevToolsSession::InjectReleaseViewportFocusKey() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(DevToolsCommand::ReleaseViewportFocus).Chord);
    }
}

void DevToolsSession::InjectImmersiveKey() noexcept {
    if (Impl && Impl->Initialized) {
        Impl->InjectKeyPress(FindShortcut(DevToolsCommand::ToggleImmersive).Chord);
    }
}

bool DevToolsSession::IsImmersive() const noexcept {
    return Impl && Impl->Immersive;
}

bool DevToolsSession::IsShortcutsWindowOpen() const noexcept {
    return Impl && Impl->ShowShortcuts;
}

std::vector<ShortcutInfo> DevToolsSession::ListShortcuts() const {
    if (!Impl || Impl->RuntimePtr == nullptr) {
        return {};
    }
    return CollectShortcuts(Impl->RuntimePtr->GetInputActionMap());
}

u64 DevToolsSession::GetBuiltFrames() const noexcept {
    return Impl ? Impl->BuiltFrames : 0ULL;
}

usize DevToolsSession::CountShownPrefabThumbnails() const noexcept {
    return (Impl && Impl->ContentBrowser != nullptr) ? Impl->ContentBrowser->CountShownThumbnails() : 0u;
}

void DevToolsSession::BringContentBrowserToFront() noexcept {
    if (Impl && Impl->ContentBrowser != nullptr) {
        Impl->ContentBrowser->BringToFront();
    }
}

bool DevToolsSession::IsContentBrowserShown() const noexcept {
    return Impl && Impl->ContentBrowser != nullptr && Impl->ContentBrowser->IsShowingContents();
}

bool DevToolsSession::IsAiChatConnected() const noexcept {
    return Impl && Impl->ChatPanel != nullptr && Impl->ChatPanel->IsConnected();
}

std::shared_ptr<agent::RebuildRestartSwitch> DevToolsSession::GetRebuildRestartSwitch() const {
    return (Impl && Impl->ChatPanel != nullptr) ? Impl->ChatPanel->GetRebuildRestartSwitch() : nullptr;
}

u64 DevToolsSession::GetSavedOperationsCount() const noexcept {
    return Impl ? Impl->SavedOperationsCount : 0ULL;
}

}  // namespace plana::devtools
