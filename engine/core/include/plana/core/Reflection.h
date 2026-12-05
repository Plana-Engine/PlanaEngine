#pragma once

#include <cmath>
#include <format>
#include <functional>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Assert.h"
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

    [[nodiscard]] static nlohmann::json ToJson(const bool& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, bool& OutValue, std::string& OutError) {
        if (!Json.is_boolean()) {
            OutError = "expected boolean";
            return false;
        }
        OutValue = Json.get<bool>();
        return true;
    }
};

template <>
struct FieldCodec<i32> {
    static constexpr FieldKind Kind = FieldKind::Int32;

    [[nodiscard]] static nlohmann::json ToJson(const i32& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, i32& OutValue, std::string& OutError) {
        if (Json.is_number_unsigned()) {
            const u64 Raw = Json.get<u64>();
            if (Raw > static_cast<u64>(std::numeric_limits<i32>::max())) {
                OutError = "integer out of 32-bit signed range";
                return false;
            }
            OutValue = static_cast<i32>(Raw);
            return true;
        }
        if (Json.is_number_integer()) {
            const i64 Raw = Json.get<i64>();
            if (Raw < static_cast<i64>(std::numeric_limits<i32>::min()) ||
                Raw > static_cast<i64>(std::numeric_limits<i32>::max())) {
                OutError = "integer out of 32-bit signed range";
                return false;
            }
            OutValue = static_cast<i32>(Raw);
            return true;
        }
        OutError = "expected 32-bit signed integer";
        return false;
    }
};

template <>
struct FieldCodec<u32> {
    static constexpr FieldKind Kind = FieldKind::UInt32;

    [[nodiscard]] static nlohmann::json ToJson(const u32& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, u32& OutValue, std::string& OutError) {
        if (Json.is_number_unsigned()) {
            const u64 Raw = Json.get<u64>();
            if (Raw > static_cast<u64>(std::numeric_limits<u32>::max())) {
                OutError = "integer out of 32-bit unsigned range";
                return false;
            }
            OutValue = static_cast<u32>(Raw);
            return true;
        }
        if (Json.is_number_integer()) {
            const i64 Raw = Json.get<i64>();
            if (Raw < 0 || std::cmp_greater(Raw, std::numeric_limits<u32>::max())) {
                OutError = "integer out of 32-bit unsigned range";
                return false;
            }
            OutValue = static_cast<u32>(Raw);
            return true;
        }
        OutError = "expected non-negative 32-bit integer";
        return false;
    }
};

template <>
struct FieldCodec<i64> {
    static constexpr FieldKind Kind = FieldKind::Int64;

    [[nodiscard]] static nlohmann::json ToJson(const i64& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, i64& OutValue, std::string& OutError) {
        if (Json.is_number_unsigned()) {
            const u64 Raw = Json.get<u64>();
            if (Raw > static_cast<u64>(std::numeric_limits<i64>::max())) {
                OutError = "integer out of 64-bit signed range";
                return false;
            }
            OutValue = static_cast<i64>(Raw);
            return true;
        }
        if (Json.is_number_integer()) {
            OutValue = Json.get<i64>();
            return true;
        }
        OutError = "expected 64-bit signed integer";
        return false;
    }
};

template <>
struct FieldCodec<u64> {
    static constexpr FieldKind Kind = FieldKind::UInt64;

    [[nodiscard]] static nlohmann::json ToJson(const u64& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, u64& OutValue, std::string& OutError) {
        if (!Json.is_number_unsigned() && !(Json.is_number_integer() && Json.get<i64>() >= 0)) {
            OutError = "expected non-negative 64-bit integer";
            return false;
        }
        OutValue = Json.get<u64>();
        return true;
    }
};

// Angles are plain JSON numbers in their own unit (degrees for `Degrees`, radians for `Radians`).
template <typename AngleType>
[[nodiscard]] bool AngleFromJson(const nlohmann::json& Json, AngleType& OutValue, std::string& OutError) {
    if (!Json.is_number()) {
        OutError = "expected angle number";
        return false;
    }
    const f32 Candidate = Json.get<f32>();
    if (!std::isfinite(Candidate)) {
        OutError = "expected finite angle number";
        return false;
    }
    OutValue = AngleType{Candidate};
    return true;
}

