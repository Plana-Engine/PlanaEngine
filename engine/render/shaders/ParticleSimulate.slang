// GPU particle simulation (RenderScene::ParticleEmitters): every emitter owns `Capacity` slots of one persistent
// state buffer. Each frame, in order (barriers between dispatches):
// Mesh emitters (ParticleFlagMesh) run first, before the culling passes, in their own pass (MeshPass = 1): SpawnMain
// and MeshUpdateMain step them and write their mesh instances, which the scene's meshes then cull and draw (shadows,
// depth, velocity, opaque lighting). The pass after the opaque passes (MeshPass = 0) leaves them alone.
//   SpawnMain: thread (i, emitter) starts particle i of the emitter's spawns this frame in slot
//     SlotOffset + (SpawnStart + i) % Capacity (a full emitter replaces its oldest particle).
//   UpdateMain: thread (i, emitter) ages, accelerates, drags, turns and moves slot i by DeltaSec, bounces it off the
//     scene depth buffer (DepthCollision emitters: this frame's opaque depth, so the simulation runs after the opaque
//     passes), then appends every live particle to the draw buffer (camera-relative sprite with its light, flipbook
//     frame and stretch: GpuParticle in Particles.slang) with a sort key, and counts the live particles and sprites
//     (stats words below). A lit particle takes the sun (cascade shadow), the sky and the clustered local lights
//     (atlas shadows) at its center, once per frame. A ribbon emitter's particles are only moved here (RibbonMain
//     draws them).
//   MeshUpdateMain: thread (i, emitter) of a mesh emitter moves slot i like UpdateMain and writes its mesh instances
//     (MeshInstances.y per particle, from MeshInstances.x): the camera-relative model of this frame and of the last
//     one (the particle stepped back by DeltaSec, for motion vectors), the bounding sphere and the tint. The renderer
//     filled them with the submeshes' draw ranges and their mesh-space bounding spheres; a dead particle's instances
//     get IndexCount 0, which no culling pass draws.
//   RibbonMain: thread (i, emitter) of a ribbon emitter appends the segment from slot i to the slot spawned just
//     before it (GpuParticleRibbonSegment in Particles.slang) when both are alive, with the same append counter and
//     sort key as a sprite and ParticleRibbonDrawBit in its sort pair. Slots hold the particles in spawn order, so
//     neighboring slots are neighboring ribbon points, except that the newest particle's next slot is the oldest.
//   SortLocalMain / SortStepMain / SortMergeMain: bitonic sort of the (key, draw index) pairs ascending. The key is
//     the emitter's draw run in its top 12 bits and the inverted distance below, so each run's sprites are together,
//     farthest first. SortCount is a power of two >= 1024; unused pairs hold key 0xFFFFFFFF and sort last.
//   RunRangesMain: one thread writes the first sorted pair of each run (the sprite counts of the runs before it).
// A draw run is a group of emitters drawn by one particle pass between transparent surfaces (TransparentOrder.h).
// Stats words: 0 = sprites appended, 1 + emitter = live particles of that emitter, then RunCount sprite counts, then
// RunCount first pairs.
// A slot whose age reached its lifetime is dead (a cleared slot is all zeros, so it starts dead). Particles are
// visual only and not deterministic: random values hash the emitter's seed of this frame and the spawn index.

import PbrCommon;

struct ParticleSimulatePushConstants {
    uint EmitterBufferBindless;
    uint StateBufferBindless;
    uint DrawBufferBindless;
    uint SortKeyBufferBindless;
    uint StatsBufferBindless;
    uint EmitterCount;
    uint SortCount;
    // Bitonic block size (k) and compare distance (j) of SortStepMain / SortMergeMain.
    uint SortBlockSize;
    uint SortCompareDistance;
    float DeltaSec;
    uint GlobalsBufferBindless;
    // Draw runs of this frame's emitters (GpuParticleEmitter.Texture.w is the emitter's run).
    uint RunCount;
    // Ribbon segments, indexed like the sprites (0xFFFFFFFF while no emitter is a ribbon).
    uint RibbonBufferBindless;
    // Scene depth that DepthCollision emitters bounce off.
    uint DepthTextureBindless;
    // The scene's instances of this frame (mesh particles write theirs).
    uint InstanceBufferBindless;
    // 1 = the mesh emitter pass (SpawnMain and MeshUpdateMain), 0 = the sprite and ribbon pass.
    uint MeshPass;
    // The camera's move since the last frame: a camera-relative position of this frame plus it is the same point
    // relative to the last frame's camera.
    float CameraMoveX;
    float CameraMoveY;
    float CameraMoveZ;
};

// Matches GpuParticleEmitter in RendererGpuTypes.h (480 bytes).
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
};

