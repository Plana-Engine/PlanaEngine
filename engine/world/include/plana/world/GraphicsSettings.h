#pragma once

#include <span>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/SchemaUpgrade.h"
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

struct GraphicsSettingsRequest {
    GraphicsQuality Quality = GraphicsQuality::High;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] core::Json GraphicsSettingsToJson(const GraphicsSettingsResource& Settings);
[[nodiscard]] core::Result<GraphicsSettingsResource> GraphicsSettingsFromJson(const core::Json& Section);

struct PlayerSettings {
    GraphicsSettingsResource Graphics{};
};

[[nodiscard]] std::span<const core::SchemaUpgradeStep> GetPlayerSettingsUpgradeSteps() noexcept;
[[nodiscard]] i32 GetPlayerSettingsSchemaVersion() noexcept;
[[nodiscard]] core::Json PlayerSettingsToJson(const PlayerSettings& Settings);
[[nodiscard]] core::Result<PlayerSettings> PlayerSettingsFromJson(
    core::Json Root,
    std::span<const core::SchemaUpgradeStep> UpgradeSteps
);
[[nodiscard]] core::Result<PlayerSettings> PlayerSettingsFromJson(core::Json Root);

}  // namespace plana::world
