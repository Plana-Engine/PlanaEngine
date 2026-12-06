#include "JsonSchemaCheck.h"

#include <format>
#include <optional>

#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonRead.h"
#include "plana/core/Types.h"

namespace plana::agent {

namespace {

[[nodiscard]] bool MatchesTypeName(const nlohmann::json& Value, std::string_view TypeName) {
    if (TypeName == "object") {
        return Value.is_object();
    }
    if (TypeName == "array") {
        return Value.is_array();
    }
    if (TypeName == "string") {
        return Value.is_string();
    }
    if (TypeName == "boolean") {
        return Value.is_boolean();
    }
    if (TypeName == "integer") {
        return Value.is_number_integer();
    }
    if (TypeName == "number") {
        return Value.is_number();
    }
    if (TypeName == "null") {
        return Value.is_null();
    }
    return false;
}

[[nodiscard]] bool CheckType(
    const nlohmann::json& Value,
    const nlohmann::json& AllowedTypes,
    std::string_view Path,
    std::string& OutError
) {
    if (const std::string* TypeName = core::JsonAsString(AllowedTypes)) {
        if (MatchesTypeName(Value, *TypeName)) {
            return true;
        }
    } else if (AllowedTypes.is_array()) {
        for (const nlohmann::json& Option : AllowedTypes) {
            if (const std::string* OptionName = core::JsonAsString(Option);
                OptionName != nullptr && MatchesTypeName(Value, *OptionName)) {
                return true;
            }
        }
    }
    OutError =
        std::format("{} must be of type {} (got {})", Path, core::ToCompactJsonText(AllowedTypes), Value.type_name());
    return false;
}

[[nodiscard]] std::string ListKeys(const nlohmann::json& Properties) {
    std::string Names;
    for (const auto& [Key, Unused] : Properties.items()) {
        Names += Names.empty() ? Key : ", " + Key;
    }
    return Names.empty() ? std::string{"none"} : Names;
}

[[nodiscard]] bool CheckObject(
    const nlohmann::json& Value,
    const nlohmann::json& Schema,
    std::string_view Path,
    std::string& OutError
) {
    static const nlohmann::json NoProperties = nlohmann::json::object();
    const auto PropertiesIt = Schema.find("properties");
    const nlohmann::json& Properties =
        (PropertiesIt != Schema.end() && PropertiesIt->is_object()) ? *PropertiesIt : NoProperties;
    const auto AdditionalIt = Schema.find("additionalProperties");

    if (const auto RequiredIt = Schema.find("required"); RequiredIt != Schema.end() && RequiredIt->is_array()) {
        for (const nlohmann::json& RequiredKey : *RequiredIt) {
            if (const std::string* Key = core::JsonAsString(RequiredKey); Key != nullptr && !Value.contains(*Key)) {
                OutError = std::format("{} is missing required '{}'", Path, *Key);
                return false;
            }
        }
    }

    for (const auto& [Key, Member] : Value.items()) {
        const std::string MemberPath = std::format("{}.{}", Path, Key);
        if (const auto PropertyIt = Properties.find(Key); PropertyIt != Properties.end()) {
            if (!CheckJsonAgainstSchema(Member, *PropertyIt, MemberPath, OutError)) {
                return false;
            }
            continue;
        }
        if (AdditionalIt == Schema.end() || core::JsonAsBool(*AdditionalIt) == true) {
            continue;
        }
        if (AdditionalIt->is_object()) {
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
    const nlohmann::json& Value,
    const nlohmann::json& Schema,
    std::string_view Path,
    std::string& OutError
) {
    const nlohmann::json* MinItems = core::JsonFind(Schema, "minItems");
    if (const std::optional<u64> Min = MinItems != nullptr ? core::JsonAsU64(*MinItems) : std::nullopt;
        Min && Value.size() < *Min) {
        OutError = std::format("{} needs at least {} items (got {})", Path, *Min, Value.size());
        return false;
    }
    const nlohmann::json* MaxItems = core::JsonFind(Schema, "maxItems");
    if (const std::optional<u64> Max = MaxItems != nullptr ? core::JsonAsU64(*MaxItems) : std::nullopt;
        Max && Value.size() > *Max) {
        OutError = std::format("{} allows at most {} items (got {})", Path, *Max, Value.size());
        return false;
    }
    const auto ItemsIt = Schema.find("items");
    if (ItemsIt == Schema.end() || !ItemsIt->is_object()) {
        return true;
    }
    usize Index = 0;
    for (const nlohmann::json& Item : Value) {
        if (!CheckJsonAgainstSchema(Item, *ItemsIt, std::format("{}[{}]", Path, Index++), OutError)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool CheckNumberRange(
    const nlohmann::json& Value,
    const nlohmann::json& Schema,
    std::string_view Path,
    std::string& OutError
) {
    const std::optional<f64> Number = core::JsonAsF64(Value);
    if (!Number) {
        OutError = std::format("{} must be a finite number", Path);
        return false;
    }
    const nlohmann::json* MinimumJson = core::JsonFind(Schema, "minimum");
    if (const std::optional<f64> Minimum = MinimumJson != nullptr ? core::JsonAsF64(*MinimumJson) : std::nullopt;
        Minimum && *Number < *Minimum) {
        OutError = std::format("{} must be >= {} (got {})", Path, *Minimum, *Number);
        return false;
    }
    const nlohmann::json* MaximumJson = core::JsonFind(Schema, "maximum");
    if (const std::optional<f64> Maximum = MaximumJson != nullptr ? core::JsonAsF64(*MaximumJson) : std::nullopt;
        Maximum && *Number > *Maximum) {
        OutError = std::format("{} must be <= {} (got {})", Path, *Maximum, *Number);
        return false;
    }
    return true;
}

}  // namespace

bool CheckJsonAgainstSchema(
    const nlohmann::json& Value,
    const nlohmann::json& Schema,
    std::string_view Path,
    std::string& OutError
) {
    if (!Schema.is_object()) {
        return true;
    }
    if (const auto TypeIt = Schema.find("type"); TypeIt != Schema.end() && !CheckType(Value, *TypeIt, Path, OutError)) {
        return false;
    }
    if (const auto EnumIt = Schema.find("enum"); EnumIt != Schema.end() && EnumIt->is_array()) {
        bool Found = false;
        for (const nlohmann::json& Option : *EnumIt) {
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
    if (Value.is_number()) {
        return CheckNumberRange(Value, Schema, Path, OutError);
    }
    if (Value.is_object()) {
        return CheckObject(Value, Schema, Path, OutError);
    }
    if (Value.is_array()) {
        return CheckArray(Value, Schema, Path, OutError);
    }
    return true;
}

void CloseObjectSchemas(nlohmann::json& Schema) {
    if (!Schema.is_object()) {
        return;
    }
    if (const auto PropertiesIt = Schema.find("properties");
        PropertiesIt != Schema.end() && PropertiesIt->is_object()) {
        for (auto& [Key, Property] : PropertiesIt->items()) {
            CloseObjectSchemas(Property);
        }
        if (!Schema.contains("additionalProperties")) {
            Schema["additionalProperties"] = false;
        }
    }
    if (const auto AdditionalIt = Schema.find("additionalProperties"); AdditionalIt != Schema.end()) {
        CloseObjectSchemas(*AdditionalIt);
    }
    if (const auto ItemsIt = Schema.find("items"); ItemsIt != Schema.end()) {
        CloseObjectSchemas(*ItemsIt);
    }
}

}  // namespace plana::agent