// Matches GpuParticleState in RendererGpuTypes.h (48 bytes).
struct GpuParticleState {
    float4 OffsetAndAge;            // xyz = position relative to the emitter's anchor, w = age (s)
    float4 VelocityAndLifetime;     // xyz = m/s, w = lifetime (s)
    float4 SizeBlendAndRotation;    // x = size at spawn (m), y = color blend, z = angle (radians), w = turn rate
};

// Matches GpuParticle in Particles.slang.
struct GpuParticle {
    float4 PositionAndSize;
    float4 RadianceAndOpacity;
    float4 StretchAndRotation;
    uint4 Sprite;
};

// Matches GpuParticleRibbonSegment in Particles.slang.
struct GpuParticleRibbonSegment {
    float4 NewerAndCoordinate;
    float4 OlderAndCoordinate;
    float4 NewerSide;
    float4 OlderSide;
    float4 NewerRadianceAndOpacity;
    float4 OlderRadianceAndOpacity;
    uint4 Texture;
};

static const uint ParticleFlagLit = 1u;
static const uint ParticleFlagRibbon = 4u;
static const uint ParticleFlagMesh = 8u;
static const uint ParticleRibbonDrawBit = 0x80000000u;

static const uint SortLocalSize = 1024u;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuParticleEmitter> EmitterBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuParticleState> StateBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuParticle> DrawBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuParticleRibbonSegment> RibbonBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint2> SortKeyBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> StatsBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];

[[vk::push_constant]] ConstantBuffer<ParticleSimulatePushConstants> Push;

#include "LocalLighting.slang"
#include "PointShadows.slang"

uint HashUint(uint Value) {
    uint State = Value * 747796405u + 2891336453u;
    uint Word = ((State >> ((State >> 28u) + 4u)) ^ State) * 277803737u;
    return (Word >> 22u) ^ Word;
}

float NextRandom01(inout uint State) {
    State = HashUint(State);
    return float(State >> 8u) * (1.0 / 16777216.0);
}

float RandomInRange(inout uint State, float2 Range) {
    float Blend = NextRandom01(State);
    return Range.y > Range.x ? lerp(Range.x, Range.y, Blend) : Range.x;
}

