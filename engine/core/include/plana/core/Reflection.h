#pragma once

#include <array>
#include <cmath>
#include <format>
#include <functional>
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

// What a field is besides a normal field. No flags = saved in scene / prefab / save files and editable by tools,
// agents, DevTools and tuning patches. Every reflected field is visible. Fields of a MarkRuntimeOnly() type take no
// flags: TypeBuilder::Build() makes each Transient | ReadOnly.
enum class FieldFlags : u32 {
    None = 0,
    // Not written to scene, prefab or save files (commands, values tuned while running).
    Transient = 1u << 0,
    // Tools, agents, DevTools and tuning patches cannot edit it; only valid together with Transient (FieldFlagSet).
    ReadOnly = 1u << 1,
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

// Reached only while a FieldFlagSet is built at compile time from ReadOnly without Transient: not constexpr, so that
// combination does not compile.
inline void ReadOnlyFieldMustBeTransient() {}

// The flags argument of TypeBuilder fields: built at compile time, so a read-only field that would be saved in files
// (ReadOnly without Transient) is a compile error.
class FieldFlagSet {
public:
    // Implicit, so a field declaration writes core::FieldFlags::Transient directly.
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

// Which fields a reader or writer of reflected values takes, by purpose.
enum class FieldFilter : u8 {
    // Every field (inspection, in-memory copies).
    All,
    // Fields written to scene, prefab and save files: not Transient. Readers of whole entities also skip
    // MarkRuntimeOnly() components.
    Saved,
    // Fields tools, agents, DevTools and tuning patches may write: not ReadOnly.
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
    // A list (std::vector) of one of the kinds above; FieldDescriptor::ElementKind names which.
    Array = 15,
    // A JSON object: named values (the arguments of a UI text, a map keyed by name) or the fields of a nested
    // reflected struct. Its codec's Schema() describes what it holds.
    Object = 16,
    // A name compared or looked up by value (core::StringId), written as its text.
    StringId = 17,
};

struct EnumEntry {
    std::string Name;
    i64 Value = 0;
};

enum class NumberArrayRead : u8 {
    Ok,
    // Not an array of Out.size() numbers.
    WrongShape,
    // The right shape, but a number does not stay finite in the target type.
    NotFinite,
};

// Reads an array of exactly Out.size() numbers into Out (the field codecs of vector types).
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

// Angles are plain JSON numbers in their own unit (degrees for `Degrees`, radians for `Radians`).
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

    [[nodiscard]] static Json ToJson(const Quat& Value) {
        // Canonical [w, x, y, z] quaternion representation matching glm::quat(w, x, y, z).
        return Json::MakeArray({Value.w, Value.x, Value.y, Value.z});
    }

    [[nodiscard]] static Result<Quat> FromJson(const Json& Value) {
        std::array<f32, 4> Parsed{};
        switch (ReadNumberArray(Value, std::span<f32>(Parsed))) {
            case NumberArrayRead::WrongShape:
                return Fail(ErrorCode::InvalidData, "expected [w, x, y, z] quaternion array");
            case NumberArrayRead::NotFinite:
                return Fail(ErrorCode::InvalidData, "expected finite [w, x, y, z] quaternion array");
            case NumberArrayRead::Ok:
                break;
        }
        const Quat Raw{Parsed[0], Parsed[1], Parsed[2], Parsed[3]};
        const f32 LengthSquared = glm::dot(Raw, Raw);
        // A quaternion already unit to float precision stays as written: normalizing it again can move it by an ulp
        // each time, so a value written and read back would not come back the same.
        constexpr f32 UnitLengthSquaredTolerance = 4.0f * std::numeric_limits<f32>::epsilon();
        if (std::abs(LengthSquared - 1.0f) <= UnitLengthSquaredTolerance) {
            return Raw;
        }
        return (LengthSquared > 1e-8f) ? glm::normalize(Raw) : Quat{1.0f, 0.0f, 0.0f, 0.0f};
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

// The JSON key of a reflected field, derived from its C++ name so the two can never disagree: snake_case of the
// member name, with a nested member path "Outer.Inner" flattened to "outer_inner" ("ChassisMassKg" ->
// "chassis_mass_kg", "RampSkin.ShadowTint" -> "ramp_skin_shadow_tint").
[[nodiscard]] std::string JsonKeyFromCppName(std::string_view CppName);

// A list field: std::vector of a type that has a FieldCodec (not of another list), written as a JSON array. Reading
// is all or nothing: one bad element leaves the field as it was and names the element's index.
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
};

// The JSON schema of one value of a simple Kind (ElementKind and EnumOptions only where Kind needs them). A codec
// whose values are richer (an object of fields, a map, a value that may be null) has a static Schema() instead.
[[nodiscard]] Json BuildKindSchema(FieldKind Kind, FieldKind ElementKind, const std::vector<EnumEntry>& EnumOptions);

template <typename ValueType>
concept HasFieldSchema = requires {
    { FieldCodec<ValueType>::Schema() } -> std::same_as<Json>;
};

// The JSON schema of one value of ValueType: its codec's Schema(), else the schema of its kind.
template <typename ValueType>
[[nodiscard]] Json FieldValueSchema() {
    if constexpr (HasFieldSchema<ValueType>) {
        return FieldCodec<ValueType>::Schema();
    } else {
        return BuildKindSchema(FieldCodec<ValueType>::Kind, FieldKind::Int32, {});
    }
}

class TypeDescriptor;

// A type described by a static DescribeType() (TypeBuilder below).
template <typename ValueType>
concept ReflectedType = requires {
    { ValueType::DescribeType() } -> std::same_as<const TypeDescriptor&>;
};

// A nested reflected struct, written as the JSON object of its fields. Reading builds the value from its defaults and
// the fields the object names, all or nothing, with every field's own checks.
template <ReflectedType ValueType>
struct FieldCodec<ValueType> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const ValueType& Value);
    [[nodiscard]] static Result<ValueType> FromJson(const Json& Value);
    [[nodiscard]] static Json Schema();
};

