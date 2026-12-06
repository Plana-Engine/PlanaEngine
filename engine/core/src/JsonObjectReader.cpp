#include "plana/core/JsonObjectReader.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <utility>

#include "plana/core/JsonRead.h"

namespace plana::core {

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
        const std::optional<bool> Parsed = JsonAsBool(*Value);
        if (!Parsed) {
            Fail(Key, "must be true or false");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, f32& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        const std::optional<f32> Parsed = JsonAsF32(*Value);
        if (!Parsed) {
            Fail(Key, "must be a finite number");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, i64& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        const std::optional<i64> Parsed = JsonAsI64(*Value);
        if (!Parsed) {
            Fail(Key, "must be an integer");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, u32& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        const std::optional<u32> Parsed = JsonAsU32(*Value);
        if (!Parsed) {
            Fail(Key, "must be an integer from 0 to 4294967295");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, std::string& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        const std::string* Parsed = JsonAsString(*Value);
        if (Parsed == nullptr) {
            Fail(Key, "must be a string");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, std::vector<std::string>& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        std::vector<std::string> Parsed;
        const bool AllStrings = Value->is_array() && std::ranges::all_of(*Value, [&Parsed](const nlohmann::json& Item) {
                                    const std::string* Text = JsonAsString(Item);
                                    if (Text != nullptr) {
                                        Parsed.push_back(*Text);
                                    }
                                    return Text != nullptr;
                                });
        if (!AllStrings) {
            Fail(Key, "must be an array of strings");
            return;
        }
        InOutValue = std::move(Parsed);
    }
}

void JsonObjectReader::Read(std::string_view Key, Vec2& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        std::array<f32, 2> Parsed{};
        if (!JsonAsFloats(*Value, Parsed)) {
            Fail(Key, "must be an array of 2 finite numbers");
            return;
        }
        InOutValue = Vec2{Parsed[0], Parsed[1]};
    }
}

void JsonObjectReader::Read(std::string_view Key, Vec3& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        std::array<f32, 3> Parsed{};
        if (!JsonAsFloats(*Value, Parsed)) {
            Fail(Key, "must be an array of 3 finite numbers");
            return;
        }
        InOutValue = Vec3{Parsed[0], Parsed[1], Parsed[2]};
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
