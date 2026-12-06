#include "plana/core/JsonObjectReader.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <utility>

#include "plana/core/JsonRead.h"

namespace plana::core {

namespace {

// Reads every element of Json with Convert (std::optional<ElementType>(const nlohmann::json&)); nullopt when Json is
// not an array or any element does not convert.
template <typename ElementType, typename ConvertFunction>
[[nodiscard]] std::optional<std::vector<ElementType>> JsonAsVector(
    const nlohmann::json& Json,
    ConvertFunction Convert
) {
    if (!Json.is_array()) {
        return std::nullopt;
    }
    std::vector<ElementType> Parsed;
    Parsed.reserve(Json.size());
    for (const nlohmann::json& Item : Json) {
        std::optional<ElementType> Element = Convert(Item);
        if (!Element) {
            return std::nullopt;
        }
        Parsed.push_back(std::move(*Element));
    }
    return Parsed;
}

}  // namespace

JsonObjectReader::JsonObjectReader(const nlohmann::json& InObject, std::string InPath, UnknownKeys InUnknownKeys)
    : Object(InObject)
    , Path(std::move(InPath))
    , Unknown(InUnknownKeys) {
    if (!Object.is_object()) {
        Error = std::format("{} must be an object", Path);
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

bool JsonObjectReader::Has(std::string_view Key) const {
    return Object.is_object() && Object.find(Key) != Object.end();
}

std::vector<std::string> JsonObjectReader::Keys() const {
    std::vector<std::string> Result;
    if (Object.is_object()) {
        for (const auto& [Key, Unused] : Object.items()) {
            Result.push_back(Key);
        }
    }
    return Result;
}

const std::string* JsonObjectReader::TakeString(std::string_view Key) {
    const nlohmann::json* Value = Take(Key);
    if (Value == nullptr) {
        return nullptr;
    }
    const std::string* Text = JsonAsString(*Value);
    if (Text == nullptr) {
        Fail(Key, "must be a string");
    }
    return Text;
}

const nlohmann::json* JsonObjectReader::TakeObject(std::string_view Key) {
    const nlohmann::json* Value = Take(Key);
    if (Value != nullptr && !Value->is_object()) {
        Fail(Key, "must be an object");
        return nullptr;
    }
    return Value;
}

const nlohmann::json* JsonObjectReader::TakeArray(std::string_view Key) {
    const nlohmann::json* Value = Take(Key);
    if (Value != nullptr && !Value->is_array()) {
        Fail(Key, "must be an array");
        return nullptr;
    }
    return Value;
}

void JsonObjectReader::Absorb(JsonObjectReader& Child) {
    std::string ChildError;
    if (!Child.Finish(ChildError) && Error.empty()) {
        Error = std::move(ChildError);
    }
}

void JsonObjectReader::FailUnknownName(
    std::string_view Key,
    std::string_view Name,
    std::span<const std::string_view> Known
) {
    std::string KnownText;
    for (const std::string_view KnownName : Known) {
        KnownText += KnownText.empty() ? std::string(KnownName) : std::format(", {}", KnownName);
    }
    Fail(Key, std::format("unknown value '{}' (known: {})", Name, KnownText));
}

std::string JsonObjectReader::ElementPath(std::string_view Key, usize Index) const {
    return std::format("{}[{}]", ChildPath(Key), Index);
}

void JsonObjectReader::ReadRaw(std::string_view Key, nlohmann::json& OutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        OutValue = *Value;
    }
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

void JsonObjectReader::Read(std::string_view Key, f64& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        const std::optional<f64> Parsed = JsonAsF64(*Value);
        if (!Parsed) {
            Fail(Key, "must be a finite number");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, i32& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        const std::optional<i32> Parsed = JsonAsI32(*Value);
        if (!Parsed) {
            Fail(Key, "must be an integer from -2147483648 to 2147483647");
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
    if (const std::string* Parsed = TakeString(Key)) {
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, std::vector<std::string>& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        std::optional<std::vector<std::string>> Parsed =
            JsonAsVector<std::string>(*Value, [](const nlohmann::json& Item) -> std::optional<std::string> {
                const std::string* Text = JsonAsString(Item);
                return Text != nullptr ? std::optional<std::string>(*Text) : std::nullopt;
            });
        if (!Parsed) {
            Fail(Key, "must be an array of strings");
            return;
        }
        InOutValue = std::move(*Parsed);
    }
}

void JsonObjectReader::Read(std::string_view Key, std::vector<f32>& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        std::optional<std::vector<f32>> Parsed = JsonAsVector<f32>(*Value, JsonAsF32);
        if (!Parsed) {
            Fail(Key, "must be an array of finite numbers");
            return;
        }
        InOutValue = std::move(*Parsed);
    }
}

void JsonObjectReader::Read(std::string_view Key, std::vector<i32>& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        std::optional<std::vector<i32>> Parsed = JsonAsVector<i32>(*Value, JsonAsI32);
        if (!Parsed) {
            Fail(Key, "must be an array of integers from -2147483648 to 2147483647");
            return;
        }
        InOutValue = std::move(*Parsed);
    }
}

void JsonObjectReader::Read(std::string_view Key, std::vector<u32>& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        std::optional<std::vector<u32>> Parsed = JsonAsVector<u32>(*Value, JsonAsU32);
        if (!Parsed) {
            Fail(Key, "must be an array of integers from 0 to 4294967295");
            return;
        }
        InOutValue = std::move(*Parsed);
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

void JsonObjectReader::Read(std::string_view Key, u64& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        const std::optional<u64> Parsed = JsonAsU64(*Value);
        if (!Parsed) {
            Fail(Key, "must be a non-negative integer");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, Vec4& InOutValue) {
    if (const nlohmann::json* Value = Take(Key)) {
        std::array<f32, 4> Parsed{};
        if (!JsonAsFloats(*Value, Parsed)) {
            Fail(Key, "must be an array of 4 finite numbers");
            return;
        }
        InOutValue = Vec4{Parsed[0], Parsed[1], Parsed[2], Parsed[3]};
    }
}

bool JsonObjectReader::Finish(std::string& OutError) {
    if (Error.empty() && Object.is_object() && Unknown == UnknownKeys::Reject) {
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