// Values by name (core::StringId keys), written as a JSON object keyed by the names' text. Reading is all or nothing
// and names the entry that failed; an empty name is refused.
template <typename ValueType>
struct FieldCodec<std::unordered_map<StringId, ValueType, StringIdHasher>> {
    static constexpr FieldKind Kind = FieldKind::Object;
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

    [[nodiscard]] static Json Schema() {
        return Json{{"type", "object"}, {"additionalProperties", FieldValueSchema<ValueType>()}};
    }
};

// A value that may be absent, written as JSON null when it is.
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
    // Derived from CppName by JsonKeyFromCppName.
    std::string JsonKey;
    // The member name, or "Outer.Inner" for a nested member; cmake/CheckArchitecture.cmake checks it against the
    // member pointer.
    std::string CppName;
    std::string Description;
    FieldKind Kind = FieldKind::Int32;
    // The kind of each element when Kind is Array (unused otherwise).
    FieldKind ElementKind = FieldKind::Int32;
    FieldFlags Flags = FieldFlags::None;
    std::vector<EnumEntry> EnumOptions;
    // Allowed values of a number field, or of every component of a vector field (TypeBuilder::Range / AtLeast).
    // WriteJson rejects a value outside them, so agents, DevTools and files all get the same check.
    std::optional<f64> Minimum;
    std::optional<f64> Maximum;
    // Editor drag step for one unit of mouse movement (TypeBuilder::Step); 0 = the editor's default.
    f64 Step = 0.0;
    // The schema of the value when its codec has a Schema() (objects, maps, nullable values); else Kind says it.
    std::function<Json()> ValueSchema;
    std::function<Json(const void*)> ReadJson;
    // Writes Value into the field of Instance; a value the field cannot take is InvalidData and leaves it unchanged.
    std::function<Result<void>(void*, const Json&)> WriteJson;

    // Whether readers and writers asking for Filter take this field.
    [[nodiscard]] bool PassesFilter(FieldFilter Filter) const noexcept;

    [[nodiscard]] bool HasRange() const noexcept {
        return Minimum.has_value() || Maximum.has_value();
    }
    [[nodiscard]] bool SupportsRange() const noexcept;
    // Checks a number, or every number of an array, against Min/Max; InvalidData with a message naming the allowed
    // range.
    [[nodiscard]] static Result<void> CheckLimits(std::optional<f64> Min, std::optional<f64> Max, const Json& Value);

    [[nodiscard]] Json BuildJsonSchema() const;
};