template <>
struct FieldCodec<Degrees> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static nlohmann::json ToJson(const Degrees& Value) {
        return Value.Value;
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, Degrees& OutValue, std::string& OutError) {
        return AngleFromJson(Json, OutValue, OutError);
    }
};

template <>
struct FieldCodec<Radians> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static nlohmann::json ToJson(const Radians& Value) {
        return Value.Value;
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, Radians& OutValue, std::string& OutError) {
        return AngleFromJson(Json, OutValue, OutError);
    }
};

template <>
struct FieldCodec<f32> {
    static constexpr FieldKind Kind = FieldKind::Float32;

    [[nodiscard]] static nlohmann::json ToJson(const f32& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, f32& OutValue, std::string& OutError) {
        if (!Json.is_number()) {
            OutError = "expected float32 number";
            return false;
        }
        const f32 Candidate = Json.get<f32>();
        if (!std::isfinite(Candidate)) {
            OutError = "expected finite float32 number";
            return false;
        }
        OutValue = Candidate;
        return true;
    }
};

template <>
struct FieldCodec<f64> {
    static constexpr FieldKind Kind = FieldKind::Float64;

    [[nodiscard]] static nlohmann::json ToJson(const f64& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, f64& OutValue, std::string& OutError) {
        if (!Json.is_number()) {
            OutError = "expected float64 number";
            return false;
        }
        const f64 Candidate = Json.get<f64>();
        if (!std::isfinite(Candidate)) {
            OutError = "expected finite float64 number";
            return false;
        }
        OutValue = Candidate;
        return true;
    }
};

template <>
struct FieldCodec<std::string> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static nlohmann::json ToJson(const std::string& Value) {
        return Value;
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, std::string& OutValue, std::string& OutError) {
        if (!Json.is_string()) {
            OutError = "expected string";
            return false;
        }
        OutValue = Json.get<std::string>();
        return true;
    }
};

template <>
struct FieldCodec<Vec2> {
    static constexpr FieldKind Kind = FieldKind::Vector2;

    [[nodiscard]] static nlohmann::json ToJson(const Vec2& Value) {
        return nlohmann::json::array({Value.x, Value.y});
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, Vec2& OutValue, std::string& OutError) {
        if (!Json.is_array() || Json.size() != 2 || !Json[0].is_number() || !Json[1].is_number()) {
            OutError = "expected [x, y] numeric array";
            return false;
        }
        const f32 X = Json[0].get<f32>();
        const f32 Y = Json[1].get<f32>();
        if (!std::isfinite(X) || !std::isfinite(Y)) {
            OutError = "expected finite [x, y] numeric array";
            return false;
        }
        OutValue = Vec2{X, Y};
        return true;
    }
};

template <>
struct FieldCodec<Vec3> {
    static constexpr FieldKind Kind = FieldKind::Vector3;

    [[nodiscard]] static nlohmann::json ToJson(const Vec3& Value) {
        return nlohmann::json::array({Value.x, Value.y, Value.z});
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, Vec3& OutValue, std::string& OutError) {
        if (!Json.is_array() || Json.size() != 3 || !Json[0].is_number() || !Json[1].is_number() ||
            !Json[2].is_number()) {
            OutError = "expected [x, y, z] numeric array";
            return false;
        }
        const f32 X = Json[0].get<f32>();
        const f32 Y = Json[1].get<f32>();
        const f32 Z = Json[2].get<f32>();
        if (!std::isfinite(X) || !std::isfinite(Y) || !std::isfinite(Z)) {
            OutError = "expected finite [x, y, z] numeric array";
            return false;
        }
        OutValue = Vec3{X, Y, Z};
        return true;
    }
};

template <>
struct FieldCodec<Vec4> {
    static constexpr FieldKind Kind = FieldKind::Vector4;

