import PbrCommon;

static const uint SortLocalSize = 1024u;
static const uint SortThreadCount = SortLocalSize / 2u;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuParticleEmitter> EmitterBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuParticleSpawn> SpawnBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuParticleState> StateBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuParticle> DrawBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuParticleRibbonSegment> RibbonBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint2> SortKeyBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> StatsBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<GpuParticlePuff> PuffBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];

[[vk::push_constant]] ConstantBuffer<ParticleSimulatePushConstants> Push;

#include "LocalLighting.slang"
#include "PointShadows.slang"
#include "SixWayLight.slang"
#include "SpriteAxes.slang"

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

float3 RandomConeDirection(inout uint State, float3 Axis, float ConeHalfAngle) {
    float CosHalfAngle = cos(clamp(ConeHalfAngle, 0.0, Pi));
    float CosTheta = 1.0 - NextRandom01(State) * (1.0 - CosHalfAngle);
    float SinTheta = sqrt(max(0.0, 1.0 - CosTheta * CosTheta));
    float Phi = NextRandom01(State) * 2.0 * Pi;
    float3 Helper = abs(Axis.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(-1.0, 0.0, 0.0);
    float3 Tangent = normalize(cross(Helper, Axis));
    float3 Bitangent = cross(Axis, Tangent);
    return Axis * CosTheta + Tangent * (SinTheta * cos(Phi)) + Bitangent * (SinTheta * sin(Phi));
}

float3 LatticeGradient(int3 Cell, uint Salt) {
    uint3 Wrapped = asuint(Cell);
    uint Random = HashUint(Wrapped.x ^ HashUint(Wrapped.y ^ HashUint(Wrapped.z ^ HashUint(Salt))));
    return float3(float(Random & 1023u), float((Random >> 10u) & 1023u), float((Random >> 20u) & 1023u)) *
        (2.0 / 1023.0) -
        1.0;
}

// The slope of a smooth random field at P.
float3 NoiseSlope(float3 P, uint Salt) {
    float3 Floor = floor(P);
    float3 F = P - Floor;
    float3 Smooth = F * F * F * (F * (F * 6.0 - 15.0) + 10.0);
    float3 SmoothSlope = 30.0 * F * F * (F * (F - 2.0) + 1.0);
    float3 Slope = float3(0.0, 0.0, 0.0);
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        float3 Side = float3(float(Corner & 1u), float((Corner >> 1u) & 1u), float(Corner >> 2u));
        float3 Gradient = LatticeGradient(int3(Floor + Side), Salt);
        float3 Weight = lerp(1.0 - Smooth, Smooth, Side);
        float3 WeightSlope = SmoothSlope * (Side * 2.0 - 1.0);
        float Height = dot(Gradient, F - Side);
        Slope += Gradient * (Weight.x * Weight.y * Weight.z) +
            WeightSlope * float3(Weight.y * Weight.z, Weight.x * Weight.z, Weight.x * Weight.y) * Height;
    }
    return Slope;
}

// The cross product of two slopes has no divergence: particles swirl and never bunch up. The field drifts upward and
// changes in place, so particles passing one spot at different times take different ways.
float3 TurbulencePush(GpuParticleEmitter Emitter, float3 Offset) {
    float Strength = Emitter.AccelerationAndTurbulence.w;
    if (Strength <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    float3 P = Offset / max(Emitter.TurbulenceScaleM, 0.01);
    float3 First = NoiseSlope(P + float3(0.0, -0.9, 0.3) * Push.TimeSec, 1u);
    float3 Second = NoiseSlope(P + float3(0.4, -0.7, 0.0) * Push.TimeSec, 2u);
    return cross(First, Second) * Strength;
}

float EvaluateSizeCurve(GpuParticleEmitter Emitter, float LifeFraction) {
    return EvaluatePairCurve(Emitter.SizeKeys, Emitter.SizeKeyCount, 1.0, LifeFraction);
}

float EvaluatePairCurve(float4 Keys[4], uint Count, float Default, float LifeFraction) {
    if (Count == 0u) {
        return Default;
    }
    float2 Previous = Keys[0].xy;
    if (LifeFraction <= Previous.x) {
        return Previous.y;
    }
    for (uint Index = 1u; Index < Count; ++Index) {
        float4 Pair = Keys[Index / 2u];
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
    uint Count = Emitter.ColorKeyCount;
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

// The same particle keeps its random look wherever its emitter sits in the state buffer.
uint ParticleRandom(GpuParticleState State, uint Salt) {
    return HashUint(asuint(State.VelocityAndLifetime.w) ^ HashUint(asuint(State.SizeBlendAndRotation.y) + Salt));
}

float FlipbookFrame(GpuParticleEmitter Emitter, GpuParticleState State, float LifeFraction) {
    float Skipped = Emitter.Flipbook.z;
    float FrameCount = max(float(Emitter.FlipbookColumns * Emitter.FlipbookRows) - Skipped, 1.0);
    if (Emitter.Flipbook.x <= 0.0) {
        return Skipped + LifeFraction * (FrameCount - 1.0);
    }
    float Start = 0.0;
    if (Emitter.Flipbook.y > 0.5) {
        Start = floor(float(ParticleRandom(State, 0u) >> 8u) * (1.0 / 16777216.0) * FrameCount);
    }
    float Frame = Start + State.OffsetAndAge.w * Emitter.Flipbook.x;
    return Skipped + Frame - floor(Frame / FrameCount) * FrameCount;
}

float3 SkyLight(GpuSceneGlobals Globals, float3 Direction) {
    float3 Sky = Globals.SkyHorizonColor.rgb * 0.5;
    if (Globals.IrradianceCubeBindless != 0xFFFFFFFFu) {
        Sky = BindlessCubemaps[NonUniformResourceIndex(Globals.IrradianceCubeBindless)].SampleLevel(Direction, 0.0).rgb;
    }
    return Sky * Globals.SunColorAndIblIntensity.w;
}

// The local lights whose cluster P is in; none for a point behind the camera.
uint2 LocalLightsNear(GpuSceneGlobals Globals, float3 P) {
    if (Globals.LocalLightCount == 0u) {
        return uint2(0u, 0u);
    }
    float4 Clip = mul(Globals.CameraRelativeViewProj, float4(P, 1.0));
    if (Clip.w <= 1e-4) {
        return uint2(0u, 0u);
    }
    float2 Ndc = Clip.xy / Clip.w;
    float2 Pixel = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5) * Globals.ViewportSizeAndInverse.xy;
    return LoadLocalLightCluster(Globals, Pixel, P);
}

float3 ParticleLight(float3 P) {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    float3 SunIrradiance = Globals.SunColorAndIblIntensity.rgb * Globals.SunDirectionAndIntensity.w;
    float3 Light = SunIrradiance * SampleSunShadowAtPoint(Globals, P);
    uint2 OffsetCount = LocalLightsNear(Globals, P);
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        GpuLocalLight Local = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, OffsetCount.x + Item));
        float3 L;
        float3 Irradiance;
        if (EvaluateLocalLight(Local, P, L, Irradiance)) {
            Light += Irradiance * SampleLocalShadowAtPoint(Globals, Local, P);
        }
    }
    return Light * (0.5 / Pi) + SkyLight(Globals, float3(0.0, 1.0, 0.0));
}