// Uniform direction inside the cone of half-angle ConeHalfAngle around Axis.
float3 RandomConeDirection(inout uint State, float3 Axis, float ConeHalfAngle) {
    float CosHalfAngle = cos(clamp(ConeHalfAngle, 0.0, Pi));
    float CosTheta = 1.0 - NextRandom01(State) * (1.0 - CosHalfAngle);
    float SinTheta = sqrt(max(0.0, 1.0 - CosTheta * CosTheta));
    float Phi = NextRandom01(State) * 2.0 * Pi;
    // A straight up or down axis measures Phi from world -X (the engine's left, AGENTS.md rule `axis-convention`).
    float3 Helper = abs(Axis.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(-1.0, 0.0, 0.0);
    float3 Tangent = normalize(cross(Helper, Axis));
    float3 Bitangent = cross(Axis, Tangent);
    return Axis * CosTheta + Tangent * (SinTheta * cos(Phi)) + Bitangent * (SinTheta * sin(Phi));
}

float EvaluateSizeCurve(GpuParticleEmitter Emitter, float LifeFraction) {
    uint Count = Emitter.Keys.y;
    if (Count == 0u) {
        return 1.0;
    }
    float2 Previous = Emitter.SizeKeys[0].xy;
    if (LifeFraction <= Previous.x) {
        return Previous.y;
    }
    for (uint Index = 1u; Index < Count; ++Index) {
        float4 Pair = Emitter.SizeKeys[Index / 2u];
        float2 Next = (Index % 2u) == 0u ? Pair.xy : Pair.zw;
        if (LifeFraction <= Next.x) {
            float Blend = (LifeFraction - Previous.x) / max(Next.x - Previous.x, 1e-6);
            return lerp(Previous.y, Next.y, Blend);
        }
        Previous = Next;
    }
    return Previous.y;
}

float4 EvaluateColorGradient(GpuParticleEmitter Emitter, float LifeFraction) {
    uint Count = Emitter.Keys.z;
    if (Count == 0u) {
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    float PreviousFraction = Emitter.ColorKeyLifeFractions[0].x;
    float4 PreviousColor = Emitter.ColorKeys[0];
    if (LifeFraction <= PreviousFraction) {
        return PreviousColor;
    }
    for (uint Index = 1u; Index < Count; ++Index) {
        float NextFraction = Emitter.ColorKeyLifeFractions[Index / 4u][Index % 4u];
        float4 NextColor = Emitter.ColorKeys[Index];
        if (LifeFraction <= NextFraction) {
            float Blend = (LifeFraction - PreviousFraction) / max(NextFraction - PreviousFraction, 1e-6);
            return lerp(PreviousColor, NextColor, Blend);
        }
        PreviousFraction = NextFraction;
        PreviousColor = NextColor;
    }
    return PreviousColor;
}

// Flipbook frame (fractional: Particles.slang blends the two frames around it). FramesPerSec > 0 loops from the
// start frame; 0 plays the frames once over the lifetime. A random start comes from the particle's own lifetime
// and slot, so it stays the same while the particle lives.
float FlipbookFrame(GpuParticleEmitter Emitter, float AgeSec, float LifeFraction, float Lifetime, uint Slot) {
    float FrameCount = float(max(Emitter.Texture.y * Emitter.Texture.z, 1u));
    if (Emitter.Flipbook.x <= 0.0) {
        return LifeFraction * (FrameCount - 1.0);
    }
    float Start = 0.0;
    if (Emitter.Flipbook.y > 0.5) {
        Start = floor(float(HashUint(asuint(Lifetime) ^ HashUint(Slot)) >> 8u) * (1.0 / 16777216.0) * FrameCount);
    }
    float Frame = Start + AgeSec * Emitter.Flipbook.x;
    return Frame - floor(Frame / FrameCount) * FrameCount;
}

// Light on a lit sprite's albedo at camera-relative P, pre-exposed. A sprite has no normal: it takes half of each
// light's direct term (like a thin two-sided cloud facing it on average) and the sky from above.
float3 ParticleLight(float3 P) {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    float3 SunIrradiance = Globals.SunColorAndIblIntensity.rgb * Globals.SunDirectionAndIntensity.w;
    float3 Light = SunIrradiance * SampleSunShadowAtPoint(Globals, P);
    if (Globals.LocalLightCount > 0u) {
        float4 Clip = mul(Globals.CameraRelativeViewProj, float4(P, 1.0));
        if (Clip.w > 1e-4) {
            float2 Ndc = Clip.xy / Clip.w;
            float2 Pixel = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5) * Globals.ViewportSizeAndInverse.xy;
            uint2 OffsetCount = LoadLocalLightCluster(Globals, Pixel, P);
            for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
                GpuLocalLight Local = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, OffsetCount.x + Item));
                float3 L;
                float3 Irradiance;
                if (EvaluateLocalLight(Local, P, L, Irradiance)) {
                    Light += Irradiance * SampleLocalShadowAtPoint(Globals, Local, P);
                }
            }
        }
    }
    float3 Sky = Globals.SkyHorizonColor.rgb * 0.5;
    if (Globals.IrradianceCubeBindless != 0xFFFFFFFFu) {
        Sky = BindlessCubemaps[NonUniformResourceIndex(Globals.IrradianceCubeBindless)]
                  .SampleLevel(float3(0.0, 1.0, 0.0), 0.0)
                  .rgb;
    }
    return Light * (0.5 / Pi) + Sky * Globals.SunColorAndIblIntensity.w;
}

// Camera-relative position of the opaque surface at Pixel (texel centers) and its device depth (1 = nothing there).
float3 SurfaceAtPixel(GpuSceneGlobals Globals, float2 Pixel, out float DeviceDepth) {
    float2 Uv = (floor(Pixel) + 0.5) * Globals.ViewportSizeAndInverse.zw;
    DeviceDepth = BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Uv, 0.0).r;
    float4 World = mul(Globals.InverseViewProj, float4(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0, DeviceDepth, 1.0));
    return World.xyz / World.w;
}

