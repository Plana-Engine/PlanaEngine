#include "ParticleFieldCodecs.h"

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace plana::core {

namespace {

[[nodiscard]] Result<void> CheckOnlyKey(const Json& Object, std::string_view Key) {
    if (!Object.Contains(Key)) {
        return Fail(ErrorCode::InvalidData, std::format("'{}' is required", Key));
    }
    if (Object.Size() != 1u) {
        return Fail(ErrorCode::InvalidData, std::format("an object here holds only '{}'", Key));
    }
    return {};
}

template <typename ValueType>
[[nodiscard]] Result<std::pair<ValueType, ValueType>> ReadBounds(const Json& Object, std::string_view Shape) {
    if (Result<void> Only = CheckOnlyKey(Object, "random"); !Only) {
        return Fail(std::move(Only).error());
    }
    const Json& Bounds = Object["random"];
    if (!Bounds.IsArray() || Bounds.Size() != 2u) {
        return Fail(ErrorCode::InvalidData, std::format("random must be {}", Shape));
    }
    Result<ValueType> Min = FieldCodec<ValueType>::FromJson(Bounds[0]);
    Result<ValueType> Max = FieldCodec<ValueType>::FromJson(Bounds[1]);
    if (!Min || !Max) {
        return Fail(ErrorCode::InvalidData, std::format("random must be {}", Shape));
    }
    return std::pair{*Min, *Max};
}

template <typename ValueType, typename KeyType, ValueType KeyType::* Member>
[[nodiscard]] Json LifeKeysToJson(std::string_view Name, const std::vector<KeyType>& Keys) {
    Json List = Json::MakeArray();
    for (const KeyType& Key : Keys) {
        Json Pair = Json::MakeArray();
        Pair.PushBack(Key.LifeFraction);
        Pair.PushBack(FieldCodec<ValueType>::ToJson(Key.*Member));
        List.PushBack(std::move(Pair));
    }
    Json Object = Json::MakeObject();
    Object[Name] = std::move(List);
    return Object;
}

template <typename ValueType, typename KeyType, ValueType KeyType::* Member>
[[nodiscard]] Result<std::vector<KeyType>> ReadLifeKeys(std::string_view Name, const Json& Value) {
    if (!Value.IsObject()) {
        const Result<ValueType> Constant = FieldCodec<ValueType>::FromJson(Value);
        if (!Constant) {
            return Fail(Constant.error());
        }
        KeyType Only{};
        Only.*Member = *Constant;
        return std::vector<KeyType>{Only};
    }
    if (Result<void> OnlyKey = CheckOnlyKey(Value, Name); !OnlyKey) {
        return Fail(std::move(OnlyKey).error());
    }
    const Json& Keys = Value[Name];
    if (!Keys.IsArray() || Keys.IsEmpty() || Keys.Size() > particles::ParticleCurveMaxKeys) {
        return Fail(
            ErrorCode::InvalidData,
            std::format("{} must be 1 to {} keys [life_fraction, value]", Name, particles::ParticleCurveMaxKeys)
        );
    }
    std::vector<KeyType> Parsed;
    for (usize Index = 0; Index < Keys.Size(); ++Index) {
        const Json& Pair = Keys[Index];
        const std::optional<f32> LifeFraction =
            Pair.IsArray() && Pair.Size() == 2u ? Pair[0].AsF32() : std::optional<f32>{};
        const Result<ValueType> KeyValue = LifeFraction ? FieldCodec<ValueType>::FromJson(Pair[1])
                                                        : Result<ValueType>(Fail(ErrorCode::InvalidData, "no pair"));
        if (!LifeFraction || !KeyValue) {
            return Fail(ErrorCode::InvalidData, std::format("{}[{}] must be [life_fraction, value]", Name, Index));
        }
        if (*LifeFraction < 0.0f || *LifeFraction > 1.0f ||
            (!Parsed.empty() && *LifeFraction <= Parsed.back().LifeFraction)) {
            return Fail(
                ErrorCode::InvalidData,
                std::format("{}[{}]: life fractions must rise from 0 to 1", Name, Index)
            );
        }
        KeyType Key{};
        Key.LifeFraction = *LifeFraction;
        Key.*Member = *KeyValue;
        Parsed.push_back(Key);
    }
    return Parsed;
}

[[nodiscard]] Json NumberSchema() {
    return BuildKindSchema(FieldKind::Float32, FieldKind::Int32, {});
}

[[nodiscard]] Json ColorSchema() {
    return BuildKindSchema(FieldKind::Vector4, FieldKind::Int32, {});
}

[[nodiscard]] Json ValueOrObjectSchema(Json Constant, std::string_view Key, Json List) {
    Json Properties = Json::MakeObject();
    Properties[Key] = std::move(List);
    Json Choices = Json::MakeArray();
    Choices.PushBack(std::move(Constant));
    Choices.PushBack(Json{{"type", "object"}, {"properties", std::move(Properties)}});
    return Json{{"anyOf", std::move(Choices)}};
}

[[nodiscard]] Json LifeKeysSchema(std::string_view Value) {
    return Json{
        {"type", "array"},
        {"maxItems", particles::ParticleCurveMaxKeys},
        {"description", std::format("[[life_fraction 0 to 1, {}], ...]", Value)},
    };
}

}  // namespace

Json FieldCodec<particles::ParticleRange>::ToJson(const particles::ParticleRange& Value) {
    if (Value.Min == Value.Max) {
        return Value.Min;
    }
    return Json{{"random", Json::MakeArray({Value.Min, Value.Max})}};
}

Result<particles::ParticleRange> FieldCodec<particles::ParticleRange>::FromJson(const Json& Value) {
    if (!Value.IsObject()) {
        const Result<f32> Constant = FieldCodec<f32>::FromJson(Value);
        if (!Constant) {
            return Fail(Constant.error());
        }
        return particles::ParticleRange{.Min = *Constant, .Max = *Constant};
    }
    const auto Bounds = ReadBounds<f32>(Value, "[min, max]");
    if (!Bounds) {
        return Fail(Bounds.error());
    }
    if (Bounds->first > Bounds->second) {
        return Fail(ErrorCode::InvalidData, "random: min is larger than max");
    }
    return particles::ParticleRange{.Min = Bounds->first, .Max = Bounds->second};
}

Json FieldCodec<particles::ParticleRange>::Schema() {
    return ValueOrObjectSchema(
        NumberSchema(),
        "random",
        Json{{"type", "array"}, {"items", NumberSchema()}, {"minItems", 2}, {"maxItems", 2}}
    );
}

Json FieldCodec<particles::ParticleColorRange>::ToJson(const particles::ParticleColorRange& Value) {
    if (Value.Min == Value.Max) {
        return FieldCodec<Vec4>::ToJson(Value.Min);
    }
    return Json{
        {"random", Json::MakeArray({FieldCodec<Vec4>::ToJson(Value.Min), FieldCodec<Vec4>::ToJson(Value.Max)})}
    };
}

Result<particles::ParticleColorRange> FieldCodec<particles::ParticleColorRange>::FromJson(const Json& Value) {
    if (!Value.IsObject()) {
        const Result<Vec4> Constant = FieldCodec<Vec4>::FromJson(Value);
        if (!Constant) {
            return Fail(Constant.error());
        }
        return particles::ParticleColorRange{.Min = *Constant, .Max = *Constant};
    }
    const auto Bounds = ReadBounds<Vec4>(Value, "[color, color] of linear RGBA colors [r, g, b, a]");
    if (!Bounds) {
        return Fail(Bounds.error());
    }
    return particles::ParticleColorRange{.Min = Bounds->first, .Max = Bounds->second};
}

Json FieldCodec<particles::ParticleColorRange>::Schema() {
    return ValueOrObjectSchema(
        ColorSchema(),
        "random",
        Json{{"type", "array"}, {"items", ColorSchema()}, {"minItems", 2}, {"maxItems", 2}}
    );
}

Json FieldCodec<particles::ParticleCurve>::ToJson(const particles::ParticleCurve& Value) {
    if (Value.Keys.size() < 2u) {
        return Value.Evaluate(0.0f);
    }
    return LifeKeysToJson<f32, particles::ParticleCurveKey, &particles::ParticleCurveKey::Value>(
        "over_life",
        Value.Keys
    );
}

Result<particles::ParticleCurve> FieldCodec<particles::ParticleCurve>::FromJson(const Json& Value) {
    auto Keys = ReadLifeKeys<f32, particles::ParticleCurveKey, &particles::ParticleCurveKey::Value>("over_life", Value);
    if (!Keys) {
        return Fail(std::move(Keys).error());
    }
    return particles::ParticleCurve{.Keys = *std::move(Keys)};
}

Json FieldCodec<particles::ParticleCurve>::Schema() {
    return ValueOrObjectSchema(NumberSchema(), "over_life", LifeKeysSchema("number"));
}

Json FieldCodec<particles::ParticleGradient>::ToJson(const particles::ParticleGradient& Value) {
    if (Value.Keys.size() < 2u) {
        return FieldCodec<Vec4>::ToJson(Value.Evaluate(0.0f));
    }
    return LifeKeysToJson<Vec4, particles::ParticleGradientKey, &particles::ParticleGradientKey::Color>(
        "gradient",
        Value.Keys
    );
}

Result<particles::ParticleGradient> FieldCodec<particles::ParticleGradient>::FromJson(const Json& Value) {
    auto Keys =
        ReadLifeKeys<Vec4, particles::ParticleGradientKey, &particles::ParticleGradientKey::Color>("gradient", Value);
    if (!Keys) {
        return Fail(std::move(Keys).error());
    }
    return particles::ParticleGradient{.Keys = *std::move(Keys)};
}

Json FieldCodec<particles::ParticleGradient>::Schema() {
    return ValueOrObjectSchema(ColorSchema(), "gradient", LifeKeysSchema("linear [r, g, b, a]"));
}

}  // namespace plana::core