    [[nodiscard]] static nlohmann::json ToJson(const Vec4& Value) {
        return nlohmann::json::array({Value.x, Value.y, Value.z, Value.w});
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, Vec4& OutValue, std::string& OutError) {
        if (!Json.is_array() || Json.size() != 4 || !Json[0].is_number() || !Json[1].is_number() ||
            !Json[2].is_number() || !Json[3].is_number()) {
            OutError = "expected [x, y, z, w] numeric array";
            return false;
        }
        const f32 X = Json[0].get<f32>();
        const f32 Y = Json[1].get<f32>();
        const f32 Z = Json[2].get<f32>();
        const f32 W = Json[3].get<f32>();
        if (!std::isfinite(X) || !std::isfinite(Y) || !std::isfinite(Z) || !std::isfinite(W)) {
            OutError = "expected finite [x, y, z, w] numeric array";
            return false;
        }
        OutValue = Vec4{X, Y, Z, W};
        return true;
    }
};

template <>
struct FieldCodec<Quat> {
    static constexpr FieldKind Kind = FieldKind::Quaternion;

    [[nodiscard]] static nlohmann::json ToJson(const Quat& Value) {
        // Canonical [w, x, y, z] quaternion representation matching glm::quat(w, x, y, z).
        return nlohmann::json::array({Value.w, Value.x, Value.y, Value.z});
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, Quat& OutValue, std::string& OutError) {
        if (!Json.is_array() || Json.size() != 4 || !Json[0].is_number() || !Json[1].is_number() ||
            !Json[2].is_number() || !Json[3].is_number()) {
            OutError = "expected [w, x, y, z] quaternion array";
            return false;
        }
        const f32 W = Json[0].get<f32>();
        const f32 X = Json[1].get<f32>();
        const f32 Y = Json[2].get<f32>();
        const f32 Z = Json[3].get<f32>();
        if (!std::isfinite(W) || !std::isfinite(X) || !std::isfinite(Y) || !std::isfinite(Z)) {
            OutError = "expected finite [w, x, y, z] quaternion array";
            return false;
        }
        const Quat Raw{W, X, Y, Z};
        const f32 LengthSquared = glm::dot(Raw, Raw);
        OutValue = (LengthSquared > 1e-8f) ? glm::normalize(Raw) : Quat{1.0f, 0.0f, 0.0f, 0.0f};
        return true;
    }
};

template <>
struct FieldCodec<WorldPosition64> {
    static constexpr FieldKind Kind = FieldKind::WorldPosition64;

    [[nodiscard]] static nlohmann::json ToJson(const WorldPosition64& Value) {
        return nlohmann::json::array({Value.X, Value.Y, Value.Z});
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, WorldPosition64& OutValue, std::string& OutError) {
        if (!Json.is_array() || Json.size() != 3 || !Json[0].is_number() || !Json[1].is_number() ||
            !Json[2].is_number()) {
            OutError = "expected [x, y, z] float64 world position array";
            return false;
        }
        const f64 X = Json[0].get<f64>();
        const f64 Y = Json[1].get<f64>();
        const f64 Z = Json[2].get<f64>();
        if (!std::isfinite(X) || !std::isfinite(Y) || !std::isfinite(Z)) {
            OutError = "expected finite float64 world coordinates";
            return false;
        }
        OutValue = WorldPosition64{X, Y, Z};
        return true;
    }
};

template <>
struct FieldCodec<Uuid> {
    static constexpr FieldKind Kind = FieldKind::Uuid;

    [[nodiscard]] static nlohmann::json ToJson(const Uuid& Value) {
        return Value.ToString();
    }

