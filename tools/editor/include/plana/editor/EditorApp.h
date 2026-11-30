#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::editor {

struct EditorConfig {
    bool EnableDocking = true;
    bool ShowSceneHierarchy = true;
    bool ShowInspector = true;
    bool ShowTuning = true;
    bool ShowDiagnostics = true;
};

// Instance-owned Dear ImGui editor session attached to a plana::runtime::Runtime.
// Strictly isolates <imgui.h>, <imgui_impl_sdl3.h>, and <SDL3/SDL.h> inside EditorApp.cpp and
// renders 100% through plana::render::OverlayDrawList + Bindless Viewport Texture without raw Vk*.
class EditorSession {
public:
    EditorSession();
    ~EditorSession();

    EditorSession(const EditorSession&) = delete;
    EditorSession& operator=(const EditorSession&) = delete;

    bool Initialize(runtime::Runtime& TargetRuntime, const EditorConfig& Config = {});
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    void SelectEntity(world::EntityId Entity) noexcept;
    [[nodiscard]] world::EntityId GetSelectedEntity() const noexcept;

    void SetScenePath(std::string_view LogicalOrPhysicalPath) noexcept;
    void InjectSaveShortcutInput() noexcept;

    [[nodiscard]] u64 GetBuiltFrames() const noexcept;
    [[nodiscard]] u64 GetSavedOperationsCount() const noexcept;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

[[nodiscard]] int RunStandaloneEditor(
    std::span<const std::string_view> Args,
    gameplay::IGameModule* GameModule = nullptr
);

}  // namespace plana::editor
