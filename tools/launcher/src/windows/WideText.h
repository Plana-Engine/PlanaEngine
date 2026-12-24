#pragma once

#include <Windows.h>

#include <filesystem>
#include <string>
#include <string_view>

#include "plana/platform/FileUtility.h"

namespace plana::launcher {

// The path conversion is the engine's one UTF-8 to UTF-16 conversion; it takes any text.
[[nodiscard]] inline std::wstring ToWide(std::string_view Utf8) {
    return platform::Utf8ToPath(Utf8).wstring();
}

[[nodiscard]] inline std::string ToUtf8(std::wstring_view Wide) {
    // u8string() and not PathToUtf8: that one turns every backslash, also one of a JSON escape, into a slash.
    const std::u8string Utf8 = std::filesystem::path(Wide).u8string();
    return {reinterpret_cast<const char*>(Utf8.data()), Utf8.size()};
}

}  // namespace plana::launcher
