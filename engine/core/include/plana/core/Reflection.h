#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::core {

enum class FieldFlags : u32 {
    None = 0,
    Transient = 1u << 0,
    ReadOnly = 1u << 1,
    Required = 1u << 2,
};

[[nodiscard]] constexpr FieldFlags operator|(FieldFlags Lhs, FieldFlags Rhs) noexcept {
    return static_cast<FieldFlags>(static_cast<u32>(Lhs) | static_cast<u32>(Rhs));
}

[[nodiscard]] constexpr FieldFlags operator&(FieldFlags Lhs, FieldFlags Rhs) noexcept {
    return static_cast<FieldFlags>(static_cast<u32>(Lhs) & static_cast<u32>(Rhs));
}

[[nodiscard]] constexpr bool HasFieldFlag(FieldFlags Flags, FieldFlags Bit) noexcept {
    return (static_cast<u32>(Flags) & static_cast<u32>(Bit)) != 0;
}

inline void ReadOnlyFieldMustBeTransient() {}

class FieldFlagSet {
public:
    consteval FieldFlagSet(FieldFlags InFlags)
        : Flags(InFlags) {
        if (HasFieldFlag(InFlags, FieldFlags::ReadOnly) && !HasFieldFlag(InFlags, FieldFlags::Transient)) {
            ReadOnlyFieldMustBeTransient();
        }
    }

    [[nodiscard]] constexpr FieldFlags Get() const noexcept {
        return Flags;
    }

private:
    FieldFlags Flags;
};

enum class FieldFilter : u8 {
    All,
    Saved,
    Editable,
};

enum class FieldKind : u8 {
    Bool = 0,
    Int32 = 1,
    UInt32 = 2,
    Int64 = 3,
    UInt64 = 4,
    Float32 = 5,
    Float64 = 6,
    String = 7,
    Vector2 = 8,
    Vector3 = 9,
    Vector4 = 10,
    Quaternion = 11,
    WorldPosition64 = 12,
    Uuid = 13,
    Enum = 14,
    Array = 15,
    Object = 16,
    StringId = 17,
};

struct EnumEntry {
    std::string Name;
    i64 Value = 0;
};

enum class NumberArrayRead : u8 {
    Ok,
    WrongShape,
    NotFinite,
};

[[nodiscard]] NumberArrayRead ReadNumberArray(const Json& Value, std::span<f32> Out);
[[nodiscard]] NumberArrayRead ReadNumberArray(const Json& Value, std::span<f64> Out);

template <typename ValueType>
struct FieldCodec;

template <>
struct FieldCodec<bool> {
    static constexpr FieldKind Kind = FieldKind::Bool;

    [[nodiscard]] static Json ToJson(const bool& Value) {
        return Value;
    }

    [[nodiscard]] static Result<bool> FromJson(const Json& Value) {
        const std::optional<bool> Parsed = Value.AsBool();
        if (!Parsed) {
            return Fail(ErrorCode::InvalidData, "expected boolean");
        }
        return *Parsed;
    }
};

template <>
struct FieldCodec<i32> {
    static constexpr FieldKind Kind = FieldKind::Int32;

    [[nodiscard]] static Json ToJson(const i32& Value) {
        return Value;
    }

    [[nodiscard]] static Result<i32> FromJson(const Json& Value) {
        if (!Value.IsInteger()) {
            return Fail(ErrorCode::InvalidData, "expected 32-bit signed integer");
        }
        const std::optional<i32> Parsed = Value.AsI32();
        if (!Parsed) {
            return Fail(ErrorCode::InvalidData, "integer out of 32-bit signed range");
        }
        return *Parsed;
    }
};

template <>
struct FieldCodec<u32> {
    static constexpr FieldKind Kind = FieldKind::UInt32;

    [[nodiscard]] static Json ToJson(const u32& Value) {
        return Value;
    }

    [[nodiscard]] static Result<u32> FromJson(const Json& Value) {
        if (!Value.IsInteger()) {
            return Fail(ErrorCode::InvalidData, "expected non-negative 32-bit integer");
        }
        const std::optional<u32> Parsed = Value.AsU32();
        if (!Parsed) {
            return Fail(ErrorCode::InvalidData, "integer out of 32-bit unsigned range");
        }
        return *Parsed;
    }
};

template <>
struct FieldCodec<i64> {
    static constexpr FieldKind Kind = FieldKind::Int64;

    [[nodiscard]] static Json ToJson(const i64& Value) {
        return Value;
    }