// DepthCollision (Collision = bounce, friction, lifetime loss, surface thickness): when the particle (a sphere of
// Radius around the camera-relative Position) touches or sinks into the opaque surface the camera sees at its pixel,
// pushes it out along the surface normal (rebuilt from the neighboring depth texels), reflects the speed into the
// surface scaled by the bounce, slows the speed along it by the friction and ages it by the lifetime loss. A particle
// off screen, in front of the camera's near plane or more than the thickness behind the surface flies on.
void CollideWithDepth(
    float4 Collision,
    float Radius,
    float Lifetime,
    inout float3 Position,
    inout float3 Velocity,
    inout float AgeSec
) {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    float4 Clip = mul(Globals.UnjitteredViewProj, float4(Position, 1.0));
    if (Clip.w <= Globals.CameraParams.x) {
        return;
    }
    float2 Ndc = Clip.xy / Clip.w;
    float2 Size = Globals.ViewportSizeAndInverse.xy;
    float2 Pixel = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5) * Size;
    if (any(Pixel < float2(1.0, 1.0)) || any(Pixel >= Size - float2(1.0, 1.0))) {
        return;
    }
    float Depth;
    float3 Surface = SurfaceAtPixel(Globals, Pixel, Depth);
    if (Depth >= 1.0) {
        return;
    }
    // Normal from the nearer neighbor on each axis, so a depth edge next to the pixel does not bend it.
    float Unused;
    float3 Right = SurfaceAtPixel(Globals, Pixel + float2(1.0, 0.0), Unused) - Surface;
    float3 Left = Surface - SurfaceAtPixel(Globals, Pixel - float2(1.0, 0.0), Unused);
    float3 Down = SurfaceAtPixel(Globals, Pixel + float2(0.0, 1.0), Unused) - Surface;
    float3 Up = Surface - SurfaceAtPixel(Globals, Pixel - float2(0.0, 1.0), Unused);
    float3 AlongX = dot(Right, Right) < dot(Left, Left) ? Right : Left;
    float3 AlongY = dot(Down, Down) < dot(Up, Up) ? Down : Up;
    float3 Normal = cross(AlongY, AlongX);
    float NormalLength = length(Normal);
    if (!(NormalLength > 1e-8)) {
        return;
    }
    Normal /= NormalLength;
    // The surface faces the camera (at the origin).
    if (dot(Normal, -Surface) < 0.0) {
        Normal = -Normal;
    }
    float Distance = dot(Position - Surface, Normal);
    if (Distance >= Radius || Distance < -Collision.w) {
        return;
    }
    Position += Normal * (Radius - Distance);
    float IntoSurface = dot(Velocity, Normal);
    if (IntoSurface < 0.0) {
        float3 Along = Velocity - Normal * IntoSurface;
        Velocity = Along * (1.0 - Collision.y) - Normal * (IntoSurface * Collision.x);
        AgeSec += Collision.z * Lifetime;
    }
}

// Ascending keys put the earlier runs first and the farthest first inside a run. The top 20 bits of a positive float
// keep its order; a live key never equals the unused key (runs stay below 4095).
uint ParticleSortKey(uint Run, float3 Position) {
    uint DistanceBits = min(asuint(dot(Position, Position)), 0x7F800000u) >> 11u;
    return (Run << 20u) | (0xFFFFFu - DistanceBits);
}

