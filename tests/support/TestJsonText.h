#pragma once

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "TestValueOf.h"
#include "plana/core/Json.h"

namespace plana::test {

[[nodiscard]] inline core::Json ParseJsonText(std::string_view Text) {
    return ValueOf(core::Json::Parse(Text));
}

[[nodiscard]] inline core::Json ReadJsonFile(const std::filesystem::path& Path) {
    std::ifstream File(Path, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    return ParseJsonText(Text);
}

}  // namespace plana::test
