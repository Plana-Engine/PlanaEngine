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

// In names the engine gives its own files: save slots and imported assets.
[[nodiscard]] constexpr bool IsFileNameCharacter(char Character) noexcept {
    return IsAsciiLower(Character) || IsAsciiDigit(Character) || Character == '_' || Character == '-';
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

// "HdrScale" and "HDRScale" both give "hdr_scale".
[[nodiscard]] inline std::string ToSnakeCase(std::string_view Name) {
    std::string Snake;
    Snake.reserve(Name.size() + 8u);
    for (usize Index = 0; Index < Name.size(); ++Index) {
        if (IsAsciiUpper(Name[Index]) && Index > 0u) {
            const char Previous = Name[Index - 1u];
            const bool NextIsLower = Index + 1u < Name.size() && IsAsciiLower(Name[Index + 1u]);
            if (IsAsciiLower(Previous) || IsAsciiDigit(Previous) || (IsAsciiUpper(Previous) && NextIsLower)) {
                Snake.push_back('_');
            }
        }
        Snake.push_back(ToLowerAscii(Name[Index]));
    }
    return Snake;
}

}  // namespace plana::core
