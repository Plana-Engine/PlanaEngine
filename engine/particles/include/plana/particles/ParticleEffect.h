#pragma once

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/JsonFileLibrary.h"

namespace plana::particles {

inline constexpr u32 ParticleEffectSchemaVersion = 1;
inline constexpr u32 ParticleCurveMaxKeys = 8;
inline constexpr u32 ParticleEmitterMaxParticles = 65536;
inline constexpr u32 ParticleMeshEmitterMaxParticles = 4096;
inline constexpr u32 ParticleFlipbookMaxSide = 16;

enum class ParticleBlendMode : u8 {
    Additive = 0,
    AlphaBlend = 1,
    Distortion = 2,
};

enum class ParticleRendererType : u8 {
    Sprite = 0,
    Ribbon = 1,
    Mesh = 2,
    Light = 3,
};

enum class ParticleFacing : u8 {
    Camera = 0,
    Effect = 1,
};

enum class ParticleLighting : u8 {
    Unlit = 0,
    Lit = 1,
};

struct ParticleRange {
    f32 Min = 0.0f;
    f32 Max = 0.0f;
};

struct ParticleColorRange {
    core::Vec4 Min{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 Max{1.0f, 1.0f, 1.0f, 1.0f};
};

struct ParticleCurveKey {
    f32 LifeFraction = 0.0f;
    f32 Value = 1.0f;
};

struct ParticleCurve {
    std::vector<ParticleCurveKey> Keys;

    [[nodiscard]] f32 Evaluate(f32 LifeFraction) const noexcept;
};

struct ParticleGradientKey {
    f32 LifeFraction = 0.0f;
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
};

struct ParticleGradient {
    std::vector<ParticleGradientKey> Keys;

    [[nodiscard]] core::Vec4 Evaluate(f32 LifeFraction) const noexcept;
};

// The values below are laid out like an effect file: one struct for each of its objects, with the file's names.
struct ParticleSpawnSettings {
    f32 DelaySec = 0.0f;
    f32 RatePerSec = 0.0f;
    u32 BurstCount = 0;
    f32 BurstIntervalSec = 0.0f;
    f32 DurationSec = 0.0f;

    [[nodiscard]] bool SpawnsOverTime() const noexcept {
        return RatePerSec > 0.0f || BurstIntervalSec > 0.0f;
    }
};

struct ParticleLifetime {
    ParticleRange Sec{.Min = 1.0f, .Max = 1.0f};
};

struct ParticleSpawnSphere {
    f32 RadiusM = 0.0f;
};

struct ParticleSpawnRing {
    f32 RadiusM = 0.0f;
    f32 WidthM = 0.0f;
};

struct ParticleConeVelocity {
    core::Degrees HalfAngleDeg{0.0f};
    core::Degrees InnerHalfAngleDeg{0.0f};
    ParticleRange SpeedMps{};
};

struct ParticleSize {
    ParticleRange M{.Min = 0.1f, .Max = 0.1f};
};

struct ParticleColor {
    ParticleColorRange Color{};
};

struct ParticleRotation {
    ParticleRange AngleDeg{};
    ParticleRange SpeedDegPerSec{};
};

struct ParticleAcceleration {
    core::Vec3 Mps2{0.0f, 0.0f, 0.0f};
};

struct ParticleDrag {
    f32 PerSec = 0.0f;
};

struct ParticleTurbulence {
    f32 StrengthMps2 = 0.0f;
    f32 ScaleM = 0.5f;
};

struct ParticleVortex {
    f32 PullMps2 = 0.0f;
    f32 SwirlMps2 = 0.0f;
    f32 EndRadiusM = 0.0f;
};

struct ParticleSizeOverLife {
    ParticleCurve Scale{};
};

struct ParticleColorOverLife {
    ParticleGradient Color{};
};

struct ParticleDepthCollision {
    bool Enabled = false;
    f32 Bounce = 0.3f;
    f32 Friction = 0.2f;
    f32 LifetimeLoss = 0.0f;
    f32 SurfaceThicknessM = 0.5f;
};

struct ParticleDissolve {
    bool Enabled = false;
    core::TexturePath Texture;
    ParticleCurve Amount{};
    f32 EdgeWidth = 0.0f;
    core::Vec3 EdgeColor{1.0f, 1.0f, 1.0f};
    f32 EdgeNits = 0.0f;
    bool Aligned = false;
};

struct ParticleFlipbook {
    u32 Columns = 1;
    u32 Rows = 1;
    f32 FramesPerSec = 0.0f;
    bool RandomStartFrame = false;
    u32 SkipFrames = 0;
    core::TexturePath MotionTexture;
};

struct ParticleSixWayLight {
    core::TexturePath PositiveTexture;
    core::TexturePath NegativeTexture;
    f32 SelfShadowScale = 1.0f;
    bool ShadesEffect = false;
};

struct ParticleUvDistortion {
    core::TexturePath Texture;
    f32 Strength = 0.0f;
    core::Vec2 Scroll{0.0f, 0.0f};
};

struct ParticleStanding {
    f32 HeightRatio = 0.0f;
};

struct ParticleRender {
    ParticleRendererType Type = ParticleRendererType::Sprite;
    ParticleBlendMode BlendMode = ParticleBlendMode::AlphaBlend;
    ParticleLighting Lighting = ParticleLighting::Unlit;
    f32 EmissiveNits = 0.0f;
    f32 ExposureWeight = 1.0f;
    core::TexturePath Texture;
    ParticleSixWayLight SixWayLight{};
    ParticleFlipbook Flipbook{};
    ParticleStanding Standing{};
    ParticleFacing Facing = ParticleFacing::Camera;
    f32 VelocityStretchSec = 0.0f;
    core::Vec2 UvScroll{0.0f, 0.0f};
    core::TexturePath AlphaMask;
    core::TexturePath EmissionTexture;
    ParticleUvDistortion UvDistortion{};
    f32 RefractionStrength = 0.0f;
    i32 SortPriority = 0;
    core::MeshPath Mesh;
    core::MaterialPath Material;
    f32 IntensityLm = 1000.0f;
    f32 RangeM = 8.0f;
    f32 ForwardOffsetM = 0.0f;
    bool CastShadows = false;
};

struct ParticleEmitterDescription {
    std::string Name;
    u32 MaxParticles = 256;
    bool MovesWithEffect = false;
    ParticleSpawnSettings Spawn{};

