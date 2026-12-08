#pragma once

#include <imgui.h>

#include "plana/core/Types.h"
#include "plana/rhi/Device.h"

namespace plana::devtools {

// ImGui texture ids are bindless texture indices plus one, so 0 stays "no texture".
constexpr ImTextureID EncodeBindlessTextureId(u32 BindlessIndex) noexcept {
    if (BindlessIndex == rhi::Device::InvalidBindlessIndex) {
        return ImTextureID_Invalid;
    }
    return static_cast<ImTextureID>(BindlessIndex) + 1ULL;
}

constexpr u32 DecodeBindlessTextureId(ImTextureID TextureId) noexcept {
    if (TextureId == ImTextureID_Invalid || TextureId == 0ULL) {
        return rhi::Device::InvalidBindlessIndex;
    }
    return static_cast<u32>(TextureId - 1ULL);
}

}  // namespace plana::devtools
