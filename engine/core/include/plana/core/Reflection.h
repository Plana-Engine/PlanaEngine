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
#include "plana/core/BinaryCodec.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/TypeName.h"
#include "plana/core/Types.h"
#include "plana/core/UnknownName.h"
#include "plana/core/Uuid.h"

namespace plana::core {

enum class FieldFlags : u32 {
    None = 0,
    Transient = 1u << 0,
    ReadOnly = 1u << 1,
    Required = 1u << 2,
    // A linear RGB or RGBA color, 1 being white; a channel may go above 1.
    LinearColor = 1u << 3,
    // A person seldom changes it: the Editor lists it under a closed Advanced row.
    Advanced = 1u << 4,
    // How the person looks at the world, not a part of it: changing it leaves nothing to save.
    ViewOption = 1u << 5,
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

enum class FieldFilter : u8 {
    All,
    Saved,
    // What a content file holds: Saved without the view options.
    InFile,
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
    EntityRef = 13,
    Enum = 14,
    Array = 15,
    Object = 16,
    StringId = 17,
};

struct EnumEntry {
    std::string Name;
    i64 Value = 0;
};

template <typename ValueType>
struct FieldCodec;

template <>
struct FieldCodec<bool> {
    static constexpr FieldKind Kind = FieldKind::Bool;

    [[nodiscard]] static Json ToJson(const bool& Value);

    [[nodiscard]] static Result<bool> FromJson(const Json& Value);
};

template <>
struct FieldCodec<i32> {
    static constexpr FieldKind Kind = FieldKind::Int32;

    [[nodiscard]] static Json ToJson(const i32& Value);

    [[nodiscard]] static Result<i32> FromJson(const Json& Value);
};

template <>
struct FieldCodec<u32> {
    static constexpr FieldKind Kind = FieldKind::UInt32;

    [[nodiscard]] static Json ToJson(const u32& Value);

    [[nodiscard]] static Result<u32> FromJson(const Json& Value);
};

template <>
struct FieldCodec<i64> {
    static constexpr FieldKind Kind = FieldKind::Int64;

    [[nodiscard]] static Json ToJson(const i64& Value);

    [[nodiscard]] static Result<i64> FromJson(const Json& Value);
};

template <>
struct FieldCodec<u64> {
    static constexpr FieldKind Kind = FieldKind::UInt64;

    [[nodiscard]] static Json ToJson(const u64& Value);

    [[nodiscard]] static Result<u64> FromJson(const Json& Value);
};

template <>
struct FieldCodec<Degrees> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static Json ToJson(const Degrees& Value);

    [[nodiscard]] static Result<Degrees> FromJson(const Json& Value);
};

template <>
struct FieldCodec<Radians> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static Json ToJson(const Radians& Value);

    [[nodiscard]] static Result<Radians> FromJson(const Json& Value);
};

template <>
struct FieldCodec<f32> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static Json ToJson(const f32& Value);

    [[nodiscard]] static Result<f32> FromJson(const Json& Value);
};

template <>
struct FieldCodec<f64> {
    static constexpr FieldKind Kind = FieldKind::Float64;

    [[nodiscard]] static Json ToJson(const f64& Value);

    [[nodiscard]] static Result<f64> FromJson(const Json& Value);
};

template <>
struct FieldCodec<std::string> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static Json ToJson(const std::string& Value);

    [[nodiscard]] static Result<std::string> FromJson(const Json& Value);
};

template <>
struct FieldCodec<StringId> {
    static constexpr FieldKind Kind = FieldKind::StringId;

    [[nodiscard]] static Json ToJson(const StringId& Value);

    [[nodiscard]] static Result<StringId> FromJson(const Json& Value);
};

template <>
struct FieldCodec<Vec2> {
    static constexpr FieldKind Kind = FieldKind::Vector2;

    [[nodiscard]] static Json ToJson(const Vec2& Value);

    [[nodiscard]] static Result<Vec2> FromJson(const Json& Value);
};

