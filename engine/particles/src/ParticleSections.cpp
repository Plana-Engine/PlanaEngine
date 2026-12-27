#include "ParticleSections.h"

#include <algorithm>
#include <functional>
#include <string>
#include <utility>

#include "ParticleFieldCodecs.h"
#include "plana/core/EngineAssets.h"
#include "plana/core/EnumNames.h"

namespace plana::particles {

namespace {

using Emitter = ParticleEmitterDescription;

const std::vector<ParticleRendererType> AnyRenderer = {
    ParticleRendererType::Sprite,
    ParticleRendererType::Ribbon,
    ParticleRendererType::Mesh,
    ParticleRendererType::Light,
};

// A Light stays at the effect, so nothing moves or sizes it.
const std::vector<ParticleRendererType> MovingRenderers = {
    ParticleRendererType::Sprite,
    ParticleRendererType::Ribbon,
    ParticleRendererType::Mesh,
};

// GetValues finds the section's struct in an emitter: a member of Emitter, or a function.
template <typename ValuesType, typename GetValuesType>
[[nodiscard]] ParticleSection MakeSection(
    ParticleSectionKind Kind,
    std::string_view Name,
    std::string_view Description,
    const std::vector<ParticleRendererType>& Renderers,
    GetValuesType GetValues,
    core::TypeBuilder<ValuesType>&& Described,
    const Emitter& Example = {}
) {
    ParticleSection Section{
        .Kind = Kind,
        .Name = std::string(Name),
        .Renderers = Renderers,
        .Fields = Described.Build(),
        .GetValues = [GetValues](Emitter& Owner) -> void* {
            ValuesType& Values = std::invoke(GetValues, Owner);
            return &Values;
        },
        .Example = Example,
    };
    Section.Fields.Name = Section.Name;
    Section.Fields.Description = std::string(Description);
    return Section;
}

[[nodiscard]] ParticleSection DescribeEmitter() {
    return MakeSection(
        ParticleSectionKind::Emitter,
        {},
        "One stream of particles that share a look; an effect plays all of its emitters together",
        AnyRenderer,
        std::identity{},
        std::move(
            core::TypeBuilder<Emitter>()
                .Field("MaxParticles", &Emitter::MaxParticles)
                .Range(1.0, ParticleEmitterMaxParticles)
                .Describe("Most particles alive at a time; more are not spawned")
                .Field("MovesWithEffect", &Emitter::MovesWithEffect)
                .Describe("Living particles are carried along when the effect moves")
        )
    );
}

[[nodiscard]] ParticleSection DescribeSpawn() {
    return MakeSection(
        ParticleSectionKind::Spawn,
        {},
        "When particles appear and how many",
        AnyRenderer,
        &Emitter::Spawn,
        std::move(
            core::TypeBuilder<ParticleSpawnSettings>()
                .Field("DelaySec", &ParticleSpawnSettings::DelaySec)
                .AtLeast(0.0)
                .Describe("Seconds after the effect starts, or after a burst request, before this emitter spawns")
                .Field("RatePerSec", &ParticleSpawnSettings::RatePerSec)
                .AtLeast(0.0)
                .Describe("Particles spawned each second while the effect emits")
                .Field("BurstCount", &ParticleSpawnSettings::BurstCount)
                .Describe("Particles spawned at once when a Once effect starts, and at each burst interval")
                .Field("BurstIntervalSec", &ParticleSpawnSettings::BurstIntervalSec)
                .AtLeast(0.0)
                .Describe("Seconds between repeated bursts; 0 does not repeat")
                .Field("DurationSec", &ParticleSpawnSettings::DurationSec)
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
                "How long each particle lives",
                AnyRenderer,
                &Emitter::Lifetime,
                std::move(
                    core::TypeBuilder<ParticleLifetime>()
                        .Field("Sec", &ParticleLifetime::Sec)
                        .Required()
                        .Describe("Seconds a particle lives")
                )
            );
        case ParticleStartModule::SpawnSphere:
            return MakeSection(
                Kind,
                Name,
                "Starts particles inside a sphere instead of at one point",
                MovingRenderers,
                &Emitter::SpawnSphere,
                std::move(
                    core::TypeBuilder<ParticleSpawnSphere>()
                        .Field("RadiusM", &ParticleSpawnSphere::RadiusM)
                        .Required()
                        .Describe("Particles start anywhere inside this sphere, in meters")
                ),
                Emitter{.SpawnSphere = {.RadiusM = 0.2f}}
            );
        case ParticleStartModule::SpawnRing:
            return MakeSection(
                Kind,
                Name,
                "Starts particles on a ring around the effect's forward",
                MovingRenderers,
                &Emitter::SpawnRing,
                std::move(
                    core::TypeBuilder<ParticleSpawnRing>()
                        .Field("RadiusM", &ParticleSpawnRing::RadiusM)
                        .Required()
                        .AtLeast(0.0)
                        .Describe("Outer radius in meters")
                        .Field("WidthM", &ParticleSpawnRing::WidthM)
                        .AtLeast(0.0)
                        .Describe("How far inward from the radius particles may start; the radius itself fills a disc")
                ),
                Emitter{.SpawnRing = {.RadiusM = 0.5f}}
            );
        case ParticleStartModule::ConeVelocity:
            return MakeSection(
                Kind,
                Name,
                "Throws particles out in a cone, such as sparks or a fountain",
                MovingRenderers,
                &Emitter::ConeVelocity,
                std::move(
                    core::TypeBuilder<ParticleConeVelocity>()
                        .Field("HalfAngleDeg", &ParticleConeVelocity::HalfAngleDeg)
                        .Required()
                        .Range(0.0, 180.0)
                        .Describe("How far from the effect's forward a particle may start; 180 is every way")
                        .Field("InnerHalfAngleDeg", &ParticleConeVelocity::InnerHalfAngleDeg)
                        .Range(0.0, 180.0)
                        .Describe(
                            "No particle starts closer to forward than this; near half_angle_deg it makes a flat ring"
                        )
                        .Field("SpeedMps", &ParticleConeVelocity::SpeedMps)
                        .Required()
                        .Describe("Starting speed in meters per second")
                ),
                Emitter{.ConeVelocity = {.HalfAngleDeg = core::Degrees{20.0f}, .SpeedMps = {.Min = 0.5f, .Max = 1.0f}}}
            );
        case ParticleStartModule::Size:
            return MakeSection(
                Kind,
                Name,
                "How big each particle starts",
                MovingRenderers,
                &Emitter::Size,
                std::move(
                    core::TypeBuilder<ParticleSize>()
                        .Field("M", &ParticleSize::M)
                        .Required()
                        .Describe("Starting size in meters")
                )
            );
        case ParticleStartModule::Color:
            return MakeSection(
                Kind,
                Name,
                "The color each particle starts with",
                AnyRenderer,
                &Emitter::Color,
                std::move(
                    core::TypeBuilder<ParticleColor>()
                        .Field("Color", &ParticleColor::Color)
                        .LinearColor()
                        .Required()
                        .Describe("Starting linear RGBA color")
                )
            );
        case ParticleStartModule::Rotation:
            return MakeSection(
                Kind,
                Name,
                "Starts particles turned, and keeps them turning",
                {ParticleRendererType::Sprite, ParticleRendererType::Mesh},
                &Emitter::Rotation,
                std::move(
                    core::TypeBuilder<ParticleRotation>()
                        .Field("AngleDeg", &ParticleRotation::AngleDeg)
                        .Required()
                        .Describe("Starting turn in degrees")
                        .Field("SpeedDegPerSec", &ParticleRotation::SpeedDegPerSec)
                        .Required()
                        .Describe("Turning speed in degrees per second")
                ),
                Emitter{.Rotation = {.AngleDeg = {.Min = 0.0f, .Max = 360.0f}}}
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
                "Pushes particles steadily one way, such as gravity, wind or rising smoke",
                MovingRenderers,
                &Emitter::Acceleration,
                std::move(
                    core::TypeBuilder<ParticleAcceleration>()
                        .Field("Mps2", &ParticleAcceleration::Mps2)
                        .Required()
                        .Describe("World acceleration in m/s^2; gravity is [0, -9.81, 0]")
                ),
                Emitter{.Acceleration = {.Mps2 = {0.0f, -9.81f, 0.0f}}}
            );
        case ParticleUpdateModule::Drag:
            return MakeSection(
                Kind,
                Name,
                "Slows particles down, as air does",
                MovingRenderers,
                &Emitter::Drag,
                std::move(
                    core::TypeBuilder<ParticleDrag>()
                        .Field("PerSec", &ParticleDrag::PerSec)
                        .Required()
                        .AtLeast(0.0)
                        .Describe("How fast the speed dies away: each second leaves exp(-this) of it (1 leaves 37 %)")
                ),
                Emitter{.Drag = {.PerSec = 1.0f}}
            );
        case ParticleUpdateModule::Turbulence:
            return MakeSection(
                Kind,
                Name,
                "Swirls particles like moving air does; add Drag to hold it",
                MovingRenderers,
                &Emitter::Turbulence,
                std::move(
                    core::TypeBuilder<ParticleTurbulence>()
                        .Field("StrengthMps2", &ParticleTurbulence::StrengthMps2)
                        .Required()
                        .AtLeast(0.0)
                        .Describe("How hard the air pushes, in m/s^2")
                        .Field("ScaleM", &ParticleTurbulence::ScaleM)
                        .Required()
                        .AtLeast(0.01)
                        .Describe("Size of a swirl in meters")
                ),
                Emitter{.Turbulence = {.StrengthMps2 = 2.0f, .ScaleM = 0.5f}}
            );
        case ParticleUpdateModule::Vortex:
            return MakeSection(
                Kind,
                Name,
                "Draws particles to the effect's position, turning around its forward; add Drag to keep them from "
                "flying past",
                MovingRenderers,
                &Emitter::Vortex,
                std::move(
                    core::TypeBuilder<ParticleVortex>()
                        .Field("PullMps2", &ParticleVortex::PullMps2)
                        .Required()
                        .Describe("How hard the effect's position pulls, in m/s^2; negative pushes away")
                        .Field("SwirlMps2", &ParticleVortex::SwirlMps2)
                        .Describe("How hard particles are turned around the effect's forward, in m/s^2")
                        .Field("EndRadiusM", &ParticleVortex::EndRadiusM)
                        .AtLeast(0.0)
                        .Describe("Particles this close to the effect's position end")
                ),
                Emitter{.Vortex = {.PullMps2 = 10.0f, .SwirlMps2 = 5.0f}}
            );
        case ParticleUpdateModule::SizeOverLife:
            return MakeSection(
                Kind,
                Name,
                "Grows or shrinks particles as they age",
                MovingRenderers,
                &Emitter::SizeOverLife,
                std::move(
                    core::TypeBuilder<ParticleSizeOverLife>()
                        .Field("Scale", &ParticleSizeOverLife::Scale)
                        .Required()
                        .Describe("Multiplies the starting size")
                ),
                Emitter{.SizeOverLife = {.Scale = MakeRamp(1.0f, 0.0f)}}
            );
        case ParticleUpdateModule::ColorOverLife:
            return MakeSection(
                Kind,
                Name,
                "Changes color as particles age, such as a fade out",
                AnyRenderer,
                &Emitter::ColorOverLife,
                std::move(
                    core::TypeBuilder<ParticleColorOverLife>()
                        .Field("Color", &ParticleColorOverLife::Color)
                        .LinearColor()
                        .Required()
                        .Describe("Multiplies the starting linear RGBA color")
                ),
                Emitter{
                    .ColorOverLife = {
                        .Color = {.Keys = {{}, {.LifeFraction = 1.0f, .Color = {1.0f, 1.0f, 1.0f, 0.0f}}}},
                    }
                }
            );
        case ParticleUpdateModule::DepthCollision:
            return MakeSection(
                Kind,
                Name,
                "Bounces particles off what the camera sees",
                {ParticleRendererType::Sprite, ParticleRendererType::Ribbon},
                &Emitter::DepthCollision,
                std::move(
                    core::TypeBuilder<ParticleDepthCollision>()
                        .Field("Bounce", &ParticleDepthCollision::Bounce)
                        .Required()
                        .Range(0.0, 1.0)
                        .Field("Friction", &ParticleDepthCollision::Friction)
                        .Required()
                        .Range(0.0, 1.0)
                        .Field("LifetimeLoss", &ParticleDepthCollision::LifetimeLoss)
                        .Required()
                        .Range(0.0, 1.0)
                        .Describe("Share of the lifetime a hit takes away")
                        .Field("SurfaceThicknessM", &ParticleDepthCollision::SurfaceThicknessM)
                        .Required()
                        .AtLeast(0.001)
                        .Describe("How deep behind a surface still counts as a hit, in meters")
                )
            );
        case ParticleUpdateModule::Dissolve:
            return MakeSection(
                Kind,
                Name,
                "Eats the sprite away along a noise texture; with six_way_light it tears the thin edges first",
                {ParticleRendererType::Sprite},
                &Emitter::Dissolve,
                std::move(
                    core::TypeBuilder<ParticleDissolve>()
                        .Field("Texture", &ParticleDissolve::Texture)
                        .Required()
                        .Field("Amount", &ParticleDissolve::Amount)
                        .Required()
                        .Describe("0 is whole, 1 is gone")
                        .Field("EdgeWidth", &ParticleDissolve::EdgeWidth)
                        .Range(0.0, 1.0)
                        .Describe("Glowing edge; not drawn with six_way_light")
                        .Field("EdgeColor", &ParticleDissolve::EdgeColor)
                        .LinearColor()
                        .Field("EdgeNits", &ParticleDissolve::EdgeNits)
                        .AtLeast(0.0)
                        .Field("Aligned", &ParticleDissolve::Aligned)
                        .Describe(
                            "Lay the texture exactly over the sprite, so it can draw a pattern in order; off shifts it "
                            "per particle"
                        )
                ),
                Emitter{
                    .Dissolve = {
                        .Texture = core::TexturePath(core::DefaultNoiseTexture),
                        .Amount = MakeRamp(0.0f, 1.0f),
                    }
                }
            );
    }
    return {};
}

[[nodiscard]] core::TypeBuilder<ParticleRender> DescribeSpriteAndRibbonLook() {
    core::TypeBuilder<ParticleRender> Look;
    Look.Field("BlendMode", &ParticleRender::BlendMode)
        .Field("Lighting", &ParticleRender::Lighting)
        .Field("EmissiveNits", &ParticleRender::EmissiveNits)
        .AtLeast(0.0)
        .Describe("Light the particle gives off, in nits")
        .Field("ExposureWeight", &ParticleRender::ExposureWeight)
        .Range(0.0, 1.0)
        .Describe(
            "How much the camera's exposure changes the glow: 1 is real light, white at night; lower keeps a fire's "
            "colors at night, with emissive_nits set for a sunny day"
        )
        .Field("Texture", &ParticleRender::Texture)
        .Field("SortPriority", &ParticleRender::SortPriority)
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
                "Draws each particle as a flat picture that faces the camera, such as smoke, fire or sparks",
                {Type},
                &Emitter::Render,
                std::move(
                    DescribeSpriteAndRibbonLook()
                        .Field("Facing", &ParticleRender::Facing)
                        .Field("VelocityStretchSec", &ParticleRender::VelocityStretchSec)
                        .AtLeast(0.0)
                        .Describe("Stretches the sprite along its path by the distance moved in this time")
                        .Field("UvScroll", &ParticleRender::UvScroll)
                        .Describe("Texture widths moved each second; needs a texture without a flipbook")
                        .Field("AlphaMask", &ParticleRender::AlphaMask)
                        .Describe("A texture whose alpha stays still while the main one moves")
                        .Field("EmissionTexture", &ParticleRender::EmissionTexture)
                        .Describe(
                            "The parts of the texture that glow, on the same frames: emissive_nits lights only these"
                        )
                        .Field("RefractionStrength", &ParticleRender::RefractionStrength)
                        .Range(0.0, ParticleMaxRefractionStrength)
                        .Describe("Only with blend_mode Distortion: the bend, as a fraction of the view height")
                )
            );
        case ParticleRendererType::Ribbon:
            return MakeSection(
                Kind,
                Name,
                "Joins the emitter's particles into one band in spawn order: a trail behind a moving thing, such as a "
                "ball, sword or bullet. An emitter that jumps to a new place draws the band across the gap",
                {Type},
                &Emitter::Render,
                DescribeSpriteAndRibbonLook()
            );
        case ParticleRendererType::Mesh:
            return MakeSection(
                Kind,
                Name,
                "Draws each particle as a 3D model, such as debris",
                {Type},
                &Emitter::Render,
                std::move(
                    core::TypeBuilder<ParticleRender>()
                        .Field("Mesh", &ParticleRender::Mesh)
                        .Required()
                        .Field("Material", &ParticleRender::Material)
                ),
                Emitter{
                    .Render = {.Type = ParticleRendererType::Mesh, .Mesh = core::MeshPath("engine://primitives/box")}
                }
            );
        case ParticleRendererType::Light:
            return MakeSection(
                Kind,
                Name,
                "One point light at the effect for its newest particle: Color and ColorOverLife color and dim it",
                {Type},
                &Emitter::Render,
                std::move(
                    core::TypeBuilder<ParticleRender>()
                        .Field("IntensityLm", &ParticleRender::IntensityLm)
                        .Required()
                        .AtLeast(0.0)
                        .Describe("Light in lumens before the color dims it")
                        .Field("ExposureWeight", &ParticleRender::ExposureWeight)
                        .Range(0.0, 1.0)
                        .Describe(
                            "How much the camera's exposure changes the light: 1 is real light; lower dims it at "
                            "night, with intensity_lm set for a sunny day"
                        )
                        .Field("RangeM", &ParticleRender::RangeM)
                        .Required()
                        .AtLeast(0.01)
                        .Describe("How far it reaches, in meters")
                        .Field("ForwardOffsetM", &ParticleRender::ForwardOffsetM)
                        .Describe("How far along the effect's forward it stands, in meters")
                        .Field("CastShadows", &ParticleRender::CastShadows)
                ),
                Emitter{.Render = {.Type = ParticleRendererType::Light}}
            );
    }
    return {};
}

