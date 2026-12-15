#include "plana/particles/ParticleEffect.h"

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::particles {

namespace {

using Reader = core::JsonObjectReader;

bool Require(Reader& Object, std::string_view Key) {
    if (Object.Has(Key)) {
        return true;
    }
    Object.Fail(Key, "is required");
    return false;
}

[[nodiscard]] std::optional<core::Vec4> AsColor(const core::Json& Value) {
    if (!Value.IsArray() || Value.Size() != 4u) {
        return std::nullopt;
    }
    core::Vec4 Color{};
    for (usize Index = 0; Index < 4u; ++Index) {
        const std::optional<f32> Channel = Value[Index].AsF32();
        if (!Channel) {
            return std::nullopt;
        }
        Color[static_cast<glm::length_t>(Index)] = *Channel;
    }
    return Color;
}

void ReadRange(Reader& Object, std::string_view Key, ParticleRange& Out) {
    const core::Json* Value = Object.Find(Key);
    if (Value == nullptr) {
        return;
    }
    if (!Value->IsObject()) {
        f32 Constant = 0.0f;
        Object.Read(Key, Constant);
        Out = ParticleRange{.Min = Constant, .Max = Constant};
        return;
    }
    Object.ReadObject(Key, [&Out](Reader& Random) {
        std::vector<f32> Bounds;
        if (!Require(Random, "random")) {
            return;
        }
        Random.Read("random", Bounds);
        if (Random.HasError()) {
            return;
        }
        if (Bounds.size() != 2u) {
            Random.Fail("random", "must be [min, max]");
        } else if (Bounds[0] > Bounds[1]) {
            Random.Fail("random", "min is larger than max");
        } else {
            Out = ParticleRange{.Min = Bounds[0], .Max = Bounds[1]};
        }
    });
}

void ReadColorRange(Reader& Object, std::string_view Key, ParticleColorRange& Out) {
    const core::Json* Value = Object.Find(Key);
    if (Value == nullptr) {
        return;
    }
    if (!Value->IsObject()) {
        core::Vec4 Constant{};
        Object.Read(Key, Constant);
        Out = ParticleColorRange{.Min = Constant, .Max = Constant};
        return;
    }
    Object.ReadObject(Key, [&Out](Reader& Random) {
        if (!Require(Random, "random")) {
            return;
        }
        const core::Json& Bounds = *Random.Find("random");
        const std::optional<core::Vec4> Min =
            Bounds.IsArray() && Bounds.Size() == 2u ? AsColor(Bounds[0]) : std::nullopt;
        const std::optional<core::Vec4> Max =
            Bounds.IsArray() && Bounds.Size() == 2u ? AsColor(Bounds[1]) : std::nullopt;
        if (!Min || !Max) {
            Random.Fail("random", "must be [color, color] of linear RGBA colors [r, g, b, a]");
            return;
        }
        Out = ParticleColorRange{.Min = *Min, .Max = *Max};
    });
}

template <typename KeyType, typename ReadValueFunction>
void ReadLifeKeys(Reader& Object, std::string_view Key, std::vector<KeyType>& Out, ReadValueFunction ReadValue) {
    if (!Require(Object, Key)) {
        return;
    }
    const core::Json& Keys = *Object.Find(Key);
    if (!Keys.IsArray() || Keys.IsEmpty() || Keys.Size() > ParticleCurveMaxKeys) {
        Object.Fail(Key, std::format("must be 1 to {} keys [life_fraction, value]", ParticleCurveMaxKeys));
        return;
    }
    std::vector<KeyType> Parsed;
    for (usize Index = 0; Index < Keys.Size(); ++Index) {
        const std::string KeyName = std::format("{}[{}]", Key, Index);
        const core::Json& Pair = Keys[Index];
        KeyType Entry{};
        const std::optional<f32> LifeFraction =
            Pair.IsArray() && Pair.Size() == 2u ? Pair[0].AsF32() : std::optional<f32>{};
        if (!LifeFraction || !ReadValue(Pair[1], Entry)) {
            Object.Fail(KeyName, "must be [life_fraction, value]");
            return;
        }
        Entry.LifeFraction = *LifeFraction;
        if (Entry.LifeFraction < 0.0f || Entry.LifeFraction > 1.0f ||
            (!Parsed.empty() && Entry.LifeFraction <= Parsed.back().LifeFraction)) {
            Object.Fail(KeyName, "life fractions must rise from 0 to 1");
            return;
        }
        Parsed.push_back(Entry);
    }
    Out = std::move(Parsed);
}

void ReadCurve(Reader& Object, std::string_view Key, ParticleCurve& Out) {
    const core::Json* Value = Object.Find(Key);
    if (Value == nullptr) {
        return;
    }
    if (!Value->IsObject()) {
        f32 Constant = 1.0f;
        Object.Read(Key, Constant);
        Out.Keys = {ParticleCurveKey{.LifeFraction = 0.0f, .Value = Constant}};
        return;
    }
    Object.ReadObject(Key, [&Out](Reader& Curve) {
        ReadLifeKeys(Curve, "over_life", Out.Keys, [](const core::Json& KeyValue, ParticleCurveKey& CurveKey) {
            const std::optional<f32> Number = KeyValue.AsF32();
            CurveKey.Value = Number.value_or(0.0f);
            return Number.has_value();
        });
    });
}

void ReadGradient(Reader& Object, std::string_view Key, ParticleGradient& Out) {
    const core::Json* Value = Object.Find(Key);
    if (Value == nullptr) {
        return;
    }
    if (!Value->IsObject()) {
        core::Vec4 Constant{};
        Object.Read(Key, Constant);
        Out.Keys = {ParticleGradientKey{.LifeFraction = 0.0f, .Color = Constant}};
        return;
    }
    Object.ReadObject(Key, [&Out](Reader& Gradient) {
        ReadLifeKeys(Gradient, "gradient", Out.Keys, [](const core::Json& KeyColor, ParticleGradientKey& GradientKey) {
            const std::optional<core::Vec4> Color = AsColor(KeyColor);
            GradientKey.Color = Color.value_or(core::Vec4{});
            return Color.has_value();
        });
    });
}

void ReadBetween(Reader& Object, std::string_view Key, f32 Min, f32 Max, f32& Out) {
    if (Require(Object, Key)) {
        Object.Read(Key, Out);
        if (!Object.HasError() && !(Out >= Min && Out <= Max)) {
            Object.Fail(Key, std::format("expected {} to {}", Min, Max));
        }
    }
}

void ReadSpawn(Reader& Spawn, ParticleEmitterDescription& Emitter) {
    Spawn.Read("rate_per_sec", Emitter.SpawnRatePerSec);
    Spawn.Read("burst_count", Emitter.BurstCount);
    Spawn.Read("burst_interval_sec", Emitter.BurstIntervalSec);
    Spawn.Read("duration_sec", Emitter.DurationSec);
    for (const auto& [Key, Value] : {
             std::pair{"rate_per_sec", Emitter.SpawnRatePerSec},
             std::pair{"burst_interval_sec", Emitter.BurstIntervalSec},
             std::pair{"duration_sec", Emitter.DurationSec},
         }) {
        if (Value < 0.0f) {
            Spawn.Fail(Key, "expected >= 0");
        }
    }
}

enum class ParticleStartModule : u8 {
    Lifetime,
    SpawnSphere,
    ConeVelocity,
    Size,
    Color,
    Rotation,
};

enum class ParticleUpdateModule : u8 {
    Acceleration,
    Drag,
    SizeOverLife,
    ColorOverLife,
    DepthCollision,
    Dissolve,
};

void ReadStartModule(Reader& Module, ParticleStartModule Type, ParticleEmitterDescription& Emitter) {
    switch (Type) {
        case ParticleStartModule::Lifetime: {
            if (Require(Module, "sec")) {
                ReadRange(Module, "sec", Emitter.LifetimeSec);
            }
            return;
        }
        case ParticleStartModule::SpawnSphere: {
            if (Require(Module, "radius_m")) {
                Module.Read("radius_m", Emitter.SpawnSphereRadiusM);
            }
            return;
        }
        case ParticleStartModule::ConeVelocity: {
            f32 AngleDeg = 0.0f;
            ReadBetween(Module, "angle_deg", 0.0f, 180.0f, AngleDeg);
            Emitter.ConeAngleDeg = core::Degrees{AngleDeg};
            if (Require(Module, "speed_mps")) {
                ReadRange(Module, "speed_mps", Emitter.SpeedMps);
            }
            return;
        }
        case ParticleStartModule::Size: {
            if (Require(Module, "m")) {
                ReadRange(Module, "m", Emitter.SizeM);
            }
            return;
        }
        case ParticleStartModule::Color: {
            if (Require(Module, "color")) {
                ReadColorRange(Module, "color", Emitter.Color);
            }
            return;
        }
        case ParticleStartModule::Rotation: {
            if (Emitter.Renderer == ParticleRendererType::Ribbon) {
                Module.Fail("type", "Rotation does not apply to a Ribbon");
                return;
            }
            if (Require(Module, "angle_deg") && Require(Module, "speed_deg_per_sec")) {
                ReadRange(Module, "angle_deg", Emitter.RotationDeg);
                ReadRange(Module, "speed_deg_per_sec", Emitter.RotationSpeedDegPerSec);
            }
            return;
        }
    }
}

void ReadMaskTexture(Reader& Object, std::string& Out) {
    if (Require(Object, "texture")) {
        Object.Read("texture", Out);
        if (!Object.HasError() && Out.empty()) {
            Object.Fail(
                "texture",
                R"(expected a cooked texture key such as "engine://particles/textures/noise_perlin")"
            );
        }
    }
}

void ReadDissolve(Reader& Module, ParticleEmitterDescription& Emitter) {
    if (Emitter.Renderer != ParticleRendererType::Sprite) {
        Module.Fail("type", "Dissolve applies to a Sprite only");
        return;
    }
    ParticleDissolve& Dissolve = Emitter.Dissolve;
    ReadMaskTexture(Module, Dissolve.TexturePath);
    if (Require(Module, "amount")) {
        ReadCurve(Module, "amount", Dissolve.Amount);
    }
    Module.Read("edge_width", Dissolve.EdgeWidth);
    if (!(Dissolve.EdgeWidth >= 0.0f && Dissolve.EdgeWidth <= 1.0f)) {
        Module.Fail("edge_width", "expected 0 to 1");
    }
    Module.Read("edge_color", Dissolve.EdgeColor);
    Module.Read("edge_nits", Dissolve.EdgeNits);
    if (Dissolve.EdgeNits < 0.0f) {
        Module.Fail("edge_nits", "expected >= 0");
    }
    Dissolve.Enabled = true;
}

void ReadUpdateModule(Reader& Module, ParticleUpdateModule Type, ParticleEmitterDescription& Emitter) {
    switch (Type) {
        case ParticleUpdateModule::Acceleration: {
            if (Require(Module, "mps2")) {
                Module.Read("mps2", Emitter.AccelerationMps2);
            }
            return;
        }
        case ParticleUpdateModule::Drag: {
            if (Require(Module, "per_sec")) {
                Module.Read("per_sec", Emitter.DragPerSec);
                if (Emitter.DragPerSec < 0.0f) {
                    Module.Fail("per_sec", "expected >= 0");
                }
            }
            return;
        }
        case ParticleUpdateModule::SizeOverLife: {
            if (Require(Module, "scale")) {
                ReadCurve(Module, "scale", Emitter.SizeOverLife);
            }
            return;
        }
        case ParticleUpdateModule::ColorOverLife: {
            if (Require(Module, "color")) {
                ReadGradient(Module, "color", Emitter.ColorOverLife);
            }
            return;
        }
        case ParticleUpdateModule::DepthCollision: {
            if (Emitter.Renderer == ParticleRendererType::Mesh) {
                Module.Fail("type", "DepthCollision does not apply to a Mesh");
                return;
            }
            ParticleDepthCollision& Collision = Emitter.DepthCollision;
            ReadBetween(Module, "bounce", 0.0f, 1.0f, Collision.Bounce);
            ReadBetween(Module, "friction", 0.0f, 1.0f, Collision.Friction);
            ReadBetween(Module, "lifetime_loss", 0.0f, 1.0f, Collision.LifetimeLoss);
            if (Require(Module, "surface_thickness_m")) {
                Module.Read("surface_thickness_m", Collision.SurfaceThicknessM);
                if (!(Collision.SurfaceThicknessM > 0.0f)) {
                    Module.Fail("surface_thickness_m", "expected > 0");
                }
            }
            Collision.Enabled = true;
            return;
        }
        case ParticleUpdateModule::Dissolve: {
            ReadDissolve(Module, Emitter);
            return;
        }
    }
}

template <typename ModuleType, typename ReadModuleFunction>
void ReadStage(
    Reader& Object,
    std::string_view Key,
    ParticleEmitterDescription& Emitter,
    ReadModuleFunction ReadModule
) {
    std::vector<ModuleType> Modules;
    std::vector<ModuleType> Listed;
    Object.ReadArray(Key, Modules, [&Emitter, &Listed, ReadModule](Reader& Module, ModuleType& Type) {
        if (!Require(Module, "type")) {
            return;
        }
        Module.Read("type", Type);
        if (Module.HasError()) {
            return;
        }
        if (std::ranges::find(Listed, Type) != Listed.end()) {
            Module.Fail("type", std::format("module '{}' is listed twice", core::EnumName(Type)));
            return;
        }
        Listed.push_back(Type);
        ReadModule(Module, Type, Emitter);
    });
}

void ReadMeshRender(Reader& Render, ParticleEmitterDescription& Emitter) {
    for (const std::string_view FacingOnly :
         {"blend_mode", "lighting", "emissive_nits", "texture", "flipbook", "velocity_stretch_sec", "sort_priority"}) {
        if (Render.Has(FacingOnly)) {
            Render.Fail(FacingOnly, "applies to a Sprite or a Ribbon, not a Mesh (the mesh's material sets its look)");
            return;
        }
    }
    if (Require(Render, "mesh")) {
        Render.Read("mesh", Emitter.MeshPath);
        if (Emitter.MeshPath.empty()) {
            Render.Fail("mesh", R"(expected a key such as "engine://primitives/box")");
        }
    }
    if (Render.Has("material")) {
        Render.Read("material", Emitter.MaterialPath);
        if (Emitter.MaterialPath.empty()) {
            Render.Fail("material", R"(expected a key such as "engine://materials/checker")");
        }
    }
}

void ReadFlipbook(Reader& Flipbook, ParticleEmitterDescription& Emitter) {
    for (const auto& [Key, Field] : {
             std::pair{"columns", &ParticleEmitterDescription::FlipbookColumns},
             std::pair{"rows", &ParticleEmitterDescription::FlipbookRows},
         }) {
        if (Require(Flipbook, Key)) {
            Flipbook.Read(Key, Emitter.*Field);
            if (!Flipbook.HasError() && (Emitter.*Field < 1u || Emitter.*Field > ParticleFlipbookMaxSide)) {
                Flipbook.Fail(Key, std::format("expected a whole number from 1 to {}", ParticleFlipbookMaxSide));
            }
        }
    }
    Flipbook.Read("frames_per_sec", Emitter.FlipbookFramesPerSec);
    if (Emitter.FlipbookFramesPerSec < 0.0f) {
        Flipbook.Fail("frames_per_sec", "expected >= 0");
    }
    Flipbook.Read("random_start_frame", Emitter.FlipbookRandomStartFrame);
}

void ReadUvMotion(Reader& Render, ParticleEmitterDescription& Emitter) {
    for (const std::string_view SpriteOnly : {"uv_scroll", "uv_distortion", "alpha_mask"}) {
        if (Render.Has(SpriteOnly) && Emitter.Renderer != ParticleRendererType::Sprite) {
            Render.Fail(SpriteOnly, "applies to a Sprite only");
            return;
        }
    }
    if (Render.Has("uv_scroll")) {
        if (Emitter.TexturePath.empty() || Emitter.FlipbookColumns * Emitter.FlipbookRows > 1u) {
            Render.Fail("uv_scroll", R"(needs a "texture" without a "flipbook")");
            return;
        }
        Render.Read("uv_scroll", Emitter.UvScrollPerSec);
    }
    Render.ReadObject("uv_distortion", [&Emitter](Reader& Distortion) {
        ReadMaskTexture(Distortion, Emitter.UvDistortion.TexturePath);
        ReadBetween(Distortion, "strength", 0.0f, 1.0f, Emitter.UvDistortion.Strength);
        Distortion.Read("scroll", Emitter.UvDistortion.ScrollPerSec);
    });
    if (Render.Has("uv_distortion") && Emitter.TexturePath.empty()) {
        Render.Fail("uv_distortion", R"(needs a "texture" to distort)");
    }
    if (Render.Has("alpha_mask")) {
        Render.Read("alpha_mask", Emitter.AlphaMaskPath);
        if (!Render.HasError() && Emitter.AlphaMaskPath.empty()) {
            Render.Fail(
                "alpha_mask",
                R"(expected a cooked texture key such as "engine://particles/textures/soft_circle")"
            );
        }
    }
}

void ReadRefraction(Reader& Render, ParticleEmitterDescription& Emitter) {
    if (Render.HasError()) {
        return;
    }
    if (Emitter.BlendMode != ParticleBlendMode::Distortion) {
        if (Render.Has("refraction_strength")) {
            Render.Fail("refraction_strength", R"(needs "blend_mode": "Distortion")");
        }
        return;
    }
    if (Emitter.Renderer != ParticleRendererType::Sprite) {
        Render.Fail("blend_mode", "Distortion applies to a Sprite only");
        return;
    }
    if (Emitter.Lighting == ParticleLighting::Lit) {
        Render.Fail("lighting", "a Distortion sprite bends the view behind it and takes no light");
        return;
    }
    if (!Require(Render, "refraction_strength")) {
        return;
    }
    Render.Read("refraction_strength", Emitter.RefractionStrength);
    if (!Render.HasError() && !(Emitter.RefractionStrength > 0.0f && Emitter.RefractionStrength <= 0.2f)) {
        Render.Fail("refraction_strength", "expected more than 0 and at most 0.2 (a fraction of the view height)");
    }
}

void ReadRender(Reader& Render, ParticleEmitterDescription& Emitter) {
    if (!Require(Render, "type")) {
        return;
    }
    Render.Read("type", Emitter.Renderer);
    if (Render.HasError()) {
        return;
    }
    if (Emitter.Renderer == ParticleRendererType::Mesh) {
        ReadMeshRender(Render, Emitter);
        return;
    }
    for (const std::string_view MeshOnly : {"mesh", "material"}) {
        if (Render.Has(MeshOnly)) {
            Render.Fail(MeshOnly, "applies to a Mesh only");
            return;
        }
    }
    if (Emitter.Renderer == ParticleRendererType::Ribbon) {
        for (const std::string_view SpriteOnly : {"flipbook", "velocity_stretch_sec"}) {
            if (Render.Has(SpriteOnly)) {
                Render.Fail(SpriteOnly, "applies to a Sprite, not a Ribbon");
                return;
            }
        }
    }
    Render.Read("blend_mode", Emitter.BlendMode);
    Render.Read("lighting", Emitter.Lighting);
    Render.Read("emissive_nits", Emitter.EmissiveNits);
    if (Render.Has("texture")) {
        Render.Read("texture", Emitter.TexturePath);
        if (Emitter.TexturePath.empty()) {
            Render.Fail("texture", R"(expected a cooked texture key such as "engine://particles/textures/smoke_puff")");
        }
    }
    if (Render.Has("flipbook") && Emitter.TexturePath.empty()) {
        Render.Fail("flipbook", R"(needs a "texture")");
    }
    Render.ReadObject("flipbook", [&Emitter](Reader& Flipbook) {
        ReadFlipbook(Flipbook, Emitter);
    });
    Render.Read("velocity_stretch_sec", Emitter.VelocityStretchSec);
    if (Emitter.VelocityStretchSec < 0.0f) {
        Render.Fail("velocity_stretch_sec", "expected >= 0");
    }
    ReadUvMotion(Render, Emitter);
    ReadRefraction(Render, Emitter);
    Render.Read("sort_priority", Emitter.SortPriority);
}

void ReadEmitter(Reader& Object, ParticleEmitterDescription& Emitter) {
    if (Require(Object, "name")) {
        Object.Read("name", Emitter.Name);
        if (!Object.HasError() && Emitter.Name.empty()) {
            Object.Fail("name", "expected a non-empty name");
        }
    }
    if (Require(Object, "render")) {
        Object.ReadObject("render", [&Emitter](Reader& Render) {
            ReadRender(Render, Emitter);
        });
    }
    const u32 MostParticles =
        Emitter.Renderer == ParticleRendererType::Mesh ? ParticleMeshEmitterMaxParticles : ParticleEmitterMaxParticles;
    Object.Read("max_particles", Emitter.MaxParticles);
    if (!Object.HasError() && (Emitter.MaxParticles < 1u || Emitter.MaxParticles > MostParticles)) {
        Object.Fail(
            "max_particles",
            Emitter.Renderer == ParticleRendererType::Mesh
                ? std::format("a Mesh emitter draws at most {} particles", ParticleMeshEmitterMaxParticles)
                : std::format("expected a whole number from 1 to {}", ParticleEmitterMaxParticles)
        );
    }
    Object.ReadObject("spawn", [&Emitter](Reader& Spawn) {
        ReadSpawn(Spawn, Emitter);
    });
    ReadStage<ParticleStartModule>(Object, "init", Emitter, ReadStartModule);
    ReadStage<ParticleUpdateModule>(Object, "update", Emitter, ReadUpdateModule);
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

core::Result<ParticleEffectDescription> ParseParticleEffect(const core::Json& Root, std::string_view Path) {
    ParticleEffectDescription Effect{};
    Effect.Path = std::string(Path);
    if (!Root.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "an effect file must be a JSON object");
    }
    Reader Object(Root, "");
    if (Require(Object, "schema_version")) {
        u32 SchemaVersion = 0;
        Object.Read("schema_version", SchemaVersion);
        if (!Object.HasError() && SchemaVersion != ParticleEffectSchemaVersion) {
            Object.Fail("schema_version", std::format("expected {}", ParticleEffectSchemaVersion));
        }
    }
    if (Require(Object, "emitters")) {
        Object.ReadArray("emitters", Effect.Emitters, ReadEmitter);
    }
    Object.Read("max_instances", Effect.MaxInstances);
    if (!Object.HasError() && Effect.MaxInstances == 0u) {
        Object.Fail("max_instances", "expected >= 1");
    }
    Object.Read("cull_distance_m", Effect.CullDistanceM);
    if (!Object.HasError() && !(Effect.CullDistanceM > 0.0f)) {
        Object.Fail("cull_distance_m", "expected > 0");
    }
    if (!Object.HasError() && Effect.Emitters.empty()) {
        Object.Fail("emitters", "expected a list of at least one emitter");
    }
    for (usize Index = 0; Index < Effect.Emitters.size(); ++Index) {
        for (usize Other = 0; Other < Index; ++Other) {
            if (Effect.Emitters[Other].Name == Effect.Emitters[Index].Name) {
                Object.Fail(std::format("emitters[{}].name", Index), "two emitters share this name");
            }
        }
    }
    if (core::Result<void> Read = Object.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Effect;
}

core::Result<ParticleEffectDescription> ParticleEffectFormat::Parse(const core::Json& Root, std::string_view Path) {
    return ParseParticleEffect(Root, Path);
}

void ParticleEffectFormat::Inspect(const Document& Effect, core::Json& Out) {
    core::Json Names = core::Json::MakeArray();
    for (const ParticleEmitterDescription& Emitter : Effect.Emitters) {
        Names.PushBack(Emitter.Name);
    }
    Out["emitters"] = std::move(Names);
}

}  // namespace plana::particles