bool IsMeshEmitter(GpuParticleEmitter Emitter) {
    return (Emitter.Keys.w & ParticleFlagMesh) != 0u;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void SpawnMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    uint EmitterIndex = DispatchThreadId.y;
    if (EmitterIndex >= Push.EmitterCount) {
        return;
    }
    GpuParticleEmitter Emitter = EmitterBuffers[NonUniformResourceIndex(Push.EmitterBufferBindless)][EmitterIndex];
    uint SpawnIndex = DispatchThreadId.x;
    uint Capacity = Emitter.Slots.y;
    if (SpawnIndex >= Emitter.Slots.w || Capacity == 0u || IsMeshEmitter(Emitter) != (Push.MeshPass != 0u)) {
        return;
    }
    uint Random = HashUint(Emitter.Keys.x ^ HashUint(SpawnIndex));
    float3 Direction = RandomConeDirection(Random, Emitter.AxisAndConeAngle.xyz, Emitter.AxisAndConeAngle.w);
    float3 Offset = float3(0.0, 0.0, 0.0);
    if (Emitter.SpawnOffsetAndRadius.w > 0.0) {
        float3 SphereDirection = RandomConeDirection(Random, float3(0.0, 1.0, 0.0), Pi);
        Offset = SphereDirection * (Emitter.SpawnOffsetAndRadius.w * pow(NextRandom01(Random), 1.0 / 3.0));
    }
    float Speed = max(RandomInRange(Random, Emitter.SpeedAndLifetime.xy), 0.0);
    float Lifetime = max(RandomInRange(Random, Emitter.SpeedAndLifetime.zw), 0.01);
    float Size = max(RandomInRange(Random, Emitter.SizeAndEmissive.xy), 0.0);
    float ColorBlend = NextRandom01(Random);
    float Angle = RandomInRange(Random, Emitter.Rotation.xy);
    float TurnRate = RandomInRange(Random, Emitter.Rotation.zw);

    // A ribbon spreads this frame's spawns along the emitter's path since the last spawning frame (the newest at the
    // emitter), each as old as the time since the emitter passed there, so a fast emitter leaves a smooth trail.
    float3 Origin = Emitter.SpawnOffsetAndRadius.xyz;
    float Age = 0.0;
    if ((Emitter.Keys.w & ParticleFlagRibbon) != 0u) {
        float Along = float(SpawnIndex + 1u) / float(Emitter.Slots.w);
        Origin = lerp(Emitter.PreviousSpawnOffset.xyz, Origin, Along);
        Age = (1.0 - Along) * Push.DeltaSec;
    }
    GpuParticleState State;
    State.OffsetAndAge = float4(Origin + Offset, Age);
    State.VelocityAndLifetime = float4(Direction * Speed, Lifetime);
    State.SizeBlendAndRotation = float4(Size, ColorBlend, Angle, TurnRate);
    uint Slot = Emitter.Slots.x + (Emitter.Slots.z + SpawnIndex) % Capacity;
    StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot] = State;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void UpdateMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    uint EmitterIndex = DispatchThreadId.y;
    if (EmitterIndex >= Push.EmitterCount) {
        return;
    }
    GpuParticleEmitter Emitter = EmitterBuffers[NonUniformResourceIndex(Push.EmitterBufferBindless)][EmitterIndex];
    if (DispatchThreadId.x >= Emitter.Slots.y || IsMeshEmitter(Emitter)) {
        return;
    }
    uint Slot = Emitter.Slots.x + DispatchThreadId.x;
    GpuParticleState State = StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot];
    float Lifetime = State.VelocityAndLifetime.w;
    if (State.OffsetAndAge.w >= Lifetime) {
        return;
    }
    float DeltaSec = Push.DeltaSec;
    State.OffsetAndAge.w += DeltaSec;
    float3 Velocity = State.VelocityAndLifetime.xyz + Emitter.Acceleration.xyz * DeltaSec;
    Velocity *= exp(-max(Emitter.AnchorAndDrag.w, 0.0) * DeltaSec);
    State.OffsetAndAge.xyz += Velocity * DeltaSec;
    State.SizeBlendAndRotation.z += State.SizeBlendAndRotation.w * DeltaSec;
    if (Emitter.DepthCollision.w > 0.0 && DeltaSec > 0.0) {
        float Fraction = saturate(State.OffsetAndAge.w / max(Lifetime, 1e-4));
        float Radius = 0.5 * max(State.SizeBlendAndRotation.x * EvaluateSizeCurve(Emitter, Fraction), 0.0);
        float3 Position = Emitter.AnchorAndDrag.xyz + State.OffsetAndAge.xyz;
        CollideWithDepth(Emitter.DepthCollision, Radius, Lifetime, Position, Velocity, State.OffsetAndAge.w);
        State.OffsetAndAge.xyz = Position - Emitter.AnchorAndDrag.xyz;
    }
    State.VelocityAndLifetime.xyz = Velocity;
    StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot] = State;
    if (State.OffsetAndAge.w >= Lifetime) {
        return;
    }
    InterlockedAdd(StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][1u + EmitterIndex], 1u);
    if ((Emitter.Keys.w & ParticleFlagRibbon) != 0u) {
        return;
    }

    float LifeFraction = saturate(State.OffsetAndAge.w / max(Lifetime, 1e-4));
    float Size = max(State.SizeBlendAndRotation.x * EvaluateSizeCurve(Emitter, LifeFraction), 0.0);
    float4 Color = lerp(Emitter.ColorMin, Emitter.ColorMax, State.SizeBlendAndRotation.y) *
        EvaluateColorGradient(Emitter, LifeFraction);
    if (!(Size > 0.0) || !(Color.a > 0.0)) {
        return;
    }
    uint DrawIndex = 0u;
    InterlockedAdd(StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][0], 1u, DrawIndex);
    uint Run = Emitter.Texture.w;
    InterlockedAdd(StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][1u + Push.EmitterCount + Run], 1u);

    float3 Position = Emitter.AnchorAndDrag.xyz + State.OffsetAndAge.xyz;
    uint Flags = Emitter.Keys.w;
    float3 Radiance = Color.rgb * Emitter.SizeAndEmissive.z;
    if ((Flags & ParticleFlagLit) != 0u) {
        Radiance += Color.rgb * ParticleLight(Position);
    }
    GpuParticle Particle;
    Particle.PositionAndSize = float4(Position, Size);
    Particle.RadianceAndOpacity = float4(Radiance, Color.a);
    Particle.StretchAndRotation = float4(Velocity * Emitter.SizeAndEmissive.w, State.SizeBlendAndRotation.z);
    Particle.Sprite = uint4(Emitter.Texture.x,
                            Emitter.Texture.y | (Emitter.Texture.z << 16u),
                            asuint(FlipbookFrame(Emitter, State.OffsetAndAge.w, LifeFraction, Lifetime, Slot)),
                            Flags);
    DrawBuffers[NonUniformResourceIndex(Push.DrawBufferBindless)][DrawIndex] = Particle;
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][DrawIndex] =
        uint2(ParticleSortKey(Run, Position), DrawIndex);
}