float3 SurfaceAtPixel(GpuSceneGlobals Globals, float2 Pixel, out float DeviceDepth) {
    float2 Uv = (floor(Pixel) + 0.5) * Globals.ViewportSizeAndInverse.zw;
    DeviceDepth = BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Uv, 0.0).r;
    float4 World = mul(Globals.InverseViewProj, float4(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0, DeviceDepth, 1.0));
    return World.xyz / World.w;
}

bool FindVisibleSurface(GpuSceneGlobals Globals, float3 Point, out float3 Surface, out float3 Normal) {
    Surface = float3(0.0, 0.0, 0.0);
    Normal = float3(0.0, 0.0, 0.0);
    float4 Clip = mul(Globals.UnjitteredViewProj, float4(Point, 1.0));
    bool BeforeNearPlane = (Globals.CameraOrthographic != 0u) ? (Clip.z < 0.0) : (Clip.w <= Globals.CameraParams.x);
    if (BeforeNearPlane) {
        return false;
    }
    float2 Ndc = Clip.xy / Clip.w;
    float2 Size = Globals.ViewportSizeAndInverse.xy;
    float2 Pixel = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5) * Size;
    if (any(Pixel < float2(1.0, 1.0)) || any(Pixel >= Size - float2(1.0, 1.0))) {
        return false;
    }
    float Depth;
    Surface = SurfaceAtPixel(Globals, Pixel, Depth);
    if (Depth >= 1.0) {
        return false;
    }
    float Unused;
    float3 Right = SurfaceAtPixel(Globals, Pixel + float2(1.0, 0.0), Unused) - Surface;
    float3 Left = Surface - SurfaceAtPixel(Globals, Pixel - float2(1.0, 0.0), Unused);
    float3 Down = SurfaceAtPixel(Globals, Pixel + float2(0.0, 1.0), Unused) - Surface;
    float3 Up = Surface - SurfaceAtPixel(Globals, Pixel - float2(0.0, 1.0), Unused);
    float3 AlongX = dot(Right, Right) < dot(Left, Left) ? Right : Left;
    float3 AlongY = dot(Down, Down) < dot(Up, Up) ? Down : Up;
    Normal = cross(AlongY, AlongX);
    float NormalLength = length(Normal);
    if (!(NormalLength > 1e-8)) {
        return false;
    }
    Normal /= NormalLength;
    if (dot(Normal, -Surface) < 0.0) {
        Normal = -Normal;
    }
    return true;
}

bool BounceOffSurface(
    float4 Collision,
    float Radius,
    float Lifetime,
    float3 Surface,
    float3 Normal,
    inout float3 Position,
    inout float3 Velocity,
    inout float AgeSec
) {
    float Distance = dot(Position - Surface, Normal);
    if (Distance >= Radius || Distance < -Collision.w) {
        return false;
    }
    Position += Normal * (Radius - Distance);
    float IntoSurface = dot(Velocity, Normal);
    if (IntoSurface < 0.0) {
        float3 Along = Velocity - Normal * IntoSurface;
        Velocity = Along * (1.0 - Collision.y) - Normal * (IntoSurface * Collision.x);
        AgeSec += Collision.z * Lifetime;
    }
    return true;
}

static const uint MeshCollisionProbes = 8u;
static const uint MeshCollisionAgreeingProbes = 3u;
// Half the thickness a tumbling mesh rests on, as a share of its size.
static const float MeshRestRadiusOfSize = 0.32;

