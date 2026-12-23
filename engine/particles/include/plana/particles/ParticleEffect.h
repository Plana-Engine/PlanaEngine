#pragma once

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
};

enum class ParticleLighting : u8 {
    Unlit = 0,
    Lit = 1,
};

struct ParticleDepthCollision {
    bool Enabled = false;
    f32 Bounce = 0.3f;
    f32 Friction = 0.2f;
    f32 LifetimeLoss = 0.0f;
    f32 SurfaceThicknessM = 0.5f;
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

struct ParticleDissolve {
    bool Enabled = false;
    core::TexturePath TexturePath;
    ParticleCurve Amount{};
    f32 EdgeWidth = 0.0f;
    core::Vec3 EdgeColor{1.0f, 1.0f, 1.0f};
    f32 EdgeNits = 0.0f;
};

struct ParticleUvDistortion {
    core::TexturePath TexturePath;
    f32 Strength = 0.0f;
    core::Vec2 ScrollPerSec{0.0f, 0.0f};
};

struct ParticleEmitterDescription {
    std::string Name;
    u32 MaxParticles = 256;

    f32 SpawnRatePerSec = 0.0f;
    u32 BurstCount = 0;
    f32 DurationSec = 0.0f;
    f32 BurstIntervalSec = 0.0f;

    ParticleRange LifetimeSec{.Min = 1.0f, .Max = 1.0f};
    f32 SpawnSphereRadiusM = 0.0f;
    core::Degrees ConeAngleDeg{0.0f};
    ParticleRange SpeedMps{.Min = 0.0f, .Max = 0.0f};
    ParticleRange SizeM{.Min = 0.1f, .Max = 0.1f};
    ParticleColorRange Color{};
    ParticleRange RotationDeg{.Min = 0.0f, .Max = 0.0f};
    ParticleRange RotationSpeedDegPerSec{.Min = 0.0f, .Max = 0.0f};

    core::Vec3 AccelerationMps2{0.0f, 0.0f, 0.0f};
    f32 DragPerSec = 0.0f;
    ParticleCurve SizeOverLife{};
    ParticleGradient ColorOverLife{};
    ParticleDepthCollision DepthCollision{};
    ParticleDissolve Dissolve{};

    ParticleRendererType Renderer = ParticleRendererType::Sprite;
    ParticleBlendMode BlendMode = ParticleBlendMode::AlphaBlend;
    ParticleLighting Lighting = ParticleLighting::Unlit;
    f32 EmissiveNits = 0.0f;
    core::TexturePath TexturePath;
    u32 FlipbookColumns = 1;
    u32 FlipbookRows = 1;
    f32 FlipbookFramesPerSec = 0.0f;
    bool FlipbookRandomStartFrame = false;
    f32 VelocityStretchSec = 0.0f;
    core::Vec2 UvScrollPerSec{0.0f, 0.0f};
    core::TexturePath AlphaMaskPath;
    ParticleUvDistortion UvDistortion{};
    f32 RefractionStrength = 0.0f;
    i32 SortPriority = 0;
    core::MeshPath MeshPath;
    core::MaterialPath MaterialPath;
};

struct ParticleEffectDescription {
    std::string Path;
    std::vector<ParticleEmitterDescription> Emitters;
    u32 MaxInstances = 16;
    f32 CullDistanceM = 150.0f;
};

// The JSON object an emitter's values sit in: the emitter itself, "spawn", one module of "init" or "update", "render",
// or an object inside "render".
enum class ParticleSectionKind : u8 {
    Emitter,
    Spawn,
    Init,
    Update,
    Render,
    RenderOption,
};

// What a section may hold: the file reader, the Editor's rows and the schema an agent reads all come from Fields, which
// describes members of ParticleEmitterDescription. Name is a module's or a renderer's type, or a render option's key.
struct ParticleSection {
    ParticleSectionKind Kind = ParticleSectionKind::Emitter;
    std::string Name;
    std::vector<ParticleRendererType> Renderers;
    core::TypeDescriptor Fields;
    // The values a section starts with when it is added to an emitter.
    ParticleEmitterDescription Example;

    [[nodiscard]] bool AppliesTo(ParticleRendererType Renderer) const;
};

[[nodiscard]] std::span<const ParticleSection> ListParticleSections();
[[nodiscard]] const ParticleSection* FindParticleSection(ParticleSectionKind Kind, std::string_view Name);

[[nodiscard]] core::Result<ParticleEffectDescription> ParseParticleEffect(
    const core::Json& Root,
    std::string_view Path
);

struct ParticleEffectFormat {
    using Document = ParticleEffectDescription;
    static constexpr std::string_view Name = "Particle effect";
    [[nodiscard]] static core::Result<Document> Parse(const core::Json& Root, std::string_view Path);
    static void Inspect(const Document& Effect, core::Json& Out);
};

using ParticleEffectLibrary = platform::JsonFileLibrary<ParticleEffectFormat>;

}  // namespace plana::particles