    [[nodiscard]] static Result<i64> FromJson(const Json& Value) {
        if (!Value.IsInteger()) {
            return Fail(ErrorCode::InvalidData, "expected 64-bit signed integer");
        }
        const std::optional<i64> Parsed = Value.AsI64();
        if (!Parsed) {
            return Fail(ErrorCode::InvalidData, "integer out of 64-bit signed range");
        }
        return *Parsed;
    }
};

template <>
struct FieldCodec<u64> {
    static constexpr FieldKind Kind = FieldKind::UInt64;

    [[nodiscard]] static Json ToJson(const u64& Value) {
        return Value;
    }

    [[nodiscard]] static Result<u64> FromJson(const Json& Value) {
        if (!Value.IsInteger()) {
            return Fail(ErrorCode::InvalidData, "expected non-negative 64-bit integer");
        }
        const std::optional<u64> Parsed = Value.AsU64();
        if (!Parsed) {
            return Fail(ErrorCode::InvalidData, "expected non-negative 64-bit integer");
        }
        return *Parsed;
    }
};

template <typename AngleType>
[[nodiscard]] Result<AngleType> AngleFromJson(const Json& Value) {
    if (!Value.IsNumber()) {
        return Fail(ErrorCode::InvalidData, "expected angle number");
    }
    const std::optional<f32> Candidate = Value.AsF32();
    if (!Candidate) {
        return Fail(ErrorCode::InvalidData, "expected finite angle number");
    }
    return AngleType{*Candidate};
}

template <>
struct FieldCodec<Degrees> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static Json ToJson(const Degrees& Value) {
        return Value.Value;
    }

    [[nodiscard]] static Result<Degrees> FromJson(const Json& Value) {
        return AngleFromJson<Degrees>(Value);
    }
};

template <>
struct FieldCodec<Radians> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static Json ToJson(const Radians& Value) {
        return Value.Value;
    }

    [[nodiscard]] static Result<Radians> FromJson(const Json& Value) {
        return AngleFromJson<Radians>(Value);
    }
};

template <>
struct FieldCodec<f32> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static Json ToJson(const f32& Value) {
        return Value;
    }

    [[nodiscard]] static Result<f32> FromJson(const Json& Value) {
        if (!Value.IsNumber()) {
            return Fail(ErrorCode::InvalidData, "expected float32 number");
        }
        const std::optional<f32> Candidate = Value.AsF32();
        if (!Candidate) {
            return Fail(ErrorCode::InvalidData, "expected finite float32 number");
        }
        return *Candidate;
    }
};

template <>
struct FieldCodec<f64> {
    static constexpr FieldKind Kind = FieldKind::Float64;

    [[nodiscard]] static Json ToJson(const f64& Value) {
        return Value;
    }

    [[nodiscard]] static Result<f64> FromJson(const Json& Value) {
        if (!Value.IsNumber()) {
            return Fail(ErrorCode::InvalidData, "expected float64 number");
        }
        const std::optional<f64> Candidate = Value.AsF64();
        if (!Candidate) {
            return Fail(ErrorCode::InvalidData, "expected finite float64 number");
        }
        return *Candidate;
    }
};

template <>
struct FieldCodec<std::string> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static Json ToJson(const std::string& Value) {
        return Value;
    }

    [[nodiscard]] static Result<std::string> FromJson(const Json& Value) {
        const std::string* Text = Value.AsString();
        if (Text == nullptr) {
            return Fail(ErrorCode::InvalidData, "expected string");
        }
        return *Text;
    }
};

template <>
struct FieldCodec<StringId> {
    static constexpr FieldKind Kind = FieldKind::StringId;

    [[nodiscard]] static Json ToJson(const StringId& Value) {
        return std::string(Value.GetText());
    }

    [[nodiscard]] static Result<StringId> FromJson(const Json& Value) {
        const std::string* Text = Value.AsString();
        if (Text == nullptr) {
            return Fail(ErrorCode::InvalidData, "expected string");
        }
        return StringId::FromText(*Text);
    }
};

template <>
struct FieldCodec<Vec2> {
    static constexpr FieldKind Kind = FieldKind::Vector2;

    [[nodiscard]] static Json ToJson(const Vec2& Value) {
        return Json::MakeArray({Value.x, Value.y});
    }

    [[nodiscard]] static Result<Vec2> FromJson(const Json& Value) {
        std::array<f32, 2> Parsed{};
        switch (ReadNumberArray(Value, std::span<f32>(Parsed))) {
            case NumberArrayRead::WrongShape:
                return Fail(ErrorCode::InvalidData, "expected [x, y] numeric array");
            case NumberArrayRead::NotFinite:
                return Fail(ErrorCode::InvalidData, "expected finite [x, y] numeric array");
            case NumberArrayRead::Ok:
                break;
        }
        return Vec2{Parsed[0], Parsed[1]};
    }
};

