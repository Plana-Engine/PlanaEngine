#pragma once

// Enum <-> name conversion derived from the enumerators themselves, so adding an enumerator never needs a second list
// of names. Names are the C++ enumerator names (`ShadingModelOverride::LitPbr` -> "LitPbr"). A `Count` sentinel is
// not a value: EnumValues leaves it out, EnumName gives "" for it and EnumFromName never returns it.

#include <array>
#include <magic_enum/magic_enum.hpp>
#include <optional>
#include <string_view>
#include <type_traits>

#include "plana/core/Types.h"

namespace plana::core {

namespace detail {

inline constexpr std::string_view EnumCountSentinelName = "Count";

template <typename EnumType>
consteval usize CountNamedEnumValues() {
    usize Count = 0;
    for (const std::string_view Name : magic_enum::enum_names<EnumType>()) {
        if (Name != EnumCountSentinelName) {
            ++Count;
        }
    }
    return Count;
}

template <typename EnumType>
consteval auto BuildNamedEnumValues() {
    std::array<EnumType, CountNamedEnumValues<EnumType>()> Values{};
    usize Index = 0;
    for (const auto& [Value, Name] : magic_enum::enum_entries<EnumType>()) {
        if (Name != EnumCountSentinelName) {
            Values[Index] = Value;
            ++Index;
        }
    }
    return Values;
}

}  // namespace detail

// Every named value of EnumType in declaration order (without a Count sentinel).
template <typename EnumType>
    requires std::is_enum_v<EnumType>
inline constexpr auto EnumValues = detail::BuildNamedEnumValues<EnumType>();

// The enumerator name of Value; empty when Value is not a named enumerator or is the Count sentinel.
template <typename EnumType>
    requires std::is_enum_v<EnumType>
[[nodiscard]] constexpr std::string_view EnumName(EnumType Value) noexcept {
    const std::string_view Name = magic_enum::enum_name(Value);
    return Name == detail::EnumCountSentinelName ? std::string_view{} : Name;
}

// The value whose enumerator name is exactly Name (case-sensitive); nullopt for any other text and for "Count".
template <typename EnumType>
    requires std::is_enum_v<EnumType>
[[nodiscard]] constexpr std::optional<EnumType> EnumFromName(std::string_view Name) noexcept {
    if (Name == detail::EnumCountSentinelName) {
        return std::nullopt;
    }
    return magic_enum::enum_cast<EnumType>(Name);
}

}  // namespace plana::core
