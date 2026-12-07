// Particle sprites (ParticleSimulate.slang): textured or soft round quads, drawn into the HDR color after the fog
// apply pass, between the transparent surfaces (one draw per run of emitters, TransparentOrder.h), before TAA. No
// vertex buffer: vertex 6 * i + corner of the draw is corner `corner` of the run's i-th sprite in back-to-front
// order, read through the sorted (key, draw index) pairs from the run's first pair. The draw covers every slot of
// the run's emitters; vertices past the run's sprite count fall outside the view.
//
// A sprite faces the camera and turns by its angle, or, with a stretch vector, lies along its motion across the view
// (its head at the particle, its tail behind). A textured sprite blends the two flipbook frames around its frame.
// A sorted pair with ParticleRibbonDrawBit names a ribbon segment instead (ParticleSimulate.slang RibbonMain): the
// quad between two neighboring ribbon points, each end as wide as its side vectors, colored by its end, its texture
// running along the ribbon by life fraction (u) and across it (v), or without a texture soft toward the edges.
//
// There is no depth attachment. The fragment reads the scene depth itself and fades the sprite out where it nears
// an opaque surface (soft particles), which also hides it behind one. Output 0 (radiance * alpha, transmittance) is
// blended as dst * a + src, so one pipeline draws both blend modes: alpha-blended particles pass 1 - alpha as the
// transmittance and additive ones pass 1. With volumetric fog on, each sprite fogs itself at its own depth
// (FogVolume.slang). Output 1 is the TAA reactive mask (TaaResolve.slang): the same blend adds
// each sprite's alpha, so the resolve trusts this frame more where particles are and fast ones leave no trails.

import PbrCommon;

struct ParticlePushConstants {
    uint GlobalsBufferBindless;
    uint DrawBufferBindless;
    uint DepthTextureBindless;
    // Particle slots of this draw run's emitters (the most sprites it can have).
    uint SlotCount;
    uint SortKeyBufferBindless;
    uint StatsBufferBindless;
    // Stats words of this draw run: its sprite count and its first sorted pair (ParticleSimulate.slang).
    uint RunCountWord;
    uint RunFirstWord;
    float4 CameraRight;
    float4 CameraUp;
    float4 CameraForward;
    uint RibbonBufferBindless;
};

// Matches GpuParticle in RendererGpuTypes.h (written by ParticleSimulate.slang).
struct GpuParticle {
    float4 PositionAndSize;    // camera-relative center, diameter in meters
    float4 RadianceAndOpacity; // pre-exposed radiance (emitted and reflected light), a = opacity
    float4 StretchAndRotation; // xyz = camera-relative motion over the stretch time (0 = facing), w = angle (radians)
    uint4 Sprite;              // bindless texture (0xFFFFFFFF = round dot), columns | rows << 16, frame, flag bits
};

// Matches GpuParticleRibbonSegment in RendererGpuTypes.h (written by ParticleSimulate.slang).
struct GpuParticleRibbonSegment {
    float4 NewerAndCoordinate;      // camera-relative newer point, w = texture u (its life fraction)
    float4 OlderAndCoordinate;      // camera-relative older point, w = texture u
    float4 NewerSide;               // xyz = half-width offset across the strip at the newer point
    float4 OlderSide;
    float4 NewerRadianceAndOpacity; // pre-exposed radiance, a = opacity
    float4 OlderRadianceAndOpacity;
    uint4 Texture;                  // bindless texture (0xFFFFFFFF = soft strip), flag bits
};

// GpuParticle.Sprite.w and GpuParticleRibbonSegment.Texture.y bits (ParticleFlag* in RendererGpuTypes.h).
static const uint ParticleFlagAdditive = 2u;
static const uint ParticleFlagRibbon = 4u;
static const uint ParticleRibbonDrawBit = 0x80000000u;
// Sprites fade in over this distance in front of the near plane, so one passing the camera never fills the view.
static const float NearFadeDistanceM = 0.25;
static const uint NoTexture = 0xFFFFFFFFu;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuParticle> ParticleBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuParticleRibbonSegment> RibbonBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint2> SortKeyBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> StatsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4> FroxelReadBuffers[];
#include "FogVolume.slang"
[[vk::binding(1, 0)]] StructuredBuffer<GpuFogParams> FogParamsBuffers[];

[[vk::push_constant]] ConstantBuffer<ParticlePushConstants> Push;

static const float2 QuadCorners[6] = {
    float2(-1.0, -1.0), float2(1.0, -1.0), float2(1.0, 1.0),
    float2(-1.0, -1.0), float2(1.0, 1.0), float2(-1.0, 1.0),
};

