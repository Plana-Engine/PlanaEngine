#pragma once

#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::core {

[[nodiscard]] constexpr bool IsAsciiDigit(char Character) noexcept {
    return Character >= '0' && Character <= '9';
}

[[nodiscard]] constexpr bool IsAsciiLower(char Character) noexcept {
    return Character >= 'a' && Character <= 'z';
}

[[nodiscard]] constexpr bool IsAsciiUpper(char Character) noexcept {
    return Character >= 'A' && Character <= 'Z';
}

[[nodiscard]] constexpr char ToLowerAscii(char Character) noexcept {
    return IsAsciiUpper(Character) ? static_cast<char>(Character - 'A' + 'a') : Character;
}

[[nodiscard]] constexpr bool IsAsciiLetterOrDigit(char Character) noexcept {
    return IsAsciiLower(Character) || IsAsciiUpper(Character) || IsAsciiDigit(Character);
}

[[nodiscard]] constexpr std::string_view TrimAscii(std::string_view Text) noexcept {
    constexpr std::string_view Spaces = " \t\r\n";
    const usize Start = Text.find_first_not_of(Spaces);
    return Start == std::string_view::npos ? std::string_view{}
                                           : Text.substr(Start, Text.find_last_not_of(Spaces) + 1u - Start);
}

[[nodiscard]] inline std::string ToLowerAscii(std::string_view Text) {
    std::string Lower;
    Lower.reserve(Text.size());
    for (const char Character : Text) {
        Lower.push_back(ToLowerAscii(Character));
    }
    return Lower;
}

[[nodiscard]] inline std::string ToLowerAsciiLettersAndDigits(std::string_view Text) {
    std::string Lower;
    Lower.reserve(Text.size());
    for (const char Character : Text) {
        if (IsAsciiLetterOrDigit(Character)) {
            Lower.push_back(ToLowerAscii(Character));
        }
    }
    return Lower;
}

}  // namespace plana::core
