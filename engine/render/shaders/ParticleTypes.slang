// GPU records shared by ParticleSimulate.slang (writes) and Particles.slang (draws); RendererGpuTypes.h mirrors them.

struct GpuParticleEmitter {
    float4 AnchorAndDrag;           // xyz = slot anchor relative to the camera, w = drag per second
    float4 SpawnOffsetAndRadius;    // xyz = spawn origin relative to the anchor, w = spawn sphere radius (m)
    float4 AxisAndConeAngle;        // xyz = unit emission axis, w = cone half-angle (radians)
    float4 SpeedAndLifetime;        // speed min/max (m/s), lifetime min/max (s)
    float4 SizeAndEmissive;         // size min/max (m), pre-exposed emissive scale, velocity stretch (s)
    float4 ColorMin;
    float4 ColorMax;
    float4 Acceleration;            // xyz = m/s^2
    uint4 Slots;                    // slot offset, capacity, first spawn slot, spawn count
    uint4 Keys;                     // spawn seed, size key count, color key count, ParticleFlag* bits
    float4 SizeKeys[4];             // (life fraction, scale) pairs, two per float4
    float4 ColorKeyLifeFractions[2];
    float4 ColorKeys[8];
    float4 Rotation;                // angle min/max (radians), turn rate min/max (radians per second)
    float4 Flipbook;                // x = frames per second (0 = once over the lifetime), y = 1 for a random start
    uint4 Texture;                  // bindless texture (0xFFFFFFFF = round dot), flipbook columns, rows, draw run
    float4 PreviousSpawnOffset;     // xyz = spawn origin of the last spawning frame relative to the anchor
    float4 DepthCollision;          // bounce, friction, lifetime loss, surface thickness (m); thickness 0 = off
    uint4 MeshInstances;            // mesh emitter: first instance, instances per particle (0 = none drawn)
    uint4 Masks;                    // bindless dissolve mask, UV distortion mask, dissolve key count, alpha mask
                                    // (0xFFFFFFFF = none)
    float4 DissolveKeys[4];         // (life fraction, amount) pairs, two per float4
    float4 DissolveEdge;            // rgb = pre-exposed edge radiance, w = edge width (mask units)
    float4 UvMotion;                // xy = texture scroll (UV per second), zw = distortion mask scroll
    float4 Distortion;              // x = UV distortion strength (UV units), y = refraction strength (view heights)
};

struct GpuParticle {
    float4 PositionAndSize;    // camera-relative center, diameter in meters
    float4 RadianceAndOpacity; // pre-exposed radiance (emitted and reflected light), a = opacity
    float4 StretchAndRotation; // xyz = camera-relative motion over the stretch time (0 = facing), w = angle (radians)
    uint4 Sprite;              // bindless texture (0xFFFFFFFF = round dot), columns | rows << 16, frame, flag bits
    float4 Material;           // dissolve amount, age (s), random [0, 1), emitter index (asfloat of the uint)
};

static const uint ParticleFlagLit = 1u;
static const uint ParticleFlagAdditive = 2u;
static const uint ParticleFlagRibbon = 4u;
static const uint ParticleFlagMesh = 8u;
static const uint ParticleFlagMaterial = 16u;
static const uint ParticleFlagRefraction = 32u;
