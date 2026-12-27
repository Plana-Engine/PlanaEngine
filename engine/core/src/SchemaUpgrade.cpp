#include "plana/core/SchemaUpgrade.h"

#include <format>
#include <optional>
#include <utility>

namespace plana::core {

Result<void> UpgradeSchemaVersion(Json& Root, std::span<const SchemaUpgradeStep> Steps) {
    if (!Root.IsObject()) {
        return Fail(ErrorCode::InvalidData, "expected a JSON object");
    }
    const Json* const VersionJson = Root.Find("SchemaVersion");
    const std::optional<i32> Version =
        (VersionJson != nullptr && VersionJson->IsInteger()) ? VersionJson->AsI32() : std::nullopt;
    if (!Version.has_value() || *Version < 1) {
        return Fail(ErrorCode::InvalidData, "SchemaVersion: expected a positive integer");
    }
    const i32 Current = CurrentSchemaVersion(Steps);
    if (*Version > Current) {
        return Fail(
            ErrorCode::Unsupported,
            std::format("SchemaVersion {} is newer than this build reads ({})", *Version, Current)
        );
    }
    if (*Version == Current) {
        return {};
    }
    Json Upgraded = Root;
    for (i32 From = *Version; From < Current; ++From) {
        if (Result<void> Stepped = Steps[static_cast<usize>(From - 1)](Upgraded); !Stepped) {
            return Fail(std::move(Stepped).error().WithContext(std::format("SchemaVersion {} -> {}", From, From + 1)));
        }
    }
    Upgraded["SchemaVersion"] = Current;
    Root = std::move(Upgraded);
    return {};
}

}  // namespace plana::core
