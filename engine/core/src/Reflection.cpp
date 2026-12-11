#include "plana/core/Reflection.h"

#include "plana/core/CanonicalJson.h"

namespace plana::core {

namespace {

// The JSON schema of one value of Kind (ElementKind and EnumOptions only where Kind needs them).
[[nodiscard]] Json BuildKindSchema(FieldKind Kind, FieldKind ElementKind, const std::vector<EnumEntry>& EnumOptions) {
    Json Schema = Json::MakeObject();
    switch (Kind) {
        case FieldKind::Bool:
            Schema["type"] = "boolean";
            break;
        case FieldKind::Int32:
        case FieldKind::Int64:
            Schema["type"] = "integer";
            break;
        case FieldKind::UInt32:
        case FieldKind::UInt64:
            Schema["type"] = "integer";
            Schema["minimum"] = 0;
            break;
        case FieldKind::Float32:
        case FieldKind::Float64:
            Schema["type"] = "number";
            break;
        case FieldKind::String:
        case FieldKind::StringId:
            Schema["type"] = "string";
            break;
        case FieldKind::Uuid:
            Schema["type"] = "string";
            Schema["format"] = "uuid";
            break;
        case FieldKind::Vector2:
            Schema["type"] = "array";
            Schema["items"] = Json{{"type", "number"}};
            Schema["minItems"] = 2;
            Schema["maxItems"] = 2;
            break;
        case FieldKind::Vector3:
        case FieldKind::WorldPosition64:
            Schema["type"] = "array";
            Schema["items"] = Json{{"type", "number"}};
            Schema["minItems"] = 3;
            Schema["maxItems"] = 3;
            break;
        case FieldKind::Vector4:
        case FieldKind::Quaternion:
            Schema["type"] = "array";
            Schema["items"] = Json{{"type", "number"}};
            Schema["minItems"] = 4;
            Schema["maxItems"] = 4;
            break;
        case FieldKind::Enum: {
            Schema["type"] = "string";
            Json EnumValues = Json::MakeArray();
            for (const EnumEntry& Option : EnumOptions) {
                EnumValues.PushBack(Option.Name);
            }
            Schema["enum"] = std::move(EnumValues);
            break;
        }
        case FieldKind::Array:
            Schema["type"] = "array";
            Schema["items"] = BuildKindSchema(ElementKind, FieldKind::Int32, EnumOptions);
            break;
        case FieldKind::Object: {
            Schema["type"] = "object";
            Json ValueTypes = Json::MakeArray();
            ValueTypes.PushBack("string");
            ValueTypes.PushBack("number");
            ValueTypes.PushBack("boolean");
            Schema["additionalProperties"] = Json{{"type", std::move(ValueTypes)}};
            break;
        }
    }

    return Schema;
}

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
        case FieldKind::Uuid:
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
    Json Schema = BuildKindSchema(Kind, ElementKind, EnumOptions);
    if (!Description.empty()) {
        Schema["description"] = Description;
    }

