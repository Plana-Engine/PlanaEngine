#include "JsonSchemaCheck.h"

#include <format>
#include <optional>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Types.h"

namespace plana::agent {

namespace {

// The JSON Schema name of a value's type, for error messages.
[[nodiscard]] std::string_view SchemaTypeName(const core::Json& Value) {
    switch (Value.GetKind()) {
        case core::Json::Kind::Null:
            return "null";
        case core::Json::Kind::Bool:
            return "boolean";
        case core::Json::Kind::Integer:
        case core::Json::Kind::Unsigned:
            return "integer";
        case core::Json::Kind::Number:
            return "number";
        case core::Json::Kind::String:
            return "string";
        case core::Json::Kind::Array:
            return "array";
        case core::Json::Kind::Object:
            return "object";
    }
    return "unknown";
}

[[nodiscard]] bool MatchesTypeName(const core::Json& Value, std::string_view TypeName) {
    if (TypeName == "object") {
        return Value.IsObject();
    }
    if (TypeName == "array") {
        return Value.IsArray();
    }
    if (TypeName == "string") {
        return Value.IsString();
    }
    if (TypeName == "boolean") {
        return Value.IsBool();
    }
    if (TypeName == "integer") {
        return Value.IsInteger();
    }
    if (TypeName == "number") {
        return Value.IsNumber();
    }
    if (TypeName == "null") {
        return Value.IsNull();
    }
    return false;
}

[[nodiscard]] bool CheckType(
    const core::Json& Value,
    const core::Json& AllowedTypes,
    std::string_view Path,
    std::string& OutError
) {
    if (const std::string* TypeName = AllowedTypes.AsString()) {
        if (MatchesTypeName(Value, *TypeName)) {
            return true;
        }
    } else if (AllowedTypes.IsArray()) {
        for (const core::Json& Option : AllowedTypes.Elements()) {
            if (const std::string* OptionName = Option.AsString();
                OptionName != nullptr && MatchesTypeName(Value, *OptionName)) {
                return true;
            }
        }
    }
    OutError = std::format(
        "{} must be of type {} (got {})",
        Path,
        core::ToCompactJsonText(AllowedTypes),
        SchemaTypeName(Value)
    );
    return false;
}

[[nodiscard]] std::string ListKeys(const core::Json& Properties) {
    std::string Names;
    for (const auto& [Key, Unused] : Properties.Members()) {
        Names += Names.empty() ? Key : ", " + Key;
    }
    return Names.empty() ? std::string{"none"} : Names;
}

[[nodiscard]] bool CheckObject(
    const core::Json& Value,
    const core::Json& Schema,
    std::string_view Path,
    std::string& OutError
) {
    static const core::Json NoProperties = core::Json::MakeObject();
    const auto PropertiesIt = Schema.Find("properties");
    const core::Json& Properties = (PropertiesIt != nullptr && PropertiesIt->IsObject()) ? *PropertiesIt : NoProperties;
    const auto AdditionalIt = Schema.Find("additionalProperties");

    if (const auto RequiredIt = Schema.Find("required"); RequiredIt != nullptr && RequiredIt->IsArray()) {
        for (const core::Json& RequiredKey : RequiredIt->Elements()) {
            if (const std::string* Key = RequiredKey.AsString(); Key != nullptr && !Value.Contains(*Key)) {
                OutError = std::format("{} is missing required '{}'", Path, *Key);
                return false;
            }
        }
    }

    for (const auto& [Key, Member] : Value.Members()) {
        const std::string MemberPath = std::format("{}.{}", Path, Key);
        if (const auto PropertyIt = Properties.Find(Key); PropertyIt != nullptr) {
            if (!CheckJsonAgainstSchema(Member, *PropertyIt, MemberPath, OutError)) {
                return false;
            }
            continue;
        }
        if (AdditionalIt == nullptr || AdditionalIt->AsBool() == true) {
            continue;
        }
        if (AdditionalIt->IsObject()) {
            if (!CheckJsonAgainstSchema(Member, *AdditionalIt, MemberPath, OutError)) {
                return false;
            }
            continue;
        }
        OutError = std::format("{} has unknown key '{}' (allowed: {})", Path, Key, ListKeys(Properties));
        return false;
    }
    return true;
}

[[nodiscard]] bool CheckArray(
    const core::Json& Value,
    const core::Json& Schema,
    std::string_view Path,
    std::string& OutError
) {
    const core::Json* MinItems = Schema.Find("minItems");
    if (const std::optional<u64> Min = MinItems != nullptr ? MinItems->AsU64() : std::nullopt;
        Min && Value.Size() < *Min) {
        OutError = std::format("{} needs at least {} items (got {})", Path, *Min, Value.Size());
        return false;
    }
    const core::Json* MaxItems = Schema.Find("maxItems");
    if (const std::optional<u64> Max = MaxItems != nullptr ? MaxItems->AsU64() : std::nullopt;
        Max && Value.Size() > *Max) {
        OutError = std::format("{} allows at most {} items (got {})", Path, *Max, Value.Size());
        return false;
    }
    const auto ItemsIt = Schema.Find("items");
    if (ItemsIt == nullptr || !ItemsIt->IsObject()) {
        return true;
    }
    usize Index = 0;
    for (const core::Json& Item : Value.Elements()) {
        if (!CheckJsonAgainstSchema(Item, *ItemsIt, std::format("{}[{}]", Path, Index++), OutError)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool CheckNumberRange(
    const core::Json& Value,
    const core::Json& Schema,
    std::string_view Path,
    std::string& OutError
) {
    const std::optional<f64> Number = Value.AsF64();
    if (!Number) {
        OutError = std::format("{} must be a finite number", Path);
        return false;
    }
    const core::Json* MinimumJson = Schema.Find("minimum");
    if (const std::optional<f64> Minimum = MinimumJson != nullptr ? MinimumJson->AsF64() : std::nullopt;
        Minimum && *Number < *Minimum) {
        OutError = std::format("{} must be >= {} (got {})", Path, *Minimum, *Number);
        return false;
    }
    const core::Json* MaximumJson = Schema.Find("maximum");
    if (const std::optional<f64> Maximum = MaximumJson != nullptr ? MaximumJson->AsF64() : std::nullopt;
        Maximum && *Number > *Maximum) {
        OutError = std::format("{} must be <= {} (got {})", Path, *Maximum, *Number);
        return false;
    }
    return true;
}

}  // namespace

bool CheckJsonAgainstSchema(
    const core::Json& Value,
    const core::Json& Schema,
    std::string_view Path,
    std::string& OutError
) {
    if (!Schema.IsObject()) {
        return true;
    }
    if (const auto TypeIt = Schema.Find("type"); TypeIt != nullptr && !CheckType(Value, *TypeIt, Path, OutError)) {
        return false;
    }
    if (const auto EnumIt = Schema.Find("enum"); EnumIt != nullptr && EnumIt->IsArray()) {
        bool Found = false;
        for (const core::Json& Option : EnumIt->Elements()) {
            Found = Found || Option == Value;
        }
        if (!Found) {
            OutError = std::format(
                "{} must be one of {} (got {})",
                Path,
                core::ToCompactJsonText(*EnumIt),
                core::ToCompactJsonText(Value)
            );
            return false;
        }
    }
    if (Value.IsNumber()) {
        return CheckNumberRange(Value, Schema, Path, OutError);
    }
    if (Value.IsObject()) {
        return CheckObject(Value, Schema, Path, OutError);
    }
    if (Value.IsArray()) {
        return CheckArray(Value, Schema, Path, OutError);
    }
    return true;
}

void CloseObjectSchemas(core::Json& Schema) {
    if (!Schema.IsObject()) {
        return;
    }
    if (const auto PropertiesIt = Schema.Find("properties"); PropertiesIt != nullptr && PropertiesIt->IsObject()) {
        for (const auto& [Key, Unused] : PropertiesIt->Members()) {
            if (core::Json* Property = PropertiesIt->Find(Key)) {
                CloseObjectSchemas(*Property);
            }
        }
        if (!Schema.Contains("additionalProperties")) {
            Schema["additionalProperties"] = false;
        }
    }
    if (const auto AdditionalIt = Schema.Find("additionalProperties"); AdditionalIt != nullptr) {
        CloseObjectSchemas(*AdditionalIt);
    }
    if (const auto ItemsIt = Schema.Find("items"); ItemsIt != nullptr) {
        CloseObjectSchemas(*ItemsIt);
    }
}

}  // namespace plana::agent