// A mesh hides the surface right behind it, so it looks for the ground just outside its own outline. Several probes must
// see the same plane, else meshes lying side by side push each other away.
void CollideMeshWithDepth(GpuParticleEmitter Emitter, inout GpuParticleState State) {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    float Lifetime = State.VelocityAndLifetime.w;
    float Fraction = saturate(State.OffsetAndAge.w / max(Lifetime, 1e-4));
    float Size = max(State.SizeBlendAndRotation.x * EvaluateSizeCurve(Emitter, Fraction), 0.0);
    float OutlineRadius = 0.5 * Size;
    float3 Position = Emitter.AnchorAndDrag.xyz + State.OffsetAndAge.xyz;
    float3 Forward = normalize(Position);
    float3 Right = normalize(cross(Forward, abs(Forward.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
    float3 Up = cross(Right, Forward);
    float Reach = max(4.0 * OutlineRadius, Emitter.DepthCollision.w);

    float3 Surfaces[MeshCollisionProbes];
    float3 Normals[MeshCollisionProbes];
    uint FoundCount = 0u;
    for (uint Probe = 0u; Probe < MeshCollisionProbes; ++Probe) {
        float Angle = float(Probe) * (2.0 * Pi / float(MeshCollisionProbes));
        float3 Outside = Position + (Right * cos(Angle) + Up * sin(Angle)) * (1.3 * OutlineRadius);
        float3 Surface;
        float3 Normal;
        if (!FindVisibleSurface(Globals, Outside, Surface, Normal)) {
            continue;
        }
        float Away = length(Surface - Position);
        if (Away > OutlineRadius && Away <= Reach) {
            Surfaces[FoundCount] = Surface;
            Normals[FoundCount] = Normal;
            ++FoundCount;
        }
    }

    uint Best = 0u;
    uint BestAgreeing = 0u;
    for (uint Index = 0u; Index < FoundCount; ++Index) {
        uint Agreeing = 0u;
        for (uint Other = 0u; Other < FoundCount; ++Other) {
            float OffPlane = abs(dot(Surfaces[Other] - Surfaces[Index], Normals[Index]));
            Agreeing += OffPlane < 0.2 * OutlineRadius ? 1u : 0u;
        }
        if (Agreeing > BestAgreeing) {
            Best = Index;
            BestAgreeing = Agreeing;
        }
    }
    if (BestAgreeing < MeshCollisionAgreeingProbes) {
        return;
    }
    float3 Velocity = State.VelocityAndLifetime.xyz;
    if (BounceOffSurface(
            Emitter.DepthCollision,
            MeshRestRadiusOfSize * Size,
            Lifetime,
            Surfaces[Best],
            Normals[Best],
            Position,
            Velocity,
            State.OffsetAndAge.w)) {
        State.OffsetAndAge.xyz = Position - Emitter.AnchorAndDrag.xyz;
        State.VelocityAndLifetime.xyz = Velocity;
        State.SizeBlendAndRotation.w *= 1.0 - Emitter.DepthCollision.y;
    }
}

// How far smoke reaches from the middle of its sprite, as a share of the sprite's size.
static const float PuffRadiusOfSize = 0.3;
// Optical depth through the middle of a puff whose color has alpha 1.
static const float PuffOpticalDepth = 2.0;

static const uint TotalDrawCountWord = 0u;
static const uint FirstEmitterCountWord = TotalDrawCountWord + 1u;

uint RunDrawCountWord(uint Run) {
    return FirstEmitterCountWord + Push.EmitterCount + Run;
}

uint RunFirstDrawWord(uint Run) {
    return RunDrawCountWord(Run) + Push.RunCount;
}

void CountLiveParticle(uint EmitterIndex) {
    uint CountWord = FirstEmitterCountWord + EmitterIndex;
    InterlockedAdd(StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][CountWord], 1u);
}

uint ReserveDrawIndex(uint Run) {
    uint DrawIndex = 0u;
    InterlockedAdd(StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][TotalDrawCountWord], 1u, DrawIndex);
    InterlockedAdd(StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][RunDrawCountWord(Run)], 1u);
    return DrawIndex;
}

uint ParticleSortKey(uint Run, float3 Position) {
    uint DistanceBits = min(asuint(dot(Position, Position)), 0x7F800000u) >> 11u;
    return (Run << 20u) | (0xFFFFFu - DistanceBits);
}

