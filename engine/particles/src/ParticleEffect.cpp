#include "plana/particles/ParticleEffect.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"

namespace plana::particles {

namespace {

using Binder = std::function<void(ParticleEmitterDescription&, const ParticleParameterValue&)>;

// Parse state of one file: the effect being built, the emitter being parsed and the first error.
struct ParseContext {
    ParticleEffectDescription& Effect;
    usize EmitterIndex = 0;
    std::string Error;

    bool Fail(std::string_view Where, std::string_view Message) {
        if (Error.empty()) {
            Error = std::format("{}: {}", Where, Message);
        }
        return false;
    }
};

[[nodiscard]] std::string JoinKeys(std::span<const std::string_view> Keys) {
    std::string Text;
    for (const std::string_view Key : Keys) {
        if (!Text.empty()) {
            Text += ", ";
        }
        Text += Key;
    }
    return Text;
}

// Every key of Object must be one of Allowed.
bool CheckKeys(
    ParseContext& Context,
    const core::Json& Object,
    std::string_view Where,
    std::span<const std::string_view> Allowed
) {
    for (const auto& [Key, Value] : Object.Members()) {
        if (std::ranges::find(Allowed, std::string_view(Key)) == Allowed.end()) {
            return Context.Fail(
                std::format("{}.{}", Where, Key),
                std::format("unknown key (allowed: {})", JoinKeys(Allowed))
            );
        }
    }
    return true;
}

bool ReadNumber(ParseContext& Context, const core::Json& Value, std::string_view Where, f32& Out) {
    if (!Value.IsNumber()) {
        return Context.Fail(Where, "expected a number");
    }
    Out = Value.AsF32().value_or(0.0f);
    return true;
}

bool ReadColor(ParseContext& Context, const core::Json& Value, std::string_view Where, core::Vec4& Out) {
    if (!Value.IsArray() || Value.Size() != 4u) {
        return Context.Fail(Where, "expected a linear RGBA color [r, g, b, a]");
    }
    for (usize Index = 0; Index < 4u; ++Index) {
        if (!Value[Index].IsNumber()) {
            return Context.Fail(Where, "expected a linear RGBA color [r, g, b, a]");
        }
        Out[static_cast<glm::length_t>(Index)] = Value[Index].AsF32().value_or(0.0f);
    }
    return true;
}

bool ReadVector3(ParseContext& Context, const core::Json& Value, std::string_view Where, core::Vec3& Out) {
    if (!Value.IsArray() || Value.Size() != 3u) {
        return Context.Fail(Where, "expected [x, y, z]");
    }
    for (usize Index = 0; Index < 3u; ++Index) {
        if (!Value[Index].IsNumber()) {
            return Context.Fail(Where, "expected [x, y, z]");
        }
        Out[static_cast<glm::length_t>(Index)] = Value[Index].AsF32().value_or(0.0f);
    }
    return true;
}

// `{"parameter": "name"}`: checks the parameter exists with the expected size and records where it goes.
bool BindParameter(
    ParseContext& Context,
    const core::Json& Value,
    std::string_view Where,
    u32 ExpectedSize,
    Binder Apply
) {
    static constexpr std::array<std::string_view, 1> Keys = {"parameter"};
    if (!CheckKeys(Context, Value, Where, Keys) || !Value.Contains("parameter") || !Value["parameter"].IsString()) {
        return Context.Fail(Where, R"(expected {"parameter": "name"})");
    }
    const std::string Name = *Value["parameter"].AsString();
    const auto Found = Context.Effect.Parameters.find(Name);
    if (Found == Context.Effect.Parameters.end()) {
        return Context.Fail(Where, std::format(R"(no parameter '{}' in "parameters")", Name));
    }
    if (Found->second.Size != ExpectedSize) {
        return Context.Fail(
            Where,
            std::format(
                "parameter '{}' is a {}, expected a {}",
                Name,
                Found->second.Size == 4u ? "color" : "number",
                ExpectedSize == 4u ? "color" : "number"
            )
        );
    }
    Context.Effect.Bindings.push_back(
        ParticleEffectDescription::ParameterBinding{
            .Parameter = Name,
            .EmitterIndex = Context.EmitterIndex,
            .Apply = std::move(Apply),
        }
    );
    return true;
}

// A number, or `{"parameter": name}` (a number parameter).
bool ReadScalar(
    ParseContext& Context,
    const core::Json& Value,
    std::string_view Where,
    f32 ParticleEmitterDescription::* Field,
    ParticleEmitterDescription& Emitter
) {
    if (Value.IsObject()) {
        return BindParameter(
            Context,
            Value,
            Where,
            1u,
            [Field](ParticleEmitterDescription& Target, const ParticleParameterValue& Parameter) {
                Target.*Field = Parameter.Value.x;
            }
        );
    }
    return ReadNumber(Context, Value, Where, Emitter.*Field);
}

// A number, `{"random": [min, max]}` or `{"parameter": name}`: drawn once per particle at spawn.
bool ReadRange(
    ParseContext& Context,
    const core::Json& Value,
    std::string_view Where,
    ParticleRange ParticleEmitterDescription::* Field,
    ParticleEmitterDescription& Emitter
) {
    if (Value.IsObject() && Value.Contains("random")) {
        static constexpr std::array<std::string_view, 1> Keys = {"random"};
        const core::Json& Bounds = Value["random"];
        if (!CheckKeys(Context, Value, Where, Keys) || !Bounds.IsArray() || Bounds.Size() != 2u) {
            return Context.Fail(Where, R"(expected {"random": [min, max]})");
        }
        ParticleRange Range{};
        if (!ReadNumber(Context, Bounds[0], std::format("{}.random[0]", Where), Range.Min) ||
            !ReadNumber(Context, Bounds[1], std::format("{}.random[1]", Where), Range.Max)) {
            return false;
        }
        if (Range.Min > Range.Max) {
            return Context.Fail(Where, "random min is larger than max");
        }
        Emitter.*Field = Range;
        return true;
    }
    if (Value.IsObject()) {
        return BindParameter(
            Context,
            Value,
            Where,
            1u,
            [Field](ParticleEmitterDescription& Target, const ParticleParameterValue& Parameter) {
                Target.*Field = ParticleRange{.Min = Parameter.Value.x, .Max = Parameter.Value.x};
            }
        );
    }
    if (!Value.IsNumber()) {
        return Context.Fail(Where, R"(expected a number, {"random": [min, max]} or {"parameter": "name"})");
    }
    const f32 Constant = Value.AsF32().value_or(0.0f);
    Emitter.*Field = ParticleRange{.Min = Constant, .Max = Constant};
    return true;
}

// A color, `{"random": [color, color]}` or `{"parameter": name}`.
bool ReadColorRange(
    ParseContext& Context,
    const core::Json& Value,
    std::string_view Where,
    ParticleEmitterDescription& Emitter
) {
    if (Value.IsObject() && Value.Contains("random")) {
        static constexpr std::array<std::string_view, 1> Keys = {"random"};
        const core::Json& Bounds = Value["random"];
        if (!CheckKeys(Context, Value, Where, Keys) || !Bounds.IsArray() || Bounds.Size() != 2u) {
            return Context.Fail(Where, R"(expected {"random": [color, color]})");
        }
        return ReadColor(Context, Bounds[0], std::format("{}.random[0]", Where), Emitter.Color.Min) &&
            ReadColor(Context, Bounds[1], std::format("{}.random[1]", Where), Emitter.Color.Max);
    }
    if (Value.IsObject()) {
        return BindParameter(
            Context,
            Value,
            Where,
            4u,
            [](ParticleEmitterDescription& Target, const ParticleParameterValue& Parameter) {
                Target.Color = ParticleColorRange{.Min = Parameter.Value, .Max = Parameter.Value};
            }
        );
    }
    core::Vec4 Constant{};
    if (!ReadColor(Context, Value, Where, Constant)) {
        return false;
    }
    Emitter.Color = ParticleColorRange{.Min = Constant, .Max = Constant};
    return true;
}

// Keys `[[life_fraction, value], ...]` in increasing life fraction inside 0..1.
template <typename KeyType, typename ReadKeyValue>
bool ReadKeys(
    ParseContext& Context,
    const core::Json& Keys,
    std::string_view Where,
    std::vector<KeyType>& Out,
    ReadKeyValue ReadValue
) {
    if (!Keys.IsArray() || Keys.IsEmpty() || Keys.Size() > ParticleCurveMaxKeys) {
        return Context.Fail(Where, std::format("expected 1 to {} keys [life_fraction, value]", ParticleCurveMaxKeys));
    }
    Out.clear();
    for (usize Index = 0; Index < Keys.Size(); ++Index) {
        const std::string KeyWhere = std::format("{}[{}]", Where, Index);
        const core::Json& Key = Keys[Index];
        KeyType Parsed{};
        if (!Key.IsArray() || Key.Size() != 2u || !ReadNumber(Context, Key[0], KeyWhere, Parsed.LifeFraction) ||
            !ReadValue(Key[1], KeyWhere, Parsed)) {
            return Context.Fail(KeyWhere, "expected [life_fraction, value]");
        }
        if (Parsed.LifeFraction < 0.0f || Parsed.LifeFraction > 1.0f ||
            (!Out.empty() && Parsed.LifeFraction <= Out.back().LifeFraction)) {
            return Context.Fail(KeyWhere, "life fractions must rise from 0 to 1");
        }
        Out.push_back(Parsed);
    }
    return true;
}

// A number (a constant multiplier) or `{"over_life": [[life_fraction, value], ...]}`.
bool ReadCurve(ParseContext& Context, const core::Json& Value, std::string_view Where, ParticleCurve& Out) {
    if (Value.IsNumber()) {
        Out.Keys = {ParticleCurveKey{.LifeFraction = 0.0f, .Value = Value.AsF32().value_or(0.0f)}};
        return true;
    }
    static constexpr std::array<std::string_view, 1> Keys = {"over_life"};
    if (!Value.IsObject() || !Value.Contains("over_life") || !CheckKeys(Context, Value, Where, Keys)) {
        return Context.Fail(Where, R"(expected a number or {"over_life": [[life_fraction, value], ...]})");
    }
    return ReadKeys(
        Context,
        Value["over_life"],
        std::format("{}.over_life", Where),
        Out.Keys,
        [&Context](const core::Json& KeyValue, std::string_view KeyWhere, ParticleCurveKey& Key) {
            return ReadNumber(Context, KeyValue, KeyWhere, Key.Value);
        }
    );
}

// A color (a constant multiplier) or `{"gradient": [[life_fraction, color], ...]}`.
bool ReadGradient(ParseContext& Context, const core::Json& Value, std::string_view Where, ParticleGradient& Out) {
    if (Value.IsArray()) {
        core::Vec4 Constant{};
        if (!ReadColor(Context, Value, Where, Constant)) {
            return false;
        }
        Out.Keys = {ParticleGradientKey{.LifeFraction = 0.0f, .Color = Constant}};
        return true;
    }
    static constexpr std::array<std::string_view, 1> Keys = {"gradient"};
    if (!Value.IsObject() || !Value.Contains("gradient") || !CheckKeys(Context, Value, Where, Keys)) {
        return Context.Fail(Where, R"(expected a color or {"gradient": [[life_fraction, color], ...]})");
    }
    return ReadKeys(
        Context,
        Value["gradient"],
        std::format("{}.gradient", Where),
        Out.Keys,
        [&Context](const core::Json& KeyValue, std::string_view KeyWhere, ParticleGradientKey& Key) {
            return ReadColor(Context, KeyValue, KeyWhere, Key.Color);
        }
    );
}

// The fields of one module: every key but "type" must be listed, and every listed key present.
bool ReadModuleFields(
    ParseContext& Context,
    const core::Json& Module,
    std::string_view Where,
    std::span<const std::string_view> Fields
) {
    std::vector<std::string_view> Allowed(Fields.begin(), Fields.end());
    Allowed.emplace_back("type");
    if (!CheckKeys(Context, Module, Where, Allowed)) {
        return false;
    }
    for (const std::string_view Field : Fields) {
        if (!Module.Contains(Field)) {
            return Context.Fail(Where, std::format(R"(missing "{}")", Field));
        }
    }
    return true;
}

bool ReadSpawn(
    ParseContext& Context,
    const core::Json& Spawn,
    std::string_view Where,
    ParticleEmitterDescription& Emitter
) {
    static constexpr std::array<std::string_view, 4> Keys =
        {"rate_per_sec", "burst_count", "burst_interval_sec", "duration_sec"};
    if (!Spawn.IsObject() || !CheckKeys(Context, Spawn, Where, Keys)) {
        return Context.Fail(Where, R"(expected {"rate_per_sec", "burst_count", "burst_interval_sec", "duration_sec"})");
    }
    if (Spawn.Contains("rate_per_sec") &&
        !ReadScalar(
            Context,
            Spawn["rate_per_sec"],
            std::format("{}.rate_per_sec", Where),
            &ParticleEmitterDescription::SpawnRatePerSec,
            Emitter
        )) {
        return false;
    }
    if (Spawn.Contains("burst_count")) {
        if (!Spawn["burst_count"].IsInteger() || Spawn["burst_count"].AsI64().value_or(0) < 0) {
            return Context.Fail(std::format("{}.burst_count", Where), "expected a whole number >= 0");
        }
        Emitter.BurstCount = Spawn["burst_count"].AsU32().value_or(0);
    }
    if (Spawn.Contains("duration_sec") &&
        !ReadNumber(Context, Spawn["duration_sec"], std::format("{}.duration_sec", Where), Emitter.DurationSec)) {
        return false;
    }
    if (Spawn.Contains("burst_interval_sec") &&
        !ReadNumber(
            Context,
            Spawn["burst_interval_sec"],
            std::format("{}.burst_interval_sec", Where),
            Emitter.BurstIntervalSec
        )) {
        return false;
    }
    if (Emitter.SpawnRatePerSec < 0.0f || Emitter.DurationSec < 0.0f || Emitter.BurstIntervalSec < 0.0f) {
        return Context.Fail(Where, "rate_per_sec, burst_interval_sec and duration_sec must be >= 0");
    }
    return true;
}

// The "type" of an "init" module, written as the enumerator name.
enum class ParticleStartModule : u8 {
    Lifetime,
    SpawnSphere,
    ConeVelocity,
    Size,
    Color,
    Rotation,
};

// The "type" of an "update" module, written as the enumerator name.
enum class ParticleUpdateModule : u8 {
    Acceleration,
    Drag,
    SizeOverLife,
    ColorOverLife,
    DepthCollision,
};

bool ReadStartModule(
    ParseContext& Context,
    const core::Json& Module,
    ParticleStartModule Type,
    std::string_view Where,
    ParticleEmitterDescription& Emitter
) {
    const auto Fields = [&](std::initializer_list<std::string_view> Names) {
        return ReadModuleFields(Context, Module, Where, std::span(Names.begin(), Names.size()));
    };
    const auto At = [&](std::string_view Key) {
        return std::format("{}.{}", Where, Key);
    };
    switch (Type) {
        case ParticleStartModule::Lifetime: {
            return Fields({"sec"}) &&
                ReadRange(Context, Module["sec"], At("sec"), &ParticleEmitterDescription::LifetimeSec, Emitter);
        }
        case ParticleStartModule::SpawnSphere: {
            return Fields({"radius_m"}) &&
                ReadScalar(
                       Context,
                       Module["radius_m"],
                       At("radius_m"),
                       &ParticleEmitterDescription::SpawnSphereRadiusM,
                       Emitter
                );
        }
        case ParticleStartModule::ConeVelocity: {
            f32 AngleDeg = 0.0f;
            if (!Fields({"angle_deg", "speed_mps"}) ||
                !ReadNumber(Context, Module["angle_deg"], At("angle_deg"), AngleDeg) ||
                !ReadRange(
                    Context,
                    Module["speed_mps"],
                    At("speed_mps"),
                    &ParticleEmitterDescription::SpeedMps,
                    Emitter
                )) {
                return false;
            }
            if (AngleDeg < 0.0f || AngleDeg > 180.0f) {
                return Context.Fail(At("angle_deg"), "expected 0 to 180");
            }
            Emitter.ConeAngleDeg = core::Degrees{AngleDeg};
            return true;
        }
        case ParticleStartModule::Size: {
            return Fields({"m"}) &&
                ReadRange(Context, Module["m"], At("m"), &ParticleEmitterDescription::SizeM, Emitter);
        }
        case ParticleStartModule::Color: {
            return Fields({"color"}) && ReadColorRange(Context, Module["color"], At("color"), Emitter);
        }
        case ParticleStartModule::Rotation: {
            return Fields({"angle_deg", "speed_deg_per_sec"}) &&
                ReadRange(
                       Context,
                       Module["angle_deg"],
                       At("angle_deg"),
                       &ParticleEmitterDescription::RotationDeg,
                       Emitter
                ) &&
                ReadRange(
                       Context,
                       Module["speed_deg_per_sec"],
                       At("speed_deg_per_sec"),
                       &ParticleEmitterDescription::RotationSpeedDegPerSec,
                       Emitter
                );
        }
    }
    return false;
}

bool ReadUpdateModule(
    ParseContext& Context,
    const core::Json& Module,
    ParticleUpdateModule Type,
    std::string_view Where,
    ParticleEmitterDescription& Emitter
) {
    const auto Fields = [&](std::initializer_list<std::string_view> Names) {
        return ReadModuleFields(Context, Module, Where, std::span(Names.begin(), Names.size()));
    };
    const auto At = [&](std::string_view Key) {
        return std::format("{}.{}", Where, Key);
    };
    switch (Type) {
        case ParticleUpdateModule::Acceleration: {
            return Fields({"mps2"}) && ReadVector3(Context, Module["mps2"], At("mps2"), Emitter.AccelerationMps2);
        }
        case ParticleUpdateModule::Drag: {
            if (!Fields({"per_sec"}) ||
                !ReadScalar(
                    Context,
                    Module["per_sec"],
                    At("per_sec"),
                    &ParticleEmitterDescription::DragPerSec,
                    Emitter
                )) {
                return false;
            }
            return Emitter.DragPerSec >= 0.0f || Context.Fail(At("per_sec"), "expected >= 0");
        }
        case ParticleUpdateModule::SizeOverLife: {
            return Fields({"scale"}) && ReadCurve(Context, Module["scale"], At("scale"), Emitter.SizeOverLife);
        }
        case ParticleUpdateModule::ColorOverLife: {
            return Fields({"color"}) && ReadGradient(Context, Module["color"], At("color"), Emitter.ColorOverLife);
        }
        case ParticleUpdateModule::DepthCollision: {
            ParticleDepthCollision& Collision = Emitter.DepthCollision;
            if (!Fields({"bounce", "friction", "lifetime_loss", "surface_thickness_m"}) ||
                !ReadNumber(Context, Module["bounce"], At("bounce"), Collision.Bounce) ||
                !ReadNumber(Context, Module["friction"], At("friction"), Collision.Friction) ||
                !ReadNumber(Context, Module["lifetime_loss"], At("lifetime_loss"), Collision.LifetimeLoss) ||
                !ReadNumber(
                    Context,
                    Module["surface_thickness_m"],
                    At("surface_thickness_m"),
                    Collision.SurfaceThicknessM
                )) {
                return false;
            }
            for (const auto& [Key, Value] : {
                     std::pair{"bounce", Collision.Bounce},
                     std::pair{"friction", Collision.Friction},
                     std::pair{"lifetime_loss", Collision.LifetimeLoss},
                 }) {
                if (!(Value >= 0.0f && Value <= 1.0f)) {
                    return Context.Fail(At(Key), "expected 0 to 1");
                }
            }
            if (!(Collision.SurfaceThicknessM > 0.0f)) {
                return Context.Fail(At("surface_thickness_m"), "expected > 0");
            }
            Collision.Enabled = true;
            return true;
        }
    }
    return false;
}

// The enumerator names of ModuleType, for an error message: "Lifetime, SpawnSphere, ...".
template <typename ModuleType>
std::string ListModuleNames() {
    std::string Names;
    for (const ModuleType Module : core::EnumValues<ModuleType>) {
        Names += Names.empty() ? "" : ", ";
        Names += core::EnumName(Module);
    }
    return Names;
}

// "init" or "update": a list of modules, each type at most once. StageName names the stage in error messages.
template <typename ModuleType, typename ReadModule>
bool ReadStage(
    ParseContext& Context,
    const core::Json& Stage,
    std::string_view Where,
    std::string_view StageName,
    ParticleEmitterDescription& Emitter,
    ReadModule Read
) {
    if (!Stage.IsArray()) {
        return Context.Fail(Where, R"(expected a list of modules [{"type": ...}, ...])");
    }
    std::vector<ModuleType> Seen;
    for (usize Index = 0; Index < Stage.Size(); ++Index) {
        const std::string ModuleWhere = std::format("{}[{}]", Where, Index);
        const core::Json& Module = Stage[Index];
        if (!Module.IsObject() || !Module.Contains("type") || !Module["type"].IsString()) {
            return Context.Fail(ModuleWhere, R"(expected a module {"type": ...})");
        }
        const std::string_view TypeName = *Module["type"].AsString();
        const std::optional<ModuleType> Type = core::EnumFromName<ModuleType>(TypeName);
        if (!Type) {
            return Context.Fail(
                std::format("{}.type", ModuleWhere),
                std::format("unknown {} module '{}' (known: {})", StageName, TypeName, ListModuleNames<ModuleType>())
            );
        }
        if (std::ranges::find(Seen, *Type) != Seen.end()) {
            return Context.Fail(ModuleWhere, std::format("module '{}' is listed twice", TypeName));
        }
        Seen.push_back(*Type);
        if (!Read(Context, Module, *Type, ModuleWhere, Emitter)) {
            return false;
        }
    }
    return true;
}

// `"flipbook": {"columns", "rows", "frames_per_sec", "random_start_frame"}`.
bool ReadFlipbook(
    ParseContext& Context,
    const core::Json& Flipbook,
    std::string_view Where,
    ParticleEmitterDescription& Emitter
) {
    static constexpr std::array<std::string_view, 4> Keys = {
        "columns",
        "rows",
        "frames_per_sec",
        "random_start_frame",
    };
    if (!Flipbook.IsObject() || !CheckKeys(Context, Flipbook, Where, Keys)) {
        return Context.Fail(Where, R"(expected {"columns", "rows", "frames_per_sec", "random_start_frame"})");
    }
    for (const auto& [Key, Field] : {
             std::pair{"columns", &ParticleEmitterDescription::FlipbookColumns},
             std::pair{"rows", &ParticleEmitterDescription::FlipbookRows},
         }) {
        if (!Flipbook.Contains(Key)) {
            return Context.Fail(Where, std::format(R"(missing "{}")", Key));
        }
        const core::Json& Count = Flipbook[Key];
        if (!Count.IsInteger() || Count.AsI64().value_or(0) < 1 ||
            Count.AsI64().value_or(0) > ParticleFlipbookMaxSide) {
            return Context.Fail(
                std::format("{}.{}", Where, Key),
                std::format("expected a whole number from 1 to {}", ParticleFlipbookMaxSide)
            );
        }
        Emitter.*Field = Count.AsU32().value_or(0);
    }
    if (Flipbook.Contains("frames_per_sec")) {
        if (!ReadNumber(
                Context,
                Flipbook["frames_per_sec"],
                std::format("{}.frames_per_sec", Where),
                Emitter.FlipbookFramesPerSec
            )) {
            return false;
        }
        if (Emitter.FlipbookFramesPerSec < 0.0f) {
            return Context.Fail(std::format("{}.frames_per_sec", Where), "expected >= 0");
        }
    }
    if (Flipbook.Contains("random_start_frame")) {
        if (!Flipbook["random_start_frame"].IsBool()) {
            return Context.Fail(std::format("{}.random_start_frame", Where), "expected true or false");
        }
        Emitter.FlipbookRandomStartFrame = Flipbook["random_start_frame"].AsBool().value_or(false);
    }
    return true;
}

// A cooked asset key of a Mesh emitter's `render` (`mesh`, `material`).
bool ReadAssetKey(
    ParseContext& Context,
    const core::Json& Render,
    std::string_view Where,
    std::string_view Key,
    std::string_view Example,
    std::string& OutKey
) {
    if (!Render[Key].IsString() || Render[Key].AsString()->empty()) {
        return Context.Fail(std::format("{}.{}", Where, Key), std::format(R"(expected a key such as "{}")", Example));
    }
    OutKey = *Render[Key].AsString();
    return true;
}

// The Mesh renderer: `mesh` and an optional `material`, and none of the keys of the camera-facing renderers.
bool ReadMeshRender(
    ParseContext& Context,
    const core::Json& Render,
    std::string_view Where,
    ParticleEmitterDescription& Emitter
) {
    for (const std::string_view FacingOnly :
         {std::string_view{"blend_mode"},
          std::string_view{"lighting"},
          std::string_view{"emissive_nits"},
          std::string_view{"texture"},
          std::string_view{"flipbook"},
          std::string_view{"velocity_stretch_sec"},
          std::string_view{"sort_priority"}}) {
        if (Render.Contains(FacingOnly)) {
            return Context.Fail(
                std::format("{}.{}", Where, FacingOnly),
                "applies to a Sprite or a Ribbon, not a Mesh (the mesh's material sets its look)"
            );
        }
    }
    if (!Render.Contains("mesh")) {
        return Context.Fail(Where, R"(a Mesh needs "mesh")");
    }
    if (!ReadAssetKey(Context, Render, Where, "mesh", "engine://primitives/box", Emitter.MeshPath)) {
        return false;
    }
    return !Render.Contains("material") ||
        ReadAssetKey(Context, Render, Where, "material", "engine://materials/checker", Emitter.MaterialPath);
}

bool ReadRender(
    ParseContext& Context,
    const core::Json& Render,
    std::string_view Where,
    ParticleEmitterDescription& Emitter
) {
    static constexpr std::array<std::string_view, 10> Keys = {
        "type",
        "blend_mode",
        "lighting",
        "emissive_nits",
        "texture",
        "flipbook",
        "velocity_stretch_sec",
        "sort_priority",
        "mesh",
        "material",
    };
    if (!Render.IsObject() || !CheckKeys(Context, Render, Where, Keys)) {
        return Context.Fail(Where, R"(expected {"type": "Sprite", "Ribbon" or "Mesh", ...})");
    }
    if (Render.Contains("type") && Render["type"] == "Sprite") {
        Emitter.Renderer = ParticleRendererType::Sprite;
    } else if (Render.Contains("type") && Render["type"] == "Ribbon") {
        Emitter.Renderer = ParticleRendererType::Ribbon;
    } else if (Render.Contains("type") && Render["type"] == "Mesh") {
        Emitter.Renderer = ParticleRendererType::Mesh;
        return ReadMeshRender(Context, Render, Where, Emitter);
    } else {
        return Context.Fail(std::format("{}.type", Where), "unknown renderer (known: Sprite, Ribbon, Mesh)");
    }
    for (const std::string_view MeshOnly : {std::string_view{"mesh"}, std::string_view{"material"}}) {
        if (Render.Contains(MeshOnly)) {
            return Context.Fail(std::format("{}.{}", Where, MeshOnly), "applies to a Mesh only");
        }
    }
    if (Emitter.Renderer == ParticleRendererType::Ribbon) {
        for (const std::string_view SpriteOnly :
             {std::string_view{"flipbook"}, std::string_view{"velocity_stretch_sec"}}) {
            if (Render.Contains(SpriteOnly)) {
                return Context.Fail(std::format("{}.{}", Where, SpriteOnly), "applies to a Sprite, not a Ribbon");
            }
        }
    }
    if (Render.Contains("blend_mode")) {
        const core::Json& Mode = Render["blend_mode"];
        if (Mode == "Additive") {
            Emitter.BlendMode = ParticleBlendMode::Additive;
        } else if (Mode == "AlphaBlend") {
            Emitter.BlendMode = ParticleBlendMode::AlphaBlend;
        } else {
            return Context.Fail(std::format("{}.blend_mode", Where), R"(expected "Additive" or "AlphaBlend")");
        }
    }
    if (Render.Contains("lighting")) {
        const core::Json& Lighting = Render["lighting"];
        if (Lighting == "Unlit") {
            Emitter.Lighting = ParticleLighting::Unlit;
        } else if (Lighting == "Lit") {
            Emitter.Lighting = ParticleLighting::Lit;
        } else {
            return Context.Fail(std::format("{}.lighting", Where), R"(expected "Unlit" or "Lit")");
        }
    }
    if (Render.Contains("emissive_nits") &&
        !ReadScalar(
            Context,
            Render["emissive_nits"],
            std::format("{}.emissive_nits", Where),
            &ParticleEmitterDescription::EmissiveNits,
            Emitter
        )) {
        return false;
    }
    if (Render.Contains("texture")) {
        if (!Render["texture"].IsString() || Render["texture"].AsString()->empty()) {
            return Context.Fail(
                std::format("{}.texture", Where),
                R"(expected a cooked texture key such as "engine://particles/textures/smoke_puff")"
            );
        }
        Emitter.TexturePath = *Render["texture"].AsString();
    }
    if (Render.Contains("flipbook")) {
        if (Emitter.TexturePath.empty()) {
            return Context.Fail(std::format("{}.flipbook", Where), R"(needs a "texture")");
        }
        if (!ReadFlipbook(Context, Render["flipbook"], std::format("{}.flipbook", Where), Emitter)) {
            return false;
        }
    }
    if (Render.Contains("velocity_stretch_sec")) {
        if (!ReadScalar(
                Context,
                Render["velocity_stretch_sec"],
                std::format("{}.velocity_stretch_sec", Where),
                &ParticleEmitterDescription::VelocityStretchSec,
                Emitter
            )) {
            return false;
        }
        if (Emitter.VelocityStretchSec < 0.0f) {
            return Context.Fail(std::format("{}.velocity_stretch_sec", Where), "expected >= 0");
        }
    }
    if (Render.Contains("sort_priority")) {
        if (!Render["sort_priority"].IsInteger()) {
            return Context.Fail(std::format("{}.sort_priority", Where), "expected a whole number");
        }
        Emitter.SortPriority = Render["sort_priority"].AsI32().value_or(0);
    }
    return true;
}

bool ReadEmitter(
    ParseContext& Context,
    const core::Json& Value,
    std::string_view Where,
    ParticleEmitterDescription& Emitter
) {
    static constexpr std::array<std::string_view, 6> Keys =
        {"name", "max_particles", "spawn", "init", "update", "render"};
    if (!Value.IsObject() || !CheckKeys(Context, Value, Where, Keys)) {
        return Context.Fail(Where, "expected an emitter object");
    }
    if (!Value.Contains("name") || !Value["name"].IsString() || Value["name"].AsString()->empty()) {
        return Context.Fail(std::format("{}.name", Where), "expected a non-empty name");
    }
    Emitter.Name = *Value["name"].AsString();
    if (Value.Contains("max_particles")) {
        if (!Value["max_particles"].IsInteger() || Value["max_particles"].AsI64().value_or(0) < 1 ||
            Value["max_particles"].AsI64().value_or(0) > static_cast<i64>(ParticleEmitterMaxParticles)) {
            return Context.Fail(
                std::format("{}.max_particles", Where),
                std::format("expected a whole number from 1 to {}", ParticleEmitterMaxParticles)
            );
        }
        Emitter.MaxParticles = Value["max_particles"].AsU32().value_or(0);
    }
    if (!Value.Contains("render")) {
        return Context.Fail(Where, R"(missing "render")");
    }
    if (!((!Value.Contains("spawn") || ReadSpawn(Context, Value["spawn"], std::format("{}.spawn", Where), Emitter)) &&
          (!Value.Contains("init") ||
           ReadStage<ParticleStartModule>(
               Context,
               Value["init"],
               std::format("{}.init", Where),
               "init",
               Emitter,
               ReadStartModule
           )) &&
          (!Value.Contains("update") ||
           ReadStage<ParticleUpdateModule>(
               Context,
               Value["update"],
               std::format("{}.update", Where),
               "update",
               Emitter,
               ReadUpdateModule
           )) &&
          ReadRender(Context, Value["render"], std::format("{}.render", Where), Emitter))) {
        return false;
    }
    if (Emitter.Renderer == ParticleRendererType::Mesh && Emitter.MaxParticles > ParticleMeshEmitterMaxParticles) {
        return Context.Fail(
            std::format("{}.max_particles", Where),
            std::format("a Mesh emitter draws at most {} particles", ParticleMeshEmitterMaxParticles)
        );
    }
    // Mesh particles move before the opaque passes draw the depth they would collide with.
    if (Emitter.Renderer == ParticleRendererType::Mesh && Value.Contains("update")) {
        for (usize Index = 0; Index < Value["update"].Size(); ++Index) {
            if (Value["update"][Index].StringOr("type") == "DepthCollision") {
                return Context.Fail(
                    std::format("{}.update[{}].type", Where, Index),
                    "DepthCollision does not apply to a Mesh"
                );
            }
        }
    }
    // A ribbon point has no angle of its own: the strip turns with the path.
    if (Emitter.Renderer == ParticleRendererType::Ribbon && Value.Contains("init")) {
        for (usize Index = 0; Index < Value["init"].Size(); ++Index) {
            if (Value["init"][Index].StringOr("type") == "Rotation") {
                return Context.Fail(
                    std::format("{}.init[{}].type", Where, Index),
                    "Rotation does not apply to a Ribbon"
                );
            }
        }
    }
    return true;
}

bool ReadParameters(ParseContext& Context, const core::Json& Parameters) {
    if (!Parameters.IsObject()) {
        return Context.Fail("parameters", R"(expected {"name": number or [r, g, b, a], ...})");
    }
    for (const auto& [Name, Value] : Parameters.Members()) {
        const std::string Where = std::format("parameters.{}", Name);
        ParticleParameterValue Parameter{};
        if (Value.IsNumber()) {
            Parameter =
                ParticleParameterValue{.Value = core::Vec4{Value.AsF32().value_or(0.0f), 0.0f, 0.0f, 0.0f}, .Size = 1u};
        } else if (!ReadColor(Context, Value, Where, Parameter.Value)) {
            return Context.Fail(Where, "expected a number or a color [r, g, b, a]");
        } else {
            Parameter.Size = 4u;
        }
        Context.Effect.Parameters.emplace(Name, Parameter);
    }
    return true;
}

}  // namespace

f32 ParticleCurve::Evaluate(f32 LifeFraction) const noexcept {
    if (Keys.empty()) {
        return 1.0f;
    }
    if (LifeFraction <= Keys.front().LifeFraction) {
        return Keys.front().Value;
    }
    for (usize Index = 1; Index < Keys.size(); ++Index) {
        const ParticleCurveKey& Next = Keys[Index];
        if (LifeFraction <= Next.LifeFraction) {
            const ParticleCurveKey& Previous = Keys[Index - 1u];
            const f32 Blend = (LifeFraction - Previous.LifeFraction) / (Next.LifeFraction - Previous.LifeFraction);
            return Previous.Value + ((Next.Value - Previous.Value) * Blend);
        }
    }
    return Keys.back().Value;
}

core::Vec4 ParticleGradient::Evaluate(f32 LifeFraction) const noexcept {
    if (Keys.empty()) {
        return core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    }
    if (LifeFraction <= Keys.front().LifeFraction) {
        return Keys.front().Color;
    }
    for (usize Index = 1; Index < Keys.size(); ++Index) {
        const ParticleGradientKey& Next = Keys[Index];
        if (LifeFraction <= Next.LifeFraction) {
            const ParticleGradientKey& Previous = Keys[Index - 1u];
            const f32 Blend = (LifeFraction - Previous.LifeFraction) / (Next.LifeFraction - Previous.LifeFraction);
            return glm::mix(Previous.Color, Next.Color, Blend);
        }
    }
    return Keys.back().Color;
}

std::vector<ParticleEmitterDescription> ParticleEffectDescription::ResolveEmitters(
    std::span<const ParticleParameterOverride> Overrides,
    std::vector<std::string>* OutUnknown
) const {
    std::vector<ParticleEmitterDescription> Resolved = Emitters;
    for (const ParameterBinding& Binding : Bindings) {
        ParticleParameterValue Value = Parameters.at(Binding.Parameter);
        for (const ParticleParameterOverride& Override : Overrides) {
            if (Override.Name == Binding.Parameter && Override.Value.Size == Value.Size) {
                Value = Override.Value;
            }
        }
        Binding.Apply(Resolved[Binding.EmitterIndex], Value);
    }
    if (OutUnknown != nullptr) {
        for (const ParticleParameterOverride& Override : Overrides) {
            const auto Found = Parameters.find(Override.Name);
            if (Found == Parameters.end() || Found->second.Size != Override.Value.Size) {
                OutUnknown->push_back(Override.Name);
            }
        }
    }
    return Resolved;
}

core::Result<ParticleEffectDescription> ParseParticleEffect(const core::Json& Root, std::string_view Path) {
    ParticleEffectDescription Effect{};
    Effect.Path = std::string(Path);
    ParseContext Context{.Effect = Effect};
    static constexpr std::array<std::string_view, 3> Keys = {"schema_version", "parameters", "emitters"};
    bool Valid = Root.IsObject() || Context.Fail("(root)", "expected an object");
    Valid = Valid && CheckKeys(Context, Root, "(root)", Keys);
    if (Valid && (!Root.Contains("schema_version") || Root["schema_version"] != ParticleEffectSchemaVersion)) {
        Valid = Context.Fail("schema_version", std::format("expected {}", ParticleEffectSchemaVersion));
    }
    if (Valid && Root.Contains("parameters")) {
        Valid = ReadParameters(Context, Root["parameters"]);
    }
    if (Valid && (!Root.Contains("emitters") || !Root["emitters"].IsArray() || Root["emitters"].IsEmpty())) {
        Valid = Context.Fail("emitters", "expected a list of at least one emitter");
    }
    if (Valid) {
        const core::Json& Emitters = Root["emitters"];
        Effect.Emitters.resize(Emitters.Size());
        for (usize Index = 0; Valid && Index < Emitters.Size(); ++Index) {
            Context.EmitterIndex = Index;
            Valid = ReadEmitter(Context, Emitters[Index], std::format("emitters[{}]", Index), Effect.Emitters[Index]);
            for (usize Other = 0; Valid && Other < Index; ++Other) {
                if (Effect.Emitters[Other].Name == Effect.Emitters[Index].Name) {
                    Valid = Context.Fail(std::format("emitters[{}].name", Index), "two emitters share this name");
                }
            }
        }
    }
    if (!Valid) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Context.Error));
    }
    return Effect;
}

