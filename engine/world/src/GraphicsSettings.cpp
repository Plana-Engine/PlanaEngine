#include "plana/world/GraphicsSettings.h"

#include <string>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::world {

const core::TypeDescriptor& GraphicsSettingsResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GraphicsSettingsResource>(
            "The player's graphics quality (save://settings.json); change it with GraphicsSettingsRequest"
        )
            .Field("Quality", &GraphicsSettingsResource::Quality)
            .Describe("Low and Medium cap the costly render tuning values; High keeps them")
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& GraphicsSettingsRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<GraphicsSettingsRequest>(
            "Sets the player's graphics quality; the runtime keeps it in save://settings.json"
        )
            .Field("Quality", &GraphicsSettingsRequest::Quality)
            .Describe("Low, Medium or High")
            .Build();
    return Descriptor;
}

core::Json GraphicsSettingsToJson(const GraphicsSettingsResource& Settings) {
    return core::Json{{"quality", std::string(core::EnumName(Settings.Quality))}};
}

core::Result<GraphicsSettingsResource> GraphicsSettingsFromJson(const core::Json& Section) {
    GraphicsSettingsResource Settings{};
    core::JsonObjectReader Reader(Section, "graphics");
    Reader.Read("quality", Settings.Quality);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Settings;
}

}  // namespace plana::world
