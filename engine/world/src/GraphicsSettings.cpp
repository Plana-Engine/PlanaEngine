#include "plana/world/GraphicsSettings.h"

#include <format>
#include <optional>
#include <string>

#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"

namespace plana::world {

const core::TypeDescriptor& GraphicsSettingsResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GraphicsSettingsResource>(
            "GraphicsSettings",
            "The player's graphics quality (saves://settings.json); change it with GraphicsSettingsRequest"
        )
            .EnumField("Quality", &GraphicsSettingsResource::Quality)
            .Describe("Low and Medium cap the costly render tuning values; High keeps them")
            .ReadOnly()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GraphicsSettingsRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GraphicsSettingsRequest>(
            "GraphicsSettingsRequest",
            "Sets the player's graphics quality; the runtime keeps it in saves://settings.json"
        )
            .EnumField("Quality", &GraphicsSettingsRequest::Quality)
            .Describe("Low, Medium or High")
            .Build();
    return Descriptor;
}

core::Json GraphicsSettingsToJson(const GraphicsSettingsResource& Settings) {
    return core::Json{{"quality", std::string(core::EnumName(Settings.Quality))}};
}

core::Result<GraphicsSettingsResource> GraphicsSettingsFromJson(const core::Json& Section) {
    if (!Section.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "\"graphics\" is an object");
    }
    GraphicsSettingsResource Settings{};
    const core::Json* Quality = Section.Find("quality");
    if (Quality == nullptr) {
        return Settings;
    }
    const std::string* Name = Quality->AsString();
    const std::optional<GraphicsQuality> Read =
        Name != nullptr ? core::EnumFromName<GraphicsQuality>(*Name) : std::nullopt;
    if (!Read.has_value()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                R"("graphics"."quality" is "Low", "Medium" or "High", not {})",
                core::ToCompactJsonText(*Quality)
            )
        );
    }
    Settings.Quality = *Read;
    return Settings;
}

}  // namespace plana::world
