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
#include <utility>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::core {

enum class FieldFlags : u32 {
    None = 0,
    Serializable = 1u << 0,
    Inspectable = 1u << 1,
    LiveTunable = 1u << 2,
    Replicated = 1u << 3,
    Default = Serializable | Inspectable | LiveTunable,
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

    [[nodiscard]] static bool FromJson(const Json& Value, bool& OutValue, std::string& OutError) {
        const std::optional<bool> Parsed = Value.AsBool();
        if (!Parsed) {
            OutError = "expected boolean";
            return false;
        }
        OutValue = *Parsed;
        return true;
    }
};

template <>
struct FieldCodec<i32> {
    static constexpr FieldKind Kind = FieldKind::Int32;

    [[nodiscard]] static Json ToJson(const i32& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const Json& Value, i32& OutValue, std::string& OutError) {
        if (!Value.IsInteger()) {
            OutError = "expected 32-bit signed integer";
            return false;
        }
        const std::optional<i32> Parsed = Value.AsI32();
        if (!Parsed) {
            OutError = "integer out of 32-bit signed range";
            return false;
        }
        OutValue = *Parsed;
        return true;
    }
};

template <>
struct FieldCodec<u32> {
    static constexpr FieldKind Kind = FieldKind::UInt32;

    [[nodiscard]] static Json ToJson(const u32& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const Json& Value, u32& OutValue, std::string& OutError) {
        if (!Value.IsInteger()) {
            OutError = "expected non-negative 32-bit integer";
            return false;
        }
        const std::optional<u32> Parsed = Value.AsU32();
        if (!Parsed) {
            OutError = "integer out of 32-bit unsigned range";
            return false;
        }
        OutValue = *Parsed;
        return true;
    }
};

template <>
struct FieldCodec<i64> {
    static constexpr FieldKind Kind = FieldKind::Int64;

    [[nodiscard]] static Json ToJson(const i64& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const Json& Value, i64& OutValue, std::string& OutError) {
        if (!Value.IsInteger()) {
            OutError = "expected 64-bit signed integer";
            return false;
        }
        const std::optional<i64> Parsed = Value.AsI64();
        if (!Parsed) {
            OutError = "integer out of 64-bit signed range";
            return false;
        }
        OutValue = *Parsed;
        return true;
    }
};

template <>
struct FieldCodec<u64> {
    static constexpr FieldKind Kind = FieldKind::UInt64;

    [[nodiscard]] static Json ToJson(const u64& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const Json& Value, u64& OutValue, std::string& OutError) {
        if (!Value.IsInteger()) {
            OutError = "expected non-negative 64-bit integer";
            return false;
        }
        const std::optional<u64> Parsed = Value.AsU64();
        if (!Parsed) {
            OutError = "expected non-negative 64-bit integer";
            return false;
        }
        OutValue = *Parsed;
        return true;
    }
};

// Angles are plain JSON numbers in their own unit (degrees for `Degrees`, radians for `Radians`).
template <typename AngleType>
[[nodiscard]] bool AngleFromJson(const Json& Value, AngleType& OutValue, std::string& OutError) {
    if (!Value.IsNumber()) {
        OutError = "expected angle number";
        return false;
    }
    const std::optional<f32> Candidate = Value.AsF32();
    if (!Candidate) {
        OutError = "expected finite angle number";
        return false;
    }
    OutValue = AngleType{*Candidate};
    return true;
}

template <>
struct FieldCodec<Degrees> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static Json ToJson(const Degrees& Value) {
        return Value.Value;
    }

    [[nodiscard]] static bool FromJson(const Json& Value, Degrees& OutValue, std::string& OutError) {
        return AngleFromJson(Value, OutValue, OutError);
    }
};

template <>
struct FieldCodec<Radians> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static Json ToJson(const Radians& Value) {
        return Value.Value;
    }

    [[nodiscard]] static bool FromJson(const Json& Value, Radians& OutValue, std::string& OutError) {
        return AngleFromJson(Value, OutValue, OutError);
    }
};

template <>
struct FieldCodec<f32> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static Json ToJson(const f32& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const Json& Value, f32& OutValue, std::string& OutError) {
        if (!Value.IsNumber()) {
            OutError = "expected float32 number";
            return false;
        }
        const std::optional<f32> Candidate = Value.AsF32();
        if (!Candidate) {
            OutError = "expected finite float32 number";
            return false;
        }
        OutValue = *Candidate;
        return true;
    }
};