template <>
struct FieldCodec<Vec3> {
    static constexpr FieldKind Kind = FieldKind::Vector3;

    [[nodiscard]] static Json ToJson(const Vec3& Value);

    [[nodiscard]] static Result<Vec3> FromJson(const Json& Value);
};

template <>
struct FieldCodec<Vec4> {
    static constexpr FieldKind Kind = FieldKind::Vector4;

    [[nodiscard]] static Json ToJson(const Vec4& Value);

    [[nodiscard]] static Result<Vec4> FromJson(const Json& Value);
};

template <>
struct FieldCodec<Quat> {
    static constexpr FieldKind Kind = FieldKind::Quaternion;

    [[nodiscard]] static Json ToJson(const Quat& Value);

    [[nodiscard]] static Result<Quat> FromJson(const Json& Value);
};

template <>
struct FieldCodec<WorldPosition64> {
    static constexpr FieldKind Kind = FieldKind::WorldPosition64;

    [[nodiscard]] static Json ToJson(const WorldPosition64& Value);

    [[nodiscard]] static Result<WorldPosition64> FromJson(const Json& Value);
};

template <>
struct FieldCodec<Uuid> {
    // No Kind, so a Uuid cannot be a reflected field: a link to an entity is a world::EntityRef.

    [[nodiscard]] static Json ToJson(const Uuid& Value);

    [[nodiscard]] static Result<Uuid> FromJson(const Json& Value);
};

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
        return Fail(ErrorCode::InvalidData, DescribeUnknownName("name", *Wanted, EnumNames<EnumType>));
    }

    [[nodiscard]] static Json Schema() {
        Json Names = Json::MakeArray();
        for (const EnumType Value : EnumValues<EnumType>) {
            Names.PushBack(std::string(EnumName(Value)));
        }
        return Json{{"type", "string"}, {"enum", std::move(Names)}};
    }
};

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

template <typename ValueType>
[[nodiscard]] Json FieldValueToJson(const ValueType& Value, FieldFilter Filter) {
    if constexpr (requires { FieldCodec<ValueType>::ToJson(Value, Filter); }) {
        return FieldCodec<ValueType>::ToJson(Value, Filter);
    } else {
        return FieldCodec<ValueType>::ToJson(Value);
    }
}

template <typename ValueType>
[[nodiscard]] Result<ValueType> FieldValueFromJson(const Json& Value, FieldFilter Filter) {
    if constexpr (requires { FieldCodec<ValueType>::FromJson(Value, Filter); }) {
        return FieldCodec<ValueType>::FromJson(Value, Filter);
    } else {
        return FieldCodec<ValueType>::FromJson(Value);
    }
}

template <typename ElementType>
struct FieldCodec<std::vector<ElementType>> {
    static constexpr FieldKind Kind = FieldKind::Array;
    static constexpr FieldKind ElementKind = FieldCodec<ElementType>::Kind;
    static_assert(ElementKind != FieldKind::Array, "a list field holds single values, not lists");
    using ListElementType = ElementType;

    [[nodiscard]] static usize Size(const std::vector<ElementType>& Value) noexcept {
        return Value.size();
    }

    [[nodiscard]] static Json ElementToJson(const std::vector<ElementType>& Value, usize Index, FieldFilter Filter) {
        return FieldValueToJson(Value[Index], Filter);
    }

    [[nodiscard]] static Json ToJson(const std::vector<ElementType>& Value, FieldFilter Filter) {
        Json Elements = Json::MakeArray();
        for (const ElementType& Element : Value) {
            Elements.PushBack(FieldValueToJson<ElementType>(Element, Filter));
        }
        return Elements;
    }

