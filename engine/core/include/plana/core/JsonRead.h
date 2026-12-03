#pragma once

// Tolerant readers for hand-written or tool-written JSON (glTF / VRM extensions, cooked sidecar JSON): a missing key,
// a value of the wrong type, or a non-finite number gives the default instead of an error.

#include <cmath>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Types.h"

namespace plana::core {

[[nodiscard]] inline std::string JsonStringOr(
    const nlohmann::json& Obj,
    std::string_view Key,
    std::string_view DefaultVal = {}
) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_string()) {
            return It->get<std::string>();
        }
    }
    return std::string(DefaultVal);
}

[[nodiscard]] inline f32 JsonFloatOr(const nlohmann::json& Obj, std::string_view Key, f32 DefaultVal) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_number()) {
            const auto Val = static_cast<f32>(It->get<f64>());
            return std::isfinite(Val) ? Val : DefaultVal;
        }
    }
    return DefaultVal;
}

[[nodiscard]] inline i32 JsonIntOr(const nlohmann::json& Obj, std::string_view Key, i32 DefaultVal) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_number_integer()) {
            return It->get<i32>();
        }
    }
    return DefaultVal;
}

[[nodiscard]] inline bool JsonBoolOr(const nlohmann::json& Obj, std::string_view Key, bool DefaultVal) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_boolean()) {
            return It->get<bool>();
        }
    }
    return DefaultVal;
}

// Appends the integers of the array Obj[Key] that lie in [0, Limit); other entries are skipped.
inline void JsonAppendIndices(
    const nlohmann::json& Obj,
    std::string_view Key,
    usize Limit,
    std::vector<u32>& OutIndices
) {
    if (!Obj.is_object()) {
        return;
    }
    const auto It = Obj.find(Key);
    if (It == Obj.end() || !It->is_array()) {
        return;
    }
    for (const auto& Item : *It) {
        if (!Item.is_number_integer()) {
            continue;
        }
        const i64 Val = Item.get<i64>();
        if (Val >= 0 && std::cmp_less(Val, Limit)) {
            OutIndices.push_back(static_cast<u32>(Val));
        }
    }
}

}  // namespace plana::core