bool IsMeshEmitter(GpuParticleEmitter Emitter) {
    return (Emitter.Flags & ParticleFlagMesh) != 0u;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void SpawnMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    GpuParticleSpawn Spawn =
        SpawnBuffers[NonUniformResourceIndex(Push.SpawnBufferBindless)][Push.FirstSpawn + DispatchThreadId.y];
    GpuParticleEmitter Emitter =
        EmitterBuffers[NonUniformResourceIndex(Push.EmitterBufferBindless)][Spawn.EmitterIndex];
    uint SpawnIndex = DispatchThreadId.x;
    uint Capacity = Emitter.Capacity;
    if (SpawnIndex >= Spawn.Count || Capacity == 0u || IsMeshEmitter(Emitter) != (Push.MeshPass != 0u)) {
        return;
    }
    uint Random = HashUint(Spawn.Seed ^ HashUint(SpawnIndex));
    float3 Direction = RandomConeDirection(Random, Spawn.Axis.xyz, Emitter.ConeHalfAngleRadians);
    float3 Offset = float3(0.0, 0.0, 0.0);
    if (Emitter.SpawnRadiusM > 0.0) {
        float3 SphereDirection = RandomConeDirection(Random, float3(0.0, 1.0, 0.0), Pi);
        Offset = SphereDirection * (Emitter.SpawnRadiusM * pow(NextRandom01(Random), 1.0 / 3.0));
    }
    float Speed = max(RandomInRange(Random, Emitter.SpeedAndLifetime.xy), 0.0);
    float Lifetime = max(RandomInRange(Random, Emitter.SpeedAndLifetime.zw), 0.01);
    float Size = max(RandomInRange(Random, Emitter.SizeAndEmissive.xy), 0.0);
    float ColorBlend = NextRandom01(Random);
    float Angle = RandomInRange(Random, Emitter.Rotation.xy);
    float TurnRate = RandomInRange(Random, Emitter.Rotation.zw);

    float3 Origin = Spawn.Offset.xyz;
    float Age = 0.0;
    if ((Emitter.Flags & ParticleFlagRibbon) != 0u) {
        float Along = float(SpawnIndex + 1u) / float(Spawn.Count);
        Origin = lerp(Spawn.PreviousOffset.xyz, Origin, Along);
        Age = (1.0 - Along) * Push.DeltaSec;
    }
    GpuParticleState State;
    State.OffsetAndAge = float4(Origin + Offset, Age);
    State.VelocityAndLifetime = float4(Direction * Speed, Lifetime);
    State.SizeBlendAndRotation = float4(Size, ColorBlend, Angle, TurnRate);
    uint Slot = Emitter.SlotOffset + (Spawn.FirstParticle + SpawnIndex) % Capacity;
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
    if (DispatchThreadId.x >= Emitter.Capacity) {
        return;
    }
    uint Slot = Emitter.SlotOffset + DispatchThreadId.x;
    if (IsMeshEmitter(Emitter)) {
        GpuParticleState Mesh = StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot];
        bool Moving = Push.LastStep != 0u && Push.DeltaSec > 0.0 && Mesh.OffsetAndAge.w < Mesh.VelocityAndLifetime.w;
        if (Moving && Emitter.DepthCollision.w > 0.0) {
            CollideMeshWithDepth(Emitter, Mesh);
            StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot] = Mesh;
        }
        return;
    }
    bool SixWayLit = (Emitter.Flags & ParticleFlagSixWayLight) != 0u;
    if (SixWayLit) {
        PuffBuffers[NonUniformResourceIndex(Push.PuffBufferBindless)][Slot].DrawIndex = InvalidBindlessIndex;
    }
    GpuParticleState State = StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot];
    float Lifetime = State.VelocityAndLifetime.w;
    if (State.OffsetAndAge.w >= Lifetime) {
        return;
    }
    float DeltaSec = Push.DeltaSec;
    State.OffsetAndAge.w += DeltaSec;
    float3 Velocity = State.VelocityAndLifetime.xyz +
        (Emitter.AccelerationAndTurbulence.xyz + TurbulencePush(Emitter, State.OffsetAndAge.xyz)) * DeltaSec;
    Velocity *= exp(-max(Emitter.AnchorAndDrag.w, 0.0) * DeltaSec);
    State.OffsetAndAge.xyz += Velocity * DeltaSec;
    State.SizeBlendAndRotation.z += State.SizeBlendAndRotation.w * DeltaSec;
    if (Emitter.DepthCollision.w > 0.0 && DeltaSec > 0.0) {
        float Fraction = saturate(State.OffsetAndAge.w / max(Lifetime, 1e-4));
        float Radius = 0.5 * max(State.SizeBlendAndRotation.x * EvaluateSizeCurve(Emitter, Fraction), 0.0);
        float3 Position = Emitter.AnchorAndDrag.xyz + State.OffsetAndAge.xyz;
        GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
        float3 Surface;
        float3 Normal;
        if (FindVisibleSurface(Globals, Position, Surface, Normal)) {
            BounceOffSurface(
                Emitter.DepthCollision,
                Radius,
                Lifetime,
                Surface,
                Normal,
                Position,
                Velocity,
                State.OffsetAndAge.w);
        }
        State.OffsetAndAge.xyz = Position - Emitter.AnchorAndDrag.xyz;
    }
    State.VelocityAndLifetime.xyz = Velocity;
    StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot] = State;
    if (State.OffsetAndAge.w >= Lifetime || Push.LastStep == 0u) {
        return;
    }
    CountLiveParticle(EmitterIndex);
    if ((Emitter.Flags & ParticleFlagRibbon) != 0u) {
        return;
    }

    float LifeFraction = saturate(State.OffsetAndAge.w / max(Lifetime, 1e-4));
    float Size = max(State.SizeBlendAndRotation.x * EvaluateSizeCurve(Emitter, LifeFraction), 0.0);
    float4 Color = lerp(Emitter.ColorMin, Emitter.ColorMax, State.SizeBlendAndRotation.y) *
        EvaluateColorGradient(Emitter, LifeFraction);
    if (!(Size > 0.0) || !(Color.a > 0.0)) {
        return;
    }
    uint Run = Emitter.DrawRun;
    uint DrawIndex = ReserveDrawIndex(Run);

    float3 Position = Emitter.AnchorAndDrag.xyz + State.OffsetAndAge.xyz;
    uint Flags = Emitter.Flags;
    float3 Radiance = Color.rgb * Emitter.SizeAndEmissive.z;
    GpuParticle Particle;
    Particle.LightFromRightUpFront = uint4(0u, 0u, 0u, 0u);
    Particle.LightFromLeftDownBack = uint4(0u, 0u, 0u, 0u);
    if (SixWayLit) {
        GpuParticlePuff Puff;
        Puff.PositionAndRadius = float4(Position, Size * PuffRadiusOfSize);
        Puff.ColorAndOpticalDepth = float4(Color.rgb, saturate(Color.a) * PuffOpticalDepth * Emitter.SelfShadow);
        Puff.DrawIndex = DrawIndex;
        Puff.Reserved0 = 0u;
        Puff.Reserved1 = 0u;
        Puff.Reserved2 = 0u;
        PuffBuffers[NonUniformResourceIndex(Push.PuffBufferBindless)][Slot] = Puff;
    } else if ((Flags & ParticleFlagLit) != 0u) {
        Radiance += Color.rgb * ParticleLight(Position);
    }
    Particle.PositionAndSize = float4(Position, Size);
    Particle.RadianceAndOpacity = float4(Radiance, Color.a);
    float3 Stretch = Velocity * Emitter.SizeAndEmissive.w;
    if ((Flags & ParticleFlagStanding) != 0u) {
        float Speed = length(Velocity);
        Stretch = (Speed > 1e-4 ? Velocity / Speed : float3(0.0, 1.0, 0.0)) * (Size * Emitter.StandingHeightRatio);
    }
    Particle.StretchAndRotation = float4(Stretch, State.SizeBlendAndRotation.z);
    Particle.Sprite = uint4(Emitter.TextureBindless,
                            Emitter.FlipbookColumns | (Emitter.FlipbookRows << 16u),
                            asuint(FlipbookFrame(Emitter, State, LifeFraction)),
                            Flags);
    Particle.Material = float4(EvaluatePairCurve(Emitter.DissolveKeys, Emitter.DissolveKeyCount, 0.0, LifeFraction),
                               State.OffsetAndAge.w,
                               float(ParticleRandom(State, 7u) >> 8u) * (1.0 / 16777216.0),
                               asfloat(EmitterIndex));
    DrawBuffers[NonUniformResourceIndex(Push.DrawBufferBindless)][DrawIndex] = Particle;
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][DrawIndex] =
        uint2(ParticleSortKey(Run, Position), DrawIndex);
}

