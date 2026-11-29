#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

// Data-driven simulation & camera/environment parameters loaded from declarative JSON (no C++
// magic-number hardcoding; supports zero-restart Live Tuning).
struct EngineTuningParams {
    f64 SimulationSpeedScale = 1.0;
    f32 CameraMoveSpeed = 8.0f;
    f32 CameraSprintMultiplier = 2.5f;
    f32 CameraLookSensitivity = 0.0025f;
    f32 AmbientIntensity = 1.0f;
    bool DrawWorldOriginAxes = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class TuningStore {
public:
    TuningStore();

    [[nodiscard]] const EngineTuningParams& GetEngineParams() const noexcept {
        return EngineParams;
    }
    [[nodiscard]] const nlohmann::json& GetCustomParams() const noexcept { return CustomParams; }
    [[nodiscard]] u64 GetRevision() const noexcept { return Revision; }

    [[nodiscard]] nlohmann::json ToJson() const;
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& RootJson, std::string& OutError);
    [[nodiscard]] bool PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError);

    [[nodiscard]] bool LoadFromFile(const platform::VirtualFileSystem& Vfs,
                                    std::string_view LogicalOrPhysicalPath, std::string& OutError);
    [[nodiscard]] bool SaveToFile(platform::VirtualFileSystem& Vfs,
                                  std::string_view LogicalOrPhysicalPath,
                                  std::string& OutError) const;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    EngineTuningParams EngineParams{};
    nlohmann::json CustomParams = nlohmann::json::object();
    u64 Revision = 0;
};

}  // namespace plana::world
