#pragma once

#include <functional>
#include <map>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

// A particle effect file (`*.particle.json` under a content root's `particles/` folder): named emitters, each a fixed
// list of modules in four stages (spawn, init, update, render), plus named parameters that a play request
// (ParticlePlayRequest) can override; an entity's ParticleEffect uses the file's values. The modules are authoring
// sugar: the loader folds each emitter into one flat ParticleEmitterDescription, so the GPU simulation runs the same
// fixed function for every emitter. The loader (ParticleEffect.cpp) is the reference for keys, module types and
// value forms; a load error names the first bad key.

inline constexpr u32 ParticleEffectSchemaVersion = 1;
// Most keys of one `over_life` curve or `gradient`.
inline constexpr u32 ParticleCurveMaxKeys = 8;
// Largest `max_particles` of one emitter.
inline constexpr u32 ParticleEmitterMaxParticles = 65536;
// Largest `max_particles` of a Mesh emitter (each particle is one mesh instance per submesh).
inline constexpr u32 ParticleMeshEmitterMaxParticles = 4096;
// Most columns (and most rows) of one flipbook texture.
inline constexpr u32 ParticleFlipbookMaxSide = 16;

enum class ParticleBlendMode : u8 {
    // Adds light (sparks, muzzle flashes, glows): order-independent, never darkens.
    Additive = 0,
    // Covers what is behind it (dust, smoke, debris).
    AlphaBlend = 1,
};

// How an emitter's particles are drawn (`render.type`).
enum class ParticleRendererType : u8 {
    // Each particle is a camera-facing quad (textured, flipbook, rotated or stretched along its motion).
    Sprite = 0,
    // The emitter's particles, in spawn order, are the points of one strip facing the camera (trails, swooshes,
    // streamers): its width at each point is the particle's size, its color the particle's color, and a texture
    // runs along it from the newest point (u = 0) to the oldest (u = 1) by life fraction.
    Ribbon = 1,
    // Each particle is an opaque instance of a mesh (debris, shards, shell casings, leaves): lit and shadowed like a
    // StaticMesh by its own material, scaled by the particle's size, tinted by its color (alpha ignored) and tumbling
    // about a random axis of its own by the Rotation module's angle.
    Mesh = 2,
};

enum class ParticleLighting : u8 {
    // Shows only the color (and emitted light): sparks, glows, most stylized effects.
    Unlit = 0,
    // The color is an albedo lit by the sun and sky: dust, smoke, debris.
    Lit = 1,
};

// `DepthCollision` update module: particles bounce off the opaque surfaces the camera sees (the scene depth buffer),
// like Unity VFX Graph's "Collide with Depth Buffer". A particle is a sphere of half its drawn size. Particles off
// screen, or hidden behind a surface by more than SurfaceThicknessM, fly on without colliding.
struct ParticleDepthCollision {
    bool Enabled = false;
    // Fraction of the speed into the surface kept, bounced back out (0 = stops on it, 1 = no loss).
    f32 Bounce = 0.3f;
    // Fraction of the speed along the surface lost at each collision (0 = slides freely, 1 = sticks).
    f32 Friction = 0.2f;
    // Fraction of the particle's lifetime used up by each collision (1 = dies on the first hit).
    f32 LifetimeLoss = 0.0f;
    // How far behind the visible surface a particle still collides: thicker than the fastest particle moves in one
    // frame, thinner than the gaps between objects it should pass behind.
    f32 SurfaceThicknessM = 0.5f;
};

// A value drawn once per particle at spawn, uniformly between Min and Max (equal for a constant).
struct ParticleRange {
    f32 Min = 0.0f;
    f32 Max = 0.0f;
};

struct ParticleColorRange {
    core::Vec4 Min{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 Max{1.0f, 1.0f, 1.0f, 1.0f};
};

struct ParticleCurveKey {
    // Fraction of the particle's lifetime, 0..1.
    f32 LifeFraction = 0.0f;
    f32 Value = 1.0f;
};

// A multiplier over the particle's lifetime: linear between keys, flat before the first and after the last key.
// No keys = 1 everywhere.
struct ParticleCurve {
    std::vector<ParticleCurveKey> Keys;

    [[nodiscard]] f32 Evaluate(f32 LifeFraction) const noexcept;
};

struct ParticleGradientKey {
    f32 LifeFraction = 0.0f;
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
};

// A linear RGBA multiplier over the particle's lifetime, like ParticleCurve. No keys = white.
struct ParticleGradient {
    std::vector<ParticleGradientKey> Keys;

    [[nodiscard]] core::Vec4 Evaluate(f32 LifeFraction) const noexcept;
};

// One emitter folded from its modules. Defaults are what an emitter gets for a module it does not list.
struct ParticleEmitterDescription {
    std::string Name;
    // Live particles of one emitter of one effect instance never exceed this (a new one replaces the oldest).
    u32 MaxParticles = 256;

    // spawn: continuous emission while the effect plays, particles of one burst (at Play and on every Burst), and how
    // long a played effect keeps emitting continuously (an effect on an entity emits while it is enabled).
    f32 SpawnRatePerSec = 0.0f;
    u32 BurstCount = 0;
    f32 DurationSec = 0.0f;
    // While the effect emits, a burst of BurstCount every this many seconds (0 = none): on an entity from the moment
    // it starts emitting; a requested burst (Play, Burst) restarts the interval.
    f32 BurstIntervalSec = 0.0f;