template <>
struct FieldCodec<f64> {
    static constexpr FieldKind Kind = FieldKind::Float64;

    [[nodiscard]] static Json ToJson(const f64& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const Json& Value, f64& OutValue, std::string& OutError) {
        if (!Value.IsNumber()) {
            OutError = "expected float64 number";
            return false;
        }
        const std::optional<f64> Candidate = Value.AsF64();
        if (!Candidate) {
            OutError = "expected finite float64 number";
            return false;
        }
        OutValue = *Candidate;
        return true;
    }
};

template <>
struct FieldCodec<std::string> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static Json ToJson(const std::string& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const Json& Value, std::string& OutValue, std::string& OutError) {
        const std::string* Text = Value.AsString();
        if (Text == nullptr) {
            OutError = "expected string";
            return false;
        }
        OutValue = *Text;
        return true;
    }
};

template <>
struct FieldCodec<Vec2> {
    static constexpr FieldKind Kind = FieldKind::Vector2;

    [[nodiscard]] static Json ToJson(const Vec2& Value) {
        return Json::MakeArray({Value.x, Value.y});
    }

    [[nodiscard]] static bool FromJson(const Json& Value, Vec2& OutValue, std::string& OutError) {
        std::array<f32, 2> Parsed{};
        switch (ReadNumberArray(Value, std::span<f32>(Parsed))) {
            case NumberArrayRead::WrongShape:
                OutError = "expected [x, y] numeric array";
                return false;
            case NumberArrayRead::NotFinite:
                OutError = "expected finite [x, y] numeric array";
                return false;
            case NumberArrayRead::Ok:
                break;
        }
        OutValue = Vec2{Parsed[0], Parsed[1]};
        return true;
    }
};

template <>
struct FieldCodec<Vec3> {
    static constexpr FieldKind Kind = FieldKind::Vector3;

    [[nodiscard]] static Json ToJson(const Vec3& Value) {
        return Json::MakeArray({Value.x, Value.y, Value.z});
    }

    [[nodiscard]] static bool FromJson(const Json& Value, Vec3& OutValue, std::string& OutError) {
        std::array<f32, 3> Parsed{};
        switch (ReadNumberArray(Value, std::span<f32>(Parsed))) {
            case NumberArrayRead::WrongShape:
                OutError = "expected [x, y, z] numeric array";
                return false;
            case NumberArrayRead::NotFinite:
                OutError = "expected finite [x, y, z] numeric array";
                return false;
            case NumberArrayRead::Ok:
                break;
        }
        OutValue = Vec3{Parsed[0], Parsed[1], Parsed[2]};
        return true;
    }
};

template <>
struct FieldCodec<Vec4> {
    static constexpr FieldKind Kind = FieldKind::Vector4;

    [[nodiscard]] static Json ToJson(const Vec4& Value) {
        return Json::MakeArray({Value.x, Value.y, Value.z, Value.w});
    }

    [[nodiscard]] static bool FromJson(const Json& Value, Vec4& OutValue, std::string& OutError) {
        std::array<f32, 4> Parsed{};
        switch (ReadNumberArray(Value, std::span<f32>(Parsed))) {
            case NumberArrayRead::WrongShape:
                OutError = "expected [x, y, z, w] numeric array";
                return false;
            case NumberArrayRead::NotFinite:
                OutError = "expected finite [x, y, z, w] numeric array";
                return false;
            case NumberArrayRead::Ok:
                break;
        }
        OutValue = Vec4{Parsed[0], Parsed[1], Parsed[2], Parsed[3]};
        return true;
    }
};

template <>
struct FieldCodec<Quat> {
    static constexpr FieldKind Kind = FieldKind::Quaternion;

    [[nodiscard]] static Json ToJson(const Quat& Value) {
        // Canonical [w, x, y, z] quaternion representation matching glm::quat(w, x, y, z).
        return Json::MakeArray({Value.w, Value.x, Value.y, Value.z});
    }

