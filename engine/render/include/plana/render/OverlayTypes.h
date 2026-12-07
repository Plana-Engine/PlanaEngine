#pragma once

#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

// Engine-native 2D Bindless UI/Overlay draw snapshot shared by plana::devtools (Dear ImGui) and
// plana::ui (planned ECS UI) so neither UI layer ever touches raw Vk* or RHI internals.
struct OverlayVertex {
    core::Vec2 Position{0.0f, 0.0f};
    core::Vec2 Uv{0.0f, 0.0f};
    u32 ColorRgba8 = 0xFFFFFFFFu;
};
static_assert(sizeof(OverlayVertex) == 20, "OverlayVertex must be 20 bytes");

struct OverlayDrawCommand {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    i32 VertexOffset = 0;
    i32 ScissorX = 0;
    i32 ScissorY = 0;
    u32 ScissorWidth = 0;
    u32 ScissorHeight = 0;
    u32 BindlessTextureIndex = 0xFFFFFFFFu;
};

struct OverlayDrawList {
    u32 DisplayWidth = 0;
    u32 DisplayHeight = 0;
    std::vector<OverlayVertex> Vertices;
    std::vector<u32> Indices;
    std::vector<OverlayDrawCommand> Commands;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Vertices.empty() || Indices.empty() || Commands.empty();
    }

    void Clear() noexcept {
        Vertices.clear();
        Indices.clear();
        Commands.clear();
    }
};

}  // namespace plana::render
