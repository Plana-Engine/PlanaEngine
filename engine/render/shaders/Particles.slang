import PbrCommon;

static const float NearFadeDistanceM = 0.25;
// Short, because a sprite laid flat is usually just above the surface it covers.
static const float FlatFadeDistanceM = 0.01;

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

#include "SixWayLight.slang"
#include "SpriteAxes.slang"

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
    [[vk::location(5)]] nointerpolation uint4 LightFromRightUpFront : TEXCOORD4;
    [[vk::location(6)]] nointerpolation uint3 LightFromLeftDownBack : TEXCOORD5;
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
    Out.Sprite = uint4(InvalidBindlessIndex, 0u, 0u, 0u);
    Out.Material = float4(0.0, 0.0, 0.0, 0.0);
    Out.LightFromRightUpFront = uint4(0u, 0u, 0u, 0u);
    Out.LightFromLeftDownBack = uint3(0u, 0u, 0u);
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
    Out.LightFromRightUpFront = uint4(0u, 0u, 0u, 0u);
    Out.LightFromLeftDownBack = uint3(0u, 0u, 0u);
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
    bool Standing = (Particle.Sprite.w & ParticleFlagStanding) != 0u;
    bool FacesEffect = (Particle.Sprite.w & ParticleFlagFacesEffect) != 0u;
    SpriteAxes Axes = MakeSpriteAxes(Particle, Push.CameraRight.xyz, Push.CameraUp.xyz);
    float3 Position = Axes.Center + Axes.X * (Corner.x * Radius) + Axes.Y * (Corner.y * Axes.HalfLength);

    ParticleVertexOutput Out;
    Out.Position = mul(Globals.CameraRelativeViewProj, float4(Position, 1.0));
    Out.Corner = Corner;
    Out.RadianceAndOpacity = float4(Particle.RadianceAndOpacity.rgb, saturate(Particle.RadianceAndOpacity.a));
    Out.DepthFadeAndBlend = float3(
        dot(Position, Push.CameraForward.xyz),
        FacesEffect ? FlatFadeDistanceM : max(Standing ? Radius * 0.25 : Radius, 0.05),
        (Particle.Sprite.w & ParticleFlagAdditive) != 0u ? 1.0 : 0.0);
    Out.Sprite = Particle.Sprite;
    Out.Material = Particle.Material;
    Out.LightFromRightUpFront = Particle.LightFromRightUpFront;
    Out.LightFromLeftDownBack = Particle.LightFromLeftDownBack.xyz;
    return Out;
}

GpuParticleEmitter SpriteEmitter(ParticleVertexOutput Input) {
    return EmitterBuffers[NonUniformResourceIndex(Push.EmitterBufferBindless)][asuint(Input.Material.w)];
}

float2 FlipbookUv(float2 Uv, uint Frame, uint Columns, uint Rows) {
    float2 Cell = float2(float(Frame % Columns), float((Frame / Columns) % Rows));
    return (Cell + Uv) / float2(float(Columns), float(Rows));
}

// Two neighbour frames of a flipbook and how far to blend from the first to the second.
struct FlipbookSample {
    float2 FirstUv;
    float2 SecondUv;
    float Blend;
};

// A motion texture says how far the picture moves by the next frame. Each frame is shifted to where its smoke is at the
// blended time, so shapes travel instead of fading over each other. It holds 0 to 1 for -0.1 to 0.1 of a frame's side.
static const float FlipbookMotionRange = 0.1;

FlipbookSample LocateFlipbook(ParticleVertexOutput Input, float2 Uv) {
    uint Columns = max(Input.Sprite.y & 0xFFFFu, 1u);
    uint Rows = max(Input.Sprite.y >> 16u, 1u);
    uint FrameCount = Columns * Rows;
    float Frame = asfloat(Input.Sprite.z);
    uint First = uint(Frame) % FrameCount;
    uint Second = First + 1u < FrameCount ? First + 1u : uint(SpriteEmitter(Input).Flipbook.z);
    FlipbookSample Out;
    Out.Blend = FrameCount > 1u ? frac(Frame) : 0.0;
    Out.FirstUv = FlipbookUv(Uv, First, Columns, Rows);
    Out.SecondUv = FlipbookUv(Uv, Second, Columns, Rows);
    uint MotionTexture = EmitterBuffers[NonUniformResourceIndex(Push.EmitterBufferBindless)][asuint(Input.Material.w)].FlipbookMotionBindless;
    if (MotionTexture != InvalidBindlessIndex && Out.Blend > 0.0) {
        Sampler2D Motion = BindlessTextures[NonUniformResourceIndex(MotionTexture)];
        float2 FromFirst = (Motion.Sample(Out.FirstUv).rg - 0.5) * (2.0 * FlipbookMotionRange);
        float2 ToSecond = (Motion.Sample(Out.SecondUv).rg - 0.5) * (2.0 * FlipbookMotionRange);
        Out.FirstUv = FlipbookUv(saturate(Uv - FromFirst * Out.Blend), First, Columns, Rows);
        Out.SecondUv = FlipbookUv(saturate(Uv + ToSecond * (1.0 - Out.Blend)), Second, Columns, Rows);
    }
    return Out;
}

