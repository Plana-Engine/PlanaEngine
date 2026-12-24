#include "ModelSourceFiles.h"

#include <format>
#include <utility>

#include "plana/platform/FileSystem.h"
#include "plana/runtime/AssetCooking.h"

namespace plana::agent {

std::optional<std::string> FindModelSourceFile(const platform::VirtualFileSystem& Vfs, std::string_view Model) {
    const std::string_view Name = Model.substr(Model.find_last_of('/') + 1u);
    for (const std::string_view Extension : runtime::ModelExtensions) {
        for (std::string File :
             {std::format("{}{}", Model, Extension), std::format("{}/{}{}", Model, Name, Extension)}) {
            if (Vfs.Exists(File)) {
                return File;
            }
        }
    }
    return std::nullopt;
}

std::string CookSidecarPath(std::string_view ModelSourceFile) {
    return std::format("{}.cook.json", ModelSourceFile.substr(0, ModelSourceFile.find_last_of('.')));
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