template <>
struct FieldCodec<Vec3> {
    static constexpr FieldKind Kind = FieldKind::Vector3;

    [[nodiscard]] static Json ToJson(const Vec3& Value) {
        return Json::MakeArray({Value.x, Value.y, Value.z});
    }

    [[nodiscard]] static Result<Vec3> FromJson(const Json& Value) {
        std::array<f32, 3> Parsed{};
        switch (ReadNumberArray(Value, std::span<f32>(Parsed))) {
            case NumberArrayRead::WrongShape:
                return Fail(ErrorCode::InvalidData, "expected [x, y, z] numeric array");
            case NumberArrayRead::NotFinite:
                return Fail(ErrorCode::InvalidData, "expected finite [x, y, z] numeric array");
            case NumberArrayRead::Ok:
                break;
        }
        return Vec3{Parsed[0], Parsed[1], Parsed[2]};
    }
};

template <>
struct FieldCodec<Vec4> {
    static constexpr FieldKind Kind = FieldKind::Vector4;

    [[nodiscard]] static Json ToJson(const Vec4& Value) {
        return Json::MakeArray({Value.x, Value.y, Value.z, Value.w});
    }

    [[nodiscard]] static Result<Vec4> FromJson(const Json& Value) {
        std::array<f32, 4> Parsed{};
        switch (ReadNumberArray(Value, std::span<f32>(Parsed))) {
            case NumberArrayRead::WrongShape:
                return Fail(ErrorCode::InvalidData, "expected [x, y, z, w] numeric array");
            case NumberArrayRead::NotFinite:
                return Fail(ErrorCode::InvalidData, "expected finite [x, y, z, w] numeric array");
            case NumberArrayRead::Ok:
                break;
        }
        return Vec4{Parsed[0], Parsed[1], Parsed[2], Parsed[3]};
    }
};

template <>
struct FieldCodec<Quat> {
    static constexpr FieldKind Kind = FieldKind::Quaternion;

    // Degrees [pitch, yaw, roll] (core::PitchYawRollDegOf), rounded to 1e-4 and -180 written as 180, so a save, load
    // and save again writes the same text.
    [[nodiscard]] static Json ToJson(const Quat& Value) {
        const Vec3 Degrees = PitchYawRollDegOf(Value);
        const auto Rounded = [](f32 Angle) {
            const f32 Snapped = static_cast<f32>(std::round(static_cast<f64>(Angle) * 1e4) / 1e4);
            if (Snapped == -180.0f) {
                return 180.0f;  // One text for a half turn, whichever side of zero the float math landed on.
            }
            return Snapped == 0.0f ? 0.0f : Snapped;
        };
        return Json::MakeArray({Rounded(Degrees.x), Rounded(Degrees.y), Rounded(Degrees.z)});
    }

    [[nodiscard]] static Result<Quat> FromJson(const Json& Value) {
        std::array<f32, 3> Parsed{};
        switch (ReadNumberArray(Value, std::span<f32>(Parsed))) {
            case NumberArrayRead::WrongShape:
                return Fail(
                    ErrorCode::InvalidData,
                    "expected [pitch, yaw, roll] in degrees (x, y, z axes, applied yaw, then pitch, then roll); "
                    "a 4-number quaternion is not accepted (convert old files with python scripts/migrate_scenes.py)"
                );
            case NumberArrayRead::NotFinite:
                return Fail(ErrorCode::InvalidData, "expected finite [pitch, yaw, roll] in degrees");
            case NumberArrayRead::Ok:
                break;
        }
        return QuatFromPitchYawRollDeg(Vec3{Parsed[0], Parsed[1], Parsed[2]});
    }
};

template <>
struct FieldCodec<WorldPosition64> {
    static constexpr FieldKind Kind = FieldKind::WorldPosition64;

    [[nodiscard]] static Json ToJson(const WorldPosition64& Value) {
        return Json::MakeArray({Value.X, Value.Y, Value.Z});
    }

    [[nodiscard]] static Result<WorldPosition64> FromJson(const Json& Value) {
        std::array<f64, 3> Parsed{};
        switch (ReadNumberArray(Value, std::span<f64>(Parsed))) {
            case NumberArrayRead::WrongShape:
                return Fail(ErrorCode::InvalidData, "expected [x, y, z] float64 world position array");
            case NumberArrayRead::NotFinite:
                return Fail(ErrorCode::InvalidData, "expected finite float64 world coordinates");
            case NumberArrayRead::Ok:
                break;
        }
        return WorldPosition64{Parsed[0], Parsed[1], Parsed[2]};
    }
};

