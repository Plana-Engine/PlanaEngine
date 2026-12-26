#pragma once

#include <utility>

#include "plana/core/BinaryCodec.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"

namespace plana::world {

struct EntityRef {
    core::Uuid Id{};
    EntityId Entity{};

    [[nodiscard]] bool IsSet() const noexcept {
        return Id.IsValid();
    }

    void Reset() noexcept {
        Id = core::Uuid{};
        Entity = EntityId{};
    }
};

}  // namespace plana::world

namespace plana::core {

template <>
struct FieldCodec<world::EntityRef> {
    static constexpr FieldKind Kind = FieldKind::EntityRef;

    [[nodiscard]] static core::Json ToJson(const world::EntityRef& Value) {
        return FieldCodec<Uuid>::ToJson(Value.Id);
    }

    [[nodiscard]] static Result<world::EntityRef> FromJson(const core::Json& Json) {
        Result<Uuid> Parsed = FieldCodec<Uuid>::FromJson(Json);
        if (!Parsed) {
            return Fail(std::move(Parsed).error());
        }
        return world::EntityRef{.Id = *Parsed, .Entity = world::EntityId{}};
    }
};

template <>
struct BinaryCodec<world::EntityRef> {
    static void Write(BitWriter& Writer, const world::EntityRef& Value, f64) {
        BinaryCodec<Uuid>::Write(Writer, Value.Id);
    }
    [[nodiscard]] static bool Read(BitReader& Reader, world::EntityRef& OutValue, f64) noexcept {
        OutValue.Reset();
        return BinaryCodec<Uuid>::Read(Reader, OutValue.Id);
    }
};

}  // namespace plana::core
