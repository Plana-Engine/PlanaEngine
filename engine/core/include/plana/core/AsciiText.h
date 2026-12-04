#pragma once

// ASCII-only text helpers for file extensions, bone / morph / material names and keyword parsing. Bytes outside
// ASCII pass through unchanged, so UTF-8 names stay intact.

#include <string>
#include <string_view>

namespace plana::core {

[[nodiscard]] constexpr char ToLowerAscii(char Character) noexcept {
    return (Character >= 'A' && Character <= 'Z') ? static_cast<char>(Character - 'A' + 'a') : Character;
}

[[nodiscard]] constexpr bool IsAsciiLetterOrDigit(char Character) noexcept {
    return (Character >= 'a' && Character <= 'z') || (Character >= 'A' && Character <= 'Z') ||
        (Character >= '0' && Character <= '9');
}

// Lower-case copy of Text.
[[nodiscard]] inline std::string ToLowerAscii(std::string_view Text) {
    std::string Lower;
    Lower.reserve(Text.size());
    for (const char Character : Text) {
        Lower.push_back(ToLowerAscii(Character));
    }
    return Lower;
}

// Lower-case copy of Text with everything but ASCII letters and digits dropped ("Left_Upper-Arm" -> "leftupperarm"),
// for matching names that differ only in case and separators.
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