template <>
struct FieldCodec<Uuid> {
    static constexpr FieldKind Kind = FieldKind::Uuid;

    [[nodiscard]] static Json ToJson(const Uuid& Value) {
        return Value.ToString();
    }

    [[nodiscard]] static Result<Uuid> FromJson(const Json& Value) {
        const std::string* Text = Value.AsString();
        if (Text == nullptr) {
            return Fail(ErrorCode::InvalidData, "expected UUID string");
        }
        Uuid Parsed;
        if (!Uuid::TryParse(*Text, Parsed)) {
            return Fail(ErrorCode::InvalidData, "invalid UUID format (expected 8-4-4-4-12 hex)");
        }
        return Parsed;
    }
};

// An enum read and written by its enumerator name ("Physics"), for plain Field() members; EnumField() predates it.
template <typename EnumType>
    requires std::is_enum_v<EnumType>
struct FieldCodec<EnumType> {
    static constexpr FieldKind Kind = FieldKind::Enum;

    [[nodiscard]] static Json ToJson(EnumType Value) {
        return std::string(EnumName(Value));
    }

    [[nodiscard]] static Result<EnumType> FromJson(const Json& Value) {
        const std::string* Wanted = Value.AsString();
        if (Wanted == nullptr) {
            return Fail(ErrorCode::InvalidData, "expected an enum name string");
        }
        if (const std::optional<EnumType> Parsed = EnumFromName<EnumType>(*Wanted)) {
            return *Parsed;
        }
        return Fail(ErrorCode::InvalidData, std::format("unknown name '{}' (known: {})", *Wanted, KnownNames()));
    }

    [[nodiscard]] static Json Schema() {
        Json Names = Json::MakeArray();
        for (const EnumType Value : EnumValues<EnumType>) {
            Names.PushBack(std::string(EnumName(Value)));
        }
        return Json{{"type", "string"}, {"enum", std::move(Names)}};
    }

private:
    [[nodiscard]] static std::string KnownNames() {
        std::string Known;
        for (const EnumType Value : EnumValues<EnumType>) {
            Known += Known.empty() ? "" : ", ";
            Known += EnumName(Value);
        }
        return Known;
    }
};

// Raw JSON whose shape another descriptor checks later (request fields, world_query params); the schema allows any
// value.
template <>
struct FieldCodec<Json> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const Json& Value) {
        return Value;
    }

    [[nodiscard]] static Result<Json> FromJson(const Json& Value) {
        return Value;
    }

    [[nodiscard]] static Json Schema() {
        return Json::MakeObject();
    }
};

[[nodiscard]] std::string JsonKeyFromCppName(std::string_view CppName);

class TypeDescriptor;

template <typename ValueType>
concept ReflectedType = requires {
    { ValueType::DescribeType() } -> std::same_as<const TypeDescriptor&>;
};

template <typename ElementType>
struct FieldCodec<std::vector<ElementType>> {
    static constexpr FieldKind Kind = FieldKind::Array;
    static constexpr FieldKind ElementKind = FieldCodec<ElementType>::Kind;
    static_assert(ElementKind != FieldKind::Array, "a list field holds single values, not lists");

    [[nodiscard]] static Json ToJson(const std::vector<ElementType>& Value) {
        Json Elements = Json::MakeArray();
        for (const ElementType& Element : Value) {
            Elements.PushBack(FieldCodec<ElementType>::ToJson(Element));
        }
        return Elements;
    }

    [[nodiscard]] static Result<std::vector<ElementType>> FromJson(const Json& Value) {
        if (!Value.IsArray()) {
            return Fail(ErrorCode::InvalidData, "expected an array");
        }
        const std::span<const Json> Elements = Value.Elements();
        std::vector<ElementType> Parsed;
        Parsed.reserve(Elements.size());
        for (usize Index = 0; Index < Elements.size(); ++Index) {
            Result<ElementType> Element = FieldCodec<ElementType>::FromJson(Elements[Index]);
            if (!Element) {
                return Fail(std::move(Element).error().WithContext(std::format("element {}", Index)));
            }
            Parsed.push_back(*std::move(Element));
        }
        return std::move(Parsed);
    }

    [[nodiscard]] static Json Schema()
        requires ReflectedType<ElementType> || std::is_enum_v<ElementType>
    {
        return Json{{"type", "array"}, {"items", FieldCodec<ElementType>::Schema()}};
    }
};

[[nodiscard]] Json BuildKindSchema(FieldKind Kind, FieldKind ElementKind, const std::vector<EnumEntry>& EnumOptions);

