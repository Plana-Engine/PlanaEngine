#include "plana/particles/ParticleEffect.h"

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ParticleSections.h"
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

[[nodiscard]] std::string DescribeLimits(const core::FieldDescriptor& Field) {
    if (Field.Minimum.has_value() && Field.Maximum.has_value()) {
        return std::format("expected {} to {}", *Field.Minimum, *Field.Maximum);
    }
    return Field.Minimum.has_value() ? std::format("expected >= {}", *Field.Minimum)
                                     : std::format("expected <= {}", Field.Maximum.value_or(0.0));
}

void ReadFields(Reader& Object, const ParticleSection& Section, ParticleEmitterDescription& Emitter) {
    void* const Values = Section.GetValues(Emitter);
    for (const core::FieldDescriptor& Field : Section.Fields.Fields) {
        const core::Json* const Value = Object.Take(Field.Name);
        if (Value == nullptr) {
            if (core::HasFieldFlag(Field.Flags, core::FieldFlags::Required)) {
                Object.Fail(Field.Name, "is required");
            }
            continue;
        }
        if (const std::string* const Text = Value->AsString(); Text != nullptr && Text->empty()) {
            Object.Fail(Field.Name, "expected a value, not an empty text");
        } else if (
            Field.HasRange() && Value->IsNumber() &&
            !core::FieldDescriptor::CheckLimits(Field.Minimum, Field.Maximum, *Value)
        ) {
            Object.Fail(Field.Name, DescribeLimits(Field));
        } else if (const core::Result<void> Written = Field.WriteJson(Values, *Value); !Written) {
            Object.Fail(Field.Name, Written.error().Message);
        }
    }
}

void ReadSection(Reader& Object, ParticleSectionKind Kind, std::string_view Name, ParticleEmitterDescription& Emitter) {
    if (const ParticleSection* const Section = FindParticleSection(Kind, Name); Section != nullptr) {
        ReadFields(Object, *Section, Emitter);
    }
}

[[nodiscard]] std::string DescribeRenderers(const std::vector<ParticleRendererType>& Renderers) {
    std::string Names;
    for (const ParticleRendererType Renderer : Renderers) {
        Names += std::format("{}a {}", Names.empty() ? "" : " or ", core::EnumName(Renderer));
    }
    return Names;
}

template <typename ModuleType>
void ReadModules(
    Reader& Object,
    std::string_view Key,
    ParticleSectionKind Kind,
    ParticleEmitterDescription& Emitter,
    std::vector<ModuleType>& Listed
) {
    std::vector<ModuleType> Modules;
    Object.ReadArray(Key, Modules, [&Emitter, &Listed, Kind](Reader& Module, ModuleType& Type) {
        if (!Require(Module, "Type")) {
            return;
        }
        Module.Read("Type", Type);
        if (Module.HasError()) {
            return;
        }
        const std::string_view Name = core::EnumName(Type);
        if (std::ranges::contains(Listed, Type)) {
            Module.Fail("Type", std::format("module '{}' is listed twice", Name));
            return;
        }
        Listed.push_back(Type);
        const ParticleSection* const Section = FindParticleSection(Kind, Name);
        if (Section == nullptr) {
            return;
        }
        if (!Section->AppliesTo(Emitter.Render.Type)) {
            Module.Fail(
                "Type",
                Section->Renderers.size() == 1u
                    ? std::format("{} applies to {} only", Name, DescribeRenderers(Section->Renderers))
                    : std::format("{} does not apply to a {}", Name, core::EnumName(Emitter.Render.Type))
            );
            return;
        }
        ReadFields(Module, *Section, Emitter);
    });
}

void CheckKeysFitRenderer(Reader& Render, ParticleRendererType Renderer) {
    for (const std::string& Key : Render.Keys()) {
        const std::vector<ParticleRendererType> Owners = ListRenderersWithKey(Key);
        if (Owners.empty() || std::ranges::contains(Owners, Renderer)) {
            continue;
        }
        Render.Fail(
            Key,
            Owners.size() == 1u
                ? std::format("applies to {} only", DescribeRenderers(Owners))
                : std::format("applies to {}, not a {}", DescribeRenderers(Owners), core::EnumName(Renderer))
        );
        return;
    }
}