// Rotation by Angle radians about the unit Axis (rows of the 3x3 matrix).
float3x3 AxisAngleRotation(float3 Axis, float Angle) {
    float Cos = cos(Angle);
    float Sin = sin(Angle);
    float3 Scaled = Axis * (1.0 - Cos);
    return float3x3(
        float3(Scaled.x * Axis.x + Cos, Scaled.x * Axis.y - Sin * Axis.z, Scaled.x * Axis.z + Sin * Axis.y),
        float3(Scaled.y * Axis.x + Sin * Axis.z, Scaled.y * Axis.y + Cos, Scaled.y * Axis.z - Sin * Axis.x),
        float3(Scaled.z * Axis.x - Sin * Axis.y, Scaled.z * Axis.y + Sin * Axis.x, Scaled.z * Axis.z + Cos));
}

// Model matrix: uniform Scale, then Rotation, then a move to the camera-relative Position.
float4x4 ParticleModel(float3x3 Rotation, float Scale, float3 Position) {
    return float4x4(
        float4(Rotation[0] * Scale, Position.x),
        float4(Rotation[1] * Scale, Position.y),
        float4(Rotation[2] * Scale, Position.z),
        float4(0.0, 0.0, 0.0, 1.0));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void MeshUpdateMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    uint EmitterIndex = DispatchThreadId.y;
    if (EmitterIndex >= Push.EmitterCount) {
        return;
    }
    GpuParticleEmitter Emitter = EmitterBuffers[NonUniformResourceIndex(Push.EmitterBufferBindless)][EmitterIndex];
    uint Local = DispatchThreadId.x;
    if (Local >= Emitter.Slots.y || !IsMeshEmitter(Emitter)) {
        return;
    }
    uint Slot = Emitter.Slots.x + Local;
    GpuParticleState State = StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot];
    float Lifetime = State.VelocityAndLifetime.w;
    float DeltaSec = Push.DeltaSec;
    bool Alive = State.OffsetAndAge.w < Lifetime;
    float3 Velocity = State.VelocityAndLifetime.xyz;
    if (Alive) {
        // The same motion as UpdateMain.
        State.OffsetAndAge.w += DeltaSec;
        Velocity += Emitter.Acceleration.xyz * DeltaSec;
        Velocity *= exp(-max(Emitter.AnchorAndDrag.w, 0.0) * DeltaSec);
        State.VelocityAndLifetime.xyz = Velocity;
        State.OffsetAndAge.xyz += Velocity * DeltaSec;
        State.SizeBlendAndRotation.z += State.SizeBlendAndRotation.w * DeltaSec;
        StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot] = State;
        Alive = State.OffsetAndAge.w < Lifetime;
    }
    if (Alive) {
        InterlockedAdd(StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][1u + EmitterIndex], 1u);
    }
    uint PerParticle = Emitter.MeshInstances.y;
    uint First = Emitter.MeshInstances.x + Local * PerParticle;
    float LifeFraction = saturate(State.OffsetAndAge.w / max(Lifetime, 1e-4));
    float Size = max(State.SizeBlendAndRotation.x * EvaluateSizeCurve(Emitter, LifeFraction), 0.0);
    if (!Alive || !(Size > 0.0)) {
        for (uint Part = 0u; Part < PerParticle; ++Part) {
            InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][First + Part].IndexCount = 0u;
        }
        return;
    }
    float4 Color = lerp(Emitter.ColorMin, Emitter.ColorMax, State.SizeBlendAndRotation.y) *
        EvaluateColorGradient(Emitter, LifeFraction);
    // A tumble axis of the particle's own, the same while it lives (from its lifetime and slot, like a flipbook's
    // random start frame).
    uint AxisRandom = HashUint(asuint(Lifetime) ^ HashUint(Slot));
    float3 Axis = RandomConeDirection(AxisRandom, float3(0.0, 1.0, 0.0), Pi);
    float Angle = State.SizeBlendAndRotation.z;
    float3 Position = Emitter.AnchorAndDrag.xyz + State.OffsetAndAge.xyz;
    float3 CameraMove = float3(Push.CameraMoveX, Push.CameraMoveY, Push.CameraMoveZ);
    float4x4 Model = ParticleModel(AxisAngleRotation(Axis, Angle), Size, Position);
    float4x4 PreviousModel = ParticleModel(
        AxisAngleRotation(Axis, Angle - State.SizeBlendAndRotation.w * DeltaSec),
        Size,
        Position - Velocity * DeltaSec + CameraMove);
    for (uint Part = 0u; Part < PerParticle; ++Part) {
        GpuInstanceData Instance = InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][First + Part];
        // The renderer left the submesh's mesh-space bounding sphere here.
        float4 LocalSphere = Instance.BoundingSphere;
        Instance.CameraRelativeModel = Model;
        Instance.PreviousCameraRelativeModel = PreviousModel;
        Instance.BoundingSphere = float4(mul(Model, float4(LocalSphere.xyz, 1.0)).xyz, LocalSphere.w * Size);
        Instance.TintColor = float4(max(Color.rgb, float3(0.0, 0.0, 0.0)), 1.0);
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][First + Part] = Instance;
    }
}