static const uint MaxShadingPuffs = 512u;

static const float FarAwayMeters = 1e6;

// How much light the emitter's other puffs let through to P from a light Distance away in Direction. Light scattered on
// the way still arrives, so thick smoke turns dim and not black.
float PuffTransmittance(GpuParticleEmitter Emitter, uint OwnLocal, float3 P, float3 Direction, float Distance,
                        float PathLength = 1.0) {
    uint Stride = (Emitter.Capacity + MaxShadingPuffs - 1u) / MaxShadingPuffs;
    float Depth = 0.0;
    for (uint Local = OwnLocal % Stride; Local < Emitter.Capacity; Local += Stride) {
        GpuParticlePuff Other =
            PuffBuffers[NonUniformResourceIndex(Push.PuffBufferBindless)][Emitter.SlotOffset + Local];
        if (Other.DrawIndex == InvalidBindlessIndex || Local == OwnLocal) {
            continue;
        }
        float Radius = max(Other.PositionAndRadius.w, 1e-3);
        float3 ToOther = (Other.PositionAndRadius.xyz - P) / Radius;
        float Along = dot(ToOther, Direction);
        float AsideSquared = dot(ToOther, ToOther) - Along * Along;
        float InFrontOfLight = smoothstep(-1.0, 1.0, Along) - smoothstep(-1.0, 1.0, Along - Distance / Radius);
        Depth += Other.ColorAndOpticalDepth.w * exp(-AsideSquared) * InFrontOfLight;
    }
    Depth *= float(Stride) * PathLength;
    return 0.6 * exp(-Depth) + 0.3 * exp(-0.3 * Depth) + 0.1 * exp(-0.08 * Depth);
}

// A lamp's beam is narrow, so the light smoke scatters out of it is lost to the sides: the lit side stays bright and the
// core turns dark sooner than under the sun.
float BeamTransmittance(float Transmittance) {
    static const float DarkestCore = 0.018;
    return lerp(DarkestCore, 1.0, smoothstep(0.1, 0.6, Transmittance));
}

// The lit side also gets the sunlight that the smoke behind it sends back, so it is brighter than under the sun alone.
float SunTransmittance(float Transmittance) {
    static const float DarkestCore = 0.19;
    static const float BrightestSide = 1.5;
    return lerp(DarkestCore, BrightestSide, smoothstep(0.1, 0.75, Transmittance));
}

struct SpriteSides {
    float3 Axis[3];
};

void AddLight(inout SixWayLight Light, SpriteSides Sides, float3 Direction, float3 Radiance) {
    for (uint Side = 0u; Side < 3u; ++Side) {
        float Along = dot(Direction, Sides.Axis[Side]);
        if (Along >= 0.0) {
            Light.FromPositive[Side] += Radiance * (Along * Along);
        } else {
            Light.FromNegative[Side] += Radiance * (Along * Along);
        }
    }
}

// A puff is wide enough to reach across the edge of a light or a shadow, so it is lit at four corners.
float3 PuffCorner(float3 P, float Size, SpriteSides Sides, uint Corner) {
    float2 Side = float2(float(Corner & 1u), float(Corner >> 1u)) * 2.0 - 1.0;
    return P + (Sides.Axis[0] * Side.x + Sides.Axis[1] * Side.y) * (Size * 0.5 * PuffCornerReach);
}