class TypeDescriptor {
public:
    std::string Name;
    std::string Description;
    u64 TypeHash = 0;
    usize SizeBytes = 0;
    // Runtime-only component (carried simulation state): never written to scene files and kept when a scene
    // hot reload omits it; its fields are all Transient | ReadOnly, visible to Inspect / agents but not editable.
    bool RuntimeOnly = false;
    // Root-only component: its systems write the entity's world pose into TransformComponent (physics bodies, bone
    // sockets), so an entity holding it may not have a parent. Scene load and agent edits refuse that.
    bool RootOnly = false;
    // Components this one does nothing without (TypeBuilder::Requires), by type name. Nothing adds them for you: scene
    // and prefab loads, agent / DevTools edits and spawns refuse an entity that holds this component without them
    // (World::FindComponentRuleErrors), and removing one of them while this stays is refused the same way.
    std::vector<std::string> RequiredComponents;
    // Components an entity holding this one may not also hold (TypeBuilder::ConflictsWith), by type name: two ways to
    // do the same job (AnimationClipPlayer, AnimationGraphPlayer). Every edit path refuses an entity holding both, the
    // same way as a missing required component.
    std::vector<std::string> ConflictingComponents;
    std::vector<FieldDescriptor> Fields;
    std::function<bool(void*, const std::function<bool(void*)>&)> RunTransactional;

    [[nodiscard]] const FieldDescriptor* FindField(std::string_view JsonKey) const noexcept;

    [[nodiscard]] Json ToJson(const void* Instance, FieldFilter Filter = FieldFilter::Saved) const;

    // Writes every field PatchJson names, all or nothing; a field the type lacks or a value a field rejects is
    // InvalidData, a field Filter leaves out is Refused.
    [[nodiscard]] Result<void> PatchFromJson(
        void* Instance,
        const Json& PatchJson,
        FieldFilter Filter = FieldFilter::All
    ) const;

