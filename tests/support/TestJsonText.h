#pragma once

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "plana/core/Json.h"

namespace plana::test {

// Text to a value for checks: null when the text is not JSON, so the checks after it fail instead of the test
// stopping on a missing value.
[[nodiscard]] inline core::Json ParseJsonText(std::string_view Text) {
    return core::Json::Parse(Text).value_or(core::Json());
}

// A JSON file to a value; null when the file is missing or is not JSON.
[[nodiscard]] inline core::Json ReadJsonFile(const std::filesystem::path& Path) {
    std::ifstream File(Path, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    return ParseJsonText(Text);
}

}  // namespace plana::test