// Deep inside the glow of a light the smoke passes the light on from puff to puff.
float PassedOnShare(float ScatteredShare) {
    return smoothstep(0.25, 0.5, ScatteredShare);
}

// Smoke around a light scatters it far past one puff, so the glow is wide instead of burning one spot, a spot cone
// has no sharp edge in it, and close to the light it comes from all sides. ScatteredShare is that part.
float3 LocalLightAtPuffCorner(GpuSceneGlobals Globals, GpuLocalLight LocalLight, float3 Corner, float PuffRadius,
                              out float ScatteredShare) {
    static const float GlowRadiusOfPuffRadius = 3.0;
    static const float ConeEdgeOfPuffRadius = 2.0;
    float GlowRadius = PuffRadius * GlowRadiusOfPuffRadius;
    float3 ToLight = LocalLight.PositionAndRange.xyz - Corner;
    float DistanceSquared = dot(ToLight, ToLight);
    ScatteredShare = 0.0;
    float3 L;
    float3 Irradiance;
    float ConeSpread = atan(PuffRadius * ConeEdgeOfPuffRadius * rsqrt(max(DistanceSquared, 1e-8)));
    if (!EvaluateLocalLight(LocalLight, Corner, L, Irradiance, ConeSpread)) {
        return float3(0.0, 0.0, 0.0);
    }
    float Spread = DistanceSquared / (DistanceSquared + GlowRadius * GlowRadius);
    ScatteredShare = 1.0 - Spread;
    // Light passed on by the smoke fades with the distance and not with its square.
    Irradiance *= lerp(1.0, rsqrt(max(ScatteredShare, 1e-4)), PassedOnShare(ScatteredShare));
    return Irradiance * (Spread * SampleLocalShadowAtPoint(Globals, LocalLight, Corner));
}

[shader("compute")]
[numthreads(64, 1, 1)]
void SixWayLightMain(uint3 DispatchThreadId : SV_DispatchThreadID) {
    uint EmitterIndex = DispatchThreadId.y;
    if (EmitterIndex >= Push.EmitterCount) {
        return;
    }
    GpuParticleEmitter Emitter = EmitterBuffers[NonUniformResourceIndex(Push.EmitterBufferBindless)][EmitterIndex];
    uint Local = DispatchThreadId.x;
    if (Local >= Emitter.Capacity || (Emitter.Flags & ParticleFlagSixWayLight) == 0u) {
        return;
    }
    GpuParticlePuff Puff =
        PuffBuffers[NonUniformResourceIndex(Push.PuffBufferBindless)][Emitter.SlotOffset + Local];
    uint DrawIndex = Puff.DrawIndex;
    if (DrawIndex == InvalidBindlessIndex) {
        return;
    }
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    GpuParticle Particle = DrawBuffers[NonUniformResourceIndex(Push.DrawBufferBindless)][DrawIndex];
    float3 P = Particle.PositionAndSize.xyz;
    SpriteAxes Axes = MakeSpriteAxes(Particle, Globals.CameraRelativeView[0].xyz, Globals.CameraRelativeView[1].xyz);
    SpriteSides Sides;
    Sides.Axis = { Axes.X, Axes.Y, normalize(cross(Axes.X, Axes.Y)) };

    // The sky is one wide light on each side: a sixth of the sphere, seen past the other puffs.
    // Light at a slant makes the way through the smoke 5/3 as long on average.
    static const float SkyShare = 2.0 / 3.0;
    static const float SkyPathLength = 5.0 / 3.0;
    SixWayLight Light;
    float4 CornerLuminance = float4(0.0, 0.0, 0.0, 0.0);
    for (uint Side = 0u; Side < 3u; ++Side) {
        float3 Axis = Sides.Axis[Side];
        Light.FromPositive[Side] =
            SkyLight(Globals, Axis) *
            (SkyShare * PuffTransmittance(Emitter, Local, P, Axis, FarAwayMeters, SkyPathLength));
        Light.FromNegative[Side] =
            SkyLight(Globals, -Axis) *
            (SkyShare * PuffTransmittance(Emitter, Local, P, -Axis, FarAwayMeters, SkyPathLength));
        CornerLuminance += Luminance(Light.FromPositive[Side] + Light.FromNegative[Side]);
    }
    float3 Corners[4];
    for (uint Corner = 0u; Corner < 4u; ++Corner) {
        Corners[Corner] = PuffCorner(P, Particle.PositionAndSize.w, Sides, Corner);
    }
    float3 SunDirection = normalize(Globals.SunDirectionAndIntensity.xyz);
    float3 Sun = Globals.SunColorAndIblIntensity.rgb * (Globals.SunDirectionAndIntensity.w / Pi);
    if (any(Sun > 0.0)) {
        float4 Open;
        for (uint Corner = 0u; Corner < 4u; ++Corner) {
            Open[Corner] = SampleSunShadowAtPoint(Globals, Corners[Corner]) *
                SunTransmittance(PuffTransmittance(Emitter, Local, Corners[Corner], SunDirection, FarAwayMeters));
        }
        AddLight(Light, Sides, SunDirection, Sun * (dot(Open, float4(1.0, 1.0, 1.0, 1.0)) * 0.25));
        CornerLuminance += Luminance(Sun) * Open;
    }
    uint2 OffsetCount = LocalLightsNear(Globals, P);
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        GpuLocalLight LocalLight = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, OffsetCount.x + Item));
        float3 ToLight = LocalLight.PositionAndRange.xyz - P;
        float Distance = max(length(ToLight), 1e-4);
        float3 L = ToLight / Distance;
        float3 Direct = float3(0.0, 0.0, 0.0);
        float3 Scattered = float3(0.0, 0.0, 0.0);
        for (uint Corner = 0u; Corner < 4u; ++Corner) {
            float3 CornerToLight = LocalLight.PositionAndRange.xyz - Corners[Corner];
            float CornerDistance = max(length(CornerToLight), 1e-4);
            float Open = PuffTransmittance(Emitter, Local, Corners[Corner], CornerToLight / CornerDistance,
                                           CornerDistance);
            float ScatteredShare;
            float3 Radiance = LocalLightAtPuffCorner(Globals, LocalLight, Corners[Corner], Puff.PositionAndRadius.w,
                                                     ScatteredShare) / Pi;
            // Light passed on finds its way around thick smoke, so it sees only half of the depth.
            Radiance *= lerp(BeamTransmittance(Open), sqrt(Open), PassedOnShare(ScatteredShare));
            Direct += Radiance * (1.0 - ScatteredShare);
            Scattered += Radiance * ScatteredShare;
            CornerLuminance[Corner] += Luminance(Radiance);
        }
        AddLight(Light, Sides, L, Direct * 0.25);
        // Light from everywhere puts a quarter of itself on each side; the 4 corners are averaged too.
        for (uint Side = 0u; Side < 3u; ++Side) {
            Light.FromPositive[Side] += Scattered * (0.25 * 0.25);
            Light.FromNegative[Side] += Scattered * (0.25 * 0.25);
        }
    }
    float3 Color = Puff.ColorAndOpticalDepth.rgb;
    for (uint Side = 0u; Side < 3u; ++Side) {
        Particle.LightFromRightUpFront[Side] = PackSharedExponent(Light.FromPositive[Side] * Color);
        Particle.LightFromLeftDownBack[Side] = PackSharedExponent(Light.FromNegative[Side] * Color);
    }
    Particle.LightFromRightUpFront.w = PackCornerShares(CornerLuminance);
    DrawBuffers[NonUniformResourceIndex(Push.DrawBufferBindless)][DrawIndex] = Particle;
}

