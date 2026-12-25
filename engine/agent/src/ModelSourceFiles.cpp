#include "ModelSourceFiles.h"

#include <format>
#include <utility>

#include "plana/platform/FileSystem.h"

namespace plana::agent {

std::string CookSidecarPath(std::string_view ModelSourceFile) {
    return std::format("{}.cook.json", ModelSourceFile);
}

core::Result<core::Json> ReadJsonObjectFile(const platform::VirtualFileSystem& Vfs, const std::string& File) {
    if (!Vfs.Exists(File)) {
        return core::Json::MakeObject();
    }
    core::Result<core::Json> Parsed = Vfs.ReadJson(File);
    if (Parsed && !Parsed->IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not a JSON object", File));
    }
    return Parsed;
}

}  // namespace plana::agent
