#pragma once

// The player's graphics quality, chosen in a game's settings screen (GraphicsSettingsRequest) and kept by the runtime
// in saves://settings.json. It is a layer over the developer's "render" tuning, never a second way to edit it:
// render_extract::WithGraphicsQuality keeps the developer's values at High and caps the costly ones below that.

#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::render_extract {
struct RenderExtractWriteKey;
}  // namespace plana::render_extract

namespace plana::world {

enum class GraphicsQuality : u8 {
    Low,
    Medium,
    High,
};

struct GraphicsSettingsResource {
    static constexpr std::string_view ResourceName = "GraphicsSettings";
    using WriteKey = render_extract::RenderExtractWriteKey;

    GraphicsQuality Quality = GraphicsQuality::High;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Several in one tick: the last one wins.
struct GraphicsSettingsRequest {
    GraphicsQuality Quality = GraphicsQuality::High;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The "graphics" section of saves://settings.json.
[[nodiscard]] core::Json GraphicsSettingsToJson(const GraphicsSettingsResource& Settings);
[[nodiscard]] core::Result<GraphicsSettingsResource> GraphicsSettingsFromJson(const core::Json& Section);

}  // namespace plana::world