float3x3 AxisAngleRotation(float3 Axis, float Angle) {
    float Cos = cos(Angle);
    float Sin = sin(Angle);
    float3 Scaled = Axis * (1.0 - Cos);
    return float3x3(
        float3(Scaled.x * Axis.x + Cos, Scaled.x * Axis.y - Sin * Axis.z, Scaled.x * Axis.z + Sin * Axis.y),
        float3(Scaled.y * Axis.x + Sin * Axis.z, Scaled.y * Axis.y + Cos, Scaled.y * Axis.z - Sin * Axis.x),
        float3(Scaled.z * Axis.x - Sin * Axis.y, Scaled.z * Axis.y + Sin * Axis.x, Scaled.z * Axis.z + Cos));
}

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
    if (Local >= Emitter.Capacity || !IsMeshEmitter(Emitter)) {
        return;
    }
    uint Slot = Emitter.SlotOffset + Local;
    GpuParticleState State = StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot];
    float Lifetime = State.VelocityAndLifetime.w;
    float DeltaSec = Push.DeltaSec;
    bool Alive = State.OffsetAndAge.w < Lifetime;
    float3 Velocity = State.VelocityAndLifetime.xyz;
    if (Alive) {
        State.OffsetAndAge.w += DeltaSec;
        Velocity += (Emitter.AccelerationAndTurbulence.xyz + TurbulencePush(Emitter, State.OffsetAndAge.xyz)) *
            DeltaSec;
        Velocity *= exp(-max(Emitter.AnchorAndDrag.w, 0.0) * DeltaSec);
        State.VelocityAndLifetime.xyz = Velocity;
        State.OffsetAndAge.xyz += Velocity * DeltaSec;
        State.SizeBlendAndRotation.z += State.SizeBlendAndRotation.w * DeltaSec;
        StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Slot] = State;
        Alive = State.OffsetAndAge.w < Lifetime;
    }
    if (Push.LastStep == 0u) {
        return;
    }
    if (Alive) {
        CountLiveParticle(EmitterIndex);
    }
    uint PerParticle = Emitter.InstancesPerParticle;
    uint First = Emitter.FirstMeshInstance + Local * PerParticle;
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
    uint AxisRandom = ParticleRandom(State, 0u);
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
        float4 LocalSphere = Instance.BoundingSphere;
        Instance.CameraRelativeModel = Model;
        Instance.PreviousCameraRelativeModel = PreviousModel;
        Instance.BoundingSphere = float4(mul(Model, float4(LocalSphere.xyz, 1.0)).xyz, LocalSphere.w * Size);
        Instance.TintColor = float4(max(Color.rgb, float3(0.0, 0.0, 0.0)), 1.0);
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][First + Part] = Instance;
    }
}

struct RibbonPoint {
    float3 Position;
    float3 Side;
    float4 RadianceAndOpacity;
    float Coordinate;
};

bool IsAlive(GpuParticleState State) {
    return State.OffsetAndAge.w < State.VelocityAndLifetime.w;
}

GpuParticleState LoadRibbonState(GpuParticleEmitter Emitter, uint Local) {
    return StateBuffers[NonUniformResourceIndex(Push.StateBufferBindless)][Emitter.SlotOffset + Local];
}

