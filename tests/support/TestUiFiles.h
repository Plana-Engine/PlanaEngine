#pragma once

#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "TestPaths.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"

namespace plana::test {

// Reads engine:// paths from the repository's content/ folder, as the runtime's file system does, for UI worlds made
// without a Runtime.
inline ui::UiFileReader MakeContentFileReader() {
    return [](std::string_view Path) -> core::Result<std::vector<u8>> {
        constexpr std::string_view Prefix = "engine://";
        if (!Path.starts_with(Prefix)) {
            return core::Fail(core::ErrorCode::NotFound, std::format("'{}' is not an engine:// path", Path));
        }
        std::ifstream File(GetContentDirectory() / std::string(Path.substr(Prefix.size())), std::ios::binary);
        if (!File) {
            return core::Fail(core::ErrorCode::NotFound, std::format("'{}' does not exist", Path));
        }
        return std::vector<u8>(std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>());
    };
}

}  // namespace plana::test