template <typename ValueType>
concept HasFieldSchema = requires {
    { FieldCodec<ValueType>::Schema() } -> std::same_as<Json>;
};

template <typename ValueType>
[[nodiscard]] Json FieldValueSchema() {
    if constexpr (HasFieldSchema<ValueType>) {
        return FieldCodec<ValueType>::Schema();
    } else {
        return BuildKindSchema(FieldCodec<ValueType>::Kind, FieldKind::Int32, {});
    }
}

template <ReflectedType ValueType>
struct FieldCodec<ValueType> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const ValueType& Value);
    [[nodiscard]] static Result<ValueType> FromJson(const Json& Value);
    [[nodiscard]] static Json Schema();
};

template <typename ValueType>
struct FieldCodec<std::unordered_map<StringId, ValueType, StringIdHasher>> {
    static constexpr FieldKind Kind = FieldKind::Object;
    static constexpr FieldKind ElementKind = FieldCodec<ValueType>::Kind;
    using MapType = std::unordered_map<StringId, ValueType, StringIdHasher>;

    [[nodiscard]] static Json ToJson(const MapType& Value) {
        Json Object = Json::MakeObject();
        for (const auto& [Name, Entry] : Value) {
            Object[Name.GetText()] = FieldCodec<ValueType>::ToJson(Entry);
        }
        return Object;
    }

    [[nodiscard]] static Result<MapType> FromJson(const Json& Value) {
        if (!Value.IsObject()) {
            return Fail(ErrorCode::InvalidData, "expected an object keyed by name");
        }
        MapType Parsed;
        for (const auto& [Name, EntryJson] : Value.Members()) {
            if (Name.empty()) {
                return Fail(ErrorCode::InvalidData, "a name cannot be empty");
            }
            Result<ValueType> Entry = FieldCodec<ValueType>::FromJson(EntryJson);
            if (!Entry) {
                return Fail(std::move(Entry).error().WithContext(std::format("'{}'", Name)));
            }
            Parsed.emplace(StringId::FromText(Name), *std::move(Entry));
        }
        return std::move(Parsed);
    }

    // Writing a map field adds or replaces the named entries and keeps the rest (Bevy's Map apply), so a game file can
    // add its own input context without restating the engine's.
    [[nodiscard]] static Result<void> MergeInto(MapType& Target, const Json& Value) {
        Result<MapType> Parsed = FromJson(Value);
        if (!Parsed) {
            return Fail(std::move(Parsed).error());
        }
        for (auto& [Name, Entry] : *Parsed) {
            Target.insert_or_assign(Name, std::move(Entry));
        }
        return {};
    }

    [[nodiscard]] static Json Schema() {
        return Json{{"type", "object"}, {"additionalProperties", FieldValueSchema<ValueType>()}};
    }
};

template <typename ValueType>
struct FieldCodec<std::optional<ValueType>> {
    static constexpr FieldKind Kind = FieldCodec<ValueType>::Kind;
    static_assert(Kind != FieldKind::Array, "an optional field holds a single value, not a list");

    [[nodiscard]] static Json ToJson(const std::optional<ValueType>& Value) {
        return Value.has_value() ? FieldCodec<ValueType>::ToJson(*Value) : Json{};
    }

    [[nodiscard]] static Result<std::optional<ValueType>> FromJson(const Json& Value) {
        if (Value.IsNull()) {
            return std::optional<ValueType>{};
        }
        Result<ValueType> Parsed = FieldCodec<ValueType>::FromJson(Value);
        if (!Parsed) {
            return Fail(std::move(Parsed).error());
        }
        return std::optional<ValueType>{*std::move(Parsed)};
    }

    [[nodiscard]] static Json Schema() {
        Json Choices = Json::MakeArray();
        Choices.PushBack(FieldValueSchema<ValueType>());
        Choices.PushBack(Json{{"type", "null"}});
        return Json{{"anyOf", std::move(Choices)}};
    }
};

struct FieldDescriptor {
    std::string JsonKey;
    std::string CppName;
    std::string Description;
    FieldKind Kind = FieldKind::Int32;
    FieldKind ElementKind = FieldKind::Int32;
    FieldFlags Flags = FieldFlags::None;
    std::vector<EnumEntry> EnumOptions;
    std::vector<std::string> AllowedStrings;
    std::optional<f64> Minimum;
    std::optional<f64> Maximum;
    f64 Step = 0.0;
    std::function<Json()> ValueSchema;
    std::function<Json(const void*)> ReadJson;
    std::function<Result<void>(void*, const Json&)> WriteJson;

    [[nodiscard]] bool PassesFilter(FieldFilter Filter) const noexcept;

