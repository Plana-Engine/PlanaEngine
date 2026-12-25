#pragma once

#include <array>
#include <optional>
#include <plana/core/detail/magic_enum/magic_enum.hpp>
#include <string_view>
#include <type_traits>

#include "plana/core/Types.h"

namespace plana::core {

namespace detail {

inline constexpr std::string_view EnumCountSentinelName = "Count";
inline constexpr std::string_view EmptyEnumName = "";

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

template <typename EnumType>
consteval auto BuildNamedEnumNames() {
    std::array<std::string_view, CountNamedEnumValues<EnumType>()> Names{};
    usize Index = 0;
    for (const std::string_view Name : magic_enum::enum_names<EnumType>()) {
        if (Name != EnumCountSentinelName) {
            Names[Index] = Name;
            ++Index;
        }
    }
    return Names;
}

}  // namespace detail

template <typename EnumType>
    requires std::is_enum_v<EnumType>
inline constexpr auto EnumValues = detail::BuildNamedEnumValues<EnumType>();

template <typename EnumType>
    requires std::is_enum_v<EnumType>
inline constexpr auto EnumNames = detail::BuildNamedEnumNames<EnumType>();

template <typename EnumType>
    requires std::is_enum_v<EnumType>
[[nodiscard]] constexpr std::string_view EnumName(EnumType Value) noexcept {
    const std::string_view Name = magic_enum::enum_name(Value);
    return Name.empty() || Name == detail::EnumCountSentinelName ? detail::EmptyEnumName : Name;
}

template <typename EnumType>
    requires std::is_enum_v<EnumType>
[[nodiscard]] constexpr std::optional<EnumType> EnumFromName(std::string_view Name) noexcept {
    if (Name == detail::EnumCountSentinelName) {
        return std::nullopt;
    }
    return magic_enum::enum_cast<EnumType>(Name);
}

}  // namespace plana::core
