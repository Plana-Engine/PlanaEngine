#pragma once

// Tolerant readers for hand-written or tool-written JSON (glTF / VRM extensions, cooked sidecar JSON): a missing key,
// a value of the wrong type, a non-finite number, or an out-of-range integer gives the default instead of an error.

#include <cmath>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Types.h"

namespace plana::core {

[[nodiscard]] inline std::string JsonStringOr(
    const nlohmann::json& Object,
    std::string_view Key,
    std::string_view DefaultValue = {}
) {
    if (Object.is_object()) {
        if (const auto It = Object.find(Key); It != Object.end() && It->is_string()) {
            return It->get<std::string>();
        }
    }
    return std::string(DefaultValue);
}

[[nodiscard]] inline f32 JsonFloatOr(const nlohmann::json& Object, std::string_view Key, f32 DefaultValue) {
    if (Object.is_object()) {
        if (const auto It = Object.find(Key); It != Object.end() && It->is_number()) {
            const auto Value = static_cast<f32>(It->get<f64>());
            return std::isfinite(Value) ? Value : DefaultValue;
        }
    }
    return DefaultValue;
}

[[nodiscard]] inline i32 JsonIntOr(const nlohmann::json& Object, std::string_view Key, i32 DefaultValue) {
    if (Object.is_object()) {
        if (const auto It = Object.find(Key); It != Object.end() && It->is_number_integer()) {
            // A value outside the i32 range gives the default instead of a silently truncated number.
            if (It->is_number_unsigned()) {
                const u64 Value = It->get<u64>();
                return std::in_range<i32>(Value) ? static_cast<i32>(Value) : DefaultValue;
            }
            const i64 Value = It->get<i64>();
            return std::in_range<i32>(Value) ? static_cast<i32>(Value) : DefaultValue;
        }
    }
    return DefaultValue;
}

[[nodiscard]] inline bool JsonBoolOr(const nlohmann::json& Object, std::string_view Key, bool DefaultValue) {
    if (Object.is_object()) {
        if (const auto It = Object.find(Key); It != Object.end() && It->is_boolean()) {
            return It->get<bool>();
        }
    }
    return DefaultValue;
}

// Appends the integers of the array Object[Key] that lie in [0, Limit); other entries are skipped.
inline void JsonAppendIndices(
    const nlohmann::json& Object,
    std::string_view Key,
    usize Limit,
    std::vector<u32>& OutIndices
) {
    if (!Object.is_object()) {
        return;
    }
    const auto It = Object.find(Key);
    if (It == Object.end() || !It->is_array()) {
        return;
    }
    for (const auto& Item : *It) {
        if (!Item.is_number_integer()) {
            continue;
        }
        const i64 Value = Item.get<i64>();
        if (Value >= 0 && std::cmp_less(Value, Limit)) {
            OutIndices.push_back(static_cast<u32>(Value));
        }
    }
}

}  // namespace plana::core