    [[nodiscard]] bool HasRange() const noexcept {
        return Minimum.has_value() || Maximum.has_value();
    }
    [[nodiscard]] bool SupportsRange() const noexcept;
    [[nodiscard]] static Result<void> CheckLimits(std::optional<f64> Min, std::optional<f64> Max, const Json& Value);

    [[nodiscard]] Json BuildJsonSchema() const;
};

class TypeDescriptor {
public:
    std::string Name;
    std::string Description;
    u64 TypeHash = 0;
    usize SizeBytes = 0;
    bool RuntimeOnly = false;
    bool RootOnly = false;
    std::vector<std::string> RequiredComponents;
    std::vector<std::string> ConflictingComponents;
    std::vector<FieldDescriptor> Fields;
    std::function<bool(void*, const std::function<bool(void*)>&)> RunTransactional;

    [[nodiscard]] const FieldDescriptor* FindField(std::string_view JsonKey) const noexcept;

    [[nodiscard]] Json ToJson(const void* Instance, FieldFilter Filter = FieldFilter::Saved) const;

    [[nodiscard]] Result<void> PatchFromJson(
        void* Instance,
        const Json& PatchJson,
        FieldFilter Filter = FieldFilter::All
    ) const;

    // Fails naming the first Required() field the object lacks or sets to null.
    [[nodiscard]] Result<void> CheckRequiredFields(const Json& Object) const;

    [[nodiscard]] Json BuildJsonSchema() const;
};

template <typename MemberType>
[[nodiscard]] Result<void> WriteFieldJson(MemberType& Target, const Json& Value) {
    if constexpr (requires { FieldCodec<MemberType>::MergeInto(Target, Value); }) {
        return FieldCodec<MemberType>::MergeInto(Target, Value);
    } else {
        Result<MemberType> Parsed = FieldCodec<MemberType>::FromJson(Value);
        if (!Parsed) {
            return Fail(std::move(Parsed).error());
        }
        Target = *std::move(Parsed);
        return {};
    }
}

template <typename ClassType>
class TypeBuilder {
public:
    explicit TypeBuilder(std::string_view TypeName, std::string_view TypeDescription = {}) {
        Descriptor.Name = std::string(TypeName);
        Descriptor.Description = std::string(TypeDescription);
        Descriptor.TypeHash = HashString64(TypeName);
        Descriptor.SizeBytes = sizeof(ClassType);
        if constexpr (std::is_copy_constructible_v<ClassType> && std::is_move_assignable_v<ClassType>) {
            Descriptor.RunTransactional = [](void* RawInstance, const std::function<bool(void*)>& Mutator) -> bool {
                auto* Typed = static_cast<ClassType*>(RawInstance);
                ClassType Staged(*Typed);
                if (!Mutator(&Staged)) {
                    return false;
                }
                *Typed = std::move(Staged);
                return true;
            };
        }
    }

    TypeBuilder& MarkRuntimeOnly() {
        Descriptor.RuntimeOnly = true;
        return *this;
    }

    TypeBuilder& MarkRootOnly() {
        Descriptor.RootOnly = true;
        return *this;
    }

    template <typename... RequiredTypes>
    TypeBuilder& Requires() {
        (Descriptor.RequiredComponents.push_back(RequiredTypes::DescribeType().Name), ...);
        return *this;
    }

    template <typename... ConflictingTypes>
    TypeBuilder& ConflictsWith() {
        (Descriptor.ConflictingComponents.push_back(ConflictingTypes::DescribeType().Name), ...);
        return *this;
    }

