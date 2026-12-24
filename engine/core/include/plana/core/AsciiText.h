#pragma once

#include <string>
#include <string_view>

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
