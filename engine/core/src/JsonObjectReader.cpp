#include "plana/core/JsonObjectReader.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

namespace plana::core {

namespace {

[[nodiscard]] bool ReadFiniteFloat(const nlohmann::json& Value, f32& OutValue) {
    if (!Value.is_number()) {
        return false;
    }
    const f64 Wide = Value.get<f64>();
    if (!std::isfinite(Wide) || std::abs(Wide) > static_cast<f64>(std::numeric_limits<f32>::max())) {
        return false;
    }
    OutValue = static_cast<f32>(Wide);
    return true;
}

}  // namespace

JsonObjectReader::JsonObjectReader(const nlohmann::json& InObject, std::string InPath)
    : Object(InObject)
    , Path(std::move(InPath)) {
    if (!Object.is_object()) {
        Error = std::format("{} must be a JSON object", Path);
    }
}

const nlohmann::json* JsonObjectReader::Take(std::string_view Key) {
    if (!Object.is_object()) {
        return nullptr;
    }
    ReadKeys.emplace_back(Key);
    const auto It = Object.find(Key);
    return It == Object.end() ? nullptr : &*It;
}

const nlohmann::json* JsonObjectReader::Find(std::string_view Key) {
    return Take(Key);
}

void JsonObjectReader::Fail(std::string_view Key, std::string_view Message) {
    if (Error.empty()) {
        Error = std::format("{}: {}", ChildPath(Key), Message);
    }
}

std::string JsonObjectReader::ChildPath(std::string_view Key) const {
    return Path.empty() ? std::string(Key) : std::format("{}.{}", Path, Key);
}

void JsonObjectReader::Read(std::string_view Key, bool& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        if (!Value->is_boolean()) {
            Fail(Key, "must be true or false");
            return;
        }
        InOutValue = Value->get<bool>();
    }
}

void JsonObjectReader::Read(std::string_view Key, f32& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        if (!ReadFiniteFloat(*Value, InOutValue)) {
            Fail(Key, "must be a finite number");
        }
    }
}

void JsonObjectReader::Read(std::string_view Key, i64& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        if (!Value->is_number_integer()) {
            Fail(Key, "must be an integer");
            return;
        }
        InOutValue = Value->get<i64>();
    }
}

void JsonObjectReader::Read(std::string_view Key, u32& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        if (!Value->is_number_integer() || Value->get<i64>() < 0 ||
            Value->get<i64>() > static_cast<i64>(std::numeric_limits<u32>::max())) {
            Fail(Key, "must be an integer from 0 to 4294967295");
            return;
        }
        InOutValue = static_cast<u32>(Value->get<i64>());
    }
}

void JsonObjectReader::Read(std::string_view Key, std::string& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        if (!Value->is_string()) {
            Fail(Key, "must be a string");
            return;
        }
        InOutValue = Value->get<std::string>();
    }
}

void JsonObjectReader::Read(std::string_view Key, std::vector<std::string>& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        if (!Value->is_array() || !std::ranges::all_of(*Value, [](const nlohmann::json& Item) {
                return Item.is_string();
            })) {
            Fail(Key, "must be an array of strings");
            return;
        }
        InOutValue = Value->get<std::vector<std::string>>();
    }
}

void JsonObjectReader::Read(std::string_view Key, Vec2& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        Vec2 Parsed{};
        if (!Value->is_array() || Value->size() != 2u || !ReadFiniteFloat((*Value)[0], Parsed.x) ||
            !ReadFiniteFloat((*Value)[1], Parsed.y)) {
            Fail(Key, "must be an array of 2 finite numbers");
            return;
        }
        InOutValue = Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, Vec3& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        Vec3 Parsed{};
        if (!Value->is_array() || Value->size() != 3u || !ReadFiniteFloat((*Value)[0], Parsed.x) ||
            !ReadFiniteFloat((*Value)[1], Parsed.y) || !ReadFiniteFloat((*Value)[2], Parsed.z)) {
            Fail(Key, "must be an array of 3 finite numbers");
            return;
        }
        InOutValue = Parsed;
    }
}

bool JsonObjectReader::Finish(std::string& OutError) {
    if (Error.empty() && Object.is_object()) {
        for (const auto& [Key, Unused] : Object.items()) {
            if (std::ranges::find(ReadKeys, Key) == ReadKeys.end()) {
                std::string Known;
                for (const std::string& ReadKey : ReadKeys) {
                    Known += Known.empty() ? ReadKey : ", " + ReadKey;
                }
                Error = std::format("{}: unknown key '{}' (known: {})", Path, Key, Known.empty() ? "none" : Known);
                break;
            }
        }
    }
    if (Error.empty()) {
        return true;
    }
    OutError = Error;
    return false;
}

}  // namespace plana::core