    template <typename MemberType>
    TypeBuilder& Field(std::string_view CppName, MemberType ClassType::* MemberPtr) {
        FieldDescriptor NewField = MakeFieldDescriptor<MemberType>(CppName);
        NewField.ReadJson = [MemberPtr](const void* RawInstance) -> Json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            return FieldCodec<MemberType>::ToJson(Typed->*MemberPtr);
        };
        NewField.WriteJson = [MemberPtr](void* RawInstance, const Json& Value) -> Result<void> {
            return WriteFieldJson(static_cast<ClassType*>(RawInstance)->*MemberPtr, Value);
        };
        Descriptor.Fields.push_back(std::move(NewField));
        return *this;
    }

    template <typename NestedType, typename MemberType>
    TypeBuilder& Field(
        std::string_view CppName,
        NestedType ClassType::* NestedPtr,
        MemberType NestedType::* MemberPtr
    ) {
        FieldDescriptor NewField = MakeFieldDescriptor<MemberType>(CppName);
        NewField.ReadJson = [NestedPtr, MemberPtr](const void* RawInstance) -> Json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            return FieldCodec<MemberType>::ToJson((Typed->*NestedPtr).*MemberPtr);
        };
        NewField.WriteJson = [NestedPtr, MemberPtr](void* RawInstance, const Json& Value) -> Result<void> {
            return WriteFieldJson((static_cast<ClassType*>(RawInstance)->*NestedPtr).*MemberPtr, Value);
        };
        Descriptor.Fields.push_back(std::move(NewField));
        return *this;
    }

    template <typename EnumType>
        requires std::is_enum_v<EnumType>
    TypeBuilder& EnumField(std::string_view CppName, EnumType ClassType::* MemberPtr) {
        return AddEnumField<EnumType>(CppName, [MemberPtr](auto& Instance) -> auto& {
            return Instance.*MemberPtr;
        });
    }

    template <typename NestedType, typename EnumType>
        requires std::is_enum_v<EnumType>
    TypeBuilder& EnumField(
        std::string_view CppName,
        NestedType ClassType::* NestedPtr,
        EnumType NestedType::* MemberPtr
    ) {
        return AddEnumField<EnumType>(CppName, [NestedPtr, MemberPtr](auto& Instance) -> auto& {
            return (Instance.*NestedPtr).*MemberPtr;
        });
    }

    TypeBuilder& Describe(std::string_view Text) {
        FieldDescriptor& Last = LastField();
        Last.Description = std::string(Text);
        return *this;
    }

    TypeBuilder& Transient() {
        FieldDescriptor& Last = LastField();
        Last.Flags = Last.Flags | FieldFlags::Transient;
        return *this;
    }

    // Read-only fields are never saved either, so this also marks the field Transient.
    TypeBuilder& ReadOnly() {
        FieldDescriptor& Last = LastField();
        Last.Flags = Last.Flags | FieldFlags::Transient | FieldFlags::ReadOnly;
        return *this;
    }

    // A full read (FieldCodec FromJson, agent tool params) fails when the key is missing; patches stay partial.
    TypeBuilder& Required() {
        FieldDescriptor& Last = LastField();
        Last.Flags = Last.Flags | FieldFlags::Required;
        return *this;
    }

    // A string field that takes only these values; the schema lists them as its enum.
    TypeBuilder& OneOf(std::initializer_list<std::string_view> Values) {
        FieldDescriptor& Last = LastField();
        PLANA_ASSERT(
            Last.Kind == FieldKind::String,
            "{}.{}: OneOf() needs a string field",
            Descriptor.Name,
            Last.CppName
        );
        Last.AllowedStrings.assign(Values.begin(), Values.end());
        Last.WriteJson = [Write = std::move(Last.WriteJson),
                          Allowed = Last.AllowedStrings](void* RawInstance, const Json& Value) -> Result<void> {
            const std::string* Text = Value.AsString();
            if (Text != nullptr && std::ranges::find(Allowed, *Text) == Allowed.end()) {
                std::string Known;
                for (const std::string& Name : Allowed) {
                    Known += Known.empty() ? Name : ", " + Name;
                }
                return Fail(ErrorCode::InvalidData, std::format("unknown value '{}' (known: {})", *Text, Known));
            }
            return Write(RawInstance, Value);
        };
        return *this;
    }

    TypeBuilder& Range(f64 Min, f64 Max) {
        PLANA_ASSERT(Min <= Max, "Range({}, {}): minimum above maximum", Min, Max);
        return SetLimits(Min, Max);
    }

    TypeBuilder& AtLeast(f64 Min) {
        return SetLimits(Min, std::nullopt);
    }

    TypeBuilder& AtMost(f64 Max) {
        return SetLimits(std::nullopt, Max);
    }

    TypeBuilder& Step(f64 DragStep) {
        PLANA_ASSERT(!Descriptor.Fields.empty() && DragStep > 0.0, "Step() needs a field before it and a step > 0");
        if (!Descriptor.Fields.empty()) {
            Descriptor.Fields.back().Step = DragStep;
        }
        return *this;
    }

    [[nodiscard]] TypeDescriptor Build() {
        if (Descriptor.RuntimeOnly) {
            for (FieldDescriptor& Field : Descriptor.Fields) {
                PLANA_ASSERT(
                    Field.Flags == FieldFlags::None,
                    "{}.{}: fields of a runtime-only type take no flags (they are all Transient | ReadOnly)",
                    Descriptor.Name,
                    Field.CppName
                );
                Field.Flags = FieldFlags::Transient | FieldFlags::ReadOnly;
            }
        }
        return std::move(Descriptor);
    }

