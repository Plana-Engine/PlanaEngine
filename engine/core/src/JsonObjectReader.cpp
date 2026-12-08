#include "plana/core/JsonObjectReader.h"

#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <utility>

namespace plana::core {

namespace {

// Reads every element of Value with Convert (std::optional<ElementType>(const Json&)); nullopt when Value is not an
// array or any element does not convert.
template <typename ElementType, typename ConvertFunction>
[[nodiscard]] std::optional<std::vector<ElementType>> JsonAsVector(const Json& Value, ConvertFunction Convert) {
    if (!Value.IsArray()) {
        return std::nullopt;
    }
    std::vector<ElementType> Parsed;
    Parsed.reserve(Value.Size());
    for (const Json& Item : Value.Elements()) {
        std::optional<ElementType> Element = Convert(Item);
        if (!Element) {
            return std::nullopt;
        }
        Parsed.push_back(std::move(*Element));
    }
    return Parsed;
}

// True when Value is an array of exactly Out.size() numbers that stay finite as f32; fills Out.
[[nodiscard]] bool JsonAsFloats(const Json& Value, std::span<f32> Out) {
    const std::span<const Json> Elements = Value.Elements();
    if (!Value.IsArray() || Elements.size() != Out.size()) {
        return false;
    }
    for (usize Index = 0; Index < Out.size(); ++Index) {
        const std::optional<f32> Number = Elements[Index].AsF32();
        if (!Number) {
            return false;
        }
        Out[Index] = *Number;
    }
    return true;
}

}  // namespace

JsonObjectReader::JsonObjectReader(const Json& InObject, std::string InPath, UnknownKeys InUnknownKeys)
    : Object(InObject)
    , Path(std::move(InPath))
    , Unknown(InUnknownKeys) {
    if (!Object.IsObject()) {
        Error = std::format("{} must be an object", Path);
    }
}

const Json* JsonObjectReader::Take(std::string_view Key) {
    if (!Object.IsObject()) {
        return nullptr;
    }
    ReadKeys.emplace_back(Key);
    return Object.Find(Key);
}

const Json* JsonObjectReader::Find(std::string_view Key) {
    return Take(Key);
}

bool JsonObjectReader::Has(std::string_view Key) const {
    return Object.Contains(Key);
}

std::vector<std::string> JsonObjectReader::Keys() const {
    std::vector<std::string> Result;
    for (const JsonMember& Member : Object.Members()) {
        Result.push_back(Member.Key);
    }
    return Result;
}

const std::string* JsonObjectReader::TakeString(std::string_view Key) {
    const Json* Value = Take(Key);
    if (Value == nullptr) {
        return nullptr;
    }
    const std::string* Text = Value->AsString();
    if (Text == nullptr) {
        Fail(Key, "must be a string");
    }
    return Text;
}

const Json* JsonObjectReader::TakeObject(std::string_view Key) {
    const Json* Value = Take(Key);
    if (Value != nullptr && !Value->IsObject()) {
        Fail(Key, "must be an object");
        return nullptr;
    }
    return Value;
}

const Json* JsonObjectReader::TakeArray(std::string_view Key) {
    const Json* Value = Take(Key);
    if (Value != nullptr && !Value->IsArray()) {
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

void JsonObjectReader::ReadRaw(std::string_view Key, Json& OutValue) {
    if (const Json* Value = Take(Key)) {
        OutValue = *Value;
    }
}

JsonObjectReader::JsonObjectReader(const nlohmann::json& InObject, std::string InPath, UnknownKeys InUnknownKeys)
    : JsonObjectReader(std::make_shared<const Json>(InObject), std::move(InPath), InUnknownKeys) {}

JsonObjectReader::JsonObjectReader(std::shared_ptr<const Json> InOwned, std::string InPath, UnknownKeys InUnknownKeys)
    : JsonObjectReader(*InOwned, std::move(InPath), InUnknownKeys) {
    Owned = std::move(InOwned);
}

void JsonObjectReader::ReadRaw(std::string_view Key, nlohmann::json& OutValue) {
    if (const Json* Value = Take(Key)) {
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
    if (const Json* Value = Take(Key)) {
        const std::optional<bool> Parsed = Value->AsBool();
        if (!Parsed) {
            Fail(Key, "must be true or false");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, f32& InOutValue) {
    if (const Json* Value = Take(Key)) {
        const std::optional<f32> Parsed = Value->AsF32();
        if (!Parsed) {
            Fail(Key, "must be a finite number");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, f64& InOutValue) {
    if (const Json* Value = Take(Key)) {
        const std::optional<f64> Parsed = Value->AsF64();
        if (!Parsed) {
            Fail(Key, "must be a finite number");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, i32& InOutValue) {
    if (const Json* Value = Take(Key)) {
        const std::optional<i32> Parsed = Value->AsI32();
        if (!Parsed) {
            Fail(Key, "must be an integer from -2147483648 to 2147483647");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, i64& InOutValue) {
    if (const Json* Value = Take(Key)) {
        const std::optional<i64> Parsed = Value->AsI64();
        if (!Parsed) {
            Fail(Key, "must be an integer");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, u32& InOutValue) {
    if (const Json* Value = Take(Key)) {
        const std::optional<u32> Parsed = Value->AsU32();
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
    if (const Json* Value = Take(Key)) {
        std::optional<std::vector<std::string>> Parsed =
            JsonAsVector<std::string>(*Value, [](const Json& Item) -> std::optional<std::string> {
                const std::string* Text = Item.AsString();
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
    if (const Json* Value = Take(Key)) {
        std::optional<std::vector<f32>> Parsed = JsonAsVector<f32>(*Value, [](const Json& Item) {
            return Item.AsF32();
        });
        if (!Parsed) {
            Fail(Key, "must be an array of finite numbers");
            return;
        }
        InOutValue = std::move(*Parsed);
    }
}

void JsonObjectReader::Read(std::string_view Key, std::vector<i32>& InOutValue) {
    if (const Json* Value = Take(Key)) {
        std::optional<std::vector<i32>> Parsed = JsonAsVector<i32>(*Value, [](const Json& Item) {
            return Item.AsI32();
        });
        if (!Parsed) {
            Fail(Key, "must be an array of integers from -2147483648 to 2147483647");
            return;
        }
        InOutValue = std::move(*Parsed);
    }
}

void JsonObjectReader::Read(std::string_view Key, std::vector<u32>& InOutValue) {
    if (const Json* Value = Take(Key)) {
        std::optional<std::vector<u32>> Parsed = JsonAsVector<u32>(*Value, [](const Json& Item) {
            return Item.AsU32();
        });
        if (!Parsed) {
            Fail(Key, "must be an array of integers from 0 to 4294967295");
            return;
        }
        InOutValue = std::move(*Parsed);
    }
}

void JsonObjectReader::Read(std::string_view Key, Vec2& InOutValue) {
    if (const Json* Value = Take(Key)) {
        std::array<f32, 2> Parsed{};
        if (!JsonAsFloats(*Value, Parsed)) {
            Fail(Key, "must be an array of 2 finite numbers");
            return;
        }
        InOutValue = Vec2{Parsed[0], Parsed[1]};
    }
}

void JsonObjectReader::Read(std::string_view Key, Vec3& InOutValue) {
    if (const Json* Value = Take(Key)) {
        std::array<f32, 3> Parsed{};
        if (!JsonAsFloats(*Value, Parsed)) {
            Fail(Key, "must be an array of 3 finite numbers");
            return;
        }
        InOutValue = Vec3{Parsed[0], Parsed[1], Parsed[2]};
    }
}

void JsonObjectReader::Read(std::string_view Key, u64& InOutValue) {
    if (const Json* Value = Take(Key)) {
        const std::optional<u64> Parsed = Value->AsU64();
        if (!Parsed) {
            Fail(Key, "must be a non-negative integer");
            return;
        }
        InOutValue = *Parsed;
    }
}

void JsonObjectReader::Read(std::string_view Key, Vec4& InOutValue) {
    if (const Json* Value = Take(Key)) {
        std::array<f32, 4> Parsed{};
        if (!JsonAsFloats(*Value, Parsed)) {
            Fail(Key, "must be an array of 4 finite numbers");
            return;
        }
        InOutValue = Vec4{Parsed[0], Parsed[1], Parsed[2], Parsed[3]};
    }
}

bool JsonObjectReader::Finish(std::string& OutError) {
    if (Error.empty() && Object.IsObject() && Unknown == UnknownKeys::Reject) {
        for (const auto& [Key, Unused] : Object.Members()) {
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
