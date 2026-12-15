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
    uint SlotCount;
    uint SortKeyBufferBindless;
    uint StatsBufferBindless;
    uint RunCountWord;
    uint RunFirstWord;
    float4 CameraRight;
    float4 CameraUp;
    float4 CameraForward;
    uint RibbonBufferBindless;
    uint EmitterBufferBindless;
};

#include "ParticleTypes.slang"

struct GpuParticleRibbonSegment {
    float4 NewerAndCoordinate;      // camera-relative newer point, w = texture u (its life fraction)
    float4 OlderAndCoordinate;      // camera-relative older point, w = texture u
    float4 NewerSide;               // xyz = half-width offset across the strip at the newer point
    float4 OlderSide;
    float4 NewerRadianceAndOpacity; // pre-exposed radiance, a = opacity
    float4 OlderRadianceAndOpacity;
    uint4 Texture;                  // bindless texture (0xFFFFFFFF = soft strip), flag bits
};

static const uint ParticleRibbonDrawBit = 0x80000000u;
static const float NearFadeDistanceM = 0.25;
static const uint NoTexture = 0xFFFFFFFFu;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuParticle> ParticleBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuParticleRibbonSegment> RibbonBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuParticleEmitter> EmitterBuffers[];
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
    [[vk::location(2)]] float3 DepthFadeAndBlend : TEXCOORD1;
    [[vk::location(3)]] nointerpolation uint4 Sprite : TEXCOORD2;
    [[vk::location(4)]] nointerpolation float4 Material : TEXCOORD3;
};

struct ParticleFragmentOutput {
    float4 Color : SV_Target0;
    float4 Reactive : SV_Target1;
    float4 Refraction : SV_Target2;
};

ParticleVertexOutput HiddenVertex() {
    ParticleVertexOutput Out;
    Out.Position = float4(2.0, 2.0, 2.0, 1.0);
    Out.Corner = float2(0.0, 0.0);
    Out.RadianceAndOpacity = float4(0.0, 0.0, 0.0, 0.0);
    Out.DepthFadeAndBlend = float3(0.0, 1.0, 0.0);
    Out.Sprite = uint4(NoTexture, 0u, 0u, 0u);
    Out.Material = float4(0.0, 0.0, 0.0, 0.0);
    return Out;
}