    [[nodiscard]] static bool FromJson(const Json& Value, Quat& OutValue, std::string& OutError) {
        std::array<f32, 4> Parsed{};
        switch (ReadNumberArray(Value, std::span<f32>(Parsed))) {
            case NumberArrayRead::WrongShape:
                OutError = "expected [w, x, y, z] quaternion array";
                return false;
            case NumberArrayRead::NotFinite:
                OutError = "expected finite [w, x, y, z] quaternion array";
                return false;
            case NumberArrayRead::Ok:
                break;
        }
        const Quat Raw{Parsed[0], Parsed[1], Parsed[2], Parsed[3]};
        const f32 LengthSquared = glm::dot(Raw, Raw);
        OutValue = (LengthSquared > 1e-8f) ? glm::normalize(Raw) : Quat{1.0f, 0.0f, 0.0f, 0.0f};
        return true;
    }
};

template <>
struct FieldCodec<WorldPosition64> {
    static constexpr FieldKind Kind = FieldKind::WorldPosition64;

    [[nodiscard]] static Json ToJson(const WorldPosition64& Value) {
        return Json::MakeArray({Value.X, Value.Y, Value.Z});
    }

    [[nodiscard]] static bool FromJson(const Json& Value, WorldPosition64& OutValue, std::string& OutError) {
        std::array<f64, 3> Parsed{};
        switch (ReadNumberArray(Value, std::span<f64>(Parsed))) {
            case NumberArrayRead::WrongShape:
                OutError = "expected [x, y, z] float64 world position array";
                return false;
            case NumberArrayRead::NotFinite:
                OutError = "expected finite float64 world coordinates";
                return false;
            case NumberArrayRead::Ok:
                break;
        }
        OutValue = WorldPosition64{Parsed[0], Parsed[1], Parsed[2]};
        return true;
    }
};

template <>
struct FieldCodec<Uuid> {
    static constexpr FieldKind Kind = FieldKind::Uuid;

    [[nodiscard]] static Json ToJson(const Uuid& Value) {
        return Value.ToString();
    }

    [[nodiscard]] static bool FromJson(const Json& Value, Uuid& OutValue, std::string& OutError) {
        const std::string* Text = Value.AsString();
        if (Text == nullptr) {
            OutError = "expected UUID string";
            return false;
        }
        if (!Uuid::TryParse(*Text, OutValue)) {
            OutError = "invalid UUID format (expected 8-4-4-4-12 hex)";
            return false;
        }
        return true;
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
        Json Result = Json::MakeArray();
        for (const ElementType& Element : Value) {
            Result.PushBack(FieldCodec<ElementType>::ToJson(Element));
        }
        return Result;
    }

    [[nodiscard]] static bool FromJson(const Json& Value, std::vector<ElementType>& OutValue, std::string& OutError) {
        if (!Value.IsArray()) {
            OutError = "expected an array";
            return false;
        }
        const std::span<const Json> Elements = Value.Elements();
        std::vector<ElementType> Parsed;
        Parsed.reserve(Elements.size());
        for (usize Index = 0; Index < Elements.size(); ++Index) {
            ElementType Element{};
            std::string ElementError;
            if (!FieldCodec<ElementType>::FromJson(Elements[Index], Element, ElementError)) {
                OutError = std::format("element {}: {}", Index, ElementError);
                return false;
            }
            Parsed.push_back(std::move(Element));
        }
        OutValue = std::move(Parsed);
        return true;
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
    FieldFlags Flags = FieldFlags::Default;
    std::vector<EnumEntry> EnumOptions;
    // Allowed values of a number field, or of every component of a vector field (TypeBuilder::Range / AtLeast).
    // WriteJson rejects a value outside them, so agents, DevTools and files all get the same check.
    std::optional<f64> Minimum;
    std::optional<f64> Maximum;
    // Editor drag step for one unit of mouse movement (TypeBuilder::Step); 0 = the editor's default.
    f64 Step = 0.0;
    std::function<Json(const void*)> ReadJson;
    std::function<bool(void*, const Json&, std::string&)> WriteJson;

    [[nodiscard]] bool HasRange() const noexcept {
        return Minimum.has_value() || Maximum.has_value();
    }
    [[nodiscard]] bool SupportsRange() const noexcept;
    // Checks a number, or every number of an array, against Minimum/Maximum; false with a message naming the
    // allowed range otherwise.
    [[nodiscard]] bool CheckRange(const Json& Value, std::string& OutError) const {
        return CheckLimits(Minimum, Maximum, Value, OutError);
    }
    [[nodiscard]] static bool CheckLimits(
        std::optional<f64> Min,
        std::optional<f64> Max,
        const Json& Value,
        std::string& OutError
    );

    [[nodiscard]] Json BuildJsonSchema() const;
};

class TypeDescriptor {
public:
    std::string Name;
    std::string Description;
    u64 TypeHash = 0;
    usize SizeBytes = 0;
    // Runtime-only component (carried simulation state): never written to scene files and kept when a scene
    // hot reload omits it; still visible to Inspect / agents through its Inspectable fields.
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