[[nodiscard]] ParticleSection DescribeFlipbook() {
    return MakeSection(
        ParticleSectionKind::RenderOption,
        "flipbook",
        "Plays the texture as a grid of frames",
        {ParticleRendererType::Sprite},
        [](Emitter& Owner) -> ParticleFlipbook& {
            return Owner.Render.Flipbook;
        },
        std::move(
            core::TypeBuilder<ParticleFlipbook>()
                .Field("Columns", &ParticleFlipbook::Columns)
                .Required()
                .Range(1.0, ParticleFlipbookMaxSide)
                .Field("Rows", &ParticleFlipbook::Rows)
                .Required()
                .Range(1.0, ParticleFlipbookMaxSide)
                .Field("FramesPerSec", &ParticleFlipbook::FramesPerSec)
                .AtLeast(0.0)
                .Describe("0 plays every frame once over the particle's life")
                .Field("RandomStartFrame", &ParticleFlipbook::RandomStartFrame)
                .Field("SkipFrames", &ParticleFlipbook::SkipFrames)
                .Describe("Leaves out this many frames at the start of the grid")
                .Field("MotionTexture", &ParticleFlipbook::MotionTexture)
                .Describe(
                    "Same grid of frames; linear red and green say how far right and down the picture moves by the "
                    "next frame, 0 to 1 for -0.1 to 0.1 of a frame, so frames flow into each other instead of fading"
                )
        ),
        Emitter{.Render = {.Flipbook = {.Columns = 4, .Rows = 4}}}
    );
}