    if (HasRange()) {
        // The numbers themselves: the field, a vector's items, or a list's items (or their items, for a list of
        // vectors).
        Json* Target = &Schema;
        while ((*Target)["type"] == "array") {
            Target = &(*Target)["items"];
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
    Schema["readOnly"] = !HasFieldFlag(Flags, FieldFlags::LiveTunable);
    Schema["x_serializable"] = HasFieldFlag(Flags, FieldFlags::Serializable);
    Schema["x_replicated"] = HasFieldFlag(Flags, FieldFlags::Replicated);
    Schema["x_live_tunable"] = HasFieldFlag(Flags, FieldFlags::LiveTunable);
    return Schema;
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
            return {};  // the field codec reports the wrong type or a non-finite number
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
        // A vector's numbers, a list's values, or a list of vectors.
        for (const Json& Item : Value.Elements()) {
            if (Result<void> Within = Item.IsArray() ? CheckLimits(Min, Max, Item) : CheckOne(Item); !Within) {
                return Within;
            }
        }
        return {};
    }
    return CheckOne(Value);
}

namespace {

template <typename NumberType>
[[nodiscard]] NumberArrayRead ReadNumbers(const Json& Value, std::span<NumberType> Out) {
    const std::span<const Json> Elements = Value.Elements();
    if (!Value.IsArray() || Elements.size() != Out.size()) {
        return NumberArrayRead::WrongShape;
    }
    bool AllFinite = true;
    for (usize Index = 0; Index < Out.size(); ++Index) {
        if (!Elements[Index].IsNumber()) {
            return NumberArrayRead::WrongShape;
        }
        std::optional<NumberType> Number;
        if constexpr (std::is_same_v<NumberType, f32>) {
            Number = Elements[Index].AsF32();
        } else {
            Number = Elements[Index].AsF64();
        }
        AllFinite = AllFinite && Number.has_value();
        Out[Index] = Number.value_or(NumberType{});
    }
    return AllFinite ? NumberArrayRead::Ok : NumberArrayRead::NotFinite;
}

}  // namespace

NumberArrayRead ReadNumberArray(const Json& Value, std::span<f32> Out) {
    return ReadNumbers(Value, Out);
}

NumberArrayRead ReadNumberArray(const Json& Value, std::span<f64> Out) {
    return ReadNumbers(Value, Out);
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
            // "MassKg" -> "mass_kg", "Vec3Value" -> "vec3_value", "HDRScale" -> "hdr_scale".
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

Json TypeDescriptor::ToJson(const void* Instance, FieldFlags RequiredFlag) const {
    Json Result = Json::MakeObject();
    for (const FieldDescriptor& Field : Fields) {
        if (RequiredFlag != FieldFlags::None && !HasFieldFlag(Field.Flags, RequiredFlag)) {
            continue;
        }
        Result[Field.JsonKey] = Field.ReadJson(Instance);
    }
    return Result;
}

Result<void> TypeDescriptor::PatchFromJson(void* Instance, const Json& PatchJson, FieldFlags RequiredFlag) const {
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
            return Fail(ErrorCode::InvalidData, std::format("{}: unknown field '{}'", Name, Key));
        }
        if (RequiredFlag != FieldFlags::None && !HasFieldFlag(Field->Flags, RequiredFlag)) {
            if (RequiredFlag == FieldFlags::LiveTunable) {
                return Fail(
                    ErrorCode::Refused,
                    std::format("{}.{}: field is read-only telemetry and cannot be patched directly", Name, Key)
                );
            }
            if (RequiredFlag == FieldFlags::Serializable) {
                return Fail(
                    ErrorCode::Refused,
                    std::format("{}.{}: transient runtime field is not serializable", Name, Key)
                );
            }
            return Fail(ErrorCode::Refused, std::format("{}.{}: field is not mutable in this context", Name, Key));
        }
        Writes.push_back(
            ResolvedFieldWrite{
                .Field = Field,
                .Key = Key,
                .Value = &Value,
            }
        );
    }

    Result<void> Written;
    const auto ApplyWrites = [&](void* TargetInstance) -> bool {
        for (const ResolvedFieldWrite& Item : Writes) {
            if (Result<void> Field = Item.Field->WriteJson(TargetInstance, *Item.Value); !Field) {
                Written = Fail(std::move(Field).error().WithContext(std::format("{}.{}", Name, Item.Key)));
                return false;
            }
        }
        return true;
    };

    if (RunTransactional) {
        (void)RunTransactional(Instance, ApplyWrites);
    } else {
        (void)ApplyWrites(Instance);
    }
    return Written;
}

Json TypeDescriptor::BuildJsonSchema() const {
    Json Properties = Json::MakeObject();
    for (const FieldDescriptor& Field : Fields) {
        Properties[Field.JsonKey] = Field.BuildJsonSchema();
    }

    Json Schema{
        {"type", "object"},
        {"title", Name},
        {"additionalProperties", false},
        {"properties", std::move(Properties)},
    };
    if (!Description.empty()) {
        Schema["description"] = Description;
    }
    return Schema;
}

}  // namespace plana::core