    // init
    ParticleRange LifetimeSec{.Min = 1.0f, .Max = 1.0f};
    f32 SpawnSphereRadiusM = 0.0f;
    // Directions inside this half-angle around the effect's forward (180 = every direction), at SpeedMps.
    core::Degrees ConeAngleDeg{0.0f};
    ParticleRange SpeedMps{.Min = 0.0f, .Max = 0.0f};
    ParticleRange SizeM{.Min = 0.1f, .Max = 0.1f};
    ParticleColorRange Color{};
    // Sprite rotation in its plane at spawn (degrees) and its turn rate (degrees per second, sign = direction).
    ParticleRange RotationDeg{.Min = 0.0f, .Max = 0.0f};
    ParticleRange RotationSpeedDegPerSec{.Min = 0.0f, .Max = 0.0f};

    // update
    core::Vec3 AccelerationMps2{0.0f, 0.0f, 0.0f};
    // Velocity loses this fraction per second (exponential air drag).
    f32 DragPerSec = 0.0f;
    // Multiply the size and color drawn at spawn.
    ParticleCurve SizeOverLife{};
    ParticleGradient ColorOverLife{};
    ParticleDepthCollision DepthCollision{};

    // render (Sprite, Ribbon or Mesh; the flipbook and velocity stretch are Sprite only; blend mode, lighting,
    // emitted light, texture and sort priority are Sprite and Ribbon only)
    ParticleRendererType Renderer = ParticleRendererType::Sprite;
    ParticleBlendMode BlendMode = ParticleBlendMode::AlphaBlend;
    ParticleLighting Lighting = ParticleLighting::Unlit;
    // Light the particle emits: its color times this luminance (sunny day exposure needs ~100000 to glow).
    f32 EmissiveNits = 0.0f;
    // Cooked texture key (`engine://particles/textures/smoke_puff`); empty = a soft round dot. Its rgb multiplies the
    // color and its alpha the opacity.
    std::string TexturePath;
    // The texture is a grid of FlipbookColumns x FlipbookRows frames, left to right then top to bottom.
    u32 FlipbookColumns = 1;
    u32 FlipbookRows = 1;
    // Frames per second, looping; 0 = the frames play once over the particle's lifetime.
    f32 FlipbookFramesPerSec = 0.0f;
    // Each particle starts at a random frame (looping fire, smoke variants).
    bool FlipbookRandomStartFrame = false;
    // > 0: the sprite stretches along its motion by speed x this many seconds (sparks, rain), and does not rotate.
    f32 VelocityStretchSec = 0.0f;
    // Higher draws later (over lower), whatever the distance; transparent surfaces are 0.
    i32 SortPriority = 0;
    // Mesh only: the mesh key (`engine://primitives/box`, `engine://models/pbr_test_kit/mesh_0`) and an optional
    // material key that replaces the mesh's own materials.
    std::string MeshPath;
    std::string MaterialPath;
};

// A named value of the effect: a number (`Size` 1) or a linear RGBA color (`Size` 4, in `Value`).
struct ParticleParameterValue {
    core::Vec4 Value{0.0f, 0.0f, 0.0f, 0.0f};
    u32 Size = 1;
};

struct ParticleParameterOverride {
    std::string Name;
    ParticleParameterValue Value{};
};

struct ParticleEffectDescription {
    std::string Path;
    std::map<std::string, ParticleParameterValue, std::less<>> Parameters;
    std::vector<ParticleEmitterDescription> Emitters;

    // Where the file says `{"parameter": name}`: writes the parameter's value into an emitter.
    struct ParameterBinding {
        std::string Parameter;
        usize EmitterIndex = 0;
        std::function<void(ParticleEmitterDescription&, const ParticleParameterValue&)> Apply;
    };
    std::vector<ParameterBinding> Bindings;

    // The emitters with every parameter set (an override where one names the parameter, else the file's default).
    // Overrides naming no parameter of the effect are reported in OutUnknown.
    [[nodiscard]] std::vector<ParticleEmitterDescription> ResolveEmitters(
        std::span<const ParticleParameterOverride> Overrides,
        std::vector<std::string>* OutUnknown = nullptr
    ) const;
};

// Parses a `.particle.json` document. On failure OutError names the JSON path of the first problem
// (`emitters[1].init[0].type: unknown module 'Spin' (known: ...)`).
[[nodiscard]] bool ParseParticleEffect(
    const nlohmann::json& Root,
    std::string_view Path,
    ParticleEffectDescription& OutEffect,
    std::string& OutError
);

// Loaded effect files by logical path (`game://particles/muzzle_flash.particle.json`). Files load on first use from
// the virtual file system; a file that fails to load is remembered with its error (and retried only when reloaded).
class ParticleEffectLibrary {
public:
    void SetFileSystem(const platform::VirtualFileSystem* InFiles) noexcept {
        Files = InFiles;
    }

    // The effect at Path, loading it on first use. Null when the file is missing or invalid (logged once).
    [[nodiscard]] std::shared_ptr<const ParticleEffectDescription> Get(std::string_view Path);
    // Replaces (or adds) the effect at Path from a parsed document: hot reload and tests. On failure the previous
    // effect stays.
    [[nodiscard]] bool LoadFromJson(std::string_view Path, const nlohmann::json& Root, std::string& OutError);
    [[nodiscard]] bool Contains(std::string_view Path) const;
    // Paths read from files since the last call (the runtime watches them for hot reload).
    [[nodiscard]] std::vector<std::string> TakeNewlyReadPaths();
    void Clear();
    [[nodiscard]] nlohmann::json Inspect() const;

private:
    struct Entry {
        std::shared_ptr<const ParticleEffectDescription> Effect;
        std::string Error;
    };
    std::map<std::string, Entry, std::less<>> Entries;
    std::vector<std::string> NewlyReadPaths;
    const platform::VirtualFileSystem* Files = nullptr;
};

}  // namespace plana::world