[[nodiscard]] ParticleSection DescribeSixWayLight() {
    return MakeSection(
        ParticleSectionKind::RenderOption,
        "six_way_light",
        "Lights the sprite as a volume, for smoke and clouds: two textures baked with light from six sides take the "
        "place of \"texture\" and \"lighting\"",
        {ParticleRendererType::Sprite},
        [](Emitter& Owner) -> ParticleSixWayLight& {
            return Owner.Render.SixWayLight;
        },
        std::move(
            core::TypeBuilder<ParticleSixWayLight>()
                .Field("PositiveTexture", &ParticleSixWayLight::PositiveTexture)
                .Required()
                .Describe(
                    "Red, green, blue: light from the right, from above, from the viewer; alpha: opacity, which the "
                    "particle's alpha lowers by thinning the smoke"
                )
                .Field("NegativeTexture", &ParticleSixWayLight::NegativeTexture)
                .Required()
                .Describe("Red, green, blue: light from the left, from below, from behind")
                .Field("SelfShadowScale", &ParticleSixWayLight::SelfShadowScale)
                .AtLeast(0.0)
                .Describe("How much the emitter's particles shade each other; 0 is not at all")
                .Field("ShadesEffect", &ParticleSixWayLight::ShadesEffect)
                .Describe("The particles also shade the smoke of the effect's other emitters")
        ),
        Emitter{
            .Render = {
                .SixWayLight = {
                    .PositiveTexture = core::TexturePath(core::DefaultParticleTexture),
                    .NegativeTexture = core::TexturePath(core::DefaultParticleTexture),
                },
            }
        }
    );
}

