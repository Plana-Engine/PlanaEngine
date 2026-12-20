#pragma once

// A class's name, read from the C++ type at compile time, so a reflected type never spells its name a second time.
// TypeName<plana::navigation::NavigationAgentComponent>() is "NavigationAgentComponent": the namespace is dropped.
// ReflectedName drops a trailing Component or Resource, which is the name scenes, saves and agent tools use:
// ReflectedName<NavigationAgentComponent>() is "NavigationAgent".
// Both view a static, null-terminated string, the same in every module that asks.

#include <array>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::core {

namespace detail {

// A piece of a function signature. The signature is read with plain loops, as magic_enum reads it: MSVC does not
// constant-evaluate std::string_view's searches over __FUNCSIG__.
struct SignaturePiece {
    const char* Text = nullptr;
    usize Size = 0;
};

[[nodiscard]] constexpr usize FindFirst(SignaturePiece Piece, char Wanted) noexcept {
    for (usize Index = 0; Index < Piece.Size; ++Index) {
        if (Piece.Text[Index] == Wanted) {
            return Index;
        }
    }
    return Piece.Size;
}

[[nodiscard]] constexpr SignaturePiece AfterLastSeparator(SignaturePiece Piece) noexcept {
    for (usize Index = Piece.Size; Index > 0; --Index) {
        const char Character = Piece.Text[Index - 1];
        if (Character == ':' || Character == ' ') {
            return {.Text = Piece.Text + Index, .Size = Piece.Size - Index};
        }
    }
    return Piece;
}

[[nodiscard]] constexpr bool EndsWith(SignaturePiece Piece, std::string_view Suffix) noexcept {
    if (Piece.Size <= Suffix.size()) {
        return false;
    }
    for (usize Index = 0; Index < Suffix.size(); ++Index) {
        if (Piece.Text[Piece.Size - Suffix.size() + Index] != Suffix[Index]) {
            return false;
        }
    }
    return true;
}

// The type as this function's signature spells it, e.g. "struct plana::world::TransformComponent" on MSVC.
// The return type is spelled auto so that the signature names no other template before the type.
template <typename Type>
[[nodiscard]] constexpr auto FullTypeName() noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
    // "auto __cdecl plana::core::detail::FullTypeName<struct X>(void) noexcept"
    const SignaturePiece Signature{.Text = __FUNCSIG__, .Size = sizeof(__FUNCSIG__) - 1};
    const usize First = FindFirst(Signature, '<') + 1;
    usize Last = Signature.Size;
    while (Last > First && Signature.Text[Last - 1] != '>') {
        --Last;
    }
    return SignaturePiece{.Text = Signature.Text + First, .Size = Last - 1 - First};
#else
    // Clang "auto plana::core::detail::FullTypeName() [Type = X]", GCC "constexpr auto ... [with Type = X]"
    const SignaturePiece Signature{.Text = __PRETTY_FUNCTION__, .Size = sizeof(__PRETTY_FUNCTION__) - 1};
    const usize First = FindFirst(Signature, '=') + 2;
    usize Last = First;
    while (Last < Signature.Size && Signature.Text[Last] != ';' && Signature.Text[Last] != ']') {
        ++Last;
    }
    return SignaturePiece{.Text = Signature.Text + First, .Size = Last - First};
#endif
}

template <typename Type>
[[nodiscard]] constexpr bool IsTemplateInstance() noexcept {
    const SignaturePiece Full = FullTypeName<Type>();
    return FindFirst(Full, '<') != Full.Size;
}

// The last name after namespaces, enclosing functions and MSVC's `struct `/`class ` keyword.
template <typename Type>
[[nodiscard]] constexpr SignaturePiece ShortTypeName() noexcept {
    static_assert(
        !IsTemplateInstance<Type>(),
        "a class template instance has no plain name; give the type a name of its own"
    );
    return AfterLastSeparator(FullTypeName<Type>());
}

template <typename Type>
[[nodiscard]] constexpr SignaturePiece ReflectedTypeName() noexcept {
    const SignaturePiece Name = ShortTypeName<Type>();
    constexpr std::string_view ComponentSuffix = "Component";
    constexpr std::string_view ResourceSuffix = "Resource";
    if (EndsWith(Name, ComponentSuffix)) {
        return {.Text = Name.Text, .Size = Name.Size - ComponentSuffix.size()};
    }
    if (EndsWith(Name, ResourceSuffix)) {
        return {.Text = Name.Text, .Size = Name.Size - ResourceSuffix.size()};
    }
    return Name;
}

template <usize Size>
struct StaticName {
    std::array<char, Size + 1> Text{};

    constexpr explicit StaticName(SignaturePiece Name) noexcept {
        for (usize Index = 0; Index < Size; ++Index) {
            Text[Index] = Name.Text[Index];
        }
    }
    [[nodiscard]] constexpr std::string_view View() const noexcept {
        return {Text.data(), Size};
    }
};

// Shaped like magic_enum's type_name: the piece is a constexpr local and its size the template argument.
template <typename Type>
[[nodiscard]] constexpr auto MakeTypeName() noexcept {
    constexpr SignaturePiece Name = ShortTypeName<Type>();
    return StaticName<Name.Size>{Name};
}
template <typename Type>
[[nodiscard]] constexpr auto MakeReflectedName() noexcept {
    constexpr SignaturePiece Name = ReflectedTypeName<Type>();
    return StaticName<Name.Size>{Name};
}

template <typename Type>
inline constexpr auto TypeNameStorage = MakeTypeName<Type>();
template <typename Type>
inline constexpr auto ReflectedNameStorage = MakeReflectedName<Type>();

}  // namespace detail

template <typename Type>
[[nodiscard]] constexpr std::string_view TypeName() noexcept {
    return detail::TypeNameStorage<Type>.View();
}

template <typename Type>
[[nodiscard]] constexpr std::string_view ReflectedName() noexcept {
    return detail::ReflectedNameStorage<Type>.View();
}

}  // namespace plana::core
