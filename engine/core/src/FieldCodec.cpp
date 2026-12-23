#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

#include "plana/core/Reflection.h"

namespace plana::core {

namespace {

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

template <typename NumberType, usize Count>
[[nodiscard]] Result<std::array<NumberType, Count>> NumbersFromJson(
    const Json& Value,
    std::string_view WrongShapeMessage,
    std::string_view NotFiniteMessage
) {
    const std::span<const Json> Elements = Value.Elements();
    if (!Value.IsArray() || Elements.size() != Count || !std::ranges::all_of(Elements, &Json::IsNumber)) {
        return Fail(ErrorCode::InvalidData, std::string(WrongShapeMessage));
    }
    std::array<NumberType, Count> Parsed{};
    for (usize Index = 0; Index < Count; ++Index) {
        std::optional<NumberType> Number;
        if constexpr (std::is_same_v<NumberType, f32>) {
            Number = Elements[Index].AsF32();
        } else {
            Number = Elements[Index].AsF64();
        }
        if (!Number) {
            return Fail(ErrorCode::InvalidData, std::string(NotFiniteMessage));
        }
        Parsed[Index] = *Number;
    }
    return Parsed;
}

}  // namespace

Json FieldCodec<bool>::ToJson(const bool& Value) {
    return Value;
}

Result<bool> FieldCodec<bool>::FromJson(const Json& Value) {
    const std::optional<bool> Parsed = Value.AsBool();
    if (!Parsed) {
        return Fail(ErrorCode::InvalidData, "expected boolean");
    }
    return *Parsed;
}

Json FieldCodec<i32>::ToJson(const i32& Value) {
    return Value;
}

Result<i32> FieldCodec<i32>::FromJson(const Json& Value) {
    if (!Value.IsInteger()) {
        return Fail(ErrorCode::InvalidData, "expected 32-bit signed integer");
    }
    const std::optional<i32> Parsed = Value.AsI32();
    if (!Parsed) {
        return Fail(ErrorCode::InvalidData, "integer out of 32-bit signed range");
    }
    return *Parsed;
}

Json FieldCodec<u32>::ToJson(const u32& Value) {
    return Value;
}

Result<u32> FieldCodec<u32>::FromJson(const Json& Value) {
    if (!Value.IsInteger()) {
        return Fail(ErrorCode::InvalidData, "expected non-negative 32-bit integer");
    }
    const std::optional<u32> Parsed = Value.AsU32();
    if (!Parsed) {
        return Fail(ErrorCode::InvalidData, "integer out of 32-bit unsigned range");
    }
    return *Parsed;
}

Json FieldCodec<i64>::ToJson(const i64& Value) {
    return Value;
}

Result<i64> FieldCodec<i64>::FromJson(const Json& Value) {
    if (!Value.IsInteger()) {
        return Fail(ErrorCode::InvalidData, "expected 64-bit signed integer");
    }
    const std::optional<i64> Parsed = Value.AsI64();
    if (!Parsed) {
        return Fail(ErrorCode::InvalidData, "integer out of 64-bit signed range");
    }
    return *Parsed;
}

Json FieldCodec<u64>::ToJson(const u64& Value) {
    return Value;
}

Result<u64> FieldCodec<u64>::FromJson(const Json& Value) {
    if (!Value.IsInteger()) {
        return Fail(ErrorCode::InvalidData, "expected non-negative 64-bit integer");
    }
    const std::optional<u64> Parsed = Value.AsU64();
    if (!Parsed) {
        return Fail(ErrorCode::InvalidData, "expected non-negative 64-bit integer");
    }
    return *Parsed;
}

Json FieldCodec<Degrees>::ToJson(const Degrees& Value) {
    return Value.Value;
}

Result<Degrees> FieldCodec<Degrees>::FromJson(const Json& Value) {
    return AngleFromJson<Degrees>(Value);
}

Json FieldCodec<Radians>::ToJson(const Radians& Value) {
    return Value.Value;
}

Result<Radians> FieldCodec<Radians>::FromJson(const Json& Value) {
    return AngleFromJson<Radians>(Value);
}

Json FieldCodec<f32>::ToJson(const f32& Value) {
    return Value;
}

Result<f32> FieldCodec<f32>::FromJson(const Json& Value) {
    if (!Value.IsNumber()) {
        return Fail(ErrorCode::InvalidData, "expected float32 number");
    }
    const std::optional<f32> Candidate = Value.AsF32();
    if (!Candidate) {
        return Fail(ErrorCode::InvalidData, "expected finite float32 number");
    }
    return *Candidate;
}

Json FieldCodec<f64>::ToJson(const f64& Value) {
    return Value;
}

Result<f64> FieldCodec<f64>::FromJson(const Json& Value) {
    if (!Value.IsNumber()) {
        return Fail(ErrorCode::InvalidData, "expected float64 number");
    }
    const std::optional<f64> Candidate = Value.AsF64();
    if (!Candidate) {
        return Fail(ErrorCode::InvalidData, "expected finite float64 number");
    }
    return *Candidate;
}

Json FieldCodec<std::string>::ToJson(const std::string& Value) {
    return Value;
}

Result<std::string> FieldCodec<std::string>::FromJson(const Json& Value) {
    const std::string* Text = Value.AsString();
    if (Text == nullptr) {
        return Fail(ErrorCode::InvalidData, "expected string");
    }
    return *Text;
}

Json FieldCodec<StringId>::ToJson(const StringId& Value) {
    return std::string(Value.GetText());
}

Result<StringId> FieldCodec<StringId>::FromJson(const Json& Value) {
    const std::string* Text = Value.AsString();
    if (Text == nullptr) {
        return Fail(ErrorCode::InvalidData, "expected string");
    }
    return StringId::FromText(*Text);
}

Json FieldCodec<Vec2>::ToJson(const Vec2& Value) {
    return Json::MakeArray({Value.x, Value.y});
}

Result<Vec2> FieldCodec<Vec2>::FromJson(const Json& Value) {
    const Result<std::array<f32, 2>> Parsed =
        NumbersFromJson<f32, 2>(Value, "expected [x, y] numeric array", "expected finite [x, y] numeric array");
    if (!Parsed) {
        return Fail(Parsed.error());
    }
    return Vec2{(*Parsed)[0], (*Parsed)[1]};
}

Json FieldCodec<Vec3>::ToJson(const Vec3& Value) {
    return Json::MakeArray({Value.x, Value.y, Value.z});
}

Result<Vec3> FieldCodec<Vec3>::FromJson(const Json& Value) {
    const Result<std::array<f32, 3>> Parsed =
        NumbersFromJson<f32, 3>(Value, "expected [x, y, z] numeric array", "expected finite [x, y, z] numeric array");
    if (!Parsed) {
        return Fail(Parsed.error());
    }
    return Vec3{(*Parsed)[0], (*Parsed)[1], (*Parsed)[2]};
}

Json FieldCodec<Vec4>::ToJson(const Vec4& Value) {
    return Json::MakeArray({Value.x, Value.y, Value.z, Value.w});
}

Result<Vec4> FieldCodec<Vec4>::FromJson(const Json& Value) {
    const Result<std::array<f32, 4>> Parsed = NumbersFromJson<f32, 4>(
        Value,
        "expected [x, y, z, w] numeric array",
        "expected finite [x, y, z, w] numeric array"
    );
    if (!Parsed) {
        return Fail(Parsed.error());
    }
    return Vec4{(*Parsed)[0], (*Parsed)[1], (*Parsed)[2], (*Parsed)[3]};
}

Json FieldCodec<Quat>::ToJson(const Quat& Value) {
    const Vec3 Degrees = PitchYawRollDegOf(Value);
    const auto Rounded = [](f32 Angle) {
        const f32 Snapped = static_cast<f32>(std::round(static_cast<f64>(Angle) * 1e4) / 1e4);
        if (Snapped == -180.0f) {
            return 180.0f;
        }
        return Snapped == 0.0f ? 0.0f : Snapped;
    };
    return Json::MakeArray({Rounded(Degrees.x), Rounded(Degrees.y), Rounded(Degrees.z)});
}

Result<Quat> FieldCodec<Quat>::FromJson(const Json& Value) {
    const Result<std::array<f32, 3>> Parsed = NumbersFromJson<f32, 3>(
        Value,
        "expected [pitch, yaw, roll] in degrees (x, y, z axes, applied yaw, then pitch, then roll); a 4-number "
        "quaternion is not "
        "accepted (convert old files with python scripts/content/migrate_scenes.py)",
        "expected finite [pitch, yaw, roll] in degrees"
    );
    if (!Parsed) {
        return Fail(Parsed.error());
    }
    return QuatFromPitchYawRollDeg(Vec3{(*Parsed)[0], (*Parsed)[1], (*Parsed)[2]});
}

Json FieldCodec<WorldPosition64>::ToJson(const WorldPosition64& Value) {
    return Json::MakeArray({Value.X, Value.Y, Value.Z});
}

Result<WorldPosition64> FieldCodec<WorldPosition64>::FromJson(const Json& Value) {
    const Result<std::array<f64, 3>> Parsed = NumbersFromJson<f64, 3>(
        Value,
        "expected [x, y, z] float64 world position array",
        "expected finite float64 world coordinates"
    );
    if (!Parsed) {
        return Fail(Parsed.error());
    }
    return WorldPosition64{(*Parsed)[0], (*Parsed)[1], (*Parsed)[2]};
}

Json FieldCodec<Uuid>::ToJson(const Uuid& Value) {
    return Value.ToString();
}

Result<Uuid> FieldCodec<Uuid>::FromJson(const Json& Value) {
    const std::string* Text = Value.AsString();
    if (Text == nullptr) {
        return Fail(ErrorCode::InvalidData, "expected UUID string");
    }
    const std::optional<Uuid> Parsed = Uuid::Parse(*Text);
    if (!Parsed.has_value()) {
        return Fail(ErrorCode::InvalidData, "invalid UUID format (expected 8-4-4-4-12 hex)");
    }
    return *Parsed;
}

}  // namespace plana::core