// One end of a ribbon segment: a particle of a ribbon emitter.
struct RibbonPoint {
    float3 Position;            // camera-relative
    float3 Side;                // half the width across the strip, facing the camera
    float4 RadianceAndOpacity;  // pre-exposed
    float Coordinate;           // texture u: the life fraction
};

bool IsAlive(GpuParticleState State) {
    return State.OffsetAndAge.w < State.VelocityAndLifetime.w;
}

GpuParticleState LoadRibbonState(GpuParticleEmitter Emitter, uint Local) {
    return StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Emitter.Slots.x + Local];
}

// True when the live particles in local slots Older and Older + 1 are neighboring points of the ribbon: the slot
// after the newest particle holds the oldest one (or nothing), which is no neighbor.
bool RibbonLinked(GpuParticleEmitter Emitter, uint Older) {
    uint Capacity = Emitter.Slots.y;
    uint Newest = (Emitter.Slots.z + Emitter.Slots.w + Capacity - 1u) % Capacity;
    return Capacity > 1u && Older != Newest && IsAlive(LoadRibbonState(Emitter, Older)) &&
        IsAlive(LoadRibbonState(Emitter, (Older + 1u) % Capacity));
}

float3 RibbonPosition(GpuParticleEmitter Emitter, GpuParticleState State) {
    return Emitter.AnchorAndDrag.xyz + State.OffsetAndAge.xyz;
}

// The ribbon point of the live particle in local slot Local; its side is across the path between its linked
// neighbors (or itself where it has none) as seen from the camera.
RibbonPoint MakeRibbonPoint(GpuParticleEmitter Emitter, uint Local) {
    uint Capacity = Emitter.Slots.y;
    GpuParticleState State = LoadRibbonState(Emitter, Local);
    RibbonPoint Point;
    Point.Position = RibbonPosition(Emitter, State);
    uint OlderLocal = (Local + Capacity - 1u) % Capacity;
    uint NewerLocal = (Local + 1u) % Capacity;
    float3 Older = RibbonLinked(Emitter, OlderLocal) ? RibbonPosition(Emitter, LoadRibbonState(Emitter, OlderLocal))
                                                     : Point.Position;
    float3 Newer = RibbonLinked(Emitter, Local) ? RibbonPosition(Emitter, LoadRibbonState(Emitter, NewerLocal))
                                                : Point.Position;
    float Lifetime = State.VelocityAndLifetime.w;
    float LifeFraction = saturate(State.OffsetAndAge.w / max(Lifetime, 1e-4));
    float Width = max(State.SizeBlendAndRotation.x * EvaluateSizeCurve(Emitter, LifeFraction), 0.0);
    float3 Across = cross(Newer - Older, Point.Position);
    if (dot(Across, Across) < 1e-12) {
        // Along the view ray (or a lone point): any direction across the view.
        Across = cross(float3(0.0, 1.0, 0.0), Point.Position);
        if (dot(Across, Across) < 1e-12) {
            Across = float3(1.0, 0.0, 0.0);
        }
    }
    Point.Side = normalize(Across) * (Width * 0.5);
    float4 Color = lerp(Emitter.ColorMin, Emitter.ColorMax, State.SizeBlendAndRotation.y) *
        EvaluateColorGradient(Emitter, LifeFraction);
    float3 Radiance = Color.rgb * Emitter.SizeAndEmissive.z;
    if ((Emitter.Keys.w & ParticleFlagLit) != 0u) {
        Radiance += Color.rgb * ParticleLight(Point.Position);
    }
    Point.RadianceAndOpacity = float4(Radiance, max(Color.a, 0.0));
    Point.Coordinate = LifeFraction;
    return Point;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void RibbonMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    uint EmitterIndex = DispatchThreadId.y;
    if (EmitterIndex >= Push.EmitterCount) {
        return;
    }
    GpuParticleEmitter Emitter = EmitterBuffers[NonUniformResourceIndex(Push.EmitterBufferBindless)][EmitterIndex];
    uint Capacity = Emitter.Slots.y;
    uint Local = DispatchThreadId.x;
    if ((Emitter.Keys.w & ParticleFlagRibbon) == 0u || Local >= Capacity) {
        return;
    }
    uint OlderLocal = (Local + Capacity - 1u) % Capacity;
    if (!RibbonLinked(Emitter, OlderLocal)) {
        return;
    }
    RibbonPoint Newer = MakeRibbonPoint(Emitter, Local);
    RibbonPoint Older = MakeRibbonPoint(Emitter, OlderLocal);
    if (!(Newer.RadianceAndOpacity.a > 0.0) && !(Older.RadianceAndOpacity.a > 0.0)) {
        return;
    }
    uint DrawIndex = 0u;
    InterlockedAdd(StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][0], 1u, DrawIndex);
    uint Run = Emitter.Texture.w;
    InterlockedAdd(StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][1u + Push.EmitterCount + Run], 1u);

    GpuParticleRibbonSegment Segment;
    Segment.NewerAndCoordinate = float4(Newer.Position, Newer.Coordinate);
    Segment.OlderAndCoordinate = float4(Older.Position, Older.Coordinate);
    Segment.NewerSide = float4(Newer.Side, 0.0);
    Segment.OlderSide = float4(Older.Side, 0.0);
    Segment.NewerRadianceAndOpacity = Newer.RadianceAndOpacity;
    Segment.OlderRadianceAndOpacity = Older.RadianceAndOpacity;
    Segment.Texture = uint4(Emitter.Texture.x, Emitter.Keys.w, 0u, 0u);
    RibbonBuffers[NonUniformResourceIndex(Push.RibbonBufferBindless)][DrawIndex] = Segment;
    float3 Middle = (Newer.Position + Older.Position) * 0.5;
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][DrawIndex] =
        uint2(ParticleSortKey(Run, Middle), DrawIndex | ParticleRibbonDrawBit);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void RunRangesMain() {
    uint CountWord = 1u + Push.EmitterCount;
    uint First = 0u;
    for (uint Run = 0u; Run < Push.RunCount; ++Run) {
        StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][CountWord + Push.RunCount + Run] = First;
        First += StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][CountWord + Run];
    }
}