    [[nodiscard]] static Result<std::vector<ElementType>> FromJson(
        const Json& Value,
        FieldFilter Filter = FieldFilter::All
    ) {
        if (!Value.IsArray()) {
            return Fail(ErrorCode::InvalidData, "expected an array");
        }
        const std::span<const Json> Elements = Value.Elements();
        std::vector<ElementType> Parsed;
        Parsed.reserve(Elements.size());
        for (usize Index = 0; Index < Elements.size(); ++Index) {
            Result<ElementType> Element = FieldValueFromJson<ElementType>(Elements[Index], Filter);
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

[[nodiscard]] Json BuildKindSchema(FieldKind Kind, FieldKind ElementKind);

template <typename ValueType>
concept HasFieldSchema = requires {
    { FieldCodec<ValueType>::Schema() } -> std::same_as<Json>;
};

template <typename ValueType>
concept HasFieldArrayAccess = requires(const ValueType& Value) {
    { FieldCodec<ValueType>::Size(Value) } -> std::same_as<usize>;
    { FieldCodec<ValueType>::ElementToJson(Value, usize{0}, FieldFilter::All) } -> std::same_as<Json>;
};

template <typename ValueType>
[[nodiscard]] Json FieldValueSchema() {
    if constexpr (HasFieldSchema<ValueType>) {
        return FieldCodec<ValueType>::Schema();
    } else {
        return BuildKindSchema(FieldCodec<ValueType>::Kind, FieldKind::Int32);
    }
}

template <ReflectedType ValueType>
struct FieldCodec<ValueType> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const ValueType& Value, FieldFilter Filter);
    [[nodiscard]] static Result<ValueType> FromJson(const Json& Value, FieldFilter Filter = FieldFilter::All);
    [[nodiscard]] static Result<void> MergeInto(ValueType& Target, const Json& Value, FieldFilter Filter);
    [[nodiscard]] static Json Schema();
};

template <typename ValueType>
struct FieldCodec<std::unordered_map<StringId, ValueType, StringIdHasher>> {
    static constexpr FieldKind Kind = FieldKind::Object;
    static constexpr FieldKind ElementKind = FieldCodec<ValueType>::Kind;
    using MapType = std::unordered_map<StringId, ValueType, StringIdHasher>;

    [[nodiscard]] static Json ToJson(const MapType& Value, FieldFilter Filter) {
        Json Object = Json::MakeObject();
        for (const auto& [Name, Entry] : Value) {
            Object[Name.GetText()] = FieldValueToJson(Entry, Filter);
        }
        return Object;
    }

    [[nodiscard]] static Result<MapType> FromJson(const Json& Value, FieldFilter Filter = FieldFilter::All) {
        if (!Value.IsObject()) {
            return Fail(ErrorCode::InvalidData, "expected an object keyed by name");
        }
        MapType Parsed;
        for (const auto& [Name, EntryJson] : Value.Members()) {
            if (Name.empty()) {
                return Fail(ErrorCode::InvalidData, "a name cannot be empty");
            }
            Result<ValueType> Entry = FieldValueFromJson<ValueType>(EntryJson, Filter);
            if (!Entry) {
                return Fail(std::move(Entry).error().WithContext(std::format("'{}'", Name)));
            }
            Parsed.emplace(StringId::FromText(Name), *std::move(Entry));
        }
        return std::move(Parsed);
    }