[[nodiscard]] bool IsText(Reader& Object, std::string_view Key, std::string_view Wanted) {
    const core::Json* const Value = Object.Take(Key);
    const std::string* const Text = Value != nullptr ? Value->AsString() : nullptr;
    return Text != nullptr && *Text == Wanted;
}

void CheckDistortion(Reader& Render, ParticleRendererType Renderer) {
    constexpr std::string_view Strength = "RefractionStrength";
    if (!IsText(Render, "BlendMode", core::EnumName(ParticleBlendMode::Distortion))) {
        if (Render.Has(Strength)) {
            Render.Fail(Strength, R"(needs "BlendMode": "Distortion")");
        }
        return;
    }
    if (Renderer != ParticleRendererType::Sprite) {
        Render.Fail("BlendMode", "Distortion applies to a Sprite only");
        return;
    }
    if (IsText(Render, "Lighting", core::EnumName(ParticleLighting::Lit))) {
        Render.Fail("Lighting", "a Distortion sprite bends the view behind it and takes no light");
        return;
    }
    if (!Require(Render, Strength)) {
        return;
    }
    const std::optional<f32> Value = Render.Take(Strength)->AsF32();
    if (!Value.has_value() || !(*Value > 0.0f && *Value <= ParticleMaxRefractionStrength)) {
        Render.Fail(
            Strength,
            std::format(
                "expected more than 0 and at most {} (a fraction of the view height)",
                ParticleMaxRefractionStrength
            )
        );
    }
}

void CheckTextureUse(Reader& Render, const ParticleEmitterDescription& Emitter) {
    const bool HasTexture = Emitter.Render.Texture.IsSet() || Emitter.Render.SixWayLight.PositiveTexture.IsSet();
    if (Render.Has("Flipbook") && !HasTexture) {
        Render.Fail("Flipbook", R"(needs a "Texture")");
    }
    const ParticleFlipbook& Flipbook = Emitter.Render.Flipbook;
    if (Flipbook.SkipFrames > 0u && Flipbook.SkipFrames >= Flipbook.Columns * Flipbook.Rows) {
        Render.Fail("Flipbook", R"("SkipFrames" leaves no frame to play)");
    }
    if (Render.Has("UvScroll") && (!HasTexture || Flipbook.Columns * Flipbook.Rows > 1u)) {
        Render.Fail("UvScroll", R"(needs a "Texture" without a "Flipbook")");
    }
    if (Render.Has("UvDistortion") && !HasTexture) {
        Render.Fail("UvDistortion", R"(needs a "Texture" to distort)");
    }
    if (Render.Has("EmissionTexture") && !HasTexture) {
        Render.Fail("EmissionTexture", R"(needs a "Texture" whose frames it lights up)");
    }
}

void CheckStanding(Reader& Render) {
    if (Render.Has("Standing") && Render.Has("VelocityStretchSec")) {
        Render.Fail("Standing", R"(has a fixed height, so it does not go with "VelocityStretchSec")");
    }
}

void CheckFacing(Reader& Render) {
    if (!IsText(Render, "Facing", core::EnumName(ParticleFacing::Effect))) {
        return;
    }
    for (const std::string_view Key : {"Standing", "VelocityStretchSec"}) {
        if (Render.Has(Key)) {
            Render.Fail(
                Key,
                R"(does not go with "Facing": "Effect", which lays the sprite across the effect's forward)"
            );
            return;
        }
    }
}

void ReadRender(Reader& Render, ParticleEmitterDescription& Emitter) {
    if (!Require(Render, "Type")) {
        return;
    }
    Render.Read("Type", Emitter.Render.Type);
    if (Render.HasError()) {
        return;
    }
    CheckDistortion(Render, Emitter.Render.Type);
    CheckStanding(Render);
    CheckFacing(Render);
    CheckKeysFitRenderer(Render, Emitter.Render.Type);
    if (Render.HasError()) {
        return;
    }
    ReadSection(Render, ParticleSectionKind::Render, core::EnumName(Emitter.Render.Type), Emitter);
    for (const ParticleSection& Option : ListParticleSections()) {
        if (Option.Kind == ParticleSectionKind::RenderOption) {
            Render.ReadObject(Option.Name, [&Emitter, &Option](Reader& Object) {
                ReadFields(Object, Option, Emitter);
            });
        }
    }
    CheckTextureUse(Render, Emitter);
}

