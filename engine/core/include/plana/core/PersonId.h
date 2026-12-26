#pragma once

#include <compare>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Uuid.h"

namespace plana::core {

// Someone who plays, not one of the entities a Uuid usually names: the same on every machine and in every save.
struct PersonId {
    Uuid Value;

    [[nodiscard]] static std::optional<PersonId> Parse(std::string_view Text) noexcept {
        const std::optional<Uuid> Read = Uuid::Parse(Text);
        return Read && Read->IsValid() ? std::optional(PersonId{*Read}) : std::nullopt;
    }
    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return Value.IsValid();
    }
    [[nodiscard]] std::string ToString() const {
        return Value.ToString();
    }

    auto operator<=>(const PersonId&) const = default;
};

template <>
struct FieldCodec<PersonId> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static Json ToJson(const PersonId& Person) {
        return FieldCodec<Uuid>::ToJson(Person.Value);
    }
    [[nodiscard]] static Result<PersonId> FromJson(const Json& Text) {
        Result<Uuid> Read = FieldCodec<Uuid>::FromJson(Text);
        if (!Read) {
            return Fail(std::move(Read).error());
        }
        return PersonId{*Read};
    }
};

}  // namespace plana::core