    [[nodiscard]] static Result<void> MergeInto(MapType& Target, const Json& Value, FieldFilter Filter) {
        Result<MapType> Parsed = FromJson(Value, Filter);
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

    [[nodiscard]] static Json ToJson(const std::optional<ValueType>& Value, FieldFilter Filter) {
        return Value.has_value() ? FieldValueToJson(*Value, Filter) : Json{};
    }

    [[nodiscard]] static Result<std::optional<ValueType>> FromJson(
        const Json& Value,
        FieldFilter Filter = FieldFilter::All
    ) {
        if (Value.IsNull()) {
            return std::optional<ValueType>{};
        }
        Result<ValueType> Parsed = FieldValueFromJson<ValueType>(Value, Filter);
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

// Whose value of a field counts in a multiplayer game.
enum class FieldDecider : u8 {
    Host,
    Owner,  // the machine that steers the entity (world::ReplicatedComponent::OwnerPeer)
};

// Marks a field that every machine of a multiplayer game sees.
struct Replicated {
    FieldDecider DecidedBy = FieldDecider::Host;
    // Numbers are rounded to a multiple of it, which saves bandwidth; 0 sends them exactly.
    f64 Precision = 0.0;
};

struct FieldReplication {
    Replicated Rule;
    std::function<void(const void*, BitWriter&)> Write;
    // False leaves a broken value in the instance: read into a copy.
    std::function<bool(void*, BitReader&)> Read;
};

struct FieldDescriptor {
    std::string JsonKey;
    std::string CppName;
    std::string Description;
    FieldKind Kind = FieldKind::Int32;
    FieldKind ElementKind = FieldKind::Int32;
    // The type of each element of an array of reflected values, null for any other field.
    const TypeDescriptor& (*DescribeElementType)() = nullptr;
    FieldFlags Flags = FieldFlags::None;
    std::vector<EnumEntry> EnumOptions;
    std::vector<std::string> AllowedStrings;
    std::optional<f64> Minimum;
    std::optional<f64> Maximum;
    f64 Step = 0.0;
    // The values people usually pick, which the Editor's slider spans; Minimum and Maximum still decide what is valid.
    std::optional<f64> SliderMinimum;
    std::optional<f64> SliderMaximum;
    // Only an optional field has this: the value it starts from when a person sets it in the Editor.
    std::optional<Json> ValueWhenSet;
    std::function<Json()> ValueSchema;
    std::function<Json(const void*, FieldFilter)> ReadJson;
    std::function<usize(const void*)> GetArraySize;
    std::function<Json(const void*, usize, FieldFilter)> ReadArrayElementJson;
    // These two store the value without checking AllowedStrings, Minimum or Maximum. Call WriteJson() instead.
    std::function<Result<void>(void*, const Json&, FieldFilter)> AssignJson;
    std::function<Result<void>(void*, const Json&, FieldFilter)> MergeJson;
    std::optional<FieldReplication> Replication;

    [[nodiscard]] Result<void> WriteJson(
        void* Instance,
        const Json& Value,
        FieldFilter Filter = FieldFilter::All
    ) const;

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
    usize SizeBytes = 0;
    bool RuntimeOnly = false;
    // Runtime state a save game keeps; a scene file never holds it.
    bool SavedInGame = false;
    bool RootOnly = false;
    // Set by MarkMovesEntity.
    std::function<bool(const void*)> MovesEntity;
    // Says how the entity came to be, so no edit adds, changes or removes it.
    bool FixedAtSpawn = false;
    std::vector<std::string> RequiredComponents;
    std::vector<std::string> ConflictingComponents;
    std::vector<FieldDescriptor> Fields;
    // Runs the edit on a copy and keeps the copy only if the edit succeeds. Empty for a type that cannot be copied.
    std::function<Result<void>(void*, const std::function<Result<void>(void*)>&)> EditCopyThenCommit;

    [[nodiscard]] const FieldDescriptor* FindField(std::string_view JsonKey) const noexcept;
    [[nodiscard]] bool HasReplicatedField() const noexcept {
        return std::ranges::any_of(Fields, [](const FieldDescriptor& Field) {
            return Field.Replication.has_value();
        });
    }

    [[nodiscard]] Json ToJson(const void* Instance, FieldFilter Filter) const;

    [[nodiscard]] Result<void> PatchFromJson(void* Instance, const Json& PatchJson, FieldFilter Filter) const;

    [[nodiscard]] Result<void> CheckRequiredFields(const Json& Object) const;

    [[nodiscard]] Json BuildJsonSchema() const;
};

template <typename MemberType>
[[nodiscard]] Result<void> WriteFieldJson(MemberType& Target, const Json& Value, FieldFilter Filter) {
    Result<MemberType> Parsed = FieldValueFromJson<MemberType>(Value, Filter);
    if (!Parsed) {
        return Fail(Parsed.error());
    }
    Target = *std::move(Parsed);
    return {};
}

template <typename MemberType>
inline constexpr bool IsOptionalField = false;
template <typename ValueType>
inline constexpr bool IsOptionalField<std::optional<ValueType>> = true;

template <typename ClassType>
class TypeBuilder {
public:
    explicit TypeBuilder(std::string_view TypeDescription = {}) {
        Descriptor.Name = std::string(ReflectedName<ClassType>());
        Descriptor.Description = std::string(TypeDescription);
        Descriptor.RuntimeOnly = requires { typename ClassType::RuntimeOf; };
        Descriptor.SizeBytes = sizeof(ClassType);
        if constexpr (std::is_copy_constructible_v<ClassType> && std::is_move_assignable_v<ClassType>) {
            Descriptor.EditCopyThenCommit = [](void* RawInstance,
                                               const std::function<Result<void>(void*)>& Edit) -> Result<void> {
                auto* Typed = static_cast<ClassType*>(RawInstance);
                ClassType Staged(*Typed);
                if (Result<void> Edited = Edit(&Staged); !Edited) {
                    return Edited;
                }
                *Typed = std::move(Staged);
                return {};
            };
        }
    }

    TypeBuilder& MarkRuntimeOnly() {
        Descriptor.RuntimeOnly = true;
        return *this;
    }

    TypeBuilder& MarkSavedInGame() {
        Descriptor.SavedInGame = true;
        return *this;
    }

    TypeBuilder& MarkFixedAtSpawn() {
        Descriptor.FixedAtSpawn = true;
        return *this;
    }

    // What holds the component moves by itself, so a multiplayer game shows it in the same place on every machine.
    TypeBuilder& MarkMovesEntity(bool (*IsMoving)(const ClassType&) = [](const ClassType&) {
        return true;
    }) {
        Descriptor.MovesEntity = [IsMoving](const void* Instance) {
            return IsMoving(*static_cast<const ClassType*>(Instance));
        };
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
        return AddField<MemberType>(CppName, [MemberPtr](auto& Instance) -> auto& {
            return Instance.*MemberPtr;
        });
    }

    template <typename NestedType, typename MemberType>
    TypeBuilder& Field(
        std::string_view CppName,
        NestedType ClassType::* NestedPtr,
        MemberType NestedType::* MemberPtr
    ) {
        return AddField<MemberType>(CppName, [NestedPtr, MemberPtr](auto& Instance) -> auto& {
            return (Instance.*NestedPtr).*MemberPtr;
        });
    }

    template <typename MemberType>
    TypeBuilder& Field(std::string_view CppName, MemberType ClassType::* MemberPtr, const Replicated& Rule) {
        Field(CppName, MemberPtr);
        LastField().Replication = FieldReplication{
            .Rule = Rule,
            .Write =
                [MemberPtr, Rule](const void* RawInstance, BitWriter& Writer) {
                    BinaryCodec<MemberType>::Write(
                        Writer,
                        static_cast<const ClassType*>(RawInstance)->*MemberPtr,
                        Rule.Precision
                    );
                },
            .Read = [MemberPtr, Rule](void* RawInstance, BitReader& Reader) -> bool {
                return BinaryCodec<MemberType>::Read(
                    Reader,
                    static_cast<ClassType*>(RawInstance)->*MemberPtr,
                    Rule.Precision
                );
            },
        };
        return *this;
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

    TypeBuilder& ViewOption() {
        FieldDescriptor& Last = LastField();
        Last.Flags = Last.Flags | FieldFlags::ViewOption;
        return *this;
    }

    TypeBuilder& ReadOnlyNotSaved() {
        FieldDescriptor& Last = LastField();
        Last.Flags = Last.Flags | FieldFlags::Transient | FieldFlags::ReadOnly;
        return *this;
    }

    TypeBuilder& Required() {
        FieldDescriptor& Last = LastField();
        Last.Flags = Last.Flags | FieldFlags::Required;
        return *this;
    }

    TypeBuilder& Advanced() {
        FieldDescriptor& Last = LastField();
        Last.Flags = Last.Flags | FieldFlags::Advanced;
        return *this;
    }

    TypeBuilder& LinearColor() {
        FieldDescriptor& Last = LastField();
        PLANA_ASSERT(
            Last.Kind == FieldKind::Vector3 || Last.Kind == FieldKind::Vector4 || Last.Kind == FieldKind::Object,
            "{}.{}: LinearColor() needs a Vec3 or Vec4 field, or one whose codec holds such colors",
            Descriptor.Name,
            Last.CppName
        );
        Last.Flags = Last.Flags | FieldFlags::LinearColor;
        return *this;
    }

    // Writing a field replaces its whole value. A name map or an object marked with this keeps the entries the written
    // value leaves out, so a tuning file can name only what it changes from the engine's defaults.
    TypeBuilder& KeepsUnnamedEntries() {
        FieldDescriptor& Last = LastField();
        PLANA_ASSERT(
            static_cast<bool>(Last.MergeJson),
            "{}.{}: KeepsUnnamedEntries() needs a name map or an object with fields",
            Descriptor.Name,
            Last.CppName
        );
        Last.AssignJson = Last.MergeJson;
        return *this;
    }

    TypeBuilder& OneOf(std::initializer_list<std::string_view> Values) {
        return OneOf(std::span<const std::string_view>(Values.begin(), Values.size()));
    }

    TypeBuilder& OneOf(std::span<const std::string_view> Values) {
        FieldDescriptor& Last = LastField();
        PLANA_ASSERT(
            Last.Kind == FieldKind::String,
            "{}.{}: OneOf() needs a string field",
            Descriptor.Name,
            Last.CppName
        );
        Last.AllowedStrings.assign(Values.begin(), Values.end());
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

    TypeBuilder& SliderRange(f64 Min, f64 Max) {
        FieldDescriptor& Last = LastField();
        PLANA_ASSERT(Min < Max, "{}.{}: SliderRange({}, {})", Descriptor.Name, Last.CppName, Min, Max);
        PLANA_ASSERT(Last.SupportsRange(), "{}.{}: SliderRange() needs a number", Descriptor.Name, Last.CppName);
        Last.SliderMinimum = Min;
        Last.SliderMaximum = Max;
        return *this;
    }

    TypeBuilder& Step(f64 DragStep) {
        PLANA_ASSERT(DragStep > 0.0, "Step({}): needs a step > 0", DragStep);
        LastField().Step = DragStep;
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
    template <typename MemberType, typename AccessFunction>
    TypeBuilder& AddField(std::string_view CppName, AccessFunction Access) {
        FieldDescriptor NewField = MakeFieldDescriptor<MemberType>(CppName);
        NewField.ReadJson = [Access](const void* RawInstance, FieldFilter Filter) -> Json {
            return FieldValueToJson<MemberType>(Access(*static_cast<const ClassType*>(RawInstance)), Filter);
        };
        if constexpr (HasFieldArrayAccess<MemberType>) {
            NewField.GetArraySize = [Access](const void* RawInstance) -> usize {
                return FieldCodec<MemberType>::Size(Access(*static_cast<const ClassType*>(RawInstance)));
            };
            NewField.ReadArrayElementJson = [Access](const void* RawInstance, usize Index, FieldFilter Filter) -> Json {
                return FieldCodec<MemberType>::ElementToJson(
                    Access(*static_cast<const ClassType*>(RawInstance)),
                    Index,
                    Filter
                );
            };
        }
        NewField.AssignJson = [Access](void* RawInstance, const Json& Value, FieldFilter Filter) -> Result<void> {
            return WriteFieldJson(Access(*static_cast<ClassType*>(RawInstance)), Value, Filter);
        };
        if constexpr (requires(MemberType& Target, const Json& Value, FieldFilter Filter) {
                          FieldCodec<MemberType>::MergeInto(Target, Value, Filter);
                      }) {
            NewField.MergeJson = [Access](void* RawInstance, const Json& Value, FieldFilter Filter) -> Result<void> {
                return FieldCodec<MemberType>::MergeInto(Access(*static_cast<ClassType*>(RawInstance)), Value, Filter);
            };
        }
        Descriptor.Fields.push_back(std::move(NewField));
        return *this;
    }

    FieldDescriptor& LastField() {
        PLANA_VERIFY(!Descriptor.Fields.empty(), "{}: a field setting was called before any Field()", Descriptor.Name);
        return Descriptor.Fields.back();
    }

    TypeBuilder& SetLimits(std::optional<f64> Min, std::optional<f64> Max) {
        FieldDescriptor& Last = LastField();
        PLANA_ASSERT(
            Last.SupportsRange(),
            "{}.{}: Range()/AtLeast()/AtMost() needs a number or vector field",
            Descriptor.Name,
            Last.CppName
        );
        PLANA_ASSERT(!Last.HasRange(), "{}.{}: range set twice", Descriptor.Name, Last.CppName);
        Last.Minimum = Min;
        Last.Maximum = Max;
        return *this;
    }

    template <typename MemberType>
    [[nodiscard]] static FieldDescriptor MakeFieldDescriptor(std::string_view CppName) {
        FieldDescriptor NewField{};
        NewField.JsonKey = JsonKeyFromCppName(CppName);
        NewField.CppName = std::string(CppName);
        NewField.Kind = FieldCodec<MemberType>::Kind;
        if constexpr (requires { FieldCodec<MemberType>::ElementKind; }) {
            NewField.ElementKind = FieldCodec<MemberType>::ElementKind;
        }
        if constexpr (requires { requires ReflectedType<typename FieldCodec<MemberType>::ListElementType>; }) {
            NewField.DescribeElementType = &FieldCodec<MemberType>::ListElementType::DescribeType;
        }
        if constexpr (std::is_enum_v<MemberType>) {
            for (const MemberType Value : EnumValues<MemberType>) {
                NewField.EnumOptions.push_back(
                    EnumEntry{.Name = std::string(EnumName(Value)), .Value = static_cast<i64>(Value)}
                );
            }
        }
        if constexpr (IsOptionalField<MemberType>) {
            using ValueType = typename MemberType::value_type;
            NewField.ValueWhenSet = FieldValueToJson(ValueType{}, FieldFilter::Saved);
        }
        if constexpr (HasFieldSchema<MemberType>) {
            NewField.ValueSchema = &FieldCodec<MemberType>::Schema;
        }
        return NewField;
    }

    TypeDescriptor Descriptor{};
};

template <ReflectedType ValueType>
Json FieldCodec<ValueType>::ToJson(const ValueType& Value, FieldFilter Filter) {
    return ValueType::DescribeType().ToJson(&Value, Filter);
}

template <ReflectedType ValueType>
Result<ValueType> FieldCodec<ValueType>::FromJson(const Json& Value, FieldFilter Filter) {
    ValueType Parsed{};
    if (Result<void> Written = ValueType::DescribeType().PatchFromJson(&Parsed, Value, Filter); !Written) {
        return Fail(std::move(Written).error());
    }
    if (Result<void> Present = ValueType::DescribeType().CheckRequiredFields(Value); !Present) {
        return Fail(std::move(Present).error());
    }
    return std::move(Parsed);
}

template <ReflectedType ValueType>
Result<void> FieldCodec<ValueType>::MergeInto(ValueType& Target, const Json& Value, FieldFilter Filter) {
    ValueType Merged = Target;
    if (Result<void> Written = ValueType::DescribeType().PatchFromJson(&Merged, Value, Filter); !Written) {
        return Fail(std::move(Written).error());
    }
    Target = std::move(Merged);
    return {};
}

template <ReflectedType ValueType>
Json FieldCodec<ValueType>::Schema() {
    return ValueType::DescribeType().BuildJsonSchema();
}

}  // namespace plana::core
