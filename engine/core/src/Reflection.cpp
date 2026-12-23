#include "plana/core/Reflection.h"

#include <algorithm>
#include <format>

#include "plana/core/CanonicalJson.h"

namespace plana::core {

namespace {

[[nodiscard]] Json NumberListSchema(i32 Count) {
    return Json{{"type", "array"}, {"items", Json{{"type", "number"}}}, {"minItems", Count}, {"maxItems", Count}};
}

}  // namespace

Json BuildKindSchema(FieldKind Kind, FieldKind ElementKind) {
    switch (Kind) {
        case FieldKind::Bool:
            return Json{{"type", "boolean"}};
        case FieldKind::Int32:
        case FieldKind::Int64:
            return Json{{"type", "integer"}};
        case FieldKind::UInt32:
        case FieldKind::UInt64:
            return Json{{"type", "integer"}, {"minimum", 0}};
        case FieldKind::Float32:
        case FieldKind::Float64:
            return Json{{"type", "number"}};
        case FieldKind::String:
        case FieldKind::StringId:
        case FieldKind::Enum:
            return Json{{"type", "string"}};
        case FieldKind::EntityRef:
            return Json{{"type", "string"}, {"format", "entity name or uuid"}};
        case FieldKind::Vector2:
            return NumberListSchema(2);
        case FieldKind::Vector3:
        case FieldKind::WorldPosition64:
        case FieldKind::Quaternion:
            return NumberListSchema(3);
        case FieldKind::Vector4:
            return NumberListSchema(4);
        case FieldKind::Array:
            return Json{{"type", "array"}, {"items", BuildKindSchema(ElementKind, FieldKind::Int32)}};
        case FieldKind::Object:
            return Json{
                {"type", "object"},
                {"additionalProperties", Json{{"type", Json::MakeArray({"string", "number", "boolean"})}}},
            };
    }
    return Json::MakeObject();
}

namespace {

[[nodiscard]] bool KindSupportsRange(FieldKind Kind, FieldKind ElementKind) noexcept {
    switch (Kind) {
        case FieldKind::Int32:
        case FieldKind::UInt32:
        case FieldKind::Int64:
        case FieldKind::UInt64:
        case FieldKind::Float32:
        case FieldKind::Float64:
        case FieldKind::Vector2:
        case FieldKind::Vector3:
        case FieldKind::Vector4:
            return true;
        case FieldKind::Bool:
        case FieldKind::String:
        case FieldKind::StringId:
        case FieldKind::Quaternion:
        case FieldKind::WorldPosition64:
        case FieldKind::EntityRef:
        case FieldKind::Enum:
        case FieldKind::Object:
            return false;
        case FieldKind::Array:
            return ElementKind != FieldKind::Array && KindSupportsRange(ElementKind, FieldKind::Int32);
    }
    return false;
}

}  // namespace

Json FieldDescriptor::BuildJsonSchema() const {
    Json Schema = ValueSchema ? ValueSchema() : BuildKindSchema(Kind, ElementKind);
    if (!Description.empty()) {
        Schema["description"] = Description;
    }
    if (!AllowedStrings.empty()) {
        Json Names = Json::MakeArray();
        for (const std::string& Name : AllowedStrings) {
            Names.PushBack(Name);
        }
        Schema["enum"] = std::move(Names);
    }

    if (HasRange()) {
        Json* Target = &Schema;
        for (;;) {
            if (Target->Contains("anyOf")) {
                Target = &(*Target)["anyOf"][usize{0}];
            } else if (std::as_const(*Target)["type"] == "array") {
                Target = &(*Target)["items"];
            } else {
                break;
            }
        }
        if (Minimum.has_value()) {
            (*Target)["minimum"] = *Minimum;
        }
        if (Maximum.has_value()) {
            (*Target)["maximum"] = *Maximum;
        }
    }
    if (Step > 0.0) {
        Schema["x_step"] = Step;
    }
    if (HasFieldFlag(Flags, FieldFlags::LinearColor)) {
        Schema["x_linear_color"] = true;
    }
    Schema["readOnly"] = HasFieldFlag(Flags, FieldFlags::ReadOnly);
    Schema["x_transient"] = HasFieldFlag(Flags, FieldFlags::Transient);
    return Schema;
}

bool FieldDescriptor::PassesFilter(FieldFilter Filter) const noexcept {
    switch (Filter) {
        case FieldFilter::All:
            return true;
        case FieldFilter::Saved:
            return !HasFieldFlag(Flags, FieldFlags::Transient);
        case FieldFilter::Editable:
            return !HasFieldFlag(Flags, FieldFlags::ReadOnly);
    }
    return false;
}

Result<void> FieldDescriptor::WriteJson(void* Instance, const Json& Value) const {
    const std::string* Text = Value.AsString();
    if (!AllowedStrings.empty() && Text != nullptr &&
        std::ranges::find(AllowedStrings, *Text) == AllowedStrings.end()) {
        std::string Known;
        for (const std::string& Name : AllowedStrings) {
            Known += Known.empty() ? Name : ", " + Name;
        }
        return Fail(ErrorCode::InvalidData, std::format("unknown value '{}' (known: {})", *Text, Known));
    }
    if (Result<void> Within = CheckLimits(Minimum, Maximum, Value); !Within) {
        return Within;
    }
    return AssignJson(Instance, Value);
}

bool FieldDescriptor::SupportsRange() const noexcept {
    return KindSupportsRange(Kind, ElementKind);
}

Result<void> FieldDescriptor::CheckLimits(std::optional<f64> Min, std::optional<f64> Max, const Json& Value) {
    const auto Describe = [&Min, &Max]() {
        if (Min.has_value() && Max.has_value()) {
            return std::format("allowed range is {} to {}", *Min, *Max);
        }
        if (Min.has_value()) {
            return std::format("allowed values are {} or more", *Min);
        }
        return std::format("allowed values are {} or less", *Max);
    };
    const auto CheckOne = [&](const Json& Item) -> Result<void> {
        const std::optional<f64> Number = Item.AsF64();
        if (!Number) {
            return {};
        }
        if ((Min.has_value() && !(*Number >= *Min)) || (Max.has_value() && !(*Number <= *Max))) {
            return Fail(
                ErrorCode::InvalidData,
                std::format("value {} is out of range: {}", ToCompactJsonText(Item), Describe())
            );
        }
        return {};
    };
    if (Value.IsArray()) {
        for (const Json& Item : Value.Elements()) {
            if (Result<void> Within = Item.IsArray() ? CheckLimits(Min, Max, Item) : CheckOne(Item); !Within) {
                return Within;
            }
        }
        return {};
    }
    return CheckOne(Value);
}

std::string JsonKeyFromCppName(std::string_view CppName) {
    const auto IsUpper = [](char C) {
        return C >= 'A' && C <= 'Z';
    };
    const auto IsLowerOrDigit = [](char C) {
        return (C >= 'a' && C <= 'z') || (C >= '0' && C <= '9');
    };
    std::string Key;
    Key.reserve(CppName.size() + 8u);
    for (usize Index = 0; Index < CppName.size(); ++Index) {
        const char C = CppName[Index];
        if (C == '.') {
            Key.push_back('_');
            continue;
        }
        if (IsUpper(C) && Index > 0u) {
            const char Previous = CppName[Index - 1u];
            const bool NextIsLower =
                Index + 1u < CppName.size() && CppName[Index + 1u] >= 'a' && CppName[Index + 1u] <= 'z';
            if (IsLowerOrDigit(Previous) || (IsUpper(Previous) && NextIsLower)) {
                Key.push_back('_');
            }
        }
        Key.push_back(IsUpper(C) ? static_cast<char>(C - 'A' + 'a') : C);
    }
    return Key;
}

const FieldDescriptor* TypeDescriptor::FindField(std::string_view JsonKey) const noexcept {
    for (const FieldDescriptor& Field : Fields) {
        if (Field.JsonKey == JsonKey) {
            return &Field;
        }
    }
    return nullptr;
}

Json TypeDescriptor::ToJson(const void* Instance, FieldFilter Filter) const {
    Json Result = Json::MakeObject();
    for (const FieldDescriptor& Field : Fields) {
        if (!Field.PassesFilter(Filter)) {
            continue;
        }
        Result[Field.JsonKey] = Field.ReadJson(Instance, Filter);
    }
    return Result;
}

Result<void> TypeDescriptor::PatchFromJson(void* Instance, const Json& PatchJson, FieldFilter Filter) const {
    if (Instance == nullptr) {
        return Fail(ErrorCode::Internal, std::format("{}: null target instance", Name));
    }
    if (!PatchJson.IsObject()) {
        return Fail(ErrorCode::InvalidData, std::format("{}: expected JSON object", Name));
    }

    struct ResolvedFieldWrite {
        const FieldDescriptor* Field = nullptr;
        std::string_view Key;
        const Json* Value = nullptr;
    };

    std::vector<ResolvedFieldWrite> Writes;
    Writes.reserve(PatchJson.Size());
    for (const auto& [Key, Value] : PatchJson.Members()) {
        const FieldDescriptor* Field = FindField(Key);
        if (Field == nullptr) {
            std::string Known;
            for (const FieldDescriptor& Candidate : Fields) {
                if (Candidate.PassesFilter(Filter)) {
                    Known += Known.empty() ? "" : ", ";
                    Known += Candidate.JsonKey;
                }
            }
            return Fail(
                ErrorCode::InvalidData,
                std::format("{}: unknown field '{}' (known: {})", Name, Key, Known.empty() ? "none" : Known)
            );
        }
        if (!Field->PassesFilter(Filter)) {
            return Fail(
                ErrorCode::Refused,
                Filter == FieldFilter::Editable ? std::format("{}.{}: read-only runtime field", Name, Key)
                                                : std::format("{}.{}: transient field is not saved in files", Name, Key)
            );
        }
        Writes.push_back(
            ResolvedFieldWrite{
                .Field = Field,
                .Key = Key,
                .Value = &Value,
            }
        );
    }

    const auto ApplyWrites = [&](void* TargetInstance) -> Result<void> {
        for (const ResolvedFieldWrite& Item : Writes) {
            if (Result<void> Written = Item.Field->WriteJson(TargetInstance, *Item.Value); !Written) {
                return Fail(std::move(Written).error().WithContext(std::format("{}.{}", Name, Item.Key)));
            }
        }
        return {};
    };
    return EditCopyThenCommit ? EditCopyThenCommit(Instance, ApplyWrites) : ApplyWrites(Instance);
}

Result<void> TypeDescriptor::CheckRequiredFields(const Json& Object) const {
    for (const FieldDescriptor& Field : Fields) {
        if (!HasFieldFlag(Field.Flags, FieldFlags::Required)) {
            continue;
        }
        const Json* Value = Object.IsObject() ? Object.Find(Field.JsonKey) : nullptr;
        if (Value == nullptr || Value->IsNull()) {
            return Fail(
                ErrorCode::InvalidData,
                Field.Description.empty()
                    ? std::format("{}: missing required field '{}'", Name, Field.JsonKey)
                    : std::format("{}: missing required field '{}' ({})", Name, Field.JsonKey, Field.Description)
            );
        }
    }
    return {};
}

Json TypeDescriptor::BuildJsonSchema() const {
    Json Properties = Json::MakeObject();
    Json RequiredKeys = Json::MakeArray();
    for (const FieldDescriptor& Field : Fields) {
        Properties[Field.JsonKey] = Field.BuildJsonSchema();
        if (HasFieldFlag(Field.Flags, FieldFlags::Required)) {
            RequiredKeys.PushBack(Field.JsonKey);
        }
    }

    Json Schema{
        {"type", "object"},
        {"title", Name},
        {"additionalProperties", false},
        {"properties", std::move(Properties)},
    };
    if (!RequiredKeys.IsEmpty()) {
        Schema["required"] = std::move(RequiredKeys);
    }
    if (!Description.empty()) {
        Schema["description"] = Description;
    }
    return Schema;
}

}  // namespace plana::core
