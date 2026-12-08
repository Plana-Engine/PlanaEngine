#pragma once

// The only way engine, tool and game code reads nlohmann::json values. Every reader checks the type first and never
// throws: a missing key, a value of the wrong type, a non-finite number or an out-of-range integer gives std::nullopt,
// nullptr or the caller's default. The engine's own strict formats use JsonObjectReader.h on top of these.
//
//   if (const std::optional<f32> Weight = core::JsonAsF32(*Item)) { ... }
//   const nlohmann::json* Bones = core::JsonFind(Root, "bones");   // nullptr when Root is not an object or lacks it
//   const std::string Name = core::JsonStringOr(Root, "name");      // key-level reader with a default

#include <cmath>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::core {

// Value readers: the value when Json holds that type, otherwise std::nullopt.
[[nodiscard]] std::optional<bool> JsonAsBool(const nlohmann::json& Json) noexcept;
// Any finite number.
[[nodiscard]] std::optional<f64> JsonAsF64(const nlohmann::json& Json) noexcept;
// Any number that stays finite as f32.
[[nodiscard]] std::optional<f32> JsonAsF32(const nlohmann::json& Json) noexcept;
// Integers only (1.0 is not an integer); values outside the target range give std::nullopt.
[[nodiscard]] std::optional<i64> JsonAsI64(const nlohmann::json& Json) noexcept;
[[nodiscard]] std::optional<i32> JsonAsI32(const nlohmann::json& Json) noexcept;
[[nodiscard]] std::optional<u64> JsonAsU64(const nlohmann::json& Json) noexcept;
[[nodiscard]] std::optional<u32> JsonAsU32(const nlohmann::json& Json) noexcept;
// True when Json is an array of exactly Out.size() numbers that stay finite as the target type; fills Out. On false
// Out may be partly written.
[[nodiscard]] bool JsonAsFloats(const nlohmann::json& Json, std::span<f32> Out);
[[nodiscard]] bool JsonAsFloats(const nlohmann::json& Json, std::span<f64> Out);
// The string inside Json, or nullptr. Points into Json: keep Json alive while using it.
[[nodiscard]] const std::string* JsonAsString(const nlohmann::json& Json) noexcept;

// Object[Key] when Object is an object holding Key, otherwise nullptr (never inserts, never asserts).
[[nodiscard]] const nlohmann::json* JsonFind(const nlohmann::json& Object, std::string_view Key);
// Array[Index] when Array is an array that long, otherwise nullptr.
[[nodiscard]] const nlohmann::json* JsonElement(const nlohmann::json& Array, usize Index);

// A core::Json would convert to a temporary nlohmann::json here and the returned pointer would dangle: use
// core::Json's own AsString / Find / Element.
const std::string* JsonAsString(const Json& Value) = delete;
const nlohmann::json* JsonFind(const Json& Object, std::string_view Key) = delete;
const nlohmann::json* JsonElement(const Json& Array, usize Index) = delete;

// Key-level readers for tolerant formats (glTF / VRM extensions, cooked sidecar JSON): the value of Object[Key] when
// it has the right type, otherwise DefaultValue.
[[nodiscard]] std::string JsonStringOr(
    const nlohmann::json& Object,
    std::string_view Key,
    std::string_view DefaultValue = {}
);
[[nodiscard]] f32 JsonFloatOr(const nlohmann::json& Object, std::string_view Key, f32 DefaultValue);
[[nodiscard]] i32 JsonIntOr(const nlohmann::json& Object, std::string_view Key, i32 DefaultValue);
[[nodiscard]] bool JsonBoolOr(const nlohmann::json& Object, std::string_view Key, bool DefaultValue);

// Appends the integers of the array Object[Key] that lie in [0, Limit); other entries are skipped.
void JsonAppendIndices(const nlohmann::json& Object, std::string_view Key, usize Limit, std::vector<u32>& OutIndices);

}  // namespace plana::core