struct ParticleVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Corner : TEXCOORD0;
    [[vk::location(1)]] float4 RadianceAndOpacity : COLOR0;
    // x = view depth of this vertex, y = soft fade distance, z = 1 for additive
    [[vk::location(2)]] float3 DepthFadeAndBlend : TEXCOORD1;
    // x = texture, y = columns | rows << 16, z = frame (as float bits), w = flag bits
    [[vk::location(3)]] nointerpolation uint4 Sprite : TEXCOORD2;
};

struct ParticleFragmentOutput {
    float4 Color : SV_Target0;
    float4 Reactive : SV_Target1;
};

ParticleVertexOutput HiddenVertex() {
    ParticleVertexOutput Out;
    Out.Position = float4(2.0, 2.0, 2.0, 1.0);
    Out.Corner = float2(0.0, 0.0);
    Out.RadianceAndOpacity = float4(0.0, 0.0, 0.0, 0.0);
    Out.DepthFadeAndBlend = float3(0.0, 1.0, 0.0);
    Out.Sprite = uint4(NoTexture, 0u, 0u, 0u);
    return Out;
}

// Vertex Corner of a ribbon segment: corner x -1 is the newer end, +1 the older; y is the side.
ParticleVertexOutput RibbonVertex(GpuSceneGlobals Globals, uint SegmentIndex, float2 Corner) {
    GpuParticleRibbonSegment Segment = RibbonBuffers[NonUniformResourceIndex(Push.RibbonBufferBindless)][SegmentIndex];
    bool Newer = Corner.x < 0.0;
    float4 End = Newer ? Segment.NewerAndCoordinate : Segment.OlderAndCoordinate;
    float3 Side = Newer ? Segment.NewerSide.xyz : Segment.OlderSide.xyz;
    float4 Radiance = Newer ? Segment.NewerRadianceAndOpacity : Segment.OlderRadianceAndOpacity;
    float3 Position = End.xyz + Side * Corner.y;

    ParticleVertexOutput Out;
    Out.Position = mul(Globals.CameraRelativeViewProj, float4(Position, 1.0));
    // SpriteShape reads u = Corner.x * 0.5 + 0.5.
    Out.Corner = float2(End.w * 2.0 - 1.0, Corner.y);
    Out.RadianceAndOpacity = float4(Radiance.rgb, saturate(Radiance.a));
    Out.DepthFadeAndBlend = float3(
        dot(Position, Push.CameraForward.xyz),
        max(length(Side), 0.05),
        (Segment.Texture.y & ParticleFlagAdditive) != 0u ? 1.0 : 0.0);
    Out.Sprite = uint4(Segment.Texture.x, 1u | (1u << 16u), 0u, Segment.Texture.y);
    return Out;
}

[shader("vertex")]
ParticleVertexOutput VertexMain(uint VertexId : SV_VertexID) {
    uint SpriteIndex = VertexId / 6u;
    uint SpriteCount = StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][Push.RunCountWord];
    if (SpriteIndex >= min(SpriteCount, Push.SlotCount)) {
        return HiddenVertex();
    }
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    uint FirstPair = StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][Push.RunFirstWord];
    uint DrawIndex = SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][FirstPair + SpriteIndex].y;
    float2 Corner = QuadCorners[VertexId % 6u];
    if ((DrawIndex & ParticleRibbonDrawBit) != 0u) {
        return RibbonVertex(Globals, DrawIndex & ~ParticleRibbonDrawBit, Corner);
    }
    GpuParticle Particle = ParticleBuffers[NonUniformResourceIndex(Push.DrawBufferBindless)][DrawIndex];

    float Radius = Particle.PositionAndSize.w * 0.5;
    float3 Center = Particle.PositionAndSize.xyz;
    float3 Stretch = Particle.StretchAndRotation.xyz;
    // Motion across the view (the part toward or away from the camera does not lengthen the sprite).
    float3 ViewDirection = normalize(Center);
    float3 Across = Stretch - ViewDirection * dot(Stretch, ViewDirection);
    float AcrossLength = length(Across);
    float3 AxisX;
    float3 AxisY;
    float HalfLength = Radius;
    if (AcrossLength > Radius * 0.05) {
        // Long axis along the motion: half the stretch plus the radius, centered half the stretch behind.
        AxisY = Across / AcrossLength;
        AxisX = normalize(cross(ViewDirection, AxisY));
        HalfLength = Radius + AcrossLength * 0.5;
        Center -= Across * 0.5;
    } else {
        float Angle = Particle.StretchAndRotation.w;
        float CosAngle = cos(Angle);
        float SinAngle = sin(Angle);
        AxisX = Push.CameraRight.xyz * CosAngle + Push.CameraUp.xyz * SinAngle;
        AxisY = Push.CameraUp.xyz * CosAngle - Push.CameraRight.xyz * SinAngle;
    }
    float3 Position = Center + AxisX * (Corner.x * Radius) + AxisY * (Corner.y * HalfLength);

    ParticleVertexOutput Out;
    Out.Position = mul(Globals.CameraRelativeViewProj, float4(Position, 1.0));
    Out.Corner = Corner;
    Out.RadianceAndOpacity = float4(Particle.RadianceAndOpacity.rgb, saturate(Particle.RadianceAndOpacity.a));
    Out.DepthFadeAndBlend = float3(
        dot(Position, Push.CameraForward.xyz),
        max(Radius, 0.05),
        (Particle.Sprite.w & ParticleFlagAdditive) != 0u ? 1.0 : 0.0);
    Out.Sprite = Particle.Sprite;
    return Out;
}