float4 SampleFlipbook(uint TextureIndex, FlipbookSample At, float MipBias = 0.0) {
    Sampler2D Texture = BindlessTextures[NonUniformResourceIndex(TextureIndex)];
    float4 Sample = Texture.SampleBias(At.FirstUv, MipBias);
    if (At.Blend > 0.0) {
        Sample = lerp(Sample, Texture.SampleBias(At.SecondUv, MipBias), At.Blend);
    }
    return Sample;
}

float4 SpriteShape(ParticleVertexOutput Input, float2 Uv) {
    if (Input.Sprite.x == InvalidBindlessIndex) {
        if ((Input.Sprite.w & ParticleFlagRibbon) != 0u) {
            return float4(1.0, 1.0, 1.0, saturate(1.0 - Input.Corner.y * Input.Corner.y));
        }
        float RadiusSquared = dot(Input.Corner, Input.Corner);
        float Falloff = saturate(1.0 - RadiusSquared);
        return float4(1.0, 1.0, 1.0, Falloff * Falloff);
    }
    if ((Input.Sprite.w & ParticleFlagRibbon) != 0u) {
        return BindlessTextures[NonUniformResourceIndex(Input.Sprite.x)].Sample(Uv);
    }
    return SampleFlipbook(Input.Sprite.x, LocateFlipbook(Input, Uv));
}

struct SpriteSurface {
    float3 Radiance;
    float Opacity;
};

float2 DissolveMaskUv(ParticleVertexOutput Input, float2 Uv) {
    return Uv + Input.Material.z * float2(0.37, 0.71);
}

float SoftPositive(float Value, float Softness) {
    return 0.5 * (Value + sqrt(Value * Value + Softness * Softness));
}

// Dissolve on smoke: the noise takes thin smoke first, so round puffs get torn edges.
float EatThinSmoke(ParticleVertexOutput Input, float2 Uv, float Opacity) {
    GpuParticleEmitter Emitter = SpriteEmitter(Input);
    if (Emitter.DissolveMaskBindless == InvalidBindlessIndex) {
        return Opacity;
    }
    static const float LargeTears = 2.0;
    static const float FineTears = 5.0;
    Sampler2D Mask = BindlessTextures[NonUniformResourceIndex(Emitter.DissolveMaskBindless)];
    float2 MaskUv = DissolveMaskUv(Input, Uv);
    float Noise = lerp(Mask.Sample(MaskUv * LargeTears).r, Mask.Sample(MaskUv * FineTears).r, 0.4);
    float Amount = saturate(Input.Material.x);
    float Spared = Noise * (1.0 - pow(Amount, 4.0));
    float Left = max(pow(1.0 - min(Amount, 0.9999), 1.0 - Spared), 1e-4);
    // A straight cut would end the smoke in a hard line; the soft one leaves a wisp there.
    static const float Softness = 0.15;
    float Kept = SoftPositive((Opacity - (1.0 - Left)) / Left, Softness);
    float KeptOfNothing = SoftPositive((Left - 1.0) / Left, Softness);
    return saturate((Kept - KeptOfNothing) / (SoftPositive(1.0, Softness) - KeptOfNothing));
}

SpriteSurface ShadeSixWaySprite(ParticleVertexOutput Input, float2 Uv) {
    FlipbookSample At = LocateFlipbook(Input, Uv);
    // Far away, crisp shading on every small curl looks like wool. Close up, the finest mip is read anyway.
    static const float ShadingMipBias = 2.5;
    float3 Positive = SampleFlipbook(Input.Sprite.x, At, ShadingMipBias).rgb;
    float3 Negative = SampleFlipbook(SpriteEmitter(Input).SixWayNegativeBindless, At, ShadingMipBias).rgb;
    float Thickness = EatThinSmoke(Input, Uv, SampleFlipbook(Input.Sprite.x, At).a);
    SpriteSurface Out;
    // The particle's alpha thins the smoke itself, so a fading puff loses its edges before its middle.
    Out.Opacity = 1.0 - pow(1.0 - min(Thickness, 0.996), Input.RadianceAndOpacity.a);
    float3 Scattered = float3(0.0, 0.0, 0.0);
    for (uint Side = 0u; Side < 3u; ++Side) {
        Scattered += UnpackSharedExponent(Input.LightFromRightUpFront[Side]) * Positive[Side] +
            UnpackSharedExponent(Input.LightFromLeftDownBack[Side]) * Negative[Side];
    }
    Out.Radiance = Input.RadianceAndOpacity.rgb +
        Scattered * CornerShareAt(Input.LightFromRightUpFront.w, Input.Corner);
    return Out;
}

