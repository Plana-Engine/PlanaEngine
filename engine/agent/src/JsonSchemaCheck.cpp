#include "JsonSchemaCheck.h"

#include <format>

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
    if (AllowedTypes.is_string()) {
        if (MatchesTypeName(Value, AllowedTypes.get_ref<const std::string&>())) {
            return true;
        }
    } else if (AllowedTypes.is_array()) {
        for (const nlohmann::json& Option : AllowedTypes) {
            if (Option.is_string() && MatchesTypeName(Value, Option.get_ref<const std::string&>())) {
                return true;
            }
        }
    }
    OutError = std::format("{} must be of type {} (got {})", Path, AllowedTypes.dump(), Value.type_name());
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
            if (RequiredKey.is_string() && !Value.contains(RequiredKey.get_ref<const std::string&>())) {
                OutError = std::format("{} is missing required '{}'", Path, RequiredKey.get<std::string>());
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
        if (AdditionalIt == Schema.end() || (AdditionalIt->is_boolean() && AdditionalIt->get<bool>())) {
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
    if (const auto MinIt = Schema.find("minItems"); MinIt != Schema.end() && Value.size() < MinIt->get<usize>()) {
        OutError = std::format("{} needs at least {} items (got {})", Path, MinIt->get<usize>(), Value.size());
        return false;
    }
    if (const auto MaxIt = Schema.find("maxItems"); MaxIt != Schema.end() && Value.size() > MaxIt->get<usize>()) {
        OutError = std::format("{} allows at most {} items (got {})", Path, MaxIt->get<usize>(), Value.size());
        return false;
    }
    const auto ItemsIt = Schema.find("items");
    if (ItemsIt == Schema.end() || !ItemsIt->is_object()) {
        return true;
    }
    for (usize Index = 0; Index < Value.size(); ++Index) {
        if (!CheckJsonAgainstSchema(Value[Index], *ItemsIt, std::format("{}[{}]", Path, Index), OutError)) {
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
    const f64 Number = Value.get<f64>();
    if (const auto MinIt = Schema.find("minimum"); MinIt != Schema.end() && Number < MinIt->get<f64>()) {
        OutError = std::format("{} must be >= {} (got {})", Path, MinIt->dump(), Value.dump());
        return false;
    }
    if (const auto MaxIt = Schema.find("maximum"); MaxIt != Schema.end() && Number > MaxIt->get<f64>()) {
        OutError = std::format("{} must be <= {} (got {})", Path, MaxIt->dump(), Value.dump());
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
            OutError = std::format("{} must be one of {} (got {})", Path, EnumIt->dump(), Value.dump());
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