ParticleVertexOutput RibbonVertex(GpuSceneGlobals Globals, uint SegmentIndex, float2 Corner) {
    GpuParticleRibbonSegment Segment = RibbonBuffers[NonUniformResourceIndex(Push.RibbonBufferBindless)][SegmentIndex];
    bool Newer = Corner.x < 0.0;
    float4 End = Newer ? Segment.NewerAndCoordinate : Segment.OlderAndCoordinate;
    float3 Side = Newer ? Segment.NewerSide.xyz : Segment.OlderSide.xyz;
    float4 Radiance = Newer ? Segment.NewerRadianceAndOpacity : Segment.OlderRadianceAndOpacity;
    float3 Position = End.xyz + Side * Corner.y;

    ParticleVertexOutput Out;
    Out.Position = mul(Globals.CameraRelativeViewProj, float4(Position, 1.0));
    Out.Corner = float2(End.w * 2.0 - 1.0, Corner.y);
    Out.RadianceAndOpacity = float4(Radiance.rgb, saturate(Radiance.a));
    Out.DepthFadeAndBlend = float3(
        dot(Position, Push.CameraForward.xyz),
        max(length(Side), 0.05),
        (Segment.Texture.y & ParticleFlagAdditive) != 0u ? 1.0 : 0.0);
    Out.Sprite = uint4(Segment.Texture.x, 1u | (1u << 16u), 0u, Segment.Texture.y);
    Out.Material = float4(0.0, 0.0, 0.0, 0.0);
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
    float3 ViewDirection = normalize(Center);
    float3 Across = Stretch - ViewDirection * dot(Stretch, ViewDirection);
    float AcrossLength = length(Across);
    float3 AxisX;
    float3 AxisY;
    float HalfLength = Radius;
    if (AcrossLength > Radius * 0.05) {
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
    Out.Material = Particle.Material;
    return Out;
}

float2 FlipbookUv(float2 Uv, uint Frame, uint Columns, uint Rows) {
    float2 Cell = float2(float(Frame % Columns), float((Frame / Columns) % Rows));
    return (Cell + Uv) / float2(float(Columns), float(Rows));
}

float4 SpriteShape(ParticleVertexOutput Input, float2 Uv) {
    if (Input.Sprite.x == NoTexture) {
        if ((Input.Sprite.w & ParticleFlagRibbon) != 0u) {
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
    Sampler2D Texture = BindlessTextures[NonUniformResourceIndex(Input.Sprite.x)];
    float4 Sample = Texture.Sample(FlipbookUv(Uv, First, Columns, Rows));
    if (FrameCount > 1u && Blend > 0.0) {
        Sample = lerp(Sample, Texture.Sample(FlipbookUv(Uv, Second, Columns, Rows)), Blend);
    }
    return Sample;
}

// Effekseer-style texture effects (ParticleFlagMaterial), read from the particle's emitter: UV scroll moves the
// texture over the particle's age; UV distortion shifts the texture lookup by a scrolling mask (its red and green
// channels, 0.5 = no shift); the alpha mask multiplies the opacity and stays put (a soft edge around a scrolling
// texture); dissolve hides the sprite where the dissolve mask is below the particle's dissolve amount
// and lights a band of edge width above that threshold. The masks sit on the sprite's own square, shifted per particle
// so neighbors differ.
struct SpriteMaterial {
    float2 Uv;
    float Visible;
    float3 EdgeRadiance;
};

GpuParticleEmitter SpriteEmitter(ParticleVertexOutput Input) {
    return EmitterBuffers[NonUniformResourceIndex(Push.EmitterBufferBindless)][asuint(Input.Material.w)];
}

SpriteMaterial ApplySpriteMaterial(ParticleVertexOutput Input, float2 Uv) {
    SpriteMaterial Out;
    Out.Uv = Uv;
    Out.Visible = 1.0;
    Out.EdgeRadiance = float3(0.0, 0.0, 0.0);
    if ((Input.Sprite.w & ParticleFlagMaterial) == 0u) {
        return Out;
    }
    GpuParticleEmitter Emitter = SpriteEmitter(Input);
    float Age = Input.Material.y;
    float2 MaskUv = Uv + Input.Material.z * float2(0.37, 0.71);
    if (Emitter.Masks.y != NoTexture) {
        Sampler2D Mask = BindlessTextures[NonUniformResourceIndex(Emitter.Masks.y)];
        float2 Shift = Mask.Sample(MaskUv + Emitter.UvMotion.zw * Age).rg;
        Out.Uv += (Shift - 0.5) * 2.0 * Emitter.Distortion.x;
    }
    Out.Uv += Emitter.UvMotion.xy * Age;
    if (Emitter.Masks.w != NoTexture) {
        Out.Visible = BindlessTextures[NonUniformResourceIndex(Emitter.Masks.w)].Sample(Uv).a;
    }
    if (Emitter.Masks.x != NoTexture) {
        float Mask = BindlessTextures[NonUniformResourceIndex(Emitter.Masks.x)].Sample(MaskUv).r;
        float Above = Mask - Input.Material.x;
        Out.Visible *= Input.Material.x <= 0.0 ? 1.0 : saturate(Above / 0.02);
        float EdgeWidth = Emitter.DissolveEdge.w;
        if (EdgeWidth > 0.0 && Input.Material.x > 0.0) {
            Out.EdgeRadiance = Emitter.DissolveEdge.rgb * (1.0 - saturate(Above / EdgeWidth)) * Out.Visible;
        }
    }
    return Out;
}

// A Distortion sprite (ParticleFlagRefraction) draws no light: it adds a screen shift to output 2, which
// ParticleRefraction.slang applies to the whole HDR color after every transparent pass. The shift's direction is its
// texture's red read at two places (x and y, 0.5 = none), so a scrolling grey noise shimmers; its length is the
// emitter's refraction strength in view heights, times the sprite's opacity.
float2 RefractionShift(ParticleVertexOutput Input, float2 Uv) {
    GpuParticleEmitter Emitter = SpriteEmitter(Input);
    float2 Direction = float2(SpriteShape(Input, Uv).r, SpriteShape(Input, Uv + float2(0.37, 0.61)).r) * 2.0 - 1.0;
    return Direction * Emitter.Distortion.y;
}

[shader("fragment")]
ParticleFragmentOutput FragmentMain(ParticleVertexOutput Input) {
    SpriteMaterial Material =
        ApplySpriteMaterial(Input, float2(Input.Corner.x * 0.5 + 0.5, 0.5 - Input.Corner.y * 0.5));
    float4 Shape = SpriteShape(Input, Material.Uv);
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    float Near = Globals.CameraParams.x;
    float Far = Globals.CameraParams.y;

    float2 Uv = Input.Position.xy * Globals.ViewportSizeAndInverse.zw;
    float DeviceDepth = BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Uv, 0.0).r;
    float SceneViewDepth = (Near * Far) / max(Far - DeviceDepth * (Far - Near), 1e-6);
    float ParticleViewDepth = Input.DepthFadeAndBlend.x;
    float Fade = saturate((SceneViewDepth - ParticleViewDepth) / Input.DepthFadeAndBlend.y);
    Fade *= saturate((ParticleViewDepth - Near) / NearFadeDistanceM);

    float Alpha = Input.RadianceAndOpacity.a * Shape.a * Material.Visible * Fade;
    if (Alpha <= 1e-4) {
        discard;
    }
    ParticleFragmentOutput Out;
    if ((Input.Sprite.w & ParticleFlagRefraction) != 0u) {
        Out.Color = float4(0.0, 0.0, 0.0, 1.0);
        Out.Reactive = float4(Alpha, 0.0, 0.0, 1.0 - Alpha);
        Out.Refraction = float4(RefractionShift(Input, Material.Uv) * Alpha, 0.0, 1.0);
        return Out;
    }
    bool Additive = Input.DepthFadeAndBlend.z > 0.5;
    float Transmittance = Additive ? 1.0 : 1.0 - Alpha;
    float3 Color = Input.RadianceAndOpacity.rgb * Shape.rgb + Material.EdgeRadiance;
    if (Globals.FogParamsBindless != 0xFFFFFFFFu) {
        GpuFogParams Fog = FogParamsBuffers[NonUniformResourceIndex(Globals.FogParamsBindless)][0];
        float4 Volume = FogInFrontOf(Fog, Globals.FogIntegratedBindless, Input.Position.xy, ParticleViewDepth);
        Color *= saturate(Volume.a);
        if (!Additive) {
            Color += max(Volume.rgb, float3(0.0, 0.0, 0.0));
        }
    }
    Out.Color = float4(Color * Alpha, Transmittance);
    Out.Reactive = float4(Alpha, 0.0, 0.0, Transmittance);
    Out.Refraction = float4(0.0, 0.0, 0.0, 1.0);
    return Out;
}