SpriteSurface ShadeSprite(ParticleVertexOutput Input, float2 Uv) {
    if ((Input.Sprite.w & ParticleFlagSixWayLight) != 0u) {
        return ShadeSixWaySprite(Input, Uv);
    }
    float4 Shape = SpriteShape(Input, Uv);
    SpriteSurface Out;
    Out.Radiance = Input.RadianceAndOpacity.rgb * Shape.rgb;
    Out.Opacity = Shape.a * Input.RadianceAndOpacity.a;
    return Out;
}

struct SpriteMaterial {
    float2 Uv;
    float Visible;
    float3 AddedRadiance;
    bool Burning;  // Has an emission texture.
};

SpriteMaterial ApplySpriteMaterial(ParticleVertexOutput Input, float2 Uv) {
    SpriteMaterial Out;
    Out.Uv = Uv;
    Out.Visible = 1.0;
    Out.AddedRadiance = float3(0.0, 0.0, 0.0);
    Out.Burning = false;
    if ((Input.Sprite.w & ParticleFlagMaterial) == 0u) {
        return Out;
    }
    GpuParticleEmitter Emitter = SpriteEmitter(Input);
    float Age = Input.Material.y;
    float2 MaskUv = DissolveMaskUv(Input, Uv);
    if (Emitter.DistortionMaskBindless != InvalidBindlessIndex) {
        Sampler2D Mask = BindlessTextures[NonUniformResourceIndex(Emitter.DistortionMaskBindless)];
        float2 Shift = Mask.Sample(MaskUv + Emitter.UvMotion.zw * Age).rg;
        Out.Uv += (Shift - 0.5) * 2.0 * Emitter.Distortion.x;
    }
    Out.Uv += Emitter.UvMotion.xy * Age;
    if (Emitter.AlphaMaskBindless != InvalidBindlessIndex) {
        Out.Visible = BindlessTextures[NonUniformResourceIndex(Emitter.AlphaMaskBindless)].Sample(Uv).a;
    }
    if (Emitter.EmissionBindless != InvalidBindlessIndex) {
        float4 Emission = SampleFlipbook(Emitter.EmissionBindless, LocateFlipbook(Input, Out.Uv));
        Out.AddedRadiance = Emission.rgb * (Emission.a * Emitter.SizeAndEmissive.z);
        Out.Burning = true;
    }
    bool Smoke = (Input.Sprite.w & ParticleFlagSixWayLight) != 0u;
    if (Emitter.DissolveMaskBindless != InvalidBindlessIndex && !Smoke) {
        float Mask = BindlessTextures[NonUniformResourceIndex(Emitter.DissolveMaskBindless)].Sample(MaskUv).r;
        float Above = Mask - Input.Material.x;
        Out.Visible *= Input.Material.x <= 0.0 ? 1.0 : saturate(Above / 0.02);
        float EdgeWidth = Emitter.DissolveEdge.w;
        if (EdgeWidth > 0.0 && Input.Material.x > 0.0) {
            Out.AddedRadiance += Emitter.DissolveEdge.rgb * (1.0 - saturate(Above / EdgeWidth)) * Out.Visible;
        }
    }
    return Out;
}

float2 RefractionShift(ParticleVertexOutput Input, float2 Uv) {
    GpuParticleEmitter Emitter = SpriteEmitter(Input);
    float2 Direction = float2(SpriteShape(Input, Uv).r, SpriteShape(Input, Uv + float2(0.37, 0.61)).r) * 2.0 - 1.0;
    return Direction * Emitter.Distortion.y;
}

[shader("fragment")]
ParticleFragmentOutput FragmentMain(ParticleVertexOutput Input) {
    SpriteMaterial Material =
        ApplySpriteMaterial(Input, float2(Input.Corner.x * 0.5 + 0.5, 0.5 - Input.Corner.y * 0.5));
    SpriteSurface Surface = ShadeSprite(Input, Material.Uv);
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    float Near = Globals.CameraParams.x;

    float2 Uv = Input.Position.xy * Globals.ViewportSizeAndInverse.zw;
    float DeviceDepth = BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Uv, 0.0).r;
    float SceneViewDepth = LinearizeSceneDepth(Globals, DeviceDepth);
    float ParticleViewDepth = Input.DepthFadeAndBlend.x;
    // A cloud that burns inside is a ball, not a flat card: its middle bulges towards the viewer, so it meets the ground
    // in a curve instead of one straight line.
    float Bulge = Material.Burning ? sqrt(saturate(1.0 - dot(Input.Corner, Input.Corner))) : 0.0;
    float Fade = saturate((SceneViewDepth - ParticleViewDepth) / Input.DepthFadeAndBlend.y + Bulge);
    Fade *= saturate((ParticleViewDepth - Near) / NearFadeDistanceM);

    float Alpha = Surface.Opacity * Material.Visible * Fade;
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
    // Fire is far brighter than white, so a faint rest of it would still end in a hard edge.
    Material.AddedRadiance *= Material.Burning ? Fade * Fade : 1.0;
    bool Additive = Input.DepthFadeAndBlend.z > 0.5;
    float Transmittance = Additive ? 1.0 : 1.0 - Alpha;
    float3 Color = Surface.Radiance + Material.AddedRadiance;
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