[[nodiscard]] ParticleSection DescribeStanding() {
    return MakeSection(
        ParticleSectionKind::RenderOption,
        "standing",
        "Stands the sprite on its particle like a flame: its foot stays there, it points where the particle moves (up "
        "at rest) and turns to the camera around that direction only",
        {ParticleRendererType::Sprite},
        [](Emitter& Owner) -> ParticleStanding& {
            return Owner.Render.Standing;
        },
        std::move(
            core::TypeBuilder<ParticleStanding>()
                .Field("HeightRatio", &ParticleStanding::HeightRatio)
                .Required()
                .AtLeast(0.01)
                .Describe("Height as a multiple of the size, which is the width")
        ),
        Emitter{.Render = {.Standing = {.HeightRatio = 2.0f}}}
    );
}

[[nodiscard]] ParticleSection DescribeUvDistortion() {
    return MakeSection(
        ParticleSectionKind::RenderOption,
        "uv_distortion",
        "Warps the texture with a noise texture",
        {ParticleRendererType::Sprite},
        [](Emitter& Owner) -> ParticleUvDistortion& {
            return Owner.Render.UvDistortion;
        },
        std::move(
            core::TypeBuilder<ParticleUvDistortion>()
                .Field("Texture", &ParticleUvDistortion::Texture)
                .Required()
                .Field("Strength", &ParticleUvDistortion::Strength)
                .Required()
                .Range(0.0, 1.0)
                .Field("Scroll", &ParticleUvDistortion::Scroll)
        ),
        Emitter{
            .Render = {
                .UvDistortion = {
                    .Texture = core::TexturePath(core::DefaultNoiseTexture),
                    .Strength = 0.05f,
                    .Scroll = {0.0f, 0.2f},
                },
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
    Sections.push_back(DescribeSixWayLight());
    Sections.push_back(DescribeStanding());
    Sections.push_back(DescribeUvDistortion());
    return Sections;
}

}  // namespace

bool ParticleSection::AppliesTo(ParticleRendererType Renderer) const {
    return std::ranges::contains(Renderers, Renderer);
}

core::Json ParticleSection::ReadField(const core::FieldDescriptor& Field, ParticleEmitterDescription Emitter) const {
    return Field.ReadJson(GetValues(Emitter), core::FieldFilter::All);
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