std::shared_ptr<const ParticleEffectDescription> ParticleEffectLibrary::Get(std::string_view Path) {
    if (const auto Found = Entries.find(Path); Found != Entries.end()) {
        return Found->second.Effect;
    }
    Entry& Loaded = Entries[std::string(Path)];
    std::string Text;
    if (Files == nullptr || !Files->ReadText(Path, Text)) {
        Loaded.Error = "file not found";
        PLANA_LOG_WARN(World, "Particle effect '{}' not found", Path);
        return nullptr;
    }
    NewlyReadPaths.emplace_back(Path);
    std::optional<core::Json> ParsedRoot = core::Json::Parse(Text);
    if (!ParsedRoot.has_value()) {
        Loaded.Error = "malformed JSON";
        PLANA_LOG_WARN(World, "Particle effect '{}' is not valid JSON", Path);
        return nullptr;
    }
    core::Result<ParticleEffectDescription> Effect = ParseParticleEffect(*ParsedRoot, Path);
    if (!Effect) {
        Loaded.Error = Effect.error().Message;
        PLANA_LOG_WARN(World, "Particle effect '{}' is invalid: {}", Path, Loaded.Error);
        return nullptr;
    }
    Loaded.Effect = std::make_shared<const ParticleEffectDescription>(std::move(*Effect));
    return Loaded.Effect;
}