private:
    // Access(Instance) returns a reference to the enum member, for a const or a mutable instance.
    template <typename EnumType, typename AccessFunction>
    TypeBuilder& AddEnumField(std::string_view CppName, AccessFunction Access) {
        FieldDescriptor NewField{};
        NewField.JsonKey = JsonKeyFromCppName(CppName);
        NewField.CppName = std::string(CppName);
        NewField.Kind = FieldKind::Enum;
        for (const EnumType Value : EnumValues<EnumType>) {
            NewField.EnumOptions.push_back(
                EnumEntry{.Name = std::string(EnumName(Value)), .Value = static_cast<i64>(Value)}
            );
        }

        NewField.ReadJson = [Access](const void* RawInstance) -> Json {
            return std::string(EnumName(Access(*static_cast<const ClassType*>(RawInstance))));
        };
        NewField.WriteJson = [Access](void* RawInstance, const Json& Value) -> Result<void> {
            const std::string* Wanted = Value.AsString();
            if (Wanted == nullptr) {
                return Fail(ErrorCode::InvalidData, "expected an enum name string");
            }
            const std::optional<EnumType> Parsed = EnumFromName<EnumType>(*Wanted);
            if (!Parsed.has_value()) {
                return Fail(ErrorCode::InvalidData, std::format("unknown enum value '{}'", *Wanted));
            }
            Access(*static_cast<ClassType*>(RawInstance)) = *Parsed;
            return {};
        };

        Descriptor.Fields.push_back(std::move(NewField));
        return *this;
    }

    FieldDescriptor& LastField() {
        PLANA_ASSERT(!Descriptor.Fields.empty(), "Describe()/Transient()/ReadOnly() need a field before them");
        if (Descriptor.Fields.empty()) {
            Descriptor.Fields.emplace_back();
        }
        return Descriptor.Fields.back();
    }

    TypeBuilder& SetLimits(std::optional<f64> Min, std::optional<f64> Max) {
        PLANA_ASSERT(!Descriptor.Fields.empty(), "Range()/AtLeast()/AtMost() needs a field before it");
        if (Descriptor.Fields.empty()) {
            return *this;
        }
        FieldDescriptor& Last = Descriptor.Fields.back();
        PLANA_ASSERT(
            Last.SupportsRange(),
            "{}.{}: Range()/AtLeast()/AtMost() needs a number or vector field",
            Descriptor.Name,
            Last.CppName
        );
        PLANA_ASSERT(!Last.HasRange(), "{}.{}: range set twice", Descriptor.Name, Last.CppName);
        Last.Minimum = Min;
        Last.Maximum = Max;
        std::function<Result<void>(void*, const Json&)> Inner = std::move(Last.WriteJson);
        Last.WriteJson = [Inner = std::move(Inner), Min, Max](void* RawInstance, const Json& Value) -> Result<void> {
            if (Result<void> Within = FieldDescriptor::CheckLimits(Min, Max, Value); !Within) {
                return Within;
            }
            return Inner(RawInstance, Value);
        };
        return *this;
    }

    template <typename MemberType>
    [[nodiscard]] static FieldDescriptor MakeFieldDescriptor(std::string_view CppName) {
        FieldDescriptor NewField{};
        NewField.JsonKey = JsonKeyFromCppName(CppName);
        NewField.CppName = std::string(CppName);
        NewField.Kind = FieldCodec<MemberType>::Kind;
        if constexpr (requires { FieldCodec<MemberType>::ElementKind; }) {
            NewField.ElementKind = FieldCodec<MemberType>::ElementKind;  // A list's or a name-keyed map's values.
        }
        if constexpr (HasFieldSchema<MemberType>) {
            NewField.ValueSchema = &FieldCodec<MemberType>::Schema;
        }
        return NewField;
    }

    TypeDescriptor Descriptor{};
};

template <ReflectedType ValueType>
Json FieldCodec<ValueType>::ToJson(const ValueType& Value) {
    return ValueType::DescribeType().ToJson(&Value);
}

template <ReflectedType ValueType>
Result<ValueType> FieldCodec<ValueType>::FromJson(const Json& Value) {
    ValueType Parsed{};
    if (Result<void> Written = ValueType::DescribeType().PatchFromJson(&Parsed, Value); !Written) {
        return Fail(std::move(Written).error());
    }
    if (Result<void> Present = ValueType::DescribeType().CheckRequiredFields(Value); !Present) {
        return Fail(std::move(Present).error());
    }
    return std::move(Parsed);
}

template <ReflectedType ValueType>
Json FieldCodec<ValueType>::Schema() {
    return ValueType::DescribeType().BuildJsonSchema();
}

}  // namespace plana::core
