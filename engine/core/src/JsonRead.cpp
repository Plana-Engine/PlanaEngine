#include "plana/core/JsonRead.h"

#include <cmath>
#include <limits>
#include <utility>

namespace plana::core {

namespace {

template <typename IntegerType>
[[nodiscard]] std::optional<IntegerType> JsonAsInteger(const nlohmann::json& Json) noexcept {
    if (const auto* Unsigned = Json.get_ptr<const nlohmann::json::number_unsigned_t*>()) {
        if (std::in_range<IntegerType>(*Unsigned)) {
            return static_cast<IntegerType>(*Unsigned);
        }
        return std::nullopt;
    }
    if (const auto* Signed = Json.get_ptr<const nlohmann::json::number_integer_t*>()) {
        if (std::in_range<IntegerType>(*Signed)) {
            return static_cast<IntegerType>(*Signed);
        }
    }
    return std::nullopt;
}

}  // namespace

std::optional<bool> JsonAsBool(const nlohmann::json& Json) noexcept {
    if (const auto* Value = Json.get_ptr<const nlohmann::json::boolean_t*>()) {
        return *Value;
    }
    return std::nullopt;
}

std::optional<f64> JsonAsF64(const nlohmann::json& Json) noexcept {
    if (const auto* Float = Json.get_ptr<const nlohmann::json::number_float_t*>()) {
        return std::isfinite(*Float) ? std::optional<f64>(*Float) : std::nullopt;
    }
    if (const auto* Unsigned = Json.get_ptr<const nlohmann::json::number_unsigned_t*>()) {
        return static_cast<f64>(*Unsigned);
    }
    if (const auto* Signed = Json.get_ptr<const nlohmann::json::number_integer_t*>()) {
        return static_cast<f64>(*Signed);
    }
    return std::nullopt;
}

std::optional<f32> JsonAsF32(const nlohmann::json& Json) noexcept {
    const std::optional<f64> Value = JsonAsF64(Json);
    if (!Value || std::abs(*Value) > static_cast<f64>(std::numeric_limits<f32>::max())) {
        return std::nullopt;
    }
    return static_cast<f32>(*Value);
}

std::optional<i64> JsonAsI64(const nlohmann::json& Json) noexcept {
    return JsonAsInteger<i64>(Json);
}

std::optional<i32> JsonAsI32(const nlohmann::json& Json) noexcept {
    return JsonAsInteger<i32>(Json);
}

std::optional<u64> JsonAsU64(const nlohmann::json& Json) noexcept {
    return JsonAsInteger<u64>(Json);
}

std::optional<u32> JsonAsU32(const nlohmann::json& Json) noexcept {
    return JsonAsInteger<u32>(Json);
}

bool JsonAsFloats(const nlohmann::json& Json, std::span<f32> Out) {
    if (!Json.is_array() || Json.size() != Out.size()) {
        return false;
    }
    usize Index = 0;
    for (const nlohmann::json& Item : Json) {
        const std::optional<f32> Value = JsonAsF32(Item);
        if (!Value) {
            return false;
        }
        Out[Index++] = *Value;
    }
    return true;
}

bool JsonAsFloats(const nlohmann::json& Json, std::span<f64> Out) {
    if (!Json.is_array() || Json.size() != Out.size()) {
        return false;
    }
    usize Index = 0;
    for (const nlohmann::json& Item : Json) {
        const std::optional<f64> Value = JsonAsF64(Item);
        if (!Value) {
            return false;
        }
        Out[Index++] = *Value;
    }
    return true;
}

const std::string* JsonAsString(const nlohmann::json& Json) noexcept {
    return Json.get_ptr<const nlohmann::json::string_t*>();
}

const nlohmann::json* JsonFind(const nlohmann::json& Object, std::string_view Key) {
    if (!Object.is_object()) {
        return nullptr;
    }
    const auto It = Object.find(Key);
    return It == Object.end() ? nullptr : &*It;
}

const nlohmann::json* JsonElement(const nlohmann::json& Array, usize Index) {
    if (!Array.is_array() || Index >= Array.size()) {
        return nullptr;
    }
    return &Array[Index];
}

std::string JsonStringOr(const nlohmann::json& Object, std::string_view Key, std::string_view DefaultValue) {
    if (const nlohmann::json* Value = JsonFind(Object, Key)) {
        if (const std::string* Text = JsonAsString(*Value)) {
            return *Text;
        }
    }
    return std::string(DefaultValue);
}

f32 JsonFloatOr(const nlohmann::json& Object, std::string_view Key, f32 DefaultValue) {
    const nlohmann::json* Value = JsonFind(Object, Key);
    return Value != nullptr ? JsonAsF32(*Value).value_or(DefaultValue) : DefaultValue;
}

i32 JsonIntOr(const nlohmann::json& Object, std::string_view Key, i32 DefaultValue) {
    const nlohmann::json* Value = JsonFind(Object, Key);
    return Value != nullptr ? JsonAsI32(*Value).value_or(DefaultValue) : DefaultValue;
}

bool JsonBoolOr(const nlohmann::json& Object, std::string_view Key, bool DefaultValue) {
    const nlohmann::json* Value = JsonFind(Object, Key);
    return Value != nullptr ? JsonAsBool(*Value).value_or(DefaultValue) : DefaultValue;
}

void JsonAppendIndices(const nlohmann::json& Object, std::string_view Key, usize Limit, std::vector<u32>& OutIndices) {
    const nlohmann::json* Array = JsonFind(Object, Key);
    if (Array == nullptr || !Array->is_array()) {
        return;
    }
    for (const nlohmann::json& Item : *Array) {
        if (const std::optional<u32> Index = JsonAsU32(Item); Index && *Index < Limit) {
            OutIndices.push_back(*Index);
        }
    }
}

}  // namespace plana::core
