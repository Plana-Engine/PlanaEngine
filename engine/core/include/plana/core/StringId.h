#pragma once

#include <array>
#include <compare>
#include <string_view>
#include <type_traits>

#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::core {

class StringId final {
public:
    constexpr StringId() noexcept = default;

    [[nodiscard]] static StringId FromText(std::string_view Text) noexcept;

    [[nodiscard]] static consteval StringId HashOf(std::string_view Text) noexcept {
        return Text.empty() ? StringId{} : StringId{HashString64(Text)};
    }

    [[nodiscard]] constexpr u64 GetValue() const noexcept {
        return Value;
    }

    [[nodiscard]] constexpr bool IsEmpty() const noexcept {
        return Value == 0;
    }

    [[nodiscard]] std::string_view GetText() const noexcept;

    constexpr bool operator==(const StringId&) const noexcept = default;
    constexpr std::strong_ordering operator<=>(const StringId&) const noexcept = default;

private:
    explicit constexpr StringId(u64 InValue) noexcept
        : Value(InValue) {}

    u64 Value = 0;
};

struct StringIdHasher {
    [[nodiscard]] constexpr usize operator()(StringId Id) const noexcept {
        return static_cast<usize>(Id.GetValue());
    }
};

namespace detail {

template <usize Size>
struct StringIdLiteralText {
    std::array<char, Size> Characters{};

    // NOLINTNEXTLINE(modernize-avoid-c-arrays,google-explicit-constructor)
    consteval StringIdLiteralText(const char (&Text)[Size]) noexcept {
        for (usize Index = 0; Index < Size; ++Index) {
            Characters[Index] = Text[Index];
        }
    }

    [[nodiscard]] constexpr std::string_view View() const noexcept {
        return std::string_view{Characters.data(), Size - 1};
    }
};

template <StringIdLiteralText Text>
inline const StringId RecordedStringIdLiteral = StringId::FromText(Text.View());

}  // namespace detail

}  // namespace plana::core

namespace plana {

template <core::detail::StringIdLiteralText Text>
constexpr core::StringId operator""_id() noexcept {
    constexpr core::StringId Id = core::StringId::HashOf(Text.View());
    if (!std::is_constant_evaluated()) {
        [[maybe_unused]] const core::StringId& Recorded = core::detail::RecordedStringIdLiteral<Text>;
    }
    return Id;
}

}  // namespace plana