    [[nodiscard]] Json SerializeToJson(const void* Instance, FieldFlags RequiredFlag = FieldFlags::Serializable) const;

    [[nodiscard]] bool PatchFromJson(
        void* Instance,
        const Json& PatchJson,
        std::string& OutError,
        FieldFlags RequiredFlag = FieldFlags::None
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
        FieldFlags Flags = FieldFlags::Default,
        std::string_view Description = {}
    ) {
        FieldDescriptor NewField = MakeFieldDescriptor<MemberType>(CppName, Flags, Description);
        NewField.ReadJson = [MemberPtr](const void* RawInstance) -> Json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            return FieldCodec<MemberType>::ToJson(Typed->*MemberPtr);
        };
        NewField.WriteJson = [MemberPtr](void* RawInstance, const Json& Value, std::string& OutError) -> bool {
            auto* Typed = static_cast<ClassType*>(RawInstance);
            return FieldCodec<MemberType>::FromJson(Value, Typed->*MemberPtr, OutError);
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
        FieldFlags Flags = FieldFlags::Default,
        std::string_view Description = {}
    ) {
        FieldDescriptor NewField = MakeFieldDescriptor<MemberType>(CppName, Flags, Description);
        NewField.ReadJson = [NestedPtr, MemberPtr](const void* RawInstance) -> Json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            return FieldCodec<MemberType>::ToJson((Typed->*NestedPtr).*MemberPtr);
        };
        NewField.WriteJson = [NestedPtr,
                              MemberPtr](void* RawInstance, const Json& Value, std::string& OutError) -> bool {
            auto* Typed = static_cast<ClassType*>(RawInstance);
            return FieldCodec<MemberType>::FromJson(Value, (Typed->*NestedPtr).*MemberPtr, OutError);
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
        FieldFlags Flags = FieldFlags::Default,
        std::string_view Description = {}
    ) {
        FieldDescriptor NewField{};
        NewField.JsonKey = JsonKeyFromCppName(CppName);
        NewField.CppName = std::string(CppName);
        NewField.Description = std::string(Description);
        NewField.Kind = FieldKind::Enum;
        NewField.Flags = Flags;
        for (const EnumType Value : EnumValues<EnumType>) {
            NewField.EnumOptions.push_back(
                EnumEntry{.Name = std::string(EnumName(Value)), .Value = static_cast<i64>(Value)}
            );
        }

        NewField.ReadJson = [MemberPtr](const void* RawInstance) -> Json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            return std::string(EnumName(Typed->*MemberPtr));
        };
        NewField.WriteJson = [MemberPtr](void* RawInstance, const Json& Value, std::string& OutError) -> bool {
            const std::string* Wanted = Value.AsString();
            if (Wanted == nullptr) {
                OutError = "expected an enum name string";
                return false;
            }
            const std::optional<EnumType> Parsed = EnumFromName<EnumType>(*Wanted);
            if (!Parsed.has_value()) {
                OutError = std::format("unknown enum value '{}'", *Wanted);
                return false;
            }
            static_cast<ClassType*>(RawInstance)->*MemberPtr = *Parsed;
            return true;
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

    [[nodiscard]] TypeDescriptor Build() {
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
        std::function<bool(void*, const Json&, std::string&)> Inner = std::move(Last.WriteJson);
        Last.WriteJson =
            [Inner = std::move(Inner), Min, Max](void* RawInstance, const Json& Value, std::string& OutError) -> bool {
            return FieldDescriptor::CheckLimits(Min, Max, Value, OutError) && Inner(RawInstance, Value, OutError);
        };
        return *this;
    }

    template <typename MemberType>
    [[nodiscard]] static FieldDescriptor MakeFieldDescriptor(
        std::string_view CppName,
        FieldFlags Flags,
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
        NewField.Flags = Flags;
        return NewField;
    }

    TypeDescriptor Descriptor{};
};

}  // namespace plana::core