    [[nodiscard]] static bool FromJson(const nlohmann::json& Json, Uuid& OutValue, std::string& OutError) {
        if (!Json.is_string()) {
            OutError = "expected UUID string";
            return false;
        }
        if (!Uuid::TryParse(Json.get_ref<const std::string&>(), OutValue)) {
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

struct FieldDescriptor {
    // Derived from CppName by JsonKeyFromCppName.
    std::string JsonKey;
    // The member name, or "Outer.Inner" for a nested member; cmake/CheckArchitecture.cmake checks it against the
    // member pointer.
    std::string CppName;
    std::string Description;
    FieldKind Kind = FieldKind::Int32;
    FieldFlags Flags = FieldFlags::Default;
    std::vector<EnumEntry> EnumOptions;
    // Allowed values of a number field, or of every component of a vector field (TypeBuilder::Range / AtLeast).
    // WriteJson rejects a value outside them, so agents, DevTools and files all get the same check.
    std::optional<f64> Minimum;
    std::optional<f64> Maximum;
    // Editor drag step for one unit of mouse movement (TypeBuilder::Step); 0 = the editor's default.
    f64 Step = 0.0;
    std::function<nlohmann::json(const void*)> ReadJson;
    std::function<bool(void*, const nlohmann::json&, std::string&)> WriteJson;

    [[nodiscard]] bool HasRange() const noexcept {
        return Minimum.has_value() || Maximum.has_value();
    }
    [[nodiscard]] bool SupportsRange() const noexcept;
    // Checks a number, or every number of an array, against Minimum/Maximum; false with a message naming the
    // allowed range otherwise.
    [[nodiscard]] bool CheckRange(const nlohmann::json& Json, std::string& OutError) const {
        return CheckLimits(Minimum, Maximum, Json, OutError);
    }
    [[nodiscard]] static bool CheckLimits(
        std::optional<f64> Min,
        std::optional<f64> Max,
        const nlohmann::json& Json,
        std::string& OutError
    );

    [[nodiscard]] nlohmann::json BuildJsonSchema() const;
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
    std::vector<FieldDescriptor> Fields;
    std::function<bool(void*, const std::function<bool(void*)>&)> RunTransactional;

    [[nodiscard]] const FieldDescriptor* FindField(std::string_view JsonKey) const noexcept;

    [[nodiscard]] nlohmann::json SerializeToJson(
        const void* Instance,
        FieldFlags RequiredFlag = FieldFlags::Serializable
    ) const;

    [[nodiscard]] bool DeserializeFromJson(void* Instance, const nlohmann::json& Json, std::string& OutError) const;

    [[nodiscard]] bool PatchFromJson(
        void* Instance,
        const nlohmann::json& PatchJson,
        std::string& OutError,
        FieldFlags RequiredFlag = FieldFlags::None
    ) const;

    [[nodiscard]] nlohmann::json BuildJsonSchema() const;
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

    template <typename MemberType>
    TypeBuilder& Field(
        std::string_view CppName,
        MemberType ClassType::* MemberPtr,
        FieldFlags Flags = FieldFlags::Default,
        std::string_view Description = {}
    ) {
        FieldDescriptor NewField = MakeFieldDescriptor<MemberType>(CppName, Flags, Description);
        NewField.ReadJson = [MemberPtr](const void* RawInstance) -> nlohmann::json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            return FieldCodec<MemberType>::ToJson(Typed->*MemberPtr);
        };
        NewField.WriteJson = [MemberPtr](void* RawInstance, const nlohmann::json& Json, std::string& OutError) -> bool {
            auto* Typed = static_cast<ClassType*>(RawInstance);
            return FieldCodec<MemberType>::FromJson(Json, Typed->*MemberPtr, OutError);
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
        NewField.ReadJson = [NestedPtr, MemberPtr](const void* RawInstance) -> nlohmann::json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            return FieldCodec<MemberType>::ToJson((Typed->*NestedPtr).*MemberPtr);
        };
        NewField.WriteJson = [NestedPtr,
                              MemberPtr](void* RawInstance, const nlohmann::json& Json, std::string& OutError) -> bool {
            auto* Typed = static_cast<ClassType*>(RawInstance);
            return FieldCodec<MemberType>::FromJson(Json, (Typed->*NestedPtr).*MemberPtr, OutError);
        };
        Descriptor.Fields.push_back(std::move(NewField));
        return *this;
    }

    template <typename EnumType>
        requires std::is_enum_v<EnumType>
    TypeBuilder& EnumField(
        std::string_view CppName,
        EnumType ClassType::* MemberPtr,
        std::span<const EnumEntry> Options,
        FieldFlags Flags = FieldFlags::Default,
        std::string_view Description = {}
    ) {
        FieldDescriptor NewField{};
        NewField.JsonKey = JsonKeyFromCppName(CppName);
        NewField.CppName = std::string(CppName);
        NewField.Description = std::string(Description);
        NewField.Kind = FieldKind::Enum;
        NewField.Flags = Flags;
        NewField.EnumOptions.assign(Options.begin(), Options.end());

        std::vector<EnumEntry> CapturedOptions(Options.begin(), Options.end());
        NewField.ReadJson = [MemberPtr, CapturedOptions](const void* RawInstance) -> nlohmann::json {
            const auto* Typed = static_cast<const ClassType*>(RawInstance);
            const auto IntValue = static_cast<i64>(Typed->*MemberPtr);
            for (const EnumEntry& Option : CapturedOptions) {
                if (Option.Value == IntValue) {
                    return Option.Name;
                }
            }
            return IntValue;
        };
        NewField.WriteJson =
            [MemberPtr, CapturedOptions](void* RawInstance, const nlohmann::json& Json, std::string& OutError) -> bool {
            auto* Typed = static_cast<ClassType*>(RawInstance);
            if (Json.is_string()) {
                const auto& Wanted = Json.get_ref<const std::string&>();
                for (const EnumEntry& Option : CapturedOptions) {
                    if (Option.Name == Wanted) {
                        Typed->*MemberPtr = static_cast<EnumType>(Option.Value);
                        return true;
                    }
                }
                OutError = std::format("unknown enum value '{}'", Wanted);
                return false;
            }
            if (Json.is_number_integer()) {
                const i64 IntValue = Json.get<i64>();
                for (const EnumEntry& Option : CapturedOptions) {
                    if (Option.Value == IntValue) {
                        Typed->*MemberPtr = static_cast<EnumType>(Option.Value);
                        return true;
                    }
                }
                OutError = std::format("unknown enum integer value {}", IntValue);
                return false;
            }
            OutError = "expected enum string or integer";
            return false;
        };

        Descriptor.Fields.push_back(std::move(NewField));
        return *this;
    }

    // Limits the last added field to [Min, Max] (every component of a vector field). Writes outside it fail with
    // the allowed range in the error. Use it for limits a value can never sensibly cross (a negative mass, a cone
    // wider than 90 degrees), not for taste.
    TypeBuilder& Range(f64 Min, f64 Max) {
        PLANA_ASSERT(Min <= Max, "Range({}, {}): minimum above maximum", Min, Max);
        return SetLimits(Min, Max);
    }

    // Limits the last added field to values >= Min (every component of a vector field).
    TypeBuilder& AtLeast(f64 Min) {
        return SetLimits(Min, std::nullopt);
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
    TypeBuilder& SetLimits(f64 Min, std::optional<f64> Max) {
        PLANA_ASSERT(!Descriptor.Fields.empty(), "Range()/AtLeast() needs a field before it");
        if (Descriptor.Fields.empty()) {
            return *this;
        }
        FieldDescriptor& Last = Descriptor.Fields.back();
        PLANA_ASSERT(
            Last.SupportsRange(),
            "{}.{}: Range()/AtLeast() needs a number or vector field",
            Descriptor.Name,
            Last.CppName
        );
        PLANA_ASSERT(!Last.HasRange(), "{}.{}: range set twice", Descriptor.Name, Last.CppName);
        Last.Minimum = Min;
        Last.Maximum = Max;
        std::function<bool(void*, const nlohmann::json&, std::string&)> Inner = std::move(Last.WriteJson);
        Last.WriteJson = [Inner = std::move(Inner),
                          Min,
                          Max](void* RawInstance, const nlohmann::json& Json, std::string& OutError) -> bool {
            return FieldDescriptor::CheckLimits(Min, Max, Json, OutError) && Inner(RawInstance, Json, OutError);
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
        NewField.Flags = Flags;
        return NewField;
    }

    TypeDescriptor Descriptor{};
};

}  // namespace plana::core