bool RibbonLinked(GpuParticleEmitter Emitter, uint Older) {
    uint Capacity = Emitter.Capacity;
    uint Newest = (Emitter.NextParticle + Capacity - 1u) % Capacity;
    return Capacity > 1u && Older != Newest && IsAlive(LoadRibbonState(Emitter, Older)) &&
        IsAlive(LoadRibbonState(Emitter, (Older + 1u) % Capacity));
}

float3 RibbonPosition(GpuParticleEmitter Emitter, GpuParticleState State) {
    return Emitter.AnchorAndDrag.xyz + State.OffsetAndAge.xyz;
}

RibbonPoint MakeRibbonPoint(GpuParticleEmitter Emitter, uint Local) {
    uint Capacity = Emitter.Capacity;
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
        Across = cross(float3(0.0, 1.0, 0.0), Point.Position);
        if (dot(Across, Across) < 1e-12) {
            Across = float3(1.0, 0.0, 0.0);
        }
    }
    Point.Side = normalize(Across) * (Width * 0.5);
    float4 Color = lerp(Emitter.ColorMin, Emitter.ColorMax, State.SizeBlendAndRotation.y) *
        EvaluateColorGradient(Emitter, LifeFraction);
    float3 Radiance = Color.rgb * Emitter.SizeAndEmissive.z;
    if ((Emitter.Flags & ParticleFlagLit) != 0u) {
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
    uint Capacity = Emitter.Capacity;
    uint Local = DispatchThreadId.x;
    if ((Emitter.Flags & ParticleFlagRibbon) == 0u || Local >= Capacity) {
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
    uint Run = Emitter.DrawRun;
    uint DrawIndex = ReserveDrawIndex(Run);

    GpuParticleRibbonSegment Segment;
    Segment.NewerAndCoordinate = float4(Newer.Position, Newer.Coordinate);
    Segment.OlderAndCoordinate = float4(Older.Position, Older.Coordinate);
    Segment.NewerSide = float4(Newer.Side, 0.0);
    Segment.OlderSide = float4(Older.Side, 0.0);
    Segment.NewerRadianceAndOpacity = Newer.RadianceAndOpacity;
    Segment.OlderRadianceAndOpacity = Older.RadianceAndOpacity;
    Segment.Texture = uint4(Emitter.TextureBindless, Emitter.Flags, 0u, 0u);
    RibbonBuffers[NonUniformResourceIndex(Push.RibbonBufferBindless)][DrawIndex] = Segment;
    float3 Middle = (Newer.Position + Older.Position) * 0.5;
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][DrawIndex] =
        uint2(ParticleSortKey(Run, Middle), DrawIndex | ParticleRibbonDrawBit);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void RunRangesMain() {
    uint First = 0u;
    for (uint Run = 0u; Run < Push.RunCount; ++Run) {
        StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][RunFirstDrawWord(Run)] = First;
        First += StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][RunDrawCountWord(Run)];
    }
}

groupshared uint2 SortShared[SortLocalSize];

void CompareAndSwapShared(uint Left, uint Right, bool Ascending) {
    uint2 A = SortShared[Left];
    uint2 B = SortShared[Right];
    if ((A.x > B.x) == Ascending) {
        SortShared[Left] = B;
        SortShared[Right] = A;
    }
}

uint BitonicPairStart(uint Thread, uint Distance) {
    return 2u * Thread - (Thread & (Distance - 1u));
}

[shader("compute")]
[numthreads(SortThreadCount, 1, 1)]
void SortLocalMain(uint3 GroupId : SV_GroupID, uint3 GroupThreadId : SV_GroupThreadID) {
    uint Base = GroupId.x * SortLocalSize;
    uint Thread = GroupThreadId.x;
    SortShared[Thread] = SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread];
    SortShared[Thread + SortThreadCount] =
        SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread + SortThreadCount];
    for (uint BlockSize = 2u; BlockSize <= SortLocalSize; BlockSize <<= 1u) {
        for (uint Distance = BlockSize >> 1u; Distance > 0u; Distance >>= 1u) {
            GroupMemoryBarrierWithGroupSync();
            uint Left = BitonicPairStart(Thread, Distance);
            CompareAndSwapShared(Left, Left + Distance, ((Base + Left) & BlockSize) == 0u);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread] = SortShared[Thread];
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread + SortThreadCount] =
        SortShared[Thread + SortThreadCount];
}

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

[shader("compute")]
[numthreads(SortThreadCount, 1, 1)]
void SortMergeMain(uint3 GroupId : SV_GroupID, uint3 GroupThreadId : SV_GroupThreadID) {
    uint Base = GroupId.x * SortLocalSize;
    uint Thread = GroupThreadId.x;
    SortShared[Thread] = SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread];
    SortShared[Thread + SortThreadCount] =
        SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread + SortThreadCount];
    for (uint Distance = SortLocalSize >> 1u; Distance > 0u; Distance >>= 1u) {
        GroupMemoryBarrierWithGroupSync();
        uint Left = BitonicPairStart(Thread, Distance);
        CompareAndSwapShared(Left, Left + Distance, ((Base + Left) & Push.SortBlockSize) == 0u);
    }
    GroupMemoryBarrierWithGroupSync();
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread] = SortShared[Thread];
    SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][Base + Thread + SortThreadCount] =
        SortShared[Thread + SortThreadCount];
}