    [[nodiscard]] Json BuildJsonSchema() const;
};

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

    // The components an entity holding this one must also hold (see TypeDescriptor::RequiredComponents).
    template <typename... RequiredTypes>
    TypeBuilder& Requires() {
        (Descriptor.RequiredComponents.push_back(RequiredTypes::DescribeType().Name), ...);
        return *this;
    }

    // The components an entity holding this one may not also hold (see TypeDescriptor::ConflictingComponents). Declare
    // a pair on one of its two types only: each DescribeType() would otherwise wait for the other's.
    template <typename... ConflictingTypes>
    TypeBuilder& ConflictsWith() {
        (Descriptor.ConflictingComponents.push_back(ConflictingTypes::DescribeType().Name), ...);
        return *this;
    }

    template <typename MemberType>
    TypeBuilder& Field(
        std::string_view CppName,
        MemberType ClassType::* MemberPtr,
        FieldFlagSet Flags = FieldFlags::None,
        std::string_view Description = {}
    ) {
        FieldDescriptor NewField = MakeFieldDescriptor<MemberType>(CppName, Flags, Description);
        NewField.ReadJson = [MemberPtr](const void* RawInstance) -> Json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            return FieldCodec<MemberType>::ToJson(Typed->*MemberPtr);
        };
        NewField.WriteJson = [MemberPtr](void* RawInstance, const Json& Value) -> Result<void> {
            Result<MemberType> Parsed = FieldCodec<MemberType>::FromJson(Value);
            if (!Parsed) {
                return Fail(std::move(Parsed).error());
            }
            static_cast<ClassType*>(RawInstance)->*MemberPtr = *std::move(Parsed);
            return {};
        };
        Descriptor.Fields.push_back(std::move(NewField));
        return *this;
    }

    // A field of a nested struct member (Instance.*NestedPtr.*MemberPtr), listed under a flat key like the class's
    // own fields: lets two structs share one block of fields and defaults without inheritance (AGENTS.md rule
    // `interface-only-inheritance`).
    template <typename NestedType, typename MemberType>
    TypeBuilder& Field(
        std::string_view CppName,
        NestedType ClassType::* NestedPtr,
        MemberType NestedType::* MemberPtr,
        FieldFlagSet Flags = FieldFlags::None,
        std::string_view Description = {}
    ) {
        FieldDescriptor NewField = MakeFieldDescriptor<MemberType>(CppName, Flags, Description);
        NewField.ReadJson = [NestedPtr, MemberPtr](const void* RawInstance) -> Json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            return FieldCodec<MemberType>::ToJson((Typed->*NestedPtr).*MemberPtr);
        };
        NewField.WriteJson = [NestedPtr, MemberPtr](void* RawInstance, const Json& Value) -> Result<void> {
            Result<MemberType> Parsed = FieldCodec<MemberType>::FromJson(Value);
            if (!Parsed) {
                return Fail(std::move(Parsed).error());
            }
            (static_cast<ClassType*>(RawInstance)->*NestedPtr).*MemberPtr = *std::move(Parsed);
            return {};
        };
        Descriptor.Fields.push_back(std::move(NewField));
        return *this;
    }

    // The JSON spelling of each value is its enumerator name (core::EnumName); integers are not accepted.
    template <typename EnumType>
        requires std::is_enum_v<EnumType>
    TypeBuilder& EnumField(
        std::string_view CppName,
        EnumType ClassType::* MemberPtr,
        FieldFlagSet Flags = FieldFlags::None,
        std::string_view Description = {}
    ) {
        FieldDescriptor NewField{};
        NewField.JsonKey = JsonKeyFromCppName(CppName);
        NewField.CppName = std::string(CppName);
        NewField.Description = std::string(Description);
        NewField.Kind = FieldKind::Enum;
        NewField.Flags = Flags.Get();
        for (const EnumType Value : EnumValues<EnumType>) {
            NewField.EnumOptions.push_back(
                EnumEntry{.Name = std::string(EnumName(Value)), .Value = static_cast<i64>(Value)}
            );
        }

        NewField.ReadJson = [MemberPtr](const void* RawInstance) -> Json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            return std::string(EnumName(Typed->*MemberPtr));
        };
        NewField.WriteJson = [MemberPtr](void* RawInstance, const Json& Value) -> Result<void> {
            const std::string* Wanted = Value.AsString();
            if (Wanted == nullptr) {
                return Fail(ErrorCode::InvalidData, "expected an enum name string");
            }
            const std::optional<EnumType> Parsed = EnumFromName<EnumType>(*Wanted);
            if (!Parsed.has_value()) {
                return Fail(ErrorCode::InvalidData, std::format("unknown enum value '{}'", *Wanted));
            }
            static_cast<ClassType*>(RawInstance)->*MemberPtr = *Parsed;
            return {};
        };

        Descriptor.Fields.push_back(std::move(NewField));
        return *this;
    }

    // Limits the last added field to [Min, Max] (every component of a vector field). Writes outside it fail with
    // the allowed range in the error. Use it for limits a value can never sensibly cross (a negative mass, a cone
    // wider than 90 degrees), not for taste. This declaration is the only place the bound lives: code that reads the
    // field uses it as is (no std::max / std::clamp again), and a tuning Validate checks only relations between fields.
    TypeBuilder& Range(f64 Min, f64 Max) {
        PLANA_ASSERT(Min <= Max, "Range({}, {}): minimum above maximum", Min, Max);
        return SetLimits(Min, Max);
    }

    // Limits the last added field to values >= Min (every component of a vector field).
    TypeBuilder& AtLeast(f64 Min) {
        return SetLimits(Min, std::nullopt);
    }

    // Limits the last added field to values <= Max (every component of a vector field).
    TypeBuilder& AtMost(f64 Max) {
        return SetLimits(std::nullopt, Max);
    }

    // DevTools drag step of the last added number or vector field.
    TypeBuilder& Step(f64 DragStep) {
        PLANA_ASSERT(!Descriptor.Fields.empty() && DragStep > 0.0, "Step() needs a field before it and a step > 0");
        if (!Descriptor.Fields.empty()) {
            Descriptor.Fields.back().Step = DragStep;
        }
        return *this;
    }

    // A MarkRuntimeOnly() type's fields take no flags and become Transient | ReadOnly here.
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
    [[nodiscard]] static FieldDescriptor MakeFieldDescriptor(
        std::string_view CppName,
        FieldFlagSet Flags,
        std::string_view Description
    ) {
        FieldDescriptor NewField{};
        NewField.JsonKey = JsonKeyFromCppName(CppName);
        NewField.CppName = std::string(CppName);
        NewField.Description = std::string(Description);
        NewField.Kind = FieldCodec<MemberType>::Kind;
        if constexpr (FieldCodec<MemberType>::Kind == FieldKind::Array) {
            NewField.ElementKind = FieldCodec<MemberType>::ElementKind;
        }
        if constexpr (HasFieldSchema<MemberType>) {
            NewField.ValueSchema = &FieldCodec<MemberType>::Schema;
        }
        NewField.Flags = Flags.Get();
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
    return std::move(Parsed);
}

template <ReflectedType ValueType>
Json FieldCodec<ValueType>::Schema() {
    return ValueType::DescribeType().BuildJsonSchema();
}

}  // namespace plana::core
