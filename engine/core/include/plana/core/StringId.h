#pragma once

// A name that code compares or looks up (an input action, a tuning profile, an animation state, a system), as the
// 64-bit hash of its text. The hash is HashString64 (FNV-1a), so the same text gives the same id in every run, build
// and machine: ids can go into replays, save files and network messages as they are.
//
// Names fixed in code are constants made at compile time: `inline constexpr core::StringId Jump = "jump"_id;`.
// Names read from data become ids only through StringId::FromText; a std::string never turns into a StringId by
// itself, so mixing the two is a compile error. Paths, log lines and text shown on screen stay std::string.
//
// Both ways record the text in one process-wide table, so GetText() gives it back for logs, DevTools and agents.
// Two different texts with the same hash stop the program when the second one is recorded.

#include <array>
#include <compare>
#include <string_view>
#include <type_traits>

#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::core {

class StringId final {
public:
    // The empty id, which names nothing.
    constexpr StringId() noexcept = default;

    // The id of Text, recording Text for GetText. "" gives the empty id.
    [[nodiscard]] static StringId FromText(std::string_view Text) noexcept;

    // The id that Text would get, computed without recording Text: only for code that must run at compile time. Code
    // that runs at runtime uses FromText, and code names use the `_id` literal.
    [[nodiscard]] static consteval StringId HashOf(std::string_view Text) noexcept {
        return Text.empty() ? StringId{} : StringId{HashString64(Text)};
    }

    [[nodiscard]] constexpr u64 GetValue() const noexcept {
        return Value;
    }

    [[nodiscard]] constexpr bool IsEmpty() const noexcept {
        return Value == 0;
    }

    // The recorded text; "" for the empty id. An id whose text was never recorded in this process (one read back as a
    // number) gives "".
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
        // The value is already a well mixed hash.
        return static_cast<usize>(Id.GetValue());
    }
};

namespace detail {

// The characters of a `_id` literal, as a template argument.
template <usize Size>
struct StringIdLiteralText {
    std::array<char, Size> Characters{};

    // Implicit and from a C array: a literal operator template receives the literal this way.
    // NOLINTNEXTLINE(modernize-avoid-c-arrays)
    consteval StringIdLiteralText(const char (&Text)[Size]) noexcept {
        for (usize Index = 0; Index < Size; ++Index) {
            Characters[Index] = Text[Index];
        }
    }

    [[nodiscard]] constexpr std::string_view View() const noexcept {
        return std::string_view{Characters.data(), Size - 1};
    }
};

// Records the text of each `_id` literal in the program before main, so GetText knows names that appear only in code.
template <StringIdLiteralText Text>
inline const StringId RecordedStringIdLiteral = StringId::FromText(Text.View());

}  // namespace detail

}  // namespace plana::core

namespace plana {

// "jump"_id: the StringId of a name fixed in code, computed at compile time. Declared in namespace plana so code in
// every plana:: module namespace finds it without a using declaration.
template <core::detail::StringIdLiteralText Text>
constexpr core::StringId operator""_id() noexcept {
    constexpr core::StringId Id = core::StringId::HashOf(Text.View());
    if (!std::is_constant_evaluated()) {
        // Skipped at compile time; naming the variable makes every literal's text recorded at startup.
        static_cast<void>(core::detail::RecordedStringIdLiteral<Text>);
    }
    return Id;
}

}  // namespace plana
