#include "plana/devtools/DevToolsApp.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "plana/agent/AgentIpcServer.h"
#include "plana/anim/AnimComponents.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/devtools/SceneHandoff.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/InputActionMap.h"
#include "plana/render/OverlayTypes.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningDomainRegistry.h"

namespace plana::devtools {

namespace {

constexpr ImTextureID EncodeBindlessTexId(u32 BindlessIndex) noexcept {
    if (BindlessIndex == rhi::Device::InvalidBindlessIndex) {
        return ImTextureID_Invalid;
    }
    return static_cast<ImTextureID>(BindlessIndex) + 1ULL;
}

constexpr u32 DecodeBindlessTexId(ImTextureID TexId) noexcept {
    if (TexId == ImTextureID_Invalid || TexId == 0ULL) {
        return rhi::Device::InvalidBindlessIndex;
    }
    return static_cast<u32>(TexId - 1ULL);
}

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

bool DrawReflectedStructFields(const core::TypeDescriptor& TypeDesc, void* RawInstance) {
    bool AnyEdited = false;

    for (const core::FieldDescriptor& Field : TypeDesc.Fields) {
        if (!core::HasFieldFlag(Field.Flags, core::FieldFlags::Inspectable)) {
            continue;
        }

        const bool IsEditable = core::HasFieldFlag(Field.Flags, core::FieldFlags::LiveTunable);
        ImGui::PushID(Field.JsonKey.c_str());
        ImGui::BeginDisabled(!IsEditable);
        const nlohmann::json CurrentVal = Field.ReadJson(RawInstance);
        std::string WriteError;

        switch (Field.Kind) {
            case core::FieldKind::Bool: {
                bool Val = CurrentVal.is_boolean() ? CurrentVal.get<bool>() : false;
                if (ImGui::Checkbox(Field.CppName.c_str(), &Val)) {
                    AnyEdited |= Field.WriteJson(RawInstance, Val, WriteError);
                }
                break;
            }
            case core::FieldKind::Int32:
            case core::FieldKind::Int64: {
                i64 Val = CurrentVal.is_number_integer() ? CurrentVal.get<i64>() : 0;
                int IntVal = static_cast<int>(Val);
                if (ImGui::DragInt(Field.CppName.c_str(), &IntVal, 1.0f)) {
                    AnyEdited |= Field.WriteJson(RawInstance, static_cast<i64>(IntVal), WriteError);
                }
                break;
            }
            case core::FieldKind::UInt32:
            case core::FieldKind::UInt64: {
                u64 Val = CurrentVal.is_number_unsigned() ? CurrentVal.get<u64>() : 0ULL;
                if (ImGui::InputScalar(Field.CppName.c_str(), ImGuiDataType_U64, &Val)) {
                    AnyEdited |= Field.WriteJson(RawInstance, Val, WriteError);
                }
                break;
            }
            case core::FieldKind::Float32: {
                f32 Val = CurrentVal.is_number() ? CurrentVal.get<f32>() : 0.0f;
                if (ImGui::DragFloat(Field.CppName.c_str(), &Val, 0.02f, 0.0f, 0.0f, "%.4f")) {
                    AnyEdited |= Field.WriteJson(RawInstance, Val, WriteError);
                }
                break;
            }
            case core::FieldKind::Float64: {
                f64 Val = CurrentVal.is_number() ? CurrentVal.get<f64>() : 0.0;
                if (ImGui::InputDouble(Field.CppName.c_str(), &Val, 0.05, 0.5, "%.4f")) {
                    AnyEdited |= Field.WriteJson(RawInstance, Val, WriteError);
                }
                break;
            }
            case core::FieldKind::String:
            case core::FieldKind::Uuid: {
                std::string Text = CurrentVal.is_string() ? CurrentVal.get<std::string>() : "";
                std::array<char, 256> Buffer{};
                const usize CopyLen = std::min(Text.size(), Buffer.size() - 1u);
                std::memcpy(Buffer.data(), Text.data(), CopyLen);
                if (ImGui::InputText(
                        Field.CppName.c_str(),
                        Buffer.data(),
                        Buffer.size(),
                        ImGuiInputTextFlags_EnterReturnsTrue
                    )) {
                    AnyEdited |= Field.WriteJson(RawInstance, std::string(Buffer.data()), WriteError);
                }
                break;
            }
            case core::FieldKind::Vec2: {
                std::array<f32, 2> Vec = {0.0f, 0.0f};
                if (CurrentVal.is_array() && CurrentVal.size() == 2) {
                    Vec[0] = CurrentVal[0].get<f32>();
                    Vec[1] = CurrentVal[1].get<f32>();
                }
                if (ImGui::DragFloat2(Field.CppName.c_str(), Vec.data(), 0.05f)) {
                    AnyEdited |= Field.WriteJson(RawInstance, nlohmann::json{Vec[0], Vec[1]}, WriteError);
                }
                break;
            }
            case core::FieldKind::Vec3: {
                std::array<f32, 3> Vec = {0.0f, 0.0f, 0.0f};
                if (CurrentVal.is_array() && CurrentVal.size() == 3) {
                    Vec[0] = CurrentVal[0].get<f32>();
                    Vec[1] = CurrentVal[1].get<f32>();
                    Vec[2] = CurrentVal[2].get<f32>();
                }
                const bool IsColorField = Field.JsonKey.find("color") != std::string::npos ||
                    Field.CppName.find("Color") != std::string::npos;
                const bool Changed = IsColorField ? ImGui::ColorEdit3(Field.CppName.c_str(), Vec.data())
                                                  : ImGui::DragFloat3(Field.CppName.c_str(), Vec.data(), 0.05f);
                if (Changed) {
                    AnyEdited |= Field.WriteJson(RawInstance, nlohmann::json{Vec[0], Vec[1], Vec[2]}, WriteError);
                }
                break;
            }
            case core::FieldKind::Vec4: {
                std::array<f32, 4> Vec = {1.0f, 1.0f, 1.0f, 1.0f};
                if (CurrentVal.is_array() && CurrentVal.size() == 4) {
                    for (usize Idx = 0; Idx < 4; ++Idx) {
                        Vec[Idx] = CurrentVal[Idx].get<f32>();
                    }
                }
                const bool IsColorField = Field.JsonKey.find("color") != std::string::npos ||
                    Field.CppName.find("Color") != std::string::npos;
                const bool Changed = IsColorField ? ImGui::ColorEdit4(Field.CppName.c_str(), Vec.data())
                                                  : ImGui::DragFloat4(Field.CppName.c_str(), Vec.data(), 0.05f);
                if (Changed) {
                    AnyEdited |=
                        Field.WriteJson(RawInstance, nlohmann::json{Vec[0], Vec[1], Vec[2], Vec[3]}, WriteError);
                }
                break;
            }
            case core::FieldKind::Quat: {
                core::Quat Rot{1.0f, 0.0f, 0.0f, 0.0f};
                if (CurrentVal.is_array() && CurrentVal.size() == 4) {
                    Rot.w = CurrentVal[0].get<f32>();
                    Rot.x = CurrentVal[1].get<f32>();
                    Rot.y = CurrentVal[2].get<f32>();
                    Rot.z = CurrentVal[3].get<f32>();
                }
                core::Vec3 EulerDeg = glm::degrees(glm::eulerAngles(glm::normalize(Rot)));
                std::array<f32, 3> RawEuler = {EulerDeg.x, EulerDeg.y, EulerDeg.z};
                const std::string Label = Field.CppName + " (Deg)";
                if (ImGui::DragFloat3(Label.c_str(), RawEuler.data(), 0.5f)) {
                    const core::Quat Updated =
                        glm::quat(glm::radians(core::Vec3{RawEuler[0], RawEuler[1], RawEuler[2]}));
                    AnyEdited |= Field.WriteJson(
                        RawInstance,
                        nlohmann::json{Updated.w, Updated.x, Updated.y, Updated.z},
                        WriteError
                    );
                }
                break;
            }
            case core::FieldKind::WorldPos64: {
                std::array<f64, 3> Coords = {0.0, 0.0, 0.0};
                if (CurrentVal.is_array() && CurrentVal.size() == 3) {
                    Coords[0] = CurrentVal[0].get<f64>();
                    Coords[1] = CurrentVal[1].get<f64>();
                    Coords[2] = CurrentVal[2].get<f64>();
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
                    AnyEdited |=
                        Field.WriteJson(RawInstance, nlohmann::json{Coords[0], Coords[1], Coords[2]}, WriteError);
                }
                break;
            }
            case core::FieldKind::Enum: {
                std::string CurrentName = CurrentVal.is_string() ? CurrentVal.get<std::string>() : "";
                if (ImGui::BeginCombo(Field.CppName.c_str(), CurrentName.c_str())) {
                    for (const core::EnumEntry& Opt : Field.EnumOptions) {
                        const bool Selected = (Opt.Name == CurrentName);
                        if (ImGui::Selectable(Opt.Name.c_str(), Selected)) {
                            AnyEdited |= Field.WriteJson(RawInstance, Opt.Name, WriteError);
                        }
                        if (Selected) {
                            ImGui::SetItemDefaultFocus();
                        }
                    }
                    ImGui::EndCombo();
                }
                break;
            }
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
    std::unordered_map<int, ManagedImGuiTexture> ManagedTextures;

    world::EntityId SelectedEntity{};
    bool InitialSelectionDone = false;
    std::array<char, 256> ScenePathBuffer{};
    std::string StatusBanner = "Ready";
    u64 BuiltFrames = 0;
    u64 SavedOperationsCount = 0;
    bool PendingInjectedSaveKeyRelease = false;

    std::unordered_set<std::string> DirtyTuningDomains;
    std::vector<world::SceneFieldEdit> PendingSceneEdits;
    std::unordered_set<std::string> PendingSceneEditKeys;
    std::string PendingEditsScenePath;
    // Scene list shown by "Scene > Load Scene"; refreshed each time the submenu opens instead of every frame.
    std::vector<std::string> LoadableScenes;
    // Scenes of other registered game projects (opened through handoff), refreshed with LoadableScenes.
    std::vector<GameProjectScene> OtherProjectScenes;
    // Scene picked while it needs another game module: shown in the "Open in its game" confirmation popup.
    std::string HandoffCandidateScene;
    std::string HandoffCandidateModule;
    bool OpenHandoffPopup = false;
    std::optional<platform::ProcessLaunchRequest> PendingHandoff;
    std::array<char, 256> LoadPathBuffer{};

    [[nodiscard]] std::string_view GetActiveGameModuleName() const noexcept {
        const gameplay::IGameModule* Module = (RuntimePtr != nullptr) ? RuntimePtr->GetGameModule() : nullptr;
        return (Module != nullptr) ? Module->GetName() : std::string_view{};
    }

    [[nodiscard]] std::string_view GetActiveProjectName() const noexcept {
        const gameplay::IGameModule* Module = (RuntimePtr != nullptr) ? RuntimePtr->GetGameModule() : nullptr;
        return (Module != nullptr) ? Module->GetProjectName() : std::string_view{};
    }

    [[nodiscard]] std::string ReadSceneRequiredModule(std::string_view ScenePath) const {
        std::string Text;
        if (RuntimePtr == nullptr || !RuntimePtr->GetVfs().ReadText(ScenePath, Text)) {
            return {};
        }
        const nlohmann::json Root = nlohmann::json::parse(Text, nullptr, false, true);
        if (Root.is_object() && Root.contains("required_game_module") && Root["required_game_module"].is_string()) {
            return Root["required_game_module"].get<std::string>();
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

    // Parsed project registry; a discarded value (with OutError) when it cannot be read.
    [[nodiscard]] nlohmann::json ReadProjectRegistry(std::string& OutError) const {
        const std::filesystem::path RegistryPath = ResolveProjectRegistryPath();
        std::ifstream Stream(RegistryPath);
        if (!Stream.is_open()) {
            OutError = std::format("project registry '{}' not found", RegistryPath.string());
            nlohmann::json Discarded(nlohmann::json::value_t::discarded);
            return Discarded;
        }
        return nlohmann::json::parse(Stream, nullptr, false, true);
    }

    // Scenes in other registered game projects' own content roots (this executable's project excluded).
    [[nodiscard]] std::vector<GameProjectScene> ListOtherProjectScenes() const {
        std::string Ignored;
        return ListRegisteredGameScenes(ReadProjectRegistry(Ignored), GetActiveProjectName());
    }

    // Executable path of the registered project providing GameModule; empty (with OutError) when none.
    [[nodiscard]] std::filesystem::path FindHandoffExecutable(
        std::string_view GameModule,
        std::string& OutError
    ) const {
        const std::filesystem::path RegistryPath = ResolveProjectRegistryPath();
        const nlohmann::json Registry = ReadProjectRegistry(OutError);
        if (Registry.is_discarded()) {
            return {};
        }
        const std::string Executable = FindProjectExecutableForGameModule(Registry, GameModule);
        if (Executable.empty()) {
            OutError = std::format("no registered game project provides game module '{}'", GameModule);
            return {};
        }
        std::filesystem::path ExePath = RegistryPath.parent_path() / Executable;
        if (!std::filesystem::exists(ExePath)) {
            OutError = std::format("'{}' is not built yet", ExePath.string());
            return {};
        }
        return ExePath;
    }

    bool RequestSceneHandoff(std::string_view ScenePath, std::string& OutError) {
        return RequestSceneHandoff(ScenePath, ReadSceneRequiredModule(ScenePath), OutError);
    }

    bool RequestSceneHandoff(std::string_view ScenePath, std::string_view Module, std::string& OutError) {
        if (RuntimePtr == nullptr) {
            OutError = "DevTools session is not attached to a Runtime";
            return false;
        }
        if (Module.empty() || Module == GetActiveGameModuleName()) {
            OutError = std::format("'{}' runs in this executable; no handoff needed", ScenePath);
            return false;
        }
        const std::filesystem::path ExePath = FindHandoffExecutable(Module, OutError);
        if (ExePath.empty()) {
            StatusBanner = std::format("Cannot reopen '{}': {}", ScenePath, OutError);
            return false;
        }
        PendingHandoff = platform::ProcessLaunchRequest{
            .ExecutablePath = ExePath.string(),
            .Arguments = BuildSceneHandoffArguments(RuntimePtr->GetConfig(), ScenePath),
        };
        PLANA_LOG_INFO(
            "DevTools",
            "Scene '{}' needs game module '{}': reopening DevTools in '{}'",
            ScenePath,
            Module,
            ExePath.filename().string()
        );
        StatusBanner = std::format("Reopening in {}...", ExePath.filename().string());
        RuntimePtr->GetPlatform().RequestQuit();
        return true;
    }

    // Picking a scene: same-project scenes load in place; scenes needing another game module ask first.
    void PickSceneFromMenu(const std::string& ScenePath) {
        std::string Module = ReadSceneRequiredModule(ScenePath);
        if (!Module.empty() && Module != GetActiveGameModuleName()) {
            HandoffCandidateScene = ScenePath;
            HandoffCandidateModule = std::move(Module);
            OpenHandoffPopup = true;
            return;
        }
        std::string Error;
        (void)LoadSceneAndResetSelection(ScenePath, Error);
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
        std::string LookupError;
        const std::filesystem::path ExePath = FindHandoffExecutable(HandoffCandidateModule, LookupError);
        ImGui::Spacing();
        if (ExePath.empty()) {
            ImGui::TextColored(ImVec4{1.0f, 0.45f, 0.35f, 1.0f}, "Cannot reopen: %s", LookupError.c_str());
        } else {
            const std::string ExeName = ExePath.filename().string();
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
                std::string Error;
                (void)RequestSceneHandoff(HandoffCandidateScene, HandoffCandidateModule, Error);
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
        const usize CopyLen = std::min(PathText.size(), ScenePathBuffer.size() - 1u);
        if (CopyLen > 0) {
            std::memcpy(ScenePathBuffer.data(), PathText.data(), CopyLen);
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

    bool LoadSceneAndResetSelection(std::string_view Path, std::string& OutError) {
        if (RuntimePtr == nullptr) {
            OutError = "DevTools session is not attached to a Runtime";
            return false;
        }
        const std::string PathCopy(Path);
        if (PathCopy.empty()) {
            OutError = "Scene path is empty";
            StatusBanner = std::format("Load failed: {}", OutError);
            return false;
        }
        if (!RuntimePtr->LoadScene(PathCopy, OutError)) {
            StatusBanner = std::format("Load failed: {}", OutError);
            return false;
        }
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
        return true;
    }

    // Remembers which reflected fields the user changed so Save writes only those (Patch-Back), not the
    // whole live world.
    void RecordSceneFieldEdits(
        const core::Uuid& EntityUuid,
        const std::string& ComponentName,
        const nlohmann::json& Before,
        const nlohmann::json& After
    ) {
        if (RuntimePtr == nullptr || !After.is_object()) {
            return;
        }
        const std::string& LoadedPath = RuntimePtr->GetLoadedScenePath();
        if (PendingEditsScenePath != LoadedPath) {
            PendingSceneEdits.clear();
            PendingSceneEditKeys.clear();
            PendingEditsScenePath = LoadedPath;
        }
        for (const auto& [FieldName, Value] : After.items()) {
            if (Before.is_object() && Before.contains(FieldName) && Before[FieldName] == Value) {
                continue;
            }
            const std::string Key = std::format("{}/{}/{}", EntityUuid.ToString(), ComponentName, FieldName);
            if (PendingSceneEditKeys.insert(Key).second) {
                PendingSceneEdits.push_back(
                    world::SceneFieldEdit{
                        .EntityUuid = EntityUuid,
                        .Component = ComponentName,
                        .Field = FieldName,
                    }
                );
            }
        }
    }

    // Saves only authored changes, never values the simulation moved (AGENTS.md rule `devtools-view-agents-edit`):
    // Runtime::SaveScene writes the loaded scene file with the agent's recorded changes (a copy of it for Save As to
    // another path), then the fields edited in the Inspector are patched in. Nothing is written when the loaded file
    // has no changes.
    bool SaveSceneOrEdits(bool& OutSceneWritten, std::string& OutError) {
        OutSceneWritten = false;
        const std::string Path(ScenePathBuffer.data());
        const std::string& LoadedPath = RuntimePtr->GetLoadedScenePath();
        const bool SameFile = !Path.empty() && Path == LoadedPath && RuntimePtr->GetVfs().Exists(Path);
        const bool HasAgentEdits = !RuntimePtr->GetSceneEdits().IsEmpty();
        const bool HasInspectorEdits = PendingEditsScenePath == LoadedPath && !PendingSceneEdits.empty();
        if (!SameFile || HasAgentEdits) {
            if (!RuntimePtr->SaveScene(Path, OutError)) {
                return false;
            }
            OutSceneWritten = true;
        }
        if (HasInspectorEdits) {
            if (!RuntimePtr->PatchScene(Path, PendingSceneEdits, OutError)) {
                return false;
            }
            OutSceneWritten = true;
        }
        PendingSceneEdits.clear();
        PendingSceneEditKeys.clear();
        return true;
    }

    // F10 / Simulation > Step 1 Tick: freezes a running simulation, then advances one fixed tick per press.
    void StepOneTick() {
        if (!RuntimePtr->IsSimulationPaused()) {
            RuntimePtr->SetSimulationPaused(true);
            return;
        }
        RuntimePtr->RequestSimulationStep(1);
    }

    bool SaveSceneAndModifiedTuning() {
        if (RuntimePtr == nullptr) {
            return false;
        }
        std::string Error;
        bool SceneWritten = false;
        if (!SaveSceneOrEdits(SceneWritten, Error)) {
            StatusBanner = std::format("Save failed: {}", Error);
            return false;
        }

        u32 SavedTuningCount = 0;
        for (const world::TuningDomainEntry& Entry : RuntimePtr->GetTuningRegistry().GetEntries()) {
            if (!DirtyTuningDomains.contains(Entry.Name) || Entry.ConfigPath.empty()) {
                continue;
            }
            std::string TuningError;
            bool SavedOk = false;
            if (Entry.Name == "engine") {
                SavedOk = RuntimePtr->SaveTuning(Entry.ConfigPath, TuningError);
            } else if (Entry.SaveToFileFn) {
                SavedOk = Entry.SaveToFileFn(RuntimePtr->GetVfs(), Entry.ConfigPath, TuningError);
            }
            if (SavedOk) {
                DirtyTuningDomains.erase(Entry.Name);
                ++SavedTuningCount;
            } else if (Error.empty()) {
                Error = std::format("{} ({})", Entry.Name, TuningError);
            }
        }

        ++SavedOperationsCount;
        const std::string SceneText = SceneWritten ? std::format("Saved '{}'", ScenePathBuffer.data())
                                                   : std::format("Scene '{}' unchanged", ScenePathBuffer.data());
        if (!Error.empty()) {
            StatusBanner = std::format("{} (tuning warning: {})", SceneText, Error);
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
        rhi::Device& Dev = RuntimePtr->GetRenderer()->GetDevice();
        if (Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
            Dev.UnregisterBindlessTexture(Entry.BindlessIndex);
            Entry.BindlessIndex = rhi::Device::InvalidBindlessIndex;
        }
        if (Entry.GpuTexture.IsValid()) {
            Dev.DestroyTexture(Entry.GpuTexture);
            Entry.GpuTexture = {};
        }
    }

    void SyncImGuiTextures(const ImDrawData* DrawData) {
        if (DrawData == nullptr || DrawData->Textures == nullptr || RuntimePtr == nullptr ||
            RuntimePtr->GetRenderer() == nullptr) {
            return;
        }

        rhi::Device& Dev = RuntimePtr->GetRenderer()->GetDevice();
        for (ImTextureData* TexData : *DrawData->Textures) {
            if (TexData == nullptr || TexData->Status == ImTextureStatus_OK ||
                TexData->Status == ImTextureStatus_Destroyed) {
                continue;
            }

            ManagedImGuiTexture& Slot = ManagedTextures[TexData->UniqueID];
            if (TexData->Status == ImTextureStatus_WantDestroy) {
                DestroyManagedTexture(Slot);
                ManagedTextures.erase(TexData->UniqueID);
                TexData->SetTexID(ImTextureID_Invalid);
                TexData->SetStatus(ImTextureStatus_Destroyed);
                continue;
            }

            if (TexData->Status == ImTextureStatus_WantCreate || TexData->Status == ImTextureStatus_WantUpdates) {
                DestroyManagedTexture(Slot);
                TexData->SetTexID(ImTextureID_Invalid);

                const auto Width = static_cast<u32>(std::max(1, TexData->Width));
                const auto Height = static_cast<u32>(std::max(1, TexData->Height));
                std::vector<u8> RgbaBytes;
                const void* UploadPtr = TexData->GetPixels();
                auto UploadSize = static_cast<usize>(TexData->GetSizeInBytes());

                if (TexData->BytesPerPixel == 1) {
                    const auto* AlphaSrc = static_cast<const u8*>(TexData->GetPixels());
                    const usize Count = static_cast<usize>(Width) * Height;
                    RgbaBytes.resize(Count * 4u);
                    for (usize Idx = 0; Idx < Count; ++Idx) {
                        RgbaBytes[Idx * 4u + 0u] = 255u;
                        RgbaBytes[Idx * 4u + 1u] = 255u;
                        RgbaBytes[Idx * 4u + 2u] = 255u;
                        RgbaBytes[Idx * 4u + 3u] = AlphaSrc[Idx];
                    }
                    UploadPtr = RgbaBytes.data();
                    UploadSize = RgbaBytes.size();
                }

                Slot.GpuTexture = Dev.CreateTexture(
                    rhi::TextureDesc{
                        .Width = Width,
                        .Height = Height,
                        .PixelFormat = rhi::Format::RGBA8Unorm,
                        .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                        .DebugName = "ImGuiDynamicFontAtlas",
                    }
                );
                if (Slot.GpuTexture.IsValid() &&
                    Dev.UploadTextureData(Slot.GpuTexture, UploadPtr, UploadSize, rhi::ResourceState::ShaderRead)) {
                    Slot.BindlessIndex = Dev.RegisterBindlessTexture(Slot.GpuTexture, UiLinearSampler);
                    TexData->SetTexID(EncodeBindlessTexId(Slot.BindlessIndex));
                    TexData->SetStatus(ImTextureStatus_OK);
                }
            }
        }
    }

    render::OverlayDrawList BuildOverlayDrawList(const ImDrawData* DrawData) {
        render::OverlayDrawList Out{};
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

        const ImVec2 ClipOff = DrawData->DisplayPos;
        const ImVec2 ClipScale = DrawData->FramebufferScale;

        for (int ListIdx = 0; ListIdx < DrawData->CmdListsCount; ++ListIdx) {
            const ImDrawList* CmdList = DrawData->CmdLists[ListIdx];
            const auto GlobalVtxBase = static_cast<i32>(Out.Vertices.size());
            const auto GlobalIdxBase = static_cast<u32>(Out.Indices.size());

            for (int VIdx = 0; VIdx < CmdList->VtxBuffer.Size; ++VIdx) {
                const ImDrawVert& Src = CmdList->VtxBuffer[VIdx];
                Out.Vertices.push_back(
                    render::OverlayVertex{
                        .Position = core::Vec2{Src.pos.x - ClipOff.x, Src.pos.y - ClipOff.y},
                        .Uv = core::Vec2{Src.uv.x, Src.uv.y},
                        .ColorRgba8 = Src.col,
                    }
                );
            }

            for (int IIdx = 0; IIdx < CmdList->IdxBuffer.Size; ++IIdx) {
                Out.Indices.push_back(static_cast<u32>(CmdList->IdxBuffer[IIdx]));
            }

            for (int CIdx = 0; CIdx < CmdList->CmdBuffer.Size; ++CIdx) {
                const ImDrawCmd& SrcCmd = CmdList->CmdBuffer[CIdx];
                if (SrcCmd.UserCallback != nullptr) {
                    continue;
                }

                const ImVec2 ClipMin{
                    (SrcCmd.ClipRect.x - ClipOff.x) * ClipScale.x,
                    (SrcCmd.ClipRect.y - ClipOff.y) * ClipScale.y
                };
                const ImVec2 ClipMax{
                    (SrcCmd.ClipRect.z - ClipOff.x) * ClipScale.x,
                    (SrcCmd.ClipRect.w - ClipOff.y) * ClipScale.y
                };

                const i32 ScissorX = std::max(0, static_cast<i32>(std::floor(ClipMin.x)));
                const i32 ScissorY = std::max(0, static_cast<i32>(std::floor(ClipMin.y)));
                const i32 ScissorRight = std::min(FbWidth, static_cast<i32>(std::ceil(ClipMax.x)));
                const i32 ScissorBottom = std::min(FbHeight, static_cast<i32>(std::ceil(ClipMax.y)));

                if (ScissorRight <= ScissorX || ScissorBottom <= ScissorY) {
                    continue;
                }

                Out.Commands.push_back(
                    render::OverlayDrawCmd{
                        .FirstIndex = GlobalIdxBase + SrcCmd.IdxOffset,
                        .IndexCount = SrcCmd.ElemCount,
                        .VertexOffset = GlobalVtxBase + static_cast<i32>(SrcCmd.VtxOffset),
                        .ScissorX = ScissorX,
                        .ScissorY = ScissorY,
                        .ScissorWidth = static_cast<u32>(ScissorRight - ScissorX),
                        .ScissorHeight = static_cast<u32>(ScissorBottom - ScissorY),
                        .BindlessTextureIndex = DecodeBindlessTexId(SrcCmd.GetTexID()),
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
                HandoffCandidateModule = Other.GameModule;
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

    void DrawMainMenuBar() {
        if (!ImGui::BeginMainMenuBar()) {
            return;
        }

        if (ImGui::BeginMenu("Scene")) {
            if (ImGui::MenuItem("New Empty Scene")) {
                RuntimePtr->ClearWorldScene("empty");
                SetScenePathText("engine://scenes/untitled.scene.json");
                StatusBanner = "Created new empty scene";
                SelectedEntity = {};
                InitialSelectionDone = false;
            }
            DrawLoadSceneMenu();
            ImGui::Separator();
            ImGui::InputText("Save Path", ScenePathBuffer.data(), ScenePathBuffer.size());
            if (ImGui::MenuItem("Save Scene", "Ctrl+S")) {
                (void)SaveSceneAndModifiedTuning();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Simulation")) {
            const bool Paused = RuntimePtr->IsSimulationPaused();
            if (ImGui::MenuItem(Paused ? "Resume" : "Pause", "F9")) {
                RuntimePtr->SetSimulationPaused(!Paused);
            }
            // Pauses first when running, so the first press freezes the frame and later presses advance it.
            if (ImGui::MenuItem("Step 1 Tick", "F10")) {
                StepOneTick();
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Panels")) {
            ImGui::MenuItem("Scene Hierarchy", nullptr, &Config.ShowSceneHierarchy);
            ImGui::MenuItem("Inspector", nullptr, &Config.ShowInspector);
            ImGui::MenuItem("Tuning & PostFX", nullptr, &Config.ShowTuning);
            ImGui::MenuItem("Diagnostics & RenderGraph", nullptr, &Config.ShowDiagnostics);
            ImGui::EndMenu();
        }

        ImGui::Separator();
        ImGui::TextDisabled(
            "%s | Tick %llu",
            StatusBanner.c_str(),
            static_cast<unsigned long long>(RuntimePtr->GetStats().SimTicksExecuted)
        );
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
        ImGuiID BottomId = ImGui::DockBuilderSplitNode(MainId, ImGuiDir_Down, 0.26f, nullptr, &MainId);
        ImGuiID RightBottomId = ImGui::DockBuilderSplitNode(RightId, ImGuiDir_Down, 0.46f, nullptr, &RightId);

        ImGui::DockBuilderDockWindow("Scene Hierarchy", LeftId);
        ImGui::DockBuilderDockWindow("3D Viewport", MainId);
        ImGui::DockBuilderDockWindow("Inspector", RightId);
        ImGui::DockBuilderDockWindow("Tuning & PostFX", RightBottomId);
        ImGui::DockBuilderDockWindow("Diagnostics & RenderGraph", BottomId);
        ImGui::DockBuilderFinish(DockspaceId);
    }

    void DrawViewportWindow() {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f, 0.0f});
        const bool Open = ImGui::Begin("3D Viewport");
        ImGui::PopStyleVar();

        if (Open && RuntimePtr->GetRenderer() != nullptr) {
            render::Renderer& Ren = *RuntimePtr->GetRenderer();
            const ImVec2 Avail = ImGui::GetContentRegionAvail();
            const u32 PanelW = static_cast<u32>(std::max(64.0f, Avail.x));
            const u32 PanelH = static_cast<u32>(std::max(64.0f, Avail.y));
            Ren.SetViewportSize(PanelW, PanelH);

            const u32 ViewBindless = Ren.GetViewportBindlessTextureIndex();
            if (ViewBindless != rhi::Device::InvalidBindlessIndex) {
                ImGui::Image(
                    EncodeBindlessTexId(ViewBindless),
                    ImVec2{static_cast<f32>(PanelW), static_cast<f32>(PanelH)}
                );
            }

            const ImGuiIO& Io = ImGui::GetIO();
            const bool KeyboardCapturedByWidget = Io.WantTextInput || Io.WantCaptureKeyboard;
            const bool Hovered = ImGui::IsItemHovered();
            const bool RightDown = ImGui::IsMouseDown(ImGuiMouseButton_Right);
            RuntimePtr->SetFreeCameraEnabled(
                !KeyboardCapturedByWidget && (Hovered || (ImGui::IsWindowFocused() && RightDown))
            );
        } else {
            RuntimePtr->SetFreeCameraEnabled(false);
        }

        ImGui::End();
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

            for (const world::EntityId Ent : Entities) {
                const auto* NameComp = WorldRef.TryGet<world::NameComponent>(Ent);
                const std::string Display = (NameComp != nullptr && !NameComp->Name.empty())
                    ? std::format("{} [{}]", NameComp->Name, Ent.Index)
                    : std::format("Entity #{}", Ent.Index);
                const bool IsSel = (Ent == SelectedEntity);
                if (ImGui::Selectable(Display.c_str(), IsSel)) {
                    SelectedEntity = IsSel ? world::EntityId{} : Ent;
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

            const core::Uuid EntUuid = WorldRef.GetUuid(SelectedEntity);
            ImGui::Text("Entity #%u (gen %u)", SelectedEntity.Index, SelectedEntity.Generation);
            ImGui::TextDisabled("UUID: %s", EntUuid.ToString().c_str());
            ImGui::Separator();

            const std::vector<const core::TypeDescriptor*> Registered = WorldRef.GetRegisteredComponents();

            for (const core::TypeDescriptor* CompDesc : Registered) {
                world::IComponentPool* Pool = WorldRef.FindPoolByName(CompDesc->Name);
                if (Pool == nullptr || !Pool->Contains(SelectedEntity)) {
                    continue;
                }

                ImGui::PushID(CompDesc->Name.c_str());
                if (ImGui::CollapsingHeader(CompDesc->Name.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                    void* RawComp = Pool->GetRaw(SelectedEntity);
                    if (RawComp != nullptr) {
                        nlohmann::json Before;
                        const bool HasBefore = Pool->SerializeEntityJson(SelectedEntity, Before);
                        if (DrawReflectedStructFields(*CompDesc, RawComp) && HasBefore) {
                            nlohmann::json After;
                            if (Pool->SerializeEntityJson(SelectedEntity, After)) {
                                RecordSceneFieldEdits(EntUuid, CompDesc->Name, Before, After);
                            }
                        }
                    }
                }
                ImGui::PopID();
            }
        }
        ImGui::End();
    }

    void DrawTuningWindow() {
        if (!Config.ShowTuning) {
            return;
        }
        if (ImGui::Begin("Tuning & PostFX", &Config.ShowTuning)) {
            for (const world::TuningDomainEntry& Entry : RuntimePtr->GetTuningRegistry().GetEntries()) {
                if (Entry.ProfileTypeDescriptor == nullptr || !Entry.EditProfileFn) {
                    continue;
                }
                const char* HeaderLabel = Entry.DisplayName.empty() ? Entry.Name.c_str() : Entry.DisplayName.c_str();
                const ImGuiTreeNodeFlags Flags =
                    Entry.DefaultExpanded ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None;
                if (!ImGui::CollapsingHeader(HeaderLabel, Flags)) {
                    continue;
                }
                ImGui::PushID(Entry.Name.c_str());
                if (Entry.ListProfileNamesFn) {
                    const std::vector<std::string> ProfileNames = Entry.ListProfileNamesFn();
                    for (const std::string& ProfileName : ProfileNames) {
                        if (ImGui::TreeNode(ProfileName.c_str())) {
                            if (Entry.EditProfileFn(ProfileName, [&](void* MutablePtr) {
                                    return DrawReflectedStructFields(*Entry.ProfileTypeDescriptor, MutablePtr);
                                })) {
                                DirtyTuningDomains.insert(Entry.Name);
                            }
                            ImGui::TreePop();
                        }
                    }
                } else {
                    if (Entry.EditProfileFn("", [&](void* MutablePtr) {
                            return DrawReflectedStructFields(*Entry.ProfileTypeDescriptor, MutablePtr);
                        })) {
                        DirtyTuningDomains.insert(Entry.Name);
                    }
                }
                if (!Entry.ConfigPath.empty() && (Entry.Name == "engine" || Entry.SaveToFileFn)) {
                    const std::string SaveLabel = std::format("Save {}", Entry.ConfigPath);
                    if (ImGui::Button(SaveLabel.c_str())) {
                        std::string Error;
                        const bool SavedOk = (Entry.Name == "engine")
                            ? RuntimePtr->SaveTuning(Entry.ConfigPath, Error)
                            : Entry.SaveToFileFn(RuntimePtr->GetVfs(), Entry.ConfigPath, Error);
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
                "CPU Wall: %.2f ms (%.1f FPS) | Avg: %.2f ms | Hot-Reloads: %llu",
                RStats.LastFrameTimeMs,
                Fps,
                RStats.AvgFrameTimeMs,
                static_cast<unsigned long long>(RStats.HotReloadEventsApplied)
            );

            if (RuntimePtr->GetRenderer() != nullptr) {
                const render::Renderer& Ren = *RuntimePtr->GetRenderer();
                const render::RenderFrameStats& FStats = Ren.GetLastFrameStats();
                const rhi::Device& Dev = Ren.GetDevice();
                ImGui::Text(
                    "GPU Frame: %.2f ms | Draws: %u | Instances: %u | Tris: %u | CSM Cascades: %u",
                    FStats.GpuFrameTimeMs,
                    FStats.DrawCalls,
                    FStats.InstancesSubmitted,
                    FStats.TrianglesSubmitted,
                    FStats.ShadowCascadesRendered
                );
                ImGui::Text(
                    "RHI Pending Deletions: %u | Free Bindless Tex Slots: %u | Async Jobs: %u",
                    Dev.GetPendingDeletionCount(),
                    Dev.GetFreeBindlessTextureSlotCount(),
                    RuntimePtr->GetAssetManager().GetPendingAsyncCount()
                );

                const physics::PhysicsWorld& PhysRef = RuntimePtr->GetPhysics();
                ImGui::Text(
                    "Input Context: %s | Jolt Bodies: %u active / %u total | Contacts: %zu",
                    RuntimePtr->GetInputActions().GetActiveContext().c_str(),
                    PhysRef.GetActiveBodyCount(),
                    PhysRef.GetTotalBodyCount(),
                    PhysRef.GetLastStepContacts().size()
                );

                RuntimePtr->GetWorld().EachDeterministic<physics::CharacterControllerComponent>(
                    [&](world::EntityId CharEnt, const physics::CharacterControllerComponent& Char) {
                        ImGui::Text(
                            "Character #%u : State=%s | HorizSpeed=%.2f m/s | Grounded=%s",
                            CharEnt.Index,
                            physics::CharacterMovementStateToString(Char.State),
                            Char.HorizontalSpeedMps,
                            Char.IsGrounded ? "Yes" : "No"
                        );
                    }
                );

                if (ImGui::CollapsingHeader(
                        "GPU Pass Timings (Vulkan 1.3 Timestamps)",
                        ImGuiTreeNodeFlags_DefaultOpen
                    )) {
                    for (const rhi::GpuPassTiming& Pass : Dev.GetLastGpuPassTimings()) {
                        ImGui::BulletText("%-28s : %.3f ms", Pass.Name.c_str(), Pass.DurationMs);
                    }
                }
            }
        }
        ImGui::End();
    }

    void OnRenderSyncStage(const runtime::FrameContext& FrameCtx) {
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
            Io.DeltaTime = static_cast<f32>(std::max(1.0 / 240.0, FrameCtx.FrameDeltaSeconds));
        }

        ImGui::NewFrame();

        if (!Io.WantTextInput && Io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
            (void)SaveSceneAndModifiedTuning();
        }
        if (!Io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F9, false)) {
            RuntimePtr->SetSimulationPaused(!RuntimePtr->IsSimulationPaused());
        }
        if (!Io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F10, true)) {
            StepOneTick();
        }
        if (PendingInjectedSaveKeyRelease) {
            Io.AddKeyEvent(ImGuiKey_S, false);
            Io.AddKeyEvent(ImGuiMod_Ctrl, false);
            PendingInjectedSaveKeyRelease = false;
        }

        DrawMainMenuBar();
        DrawSceneHandoffPopup();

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

        world::World& WorldRef = RuntimePtr->GetWorld();
        const u64 SelectedPacked = WorldRef.IsAlive(SelectedEntity) ? SelectedEntity.Pack64() : 0ULL;
        RuntimePtr->GetRenderer()->SetSelectedEntityId(SelectedPacked);

        ImGui::Render();
        const ImDrawData* DrawData = ImGui::GetDrawData();
        SyncImGuiTextures(DrawData);
        RuntimePtr->GetRenderer()->SetOverlayDrawList(BuildOverlayDrawList(DrawData));
        ++BuiltFrames;
    }

    void OnInputStage() {
        if (!Initialized || RuntimePtr == nullptr) {
            return;
        }
        if (Context != nullptr) {
            ImGui::SetCurrentContext(Context);
            const ImGuiIO& Io = ImGui::GetIO();
            const bool CtrlSaveChord = Io.KeyCtrl && ImGui::IsKeyDown(ImGuiKey_S);
            const bool SuppressSimInput = Io.WantTextInput || Io.WantCaptureKeyboard || CtrlSaveChord;
            RuntimePtr->SetSimulationInputSuppressed(SuppressSimInput);
            if (SuppressSimInput) {
                RuntimePtr->SetFreeCameraEnabled(false);
            }
        }
        world::World& WorldRef = RuntimePtr->GetWorld();
        if (!WorldRef.IsAlive(SelectedEntity)) {
            return;
        }
        const bool HasRenderableMesh = (WorldRef.TryGet<world::StaticMeshComponent>(SelectedEntity) != nullptr) ||
            (WorldRef.TryGet<anim::SkeletalMeshComponent>(SelectedEntity) != nullptr);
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
        PLANA_LOG_ERROR("DevTools", "DevToolsSession requires an initialized Runtime with GPU Renderer");
        return false;
    }

    Impl->RuntimePtr = &TargetRuntime;
    Impl->Config = Config;
    Impl->BuiltFrames = 0;
    Impl->SavedOperationsCount = 0;
    Impl->PendingInjectedSaveKeyRelease = false;
    Impl->DirtyTuningDomains.clear();
    Impl->PendingSceneEdits.clear();
    Impl->PendingSceneEditKeys.clear();
    Impl->PendingEditsScenePath.clear();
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

    rhi::Device& Dev = TargetRuntime.GetRenderer()->GetDevice();
    Impl->UiLinearSampler = Dev.CreateSampler(
        rhi::SamplerDesc{
            .LinearFilter = true,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .DebugName = "ImGuiLinearClampSampler",
        }
    );

    void* NativeWindow = TargetRuntime.GetPlatform().GetNativeWindowHandle();
    if (NativeWindow != nullptr) {
        if (!ImGui_ImplSDL3_InitForVulkan(static_cast<SDL_Window*>(NativeWindow))) {
            if (Impl->UiLinearSampler.IsValid()) {
                Dev.DestroySampler(Impl->UiLinearSampler);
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
    Impl->InputCallbackId = TargetRuntime.RegisterStageCallback(
        runtime::FrameStage::Input,
        [this](const runtime::FrameContext&, core::JobSystem&, core::LinearAllocator&) {
            Impl->OnInputStage();
        }
    );
    Impl->RenderSyncCallbackId = TargetRuntime.RegisterStageCallback(
        runtime::FrameStage::RenderSync,
        [this](const runtime::FrameContext& Ctx, core::JobSystem&, core::LinearAllocator&) {
            Impl->OnRenderSyncStage(Ctx);
        }
    );

    Impl->Initialized = true;
    PLANA_LOG_INFO("DevTools", "Initialized Dear ImGui DevToolsSession (sdl3_window={})", Impl->Sdl3BackendInitialized);
    return true;
}

void DevToolsSession::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }

    if (Impl->RuntimePtr != nullptr) {
        Impl->RuntimePtr->UnregisterStageCallback(runtime::FrameStage::Input, Impl->InputCallbackId);
        Impl->RuntimePtr->UnregisterStageCallback(runtime::FrameStage::RenderSync, Impl->RenderSyncCallbackId);
        Impl->InputCallbackId = 0;
        Impl->RenderSyncCallbackId = 0;
        Impl->RuntimePtr->GetPlatform().SetNativeEventCallback(nullptr, nullptr);
        Impl->RuntimePtr->SetFreeCameraEnabled(true);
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
        ImGuiContext* PrevCtx = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(Impl->Context);
        if (Impl->Sdl3BackendInitialized) {
            ImGui_ImplSDL3_Shutdown();
            Impl->Sdl3BackendInitialized = false;
        }
        ImGui::DestroyContext(Impl->Context);
        if (PrevCtx != nullptr && PrevCtx != Impl->Context) {
            ImGui::SetCurrentContext(PrevCtx);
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

bool DevToolsSession::RequestSceneHandoff(std::string_view ScenePath, std::string& OutError) {
    if (!Impl) {
        OutError = "DevTools session is not initialized";
        return false;
    }
    return Impl->RequestSceneHandoff(ScenePath, OutError);
}

std::vector<GameProjectScene> DevToolsSession::ListOtherProjectScenes() const {
    return Impl ? Impl->ListOtherProjectScenes() : std::vector<GameProjectScene>{};
}

bool DevToolsSession::RequestSceneHandoff(
    std::string_view ScenePath,
    std::string_view GameModule,
    std::string& OutError
) {
    if (!Impl) {
        OutError = "DevTools session is not initialized";
        return false;
    }
    return Impl->RequestSceneHandoff(ScenePath, GameModule, OutError);
}

std::optional<platform::ProcessLaunchRequest> DevToolsSession::TakePendingHandoff() {
    if (!Impl) {
        return std::nullopt;
    }
    return std::exchange(Impl->PendingHandoff, std::nullopt);
}

bool DevToolsSession::LoadScene(std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    if (!Impl || !Impl->Initialized) {
        OutError = "DevTools session is not initialized";
        return false;
    }
    return Impl->LoadSceneAndResetSelection(LogicalOrPhysicalPath, OutError);
}

void DevToolsSession::InjectSaveShortcutInput() noexcept {
    if (!Impl || !Impl->Initialized || Impl->Context == nullptr) {
        return;
    }
    ImGuiContext* PrevCtx = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(Impl->Context);
    ImGuiIO& Io = ImGui::GetIO();
    Io.AddKeyEvent(ImGuiMod_Ctrl, true);
    Io.AddKeyEvent(ImGuiKey_S, true);
    Impl->PendingInjectedSaveKeyRelease = true;
    if (PrevCtx != nullptr && PrevCtx != Impl->Context) {
        ImGui::SetCurrentContext(PrevCtx);
    }
}

u64 DevToolsSession::GetBuiltFrames() const noexcept {
    return Impl ? Impl->BuiltFrames : 0ULL;
}

u64 DevToolsSession::GetSavedOperationsCount() const noexcept {
    return Impl ? Impl->SavedOperationsCount : 0ULL;
}

int RunStandaloneDevTools(std::span<const std::string_view> Args, gameplay::IGameModule* GameModule) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-devtools";
    Config.Mode = runtime::RuntimeMode::Window;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.Window.Title = "PlanaEngine DevTools";
    Config.Window.Width = 1600;
    Config.Window.Height = 900;
    Config.Window.Maximized = true;
    // DevTools opens on an empty world; pick a scene from "Scene > Load Scene" or pass --scene.
    Config.InitialScenePath.clear();
    Config.GameModule = GameModule;

    for (usize Idx = 0; Idx < Args.size(); ++Idx) {
        const std::string_view Arg = Args[Idx];
        if ((Arg == "-h" || Arg == "--help")) {
            std::cout << "Usage: plana_devtools [--scene <PATH>] [--content-root <DIR>] [--frames <N>] "
                         "[--agent-port <PORT>] [--headless]\n"
                         "Starts on an empty scene unless --scene is given.\n";
            return 0;
        }
        if (Arg == "--headless") {
            Config.Mode = runtime::RuntimeMode::Headless;
        } else if (Arg == "--scene" && Idx + 1 < Args.size()) {
            const std::string_view Val = Args[++Idx];
            if (Val == "sandbox") {
                Config.InitialScenePath = "engine://scenes/default_sandbox.scene.json";
            } else if (Val == "empty") {
                Config.InitialScenePath.clear();
            } else {
                Config.InitialScenePath = std::string(Val);
            }
        } else if (Arg == "--content-root" && Idx + 1 < Args.size()) {
            Config.ContentRootDirectory = std::string(Args[++Idx]);
        } else if (Arg == "--frames" && Idx + 1 < Args.size()) {
            const std::string_view Val = Args[++Idx];
            u64 ParsedFrames = 0;
            (void)std::from_chars(Val.data(), Val.data() + Val.size(), ParsedFrames);
            Config.MaxFrames = ParsedFrames;
        } else if (Arg == "--agent-port" && Idx + 1 < Args.size()) {
            const std::string_view Val = Args[++Idx];
            u16 Port = 0;
            (void)std::from_chars(Val.data(), Val.data() + Val.size(), Port);
            Config.EnableAgentIpc = true;
            Config.AgentIpcPort = Port;
        }
    }

    if (Config.Mode == runtime::RuntimeMode::Headless && Config.MaxFrames == 0) {
        Config.MaxFrames = 2;
    }

    runtime::Runtime EngineRuntime;
    if (!EngineRuntime.Initialize(Config)) {
        PLANA_LOG_ERROR("DevTools", "Failed to initialize Runtime for plana_devtools");
        return 1;
    }
    if (Config.InitialScenePath.empty()) {
        EngineRuntime.ClearWorldScene("empty");
    }

    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    if (Config.EnableAgentIpc) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(EngineRuntime);
        (void)IpcServer->Start(agent::AgentIpcServerConfig{.Port = Config.AgentIpcPort});
    }

    DevToolsSession Session;
    if (!Session.Initialize(EngineRuntime)) {
        if (IpcServer) {
            IpcServer->Stop();
        }
        EngineRuntime.Shutdown();
        return 1;
    }

    (void)EngineRuntime.Run();

    const std::optional<platform::ProcessLaunchRequest> Handoff = Session.TakePendingHandoff();
    Session.Shutdown();
    if (IpcServer) {
        IpcServer->Stop();
    }
    EngineRuntime.Shutdown();
    if (Handoff.has_value()) {
        std::string Error;
        if (!platform::LaunchDetachedProcess(*Handoff, Error)) {
            PLANA_LOG_ERROR("DevTools", "Scene handoff failed: {}", Error);
            return 1;
        }
    }
    return 0;
}

}  // namespace plana::devtools
