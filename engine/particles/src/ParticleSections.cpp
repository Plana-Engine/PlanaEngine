#include "ParticleSections.h"

#include <algorithm>
#include <string>
#include <utility>

#include "ParticleFieldCodecs.h"
#include "plana/core/EnumNames.h"

namespace plana::particles {

namespace {

using Emitter = ParticleEmitterDescription;
using Fields = core::TypeBuilder<Emitter>;

const std::vector<ParticleRendererType> AnyRenderer = {
    ParticleRendererType::Sprite,
    ParticleRendererType::Ribbon,
    ParticleRendererType::Mesh,
};

[[nodiscard]] ParticleSection MakeSection(
    ParticleSectionKind Kind,
    std::string_view Name,
    std::vector<ParticleRendererType> Renderers,
    Fields&& Described,
    Emitter Example = {}
) {
    ParticleSection Section{
        .Kind = Kind,
        .Name = std::string(Name),
        .Renderers = std::move(Renderers),
        .Fields = Described.Build(),
        .Example = std::move(Example),
    };
    Section.Fields.Name = Section.Name;
    return Section;
}

[[nodiscard]] ParticleSection DescribeEmitter() {
    return MakeSection(
        ParticleSectionKind::Emitter,
        {},
        AnyRenderer,
        std::move(
            Fields()
                .Field("MaxParticles", &Emitter::MaxParticles)
                .Range(1.0, ParticleEmitterMaxParticles)
                .Describe("Most particles alive at a time; more are not spawned")
        )
    );
}

[[nodiscard]] ParticleSection DescribeSpawn() {
    return MakeSection(
        ParticleSectionKind::Spawn,
        {},
        AnyRenderer,
        std::move(
            Fields()
                .Field("RatePerSec", &Emitter::SpawnRatePerSec)
                .AtLeast(0.0)
                .Describe("Particles spawned each second while the effect emits")
                .Field("BurstCount", &Emitter::BurstCount)
                .Describe("Particles spawned at once when a Once effect starts, and at each burst interval")
                .Field("BurstIntervalSec", &Emitter::BurstIntervalSec)
                .AtLeast(0.0)
                .Describe("Seconds between repeated bursts; 0 does not repeat")
                .Field("DurationSec", &Emitter::DurationSec)
                .AtLeast(0.0)
                .Describe("How long a Once effect keeps emitting")
        )
    );
}

[[nodiscard]] ParticleSection DescribeModule(ParticleStartModule Type) {
    constexpr ParticleSectionKind Kind = ParticleSectionKind::Init;
    const std::string_view Name = core::EnumName(Type);
    switch (Type) {
        case ParticleStartModule::Lifetime:
            return MakeSection(
                Kind,
                Name,
                AnyRenderer,
                std::move(Fields().Field("Sec", &Emitter::LifetimeSec).Required().Describe("Seconds a particle lives"))
            );
        case ParticleStartModule::SpawnSphere:
            return MakeSection(
                Kind,
                Name,
                AnyRenderer,
                std::move(
                    Fields()
                        .Field("RadiusM", &Emitter::SpawnSphereRadiusM)
                        .Required()
                        .Describe("Particles start anywhere inside this sphere, in meters")
                ),
                Emitter{.SpawnSphereRadiusM = 0.2f}
            );
        case ParticleStartModule::ConeVelocity:
            return MakeSection(
                Kind,
                Name,
                AnyRenderer,
                std::move(
                    Fields()
                        .Field("AngleDeg", &Emitter::ConeAngleDeg)
                        .Required()
                        .Range(0.0, 180.0)
                        .Describe("How far from the effect's forward a particle may start; 180 is every way")
                        .Field("SpeedMps", &Emitter::SpeedMps)
                        .Required()
                        .Describe("Starting speed in meters per second")
                ),
                Emitter{.ConeAngleDeg = core::Degrees{20.0f}, .SpeedMps = {.Min = 0.5f, .Max = 1.0f}}
            );
        case ParticleStartModule::Size:
            return MakeSection(
                Kind,
                Name,
                AnyRenderer,
                std::move(Fields().Field("M", &Emitter::SizeM).Required().Describe("Starting size in meters"))
            );
        case ParticleStartModule::Color:
            return MakeSection(
                Kind,
                Name,
                AnyRenderer,
                std::move(Fields().Field("Color", &Emitter::Color).Required().Describe("Starting linear RGBA color"))
            );
        case ParticleStartModule::Rotation:
            return MakeSection(
                Kind,
                Name,
                {ParticleRendererType::Sprite, ParticleRendererType::Mesh},
                std::move(
                    Fields()
                        .Field("AngleDeg", &Emitter::RotationDeg)
                        .Required()
                        .Describe("Starting turn in degrees")
                        .Field("SpeedDegPerSec", &Emitter::RotationSpeedDegPerSec)
                        .Required()
                        .Describe("Turning speed in degrees per second")
                ),
                Emitter{.RotationDeg = {.Min = 0.0f, .Max = 360.0f}}
            );
    }
    return {};
}

[[nodiscard]] ParticleCurve MakeRamp(f32 From, f32 To) {
    return ParticleCurve{
        .Keys = {{.LifeFraction = 0.0f, .Value = From}, {.LifeFraction = 1.0f, .Value = To}},
    };
}

[[nodiscard]] ParticleSection DescribeModule(ParticleUpdateModule Type) {
    constexpr ParticleSectionKind Kind = ParticleSectionKind::Update;
    const std::string_view Name = core::EnumName(Type);
    switch (Type) {
        case ParticleUpdateModule::Acceleration:
            return MakeSection(
                Kind,
                Name,
                AnyRenderer,
                std::move(
                    Fields()
                        .Field("Mps2", &Emitter::AccelerationMps2)
                        .Required()
                        .Describe("World acceleration in m/s^2; gravity is [0, -9.81, 0]")
                ),
                Emitter{.AccelerationMps2 = {0.0f, -9.81f, 0.0f}}
            );
        case ParticleUpdateModule::Drag:
            return MakeSection(
                Kind,
                Name,
                AnyRenderer,
                std::move(
                    Fields()
                        .Field("PerSec", &Emitter::DragPerSec)
                        .Required()
                        .AtLeast(0.0)
                        .Describe("Share of the speed lost each second")
                ),
                Emitter{.DragPerSec = 1.0f}
            );
        case ParticleUpdateModule::SizeOverLife:
            return MakeSection(
                Kind,
                Name,
                AnyRenderer,
                std::move(
                    Fields().Field("Scale", &Emitter::SizeOverLife).Required().Describe("Multiplies the starting size")
                ),
                Emitter{.SizeOverLife = MakeRamp(1.0f, 0.0f)}
            );
        case ParticleUpdateModule::ColorOverLife:
            return MakeSection(
                Kind,
                Name,
                AnyRenderer,
                std::move(
                    Fields()
                        .Field("Color", &Emitter::ColorOverLife)
                        .Required()
                        .Describe("Multiplies the starting linear RGBA color")
                ),
                Emitter{
                    .ColorOverLife = {
                        .Keys = {{}, {.LifeFraction = 1.0f, .Color = {1.0f, 1.0f, 1.0f, 0.0f}}},
                    }
                }
            );
        case ParticleUpdateModule::DepthCollision:
            return MakeSection(
                Kind,
                Name,
                {ParticleRendererType::Sprite, ParticleRendererType::Ribbon},
                std::move(Fields("Bounces particles off what the camera sees")
                              .Field("Bounce", &Emitter::DepthCollision, &ParticleDepthCollision::Bounce)
                              .Required()
                              .Range(0.0, 1.0)
                              .Field("Friction", &Emitter::DepthCollision, &ParticleDepthCollision::Friction)
                              .Required()
                              .Range(0.0, 1.0)
                              .Field("LifetimeLoss", &Emitter::DepthCollision, &ParticleDepthCollision::LifetimeLoss)
                              .Required()
                              .Range(0.0, 1.0)
                              .Describe("Share of the lifetime a hit takes away")
                              .Field(
                                  "SurfaceThicknessM",
                                  &Emitter::DepthCollision,
                                  &ParticleDepthCollision::SurfaceThicknessM
                              )
                              .Required()
                              .AtLeast(0.001)
                              .Describe("How deep behind a surface still counts as a hit, in meters"))
            );
        case ParticleUpdateModule::Dissolve:
            return MakeSection(
                Kind,
                Name,
                {ParticleRendererType::Sprite},
                std::move(Fields("Eats the sprite away along a noise texture")
                              .Field("Texture", &Emitter::Dissolve, &ParticleDissolve::TexturePath)
                              .Required()
                              .Field("Amount", &Emitter::Dissolve, &ParticleDissolve::Amount)
                              .Required()
                              .Describe("0 is whole, 1 is gone")
                              .Field("EdgeWidth", &Emitter::Dissolve, &ParticleDissolve::EdgeWidth)
                              .Range(0.0, 1.0)
                              .Field("EdgeColor", &Emitter::Dissolve, &ParticleDissolve::EdgeColor)
                              .Field("EdgeNits", &Emitter::Dissolve, &ParticleDissolve::EdgeNits)
                              .AtLeast(0.0)),
                Emitter{
                    .Dissolve = {
                        .TexturePath = core::TexturePath("engine://particles/textures/noise_perlin"),
                        .Amount = MakeRamp(0.0f, 1.0f),
                    }
                }
            );
    }
    return {};
}

[[nodiscard]] Fields DescribeSpriteAndRibbonLook() {
    Fields Look;
    Look.EnumField("BlendMode", &Emitter::BlendMode)
        .EnumField("Lighting", &Emitter::Lighting)
        .Field("EmissiveNits", &Emitter::EmissiveNits)
        .AtLeast(0.0)
        .Describe("Light the particle gives off, in nits")
        .Field("Texture", &Emitter::TexturePath)
        .Field("SortPriority", &Emitter::SortPriority)
        .Describe("A higher one draws over a lower one");
    return Look;
}

[[nodiscard]] ParticleSection DescribeRenderer(ParticleRendererType Type) {
    constexpr ParticleSectionKind Kind = ParticleSectionKind::Render;
    const std::string_view Name = core::EnumName(Type);
    switch (Type) {
        case ParticleRendererType::Sprite:
            return MakeSection(
                Kind,
                Name,
                {Type},
                std::move(
                    DescribeSpriteAndRibbonLook()
                        .Field("VelocityStretchSec", &Emitter::VelocityStretchSec)
                        .AtLeast(0.0)
                        .Describe("Stretches the sprite along its path by the distance moved in this time")
                        .Field("UvScroll", &Emitter::UvScrollPerSec)
                        .Describe("Texture widths moved each second; needs a texture without a flipbook")
                        .Field("AlphaMask", &Emitter::AlphaMaskPath)
                        .Describe("A texture whose alpha stays still while the main one moves")
                        .Field("RefractionStrength", &Emitter::RefractionStrength)
                        .Range(0.0, ParticleMaxRefractionStrength)
                        .Describe("Only with blend_mode Distortion: the bend, as a fraction of the view height")
                )
            );
        case ParticleRendererType::Ribbon:
            return MakeSection(Kind, Name, {Type}, DescribeSpriteAndRibbonLook());
        case ParticleRendererType::Mesh:
            return MakeSection(
                Kind,
                Name,
                {Type},
                std::move(
                    Fields().Field("Mesh", &Emitter::MeshPath).Required().Field("Material", &Emitter::MaterialPath)
                ),
                Emitter{.MeshPath = core::MeshPath("engine://primitives/box")}
            );
    }
    return {};
}

[[nodiscard]] ParticleSection DescribeFlipbook() {
    return MakeSection(
        ParticleSectionKind::RenderOption,
        "flipbook",
        {ParticleRendererType::Sprite},
        std::move(Fields("Plays the texture as a grid of frames")
                      .Field("Columns", &Emitter::FlipbookColumns)
                      .Required()
                      .Range(1.0, ParticleFlipbookMaxSide)
                      .Field("Rows", &Emitter::FlipbookRows)
                      .Required()
                      .Range(1.0, ParticleFlipbookMaxSide)
                      .Field("FramesPerSec", &Emitter::FlipbookFramesPerSec)
                      .AtLeast(0.0)
                      .Describe("0 plays every frame once over the particle's life")
                      .Field("RandomStartFrame", &Emitter::FlipbookRandomStartFrame)),
        Emitter{.FlipbookColumns = 4, .FlipbookRows = 4}
    );
}

[[nodiscard]] ParticleSection DescribeUvDistortion() {
    return MakeSection(
        ParticleSectionKind::RenderOption,
        "uv_distortion",
        {ParticleRendererType::Sprite},
        std::move(Fields("Warps the texture with a noise texture")
                      .Field("Texture", &Emitter::UvDistortion, &ParticleUvDistortion::TexturePath)
                      .Required()
                      .Field("Strength", &Emitter::UvDistortion, &ParticleUvDistortion::Strength)
                      .Required()
                      .Range(0.0, 1.0)
                      .Field("Scroll", &Emitter::UvDistortion, &ParticleUvDistortion::ScrollPerSec)),
        Emitter{
            .UvDistortion = {
                .TexturePath = core::TexturePath("engine://particles/textures/noise_perlin"),
                .Strength = 0.05f,
                .ScrollPerSec = {0.0f, 0.2f},
            }
        }
    );
}

[[nodiscard]] std::vector<ParticleSection> DescribeSections() {
    std::vector<ParticleSection> Sections;
    Sections.push_back(DescribeEmitter());
    Sections.push_back(DescribeSpawn());
    for (const ParticleStartModule Type : core::EnumValues<ParticleStartModule>) {
        Sections.push_back(DescribeModule(Type));
    }
    for (const ParticleUpdateModule Type : core::EnumValues<ParticleUpdateModule>) {
        Sections.push_back(DescribeModule(Type));
    }
    for (const ParticleRendererType Type : core::EnumValues<ParticleRendererType>) {
        Sections.push_back(DescribeRenderer(Type));
    }
    Sections.push_back(DescribeFlipbook());
    Sections.push_back(DescribeUvDistortion());
    return Sections;
}

}  // namespace

bool ParticleSection::AppliesTo(ParticleRendererType Renderer) const {
    return std::ranges::contains(Renderers, Renderer);
}

std::span<const ParticleSection> ListParticleSections() {
    static const std::vector<ParticleSection> Sections = DescribeSections();
    return Sections;
}

const ParticleSection* FindParticleSection(ParticleSectionKind Kind, std::string_view Name) {
    const std::span<const ParticleSection> Sections = ListParticleSections();
    const auto Found = std::ranges::find_if(Sections, [Kind, Name](const ParticleSection& Section) {
        return Section.Kind == Kind && Section.Name == Name;
    });
    return Found != Sections.end() ? &*Found : nullptr;
}

std::vector<ParticleRendererType> ListRenderersWithKey(std::string_view Key) {
    std::vector<ParticleRendererType> Renderers;
    for (const ParticleSection& Section : ListParticleSections()) {
        const bool HasKey = (Section.Kind == ParticleSectionKind::Render && Section.Fields.FindField(Key) != nullptr) ||
            (Section.Kind == ParticleSectionKind::RenderOption && Section.Name == Key);
        if (HasKey) {
            Renderers.insert(Renderers.end(), Section.Renderers.begin(), Section.Renderers.end());
        }
    }
    return Renderers;
}

}  // namespace plana::particles