core::Result<void> ParticleEffectLibrary::FromJson(std::string_view Path, const core::Json& Root) {
    core::Result<ParticleEffectDescription> Effect = ParseParticleEffect(Root, Path);
    if (!Effect) {
        if (const auto Found = Entries.find(Path); Found != Entries.end()) {
            Found->second.Error = Effect.error().Message;
        }
        return core::Fail(std::move(Effect).error());
    }
    Entry& Target = Entries[std::string(Path)];
    Target.Effect = std::make_shared<const ParticleEffectDescription>(std::move(*Effect));
    Target.Error.clear();
    return {};
}

bool ParticleEffectLibrary::Contains(std::string_view Path) const {
    return Entries.contains(Path);
}

std::vector<std::string> ParticleEffectLibrary::TakeNewlyReadPaths() {
    return std::exchange(NewlyReadPaths, {});
}

void ParticleEffectLibrary::Clear() {
    Entries.clear();
    NewlyReadPaths.clear();
}

core::Json ParticleEffectLibrary::Inspect() const {
    core::Json Effects = core::Json::MakeArray();
    for (const auto& [Path, Loaded] : Entries) {
        core::Json EffectJson = {{"path", Path}, {"loaded", Loaded.Effect != nullptr}};
        if (!Loaded.Error.empty()) {
            EffectJson["error"] = Loaded.Error;
        }
        if (Loaded.Effect != nullptr) {
            core::Json Names = core::Json::MakeArray();
            for (const ParticleEmitterDescription& Emitter : Loaded.Effect->Emitters) {
                Names.PushBack(Emitter.Name);
            }
            EffectJson["emitters"] = std::move(Names);
        }
        Effects.PushBack(std::move(EffectJson));
    }
    return Effects;
}

}  // namespace plana::particles