    ParticleLifetime Lifetime{};
    ParticleSpawnSphere SpawnSphere{};
    ParticleSpawnRing SpawnRing{};
    ParticleConeVelocity ConeVelocity{};
    ParticleSize Size{};
    ParticleColor Color{};
    ParticleRotation Rotation{};

    ParticleAcceleration Acceleration{};
    ParticleDrag Drag{};
    ParticleTurbulence Turbulence{};
    ParticleVortex Vortex{};
    ParticleSizeOverLife SizeOverLife{};
    ParticleColorOverLife ColorOverLife{};
    ParticleDepthCollision DepthCollision{};
    ParticleDissolve Dissolve{};

    ParticleRender Render{};
};

struct ParticleEffectDescription {
    std::string Path;
    std::vector<ParticleEmitterDescription> Emitters;
    u32 MaxInstances = 16;
    f32 CullDistanceM = 150.0f;
};

// The JSON object an emitter's values sit in: the emitter itself, "Spawn", one module of "Init" or "Update", "Render",
// or an object inside "Render".
enum class ParticleSectionKind : u8 {
    Emitter,
    Spawn,
    Init,
    Update,
    Render,
    RenderOption,
};

// What a section may hold: the file reader, the Editor's rows and the schema an agent reads all come from Fields, which
// describes the struct GetValues finds in an emitter. Name is a module's or a renderer's type, or a render option's
// key.
struct ParticleSection {
    ParticleSectionKind Kind = ParticleSectionKind::Emitter;
    std::string Name;
    std::vector<ParticleRendererType> Renderers;
    core::TypeDescriptor Fields;
    std::function<void*(ParticleEmitterDescription&)> GetValues;
    // The values a section starts with when it is added to an emitter.
    ParticleEmitterDescription Example;

    [[nodiscard]] bool AppliesTo(ParticleRendererType Renderer) const;
    [[nodiscard]] core::Json ReadField(const core::FieldDescriptor& Field, ParticleEmitterDescription Emitter) const;
};

[[nodiscard]] std::span<const ParticleSection> ListParticleSections();
[[nodiscard]] const ParticleSection* FindParticleSection(ParticleSectionKind Kind, std::string_view Name);

[[nodiscard]] core::Result<ParticleEffectDescription> ParseParticleEffect(
    const core::Json& Root,
    std::string_view Path
);

// Such an effect is previewed at night, where an emitter without light of its own cannot be seen.
[[nodiscard]] bool GivesLight(const ParticleEffectDescription& Effect);

struct ParticleEffectFormat {
    using Document = ParticleEffectDescription;
    static constexpr std::string_view Name = "Particle effect";
    [[nodiscard]] static core::Result<Document> Parse(const core::Json& Root, std::string_view Path);
    static void Inspect(const Document& Effect, core::Json& Out);
};

using ParticleEffectLibrary = platform::JsonFileLibrary<ParticleEffectFormat>;

}  // namespace plana::particles
