#include "plana/core/Reflection.h"

namespace plana::core {

nlohmann::json FieldDescriptor::BuildJsonSchema() const {
    nlohmann::json Schema = nlohmann::json::object();
    if (!Description.empty()) {
        Schema["description"] = Description;
    }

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
            Schema["type"] = "string";
            break;
        case FieldKind::Uuid:
            Schema["type"] = "string";
            Schema["format"] = "uuid";
            break;
        case FieldKind::Vector2:
            Schema["type"] = "array";
            Schema["items"] = {{"type", "number"}};
            Schema["minItems"] = 2;
            Schema["maxItems"] = 2;
            break;
        case FieldKind::Vector3:
        case FieldKind::WorldPosition64:
            Schema["type"] = "array";
            Schema["items"] = {{"type", "number"}};
            Schema["minItems"] = 3;
            Schema["maxItems"] = 3;
            break;
        case FieldKind::Vector4:
        case FieldKind::Quaternion:
            Schema["type"] = "array";
            Schema["items"] = {{"type", "number"}};
            Schema["minItems"] = 4;
            Schema["maxItems"] = 4;
            break;
        case FieldKind::Enum: {
            Schema["type"] = "string";
            nlohmann::json EnumValues = nlohmann::json::array();
            for (const EnumEntry& Option : EnumOptions) {
                EnumValues.push_back(Option.Name);
            }
            Schema["enum"] = std::move(EnumValues);
            break;
        }
    }

    Schema["readOnly"] = !HasFieldFlag(Flags, FieldFlags::LiveTunable);
    Schema["x_serializable"] = HasFieldFlag(Flags, FieldFlags::Serializable);
    Schema["x_replicated"] = HasFieldFlag(Flags, FieldFlags::Replicated);
    Schema["x_live_tunable"] = HasFieldFlag(Flags, FieldFlags::LiveTunable);
    return Schema;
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

nlohmann::json TypeDescriptor::SerializeToJson(const void* Instance, FieldFlags RequiredFlag) const {
    nlohmann::json Result = nlohmann::json::object();
    for (const FieldDescriptor& Field : Fields) {
        if (RequiredFlag != FieldFlags::None && !HasFieldFlag(Field.Flags, RequiredFlag)) {
            continue;
        }
        Result[Field.JsonKey] = Field.ReadJson(Instance);
    }
    return Result;
}

bool TypeDescriptor::DeserializeFromJson(void* Instance, const nlohmann::json& Json, std::string& OutError) const {
    return PatchFromJson(Instance, Json, OutError, FieldFlags::None);
}

bool TypeDescriptor::PatchFromJson(
    void* Instance,
    const nlohmann::json& PatchJson,
    std::string& OutError,
    FieldFlags RequiredFlag
) const {
    if (Instance == nullptr) {
        OutError = std::format("{}: null target instance", Name);
        return false;
    }
    if (!PatchJson.is_object()) {
        OutError = std::format("{}: expected JSON object", Name);
        return false;
    }

    struct ResolvedFieldWrite {
        const FieldDescriptor* Field = nullptr;
        std::string_view Key;
        const nlohmann::json* Value = nullptr;
    };

    std::vector<ResolvedFieldWrite> Writes;
    Writes.reserve(PatchJson.size());
    for (const auto& [Key, Value] : PatchJson.items()) {
        const FieldDescriptor* Field = FindField(Key);
        if (Field == nullptr) {
            OutError = std::format("{}: unknown field '{}'", Name, Key);
            return false;
        }
        if (RequiredFlag != FieldFlags::None && !HasFieldFlag(Field->Flags, RequiredFlag)) {
            if (RequiredFlag == FieldFlags::LiveTunable) {
                OutError = std::format("{}.{}: field is read-only telemetry and cannot be patched directly", Name, Key);
            } else if (RequiredFlag == FieldFlags::Serializable) {
                OutError = std::format("{}.{}: transient runtime field is not serializable", Name, Key);
            } else {
                OutError = std::format("{}.{}: field is not mutable in this context", Name, Key);
            }
            return false;
        }
        Writes.push_back(
            ResolvedFieldWrite{
                .Field = Field,
                .Key = Key,
                .Value = &Value,
            }
        );
    }

    const auto ApplyWrites = [&](void* TargetInstance) -> bool {
        for (const ResolvedFieldWrite& Item : Writes) {
            std::string FieldError;
            if (!Item.Field->WriteJson(TargetInstance, *Item.Value, FieldError)) {
                OutError = std::format("{}.{}: {}", Name, Item.Key, FieldError);
                return false;
            }
        }
        return true;
    };

    if (RunTransactional) {
        return RunTransactional(Instance, ApplyWrites);
    }
    return ApplyWrites(Instance);
}

nlohmann::json TypeDescriptor::BuildJsonSchema() const {
    nlohmann::json Properties = nlohmann::json::object();
    for (const FieldDescriptor& Field : Fields) {
        Properties[Field.JsonKey] = Field.BuildJsonSchema();
    }

    nlohmann::json Schema{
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