groupshared uint2 SortShared[1024];

void CompareAndSwapShared(uint Left, uint Right, bool Ascending) {
    uint2 A = SortShared[Left];
    uint2 B = SortShared[Right];
    if ((A.x > B.x) == Ascending) {
        SortShared[Left] = B;
        SortShared[Right] = A;
    }
}

// Index of the first element of pair Thread for compare distance Distance (the other is it + Distance).
uint BitonicPairStart(uint Thread, uint Distance) {
    return 2u * Thread - (Thread & (Distance - 1u));
}

// Sorts each block of 1024 pairs completely (bitonic block sizes 2..1024), alternating direction by block so the
// global steps can merge them.
[shader("compute")]
[numthreads(512, 1, 1)]
void SortLocalMain(uint3 GroupId : SV_GroupID, uint3 GroupThreadId : SV_GroupThreadID) {
    uint Base = GroupId.x * SortLocalSize;
    uint Thread = GroupThreadId.x;
    SortShared[Thread] = SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread];
    SortShared[Thread + 512u] =
        SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread + 512u];
    for (uint BlockSize = 2u; BlockSize <= SortLocalSize; BlockSize <<= 1u) {
        for (uint Distance = BlockSize >> 1u; Distance > 0u; Distance >>= 1u) {
            GroupMemoryBarrierWithGroupSync();
            uint Left = BitonicPairStart(Thread, Distance);
            CompareAndSwapShared(Left, Left + Distance, ((Base + Left) & BlockSize) == 0u);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread] = SortShared[Thread];
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread + 512u] =
        SortShared[Thread + 512u];
}

// One global bitonic step (compare distance >= 1024) of block size SortBlockSize.
[shader("compute")]
[numthreads(256, 1, 1)]
void SortStepMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    uint Thread = DispatchThreadId.x;
    if (Thread >= Push.SortCount / 2u) {
        return;
    }
    uint Distance = Push.SortCompareDistance;
    uint Left = BitonicPairStart(Thread, Distance);
    uint Right = Left + Distance;
    bool Ascending = (Left & Push.SortBlockSize) == 0u;
    uint2 A = SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Left];
    uint2 B = SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Right];
    if ((A.x > B.x) == Ascending) {
        SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Left] = B;
        SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Right] = A;
    }
}

// The remaining steps (compare distances 512..1) of block size SortBlockSize inside each block of 1024 pairs.
[shader("compute")]
[numthreads(512, 1, 1)]
void SortMergeMain(uint3 GroupId : SV_GroupID, uint3 GroupThreadId : SV_GroupThreadID) {
    uint Base = GroupId.x * SortLocalSize;
    uint Thread = GroupThreadId.x;
    SortShared[Thread] = SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread];
    SortShared[Thread + 512u] =
        SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread + 512u];
    for (uint Distance = SortLocalSize >> 1u; Distance > 0u; Distance >>= 1u) {
        GroupMemoryBarrierWithGroupSync();
        uint Left = BitonicPairStart(Thread, Distance);
        CompareAndSwapShared(Left, Left + Distance, ((Base + Left) & Push.SortBlockSize) == 0u);
    }
    GroupMemoryBarrierWithGroupSync();
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread] = SortShared[Thread];
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread + 512u] =
        SortShared[Thread + 512u];
}
