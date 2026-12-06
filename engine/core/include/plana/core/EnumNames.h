#pragma once

// Enum <-> name conversion derived from the enumerators themselves, so adding an enumerator never needs a second list
// of names. Names are the C++ enumerator names (`ShadingModelOverride::LitPbr` -> "LitPbr"). A `Count` sentinel is
// not a value: EnumValues leaves it out, EnumName gives "" for it and EnumFromName never returns it.
// EnumName always views a static, null-terminated string (empty included), so `EnumName(Value).data()` can be handed
// to a C API that keeps the pointer (Jolt debug names, ImGui labels).

#include <array>
#include <optional>
#include <plana/core/detail/magic_enum/magic_enum.hpp>
#include <string_view>
#include <type_traits>

#include "plana/core/Types.h"

namespace plana::core {

namespace detail {

inline constexpr std::string_view EnumCountSentinelName = "Count";
// "" from a literal: a default std::string_view has a null data() pointer, which breaks the null-terminated contract.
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

}  // namespace detail

// Every named value of EnumType in declaration order (without a Count sentinel).
template <typename EnumType>
    requires std::is_enum_v<EnumType>
inline constexpr auto EnumValues = detail::BuildNamedEnumValues<EnumType>();

// The enumerator name of Value; empty when Value is not a named enumerator or is the Count sentinel. The view is
// always a static, null-terminated string, never a null pointer.
template <typename EnumType>
    requires std::is_enum_v<EnumType>
[[nodiscard]] constexpr std::string_view EnumName(EnumType Value) noexcept {
    const std::string_view Name = magic_enum::enum_name(Value);
    if (Name.empty() || Name == detail::EnumCountSentinelName) {
        return detail::EmptyEnumName;
    }
    return Name;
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