void ReadEmitter(Reader& Object, ParticleEmitterDescription& Emitter) {
    if (Require(Object, "Name")) {
        Object.Read("Name", Emitter.Name);
        if (!Object.HasError() && Emitter.Name.empty()) {
            Object.Fail("Name", "expected a non-empty name");
        }
    }
    if (Require(Object, "Render")) {
        Object.ReadObject("Render", [&Emitter](Reader& Render) {
            ReadRender(Render, Emitter);
        });
    }
    ReadSection(Object, ParticleSectionKind::Emitter, {}, Emitter);
    if (Emitter.Render.Type == ParticleRendererType::Mesh && Emitter.MaxParticles > ParticleMeshEmitterMaxParticles) {
        Object.Fail(
            "MaxParticles",
            std::format("a Mesh emitter draws at most {} particles", ParticleMeshEmitterMaxParticles)
        );
    }
    Object.ReadObject("Spawn", [&Emitter](Reader& Spawn) {
        ReadSection(Spawn, ParticleSectionKind::Spawn, {}, Emitter);
    });
    std::vector<ParticleStartModule> StartModules;
    ReadModules(Object, "Init", ParticleSectionKind::Init, Emitter, StartModules);
    std::vector<ParticleUpdateModule> UpdateModules;
    ReadModules(Object, "Update", ParticleSectionKind::Update, Emitter, UpdateModules);
    Emitter.DepthCollision.Enabled = std::ranges::contains(UpdateModules, ParticleUpdateModule::DepthCollision);
    Emitter.Dissolve.Enabled = std::ranges::contains(UpdateModules, ParticleUpdateModule::Dissolve);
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
    if (Require(Object, "SchemaVersion")) {
        u32 SchemaVersion = 0;
        Object.Read("SchemaVersion", SchemaVersion);
        if (!Object.HasError() && SchemaVersion != ParticleEffectSchemaVersion) {
            Object.Fail("SchemaVersion", std::format("expected {}", ParticleEffectSchemaVersion));
        }
    }
    if (Require(Object, "Emitters")) {
        Object.ReadArray("Emitters", Effect.Emitters, ReadEmitter);
    }
    Object.Read("MaxInstances", Effect.MaxInstances);
    if (!Object.HasError() && Effect.MaxInstances == 0u) {
        Object.Fail("MaxInstances", "expected >= 1");
    }
    Object.Read("CullDistanceM", Effect.CullDistanceM);
    if (!Object.HasError() && !(Effect.CullDistanceM > 0.0f)) {
        Object.Fail("CullDistanceM", "expected > 0");
    }
    if (!Object.HasError() && Effect.Emitters.empty()) {
        Object.Fail("Emitters", "expected a list of at least one emitter");
    }
    for (usize Index = 0; Index < Effect.Emitters.size(); ++Index) {
        for (usize Other = 0; Other < Index; ++Other) {
            if (Effect.Emitters[Other].Name == Effect.Emitters[Index].Name) {
                Object.Fail(std::format("Emitters[{}].Name", Index), "two emitters share this name");
            }
        }
    }
    if (core::Result<void> Read = Object.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Effect;
}

bool GivesLight(const ParticleEffectDescription& Effect) {
    return std::ranges::any_of(Effect.Emitters, [](const ParticleEmitterDescription& Emitter) {
        return Emitter.Render.EmissiveNits > 0.0f || Emitter.Render.BlendMode == ParticleBlendMode::Additive;
    });
}

core::Result<ParticleEffectDescription> ParticleEffectFormat::Parse(const core::Json& Root, std::string_view Path) {
    return ParseParticleEffect(Root, Path);
}

void ParticleEffectFormat::Inspect(const Document& Effect, core::Json& Out) {
    core::Json Names = core::Json::MakeArray();
    for (const ParticleEmitterDescription& Emitter : Effect.Emitters) {
        Names.PushBack(Emitter.Name);
    }
    Out["Emitters"] = std::move(Names);
}

}  // namespace plana::particles