// Texture uv of corner uv Uv inside flipbook frame Frame (frames left to right, then top to bottom).
float2 FlipbookUv(float2 Uv, uint Frame, uint Columns, uint Rows) {
    float2 Cell = float2(float(Frame % Columns), float((Frame / Columns) % Rows));
    return (Cell + Uv) / float2(float(Columns), float(Rows));
}

// rgb = color multiplier, a = coverage of the sprite at this fragment.
float4 SpriteShape(ParticleVertexOutput Input) {
    if (Input.Sprite.x == NoTexture) {
        if ((Input.Sprite.w & ParticleFlagRibbon) != 0u) {
            // Soft toward both edges of the strip, even along it.
            return float4(1.0, 1.0, 1.0, saturate(1.0 - Input.Corner.y * Input.Corner.y));
        }
        float RadiusSquared = dot(Input.Corner, Input.Corner);
        float Falloff = saturate(1.0 - RadiusSquared);
        return float4(1.0, 1.0, 1.0, Falloff * Falloff);
    }
    uint Columns = max(Input.Sprite.y & 0xFFFFu, 1u);
    uint Rows = max(Input.Sprite.y >> 16u, 1u);
    uint FrameCount = Columns * Rows;
    float Frame = asfloat(Input.Sprite.z);
    uint First = uint(Frame) % FrameCount;
    uint Second = (First + 1u) % FrameCount;
    float Blend = frac(Frame);
    // Corner y = +1 is the top of the sprite, which is the top (v = 0) of the frame.
    float2 Uv = float2(Input.Corner.x * 0.5 + 0.5, 0.5 - Input.Corner.y * 0.5);
    Sampler2D Texture = BindlessTextures[NonUniformResourceIndex(Input.Sprite.x)];
    float4 Sample = Texture.Sample(FlipbookUv(Uv, First, Columns, Rows));
    if (FrameCount > 1u && Blend > 0.0) {
        Sample = lerp(Sample, Texture.Sample(FlipbookUv(Uv, Second, Columns, Rows)), Blend);
    }
    return Sample;
}

[shader("fragment")]
ParticleFragmentOutput FragmentMain(ParticleVertexOutput Input) {
    float4 Shape = SpriteShape(Input);
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    float Near = Globals.CameraParams.x;
    float Far = Globals.CameraParams.y;

    // Soft particles: fade out toward the opaque surface behind the sprite, and out completely in front of it.
    float2 Uv = Input.Position.xy * Globals.ViewportSizeAndInverse.zw;
    float DeviceDepth = BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Uv, 0.0).r;
    float SceneViewDepth = (Near * Far) / max(Far - DeviceDepth * (Far - Near), 1e-6);
    float ParticleViewDepth = Input.DepthFadeAndBlend.x;
    float Fade = saturate((SceneViewDepth - ParticleViewDepth) / Input.DepthFadeAndBlend.y);
    Fade *= saturate((ParticleViewDepth - Near) / NearFadeDistanceM);

    float Alpha = Input.RadianceAndOpacity.a * Shape.a * Fade;
    if (Alpha <= 1e-4) {
        discard;
    }
    bool Additive = Input.DepthFadeAndBlend.z > 0.5;
    float Transmittance = Additive ? 1.0 : 1.0 - Alpha;
    float3 Color = Input.RadianceAndOpacity.rgb * Shape.rgb;
    if (Globals.FogParamsBindless != 0xFFFFFFFFu) {
        // The color behind is fogged already. Alpha-blended sprites add T * color + in-scatter over it (as the
        // transparent surfaces do); additive ones only add light, which the fog in front dims by T.
        GpuFogParams Fog = FogParamsBuffers[NonUniformResourceIndex(Globals.FogParamsBindless)][0];
        float4 Volume = FogInFrontOf(Fog, Globals.FogIntegratedBindless, Input.Position.xy, ParticleViewDepth);
        Color *= saturate(Volume.a);
        if (!Additive) {
            Color += max(Volume.rgb, float3(0.0, 0.0, 0.0));
        }
    }
    ParticleFragmentOutput Out;
    Out.Color = float4(Color * Alpha, Transmittance);
    Out.Reactive = float4(Alpha, 0.0, 0.0, Transmittance);
    return Out;
}
