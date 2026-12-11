#include "JsonSchemaCheck.h"

#include <format>
#include <optional>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Result.h"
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

[[nodiscard]] core::Result<void> CheckType(
    const core::Json& Value,
    const core::Json& AllowedTypes,
    std::string_view Path
) {
    if (const std::string* TypeName = AllowedTypes.AsString()) {
        if (MatchesTypeName(Value, *TypeName)) {
            return {};
        }
    } else if (AllowedTypes.IsArray()) {
        for (const core::Json& Option : AllowedTypes.Elements()) {
            if (const std::string* OptionName = Option.AsString();
                OptionName != nullptr && MatchesTypeName(Value, *OptionName)) {
                return {};
            }
        }
    }
    return core::Fail(
        core::ErrorCode::InvalidData,
        std::format(
            "{} must be of type {} (got {})",
            Path,
            core::ToCompactJsonText(AllowedTypes),
            SchemaTypeName(Value)
        )
    );
}

[[nodiscard]] std::string ListKeys(const core::Json& Properties) {
    std::string Names;
    for (const auto& [Key, Unused] : Properties.Members()) {
        Names += Names.empty() ? Key : ", " + Key;
    }
    return Names.empty() ? std::string{"none"} : Names;
}

[[nodiscard]] core::Result<void> CheckObject(const core::Json& Value, const core::Json& Schema, std::string_view Path) {
    static const core::Json NoProperties = core::Json::MakeObject();
    const auto PropertiesIt = Schema.Find("properties");
    const core::Json& Properties = (PropertiesIt != nullptr && PropertiesIt->IsObject()) ? *PropertiesIt : NoProperties;
    const auto AdditionalIt = Schema.Find("additionalProperties");

    for (const auto& [Key, Member] : Value.Members()) {
        const std::string MemberPath = std::format("{}.{}", Path, Key);
        if (const auto PropertyIt = Properties.Find(Key); PropertyIt != nullptr) {
            if (core::Result<void> Checked = CheckJsonAgainstSchema(Member, *PropertyIt, MemberPath); !Checked) {
                return Checked;
            }
            continue;
        }
        if (AdditionalIt == nullptr || AdditionalIt->AsBool() == true) {
            continue;
        }
        if (AdditionalIt->IsObject()) {
            if (core::Result<void> Checked = CheckJsonAgainstSchema(Member, *AdditionalIt, MemberPath); !Checked) {
                return Checked;
            }
            continue;
        }
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} has unknown key '{}' (allowed: {})", Path, Key, ListKeys(Properties))
        );
    }

    // Unknown keys are checked first: a misspelled or wrong key ('entity_id' for 'uuid') names itself.
    if (const auto RequiredIt = Schema.Find("required"); RequiredIt != nullptr && RequiredIt->IsArray()) {
        for (const core::Json& RequiredKey : RequiredIt->Elements()) {
            if (const std::string* Key = RequiredKey.AsString(); Key != nullptr && !Value.Contains(*Key)) {
                return core::Fail(core::ErrorCode::InvalidData, std::format("{} is missing required '{}'", Path, *Key));
            }
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckArray(const core::Json& Value, const core::Json& Schema, std::string_view Path) {
    const core::Json* MinItems = Schema.Find("minItems");
    if (const std::optional<u64> Min = MinItems != nullptr ? MinItems->AsU64() : std::nullopt;
        Min && Value.Size() < *Min) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} needs at least {} items (got {})", Path, *Min, Value.Size())
        );
    }
    const core::Json* MaxItems = Schema.Find("maxItems");
    if (const std::optional<u64> Max = MaxItems != nullptr ? MaxItems->AsU64() : std::nullopt;
        Max && Value.Size() > *Max) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} allows at most {} items (got {})", Path, *Max, Value.Size())
        );
    }
    const auto ItemsIt = Schema.Find("items");
    if (ItemsIt == nullptr || !ItemsIt->IsObject()) {
        return {};
    }
    usize Index = 0;
    for (const core::Json& Item : Value.Elements()) {
        if (core::Result<void> Checked = CheckJsonAgainstSchema(Item, *ItemsIt, std::format("{}[{}]", Path, Index++));
            !Checked) {
            return Checked;
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckNumberRange(
    const core::Json& Value,
    const core::Json& Schema,
    std::string_view Path
) {
    const std::optional<f64> Number = Value.AsF64();
    if (!Number) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} must be a finite number", Path));
    }
    const core::Json* MinimumJson = Schema.Find("minimum");
    if (const std::optional<f64> Minimum = MinimumJson != nullptr ? MinimumJson->AsF64() : std::nullopt;
        Minimum && *Number < *Minimum) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} must be >= {} (got {})", Path, *Minimum, *Number)
        );
    }
    const core::Json* MaximumJson = Schema.Find("maximum");
    if (const std::optional<f64> Maximum = MaximumJson != nullptr ? MaximumJson->AsF64() : std::nullopt;
        Maximum && *Number > *Maximum) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} must be <= {} (got {})", Path, *Maximum, *Number)
        );
    }
    return {};
}

}  // namespace

core::Result<void> CheckJsonAgainstSchema(const core::Json& Value, const core::Json& Schema, std::string_view Path) {
    if (!Schema.IsObject()) {
        return {};
    }
    if (const auto TypeIt = Schema.Find("type"); TypeIt != nullptr) {
        if (core::Result<void> Typed = CheckType(Value, *TypeIt, Path); !Typed) {
            return Typed;
        }
    }
    if (const auto EnumIt = Schema.Find("enum"); EnumIt != nullptr && EnumIt->IsArray()) {
        bool Found = false;
        for (const core::Json& Option : EnumIt->Elements()) {
            Found = Found || Option == Value;
        }
        if (!Found) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(
                    "{} must be one of {} (got {})",
                    Path,
                    core::ToCompactJsonText(*EnumIt),
                    core::ToCompactJsonText(Value)
                )
            );
        }
    }
    if (Value.IsNumber()) {
        return CheckNumberRange(Value, Schema, Path);
    }
    if (Value.IsObject()) {
        return CheckObject(Value, Schema, Path);
    }
    if (Value.IsArray()) {
        return CheckArray(Value, Schema, Path);
    }
    return {};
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
