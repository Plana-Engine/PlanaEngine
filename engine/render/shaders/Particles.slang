// Particle sprites (ParticleSimulate.slang): camera-facing quads with soft round edges, drawn into the HDR color
// after the transparent and fog passes, before TAA. No vertex buffer: vertex 6 * i + corner of the draw is corner
// `corner` of the i-th sprite in back-to-front order, read through the sorted (key, draw index) pairs. The draw covers
// every particle slot; vertices past this frame's sprite count (stats word 0) fall outside the view.
//
// There is no depth attachment. The fragment reads the scene depth itself and fades the sprite out where it nears
// an opaque surface (soft particles), which also hides it behind one. Output (radiance * alpha, transmittance) is
// blended as dst * a + src, so one pipeline draws both blend modes: alpha-blended particles pass 1 - alpha as the
// transmittance and additive ones pass 1.

import PbrCommon;

struct ParticlePushConstants {
    uint GlobalsBufferBindless;
    uint DrawBufferBindless;
    uint DepthTextureBindless;
    // Particle slots (the most sprites this frame can have).
    uint SlotCount;
    uint SortKeyBufferBindless;
    uint StatsBufferBindless;
    uint Reserved0;
    uint Reserved1;
    float4 CameraRight;
    float4 CameraUp;
    float4 CameraForward;
};

// Matches GpuParticle in RendererGpuTypes.h (written by ParticleSimulate.slang).
struct GpuParticle {
    float4 PositionAndSize;  // camera-relative center, diameter in meters
    float4 Color;            // linear rgb (albedo when lit), a = opacity
    float4 EmissiveAndFlags; // pre-exposed emitted radiance, w = flag bits
};

// GpuParticle.EmissiveAndFlags.w bits (ParticleFlag* in RendererGpuTypes.h).
static const uint ParticleFlagLit = 1u;
static const uint ParticleFlagAdditive = 2u;
// Sprites fade in over this distance in front of the near plane, so one passing the camera never fills the view.
static const float NearFadeDistanceM = 0.25;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuParticle> ParticleBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint2> SortKeyBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> StatsBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];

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
};

// Sun and sky light on a sprite (no normal: half the sun's direct term plus the sky from above, like a thin cloud).
float3 ParticleLight(GpuSceneGlobals Globals) {
    float3 SunRadiance = Globals.SunColorAndIblIntensity.rgb * Globals.SunDirectionAndIntensity.w;
    float3 Irradiance = Globals.SkyHorizonColor.rgb * 0.5;
    if (Globals.IrradianceCubeBindless != 0xFFFFFFFFu) {
        Irradiance =
            BindlessCubemaps[NonUniformResourceIndex(Globals.IrradianceCubeBindless)]
                .SampleLevel(float3(0.0, 1.0, 0.0), 0.0)
                .rgb;
    }
    return SunRadiance * (0.5 / Pi) + Irradiance * Globals.SunColorAndIblIntensity.w;
}

[shader("vertex")]
ParticleVertexOutput VertexMain(uint VertexId : SV_VertexID) {
    ParticleVertexOutput Out;
    uint SpriteIndex = VertexId / 6u;
    uint SpriteCount = StatsBuffers[NonUniformResourceIndex(Push.StatsBufferBindless)][0];
    if (SpriteIndex >= min(SpriteCount, Push.SlotCount)) {
        Out.Position = float4(2.0, 2.0, 2.0, 1.0);
        Out.Corner = float2(0.0, 0.0);
        Out.RadianceAndOpacity = float4(0.0, 0.0, 0.0, 0.0);
        Out.DepthFadeAndBlend = float3(0.0, 1.0, 0.0);
        return Out;
    }
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    uint DrawIndex = SortKeyBuffers[NonUniformResourceIndex(Push.SortKeyBufferBindless)][SpriteIndex].y;
    GpuParticle Particle = ParticleBuffers[NonUniformResourceIndex(Push.DrawBufferBindless)][DrawIndex];

    float2 Corner = QuadCorners[VertexId % 6u];
    float Radius = Particle.PositionAndSize.w * 0.5;
    float3 Center = Particle.PositionAndSize.xyz;
    float3 Position = Center + (Push.CameraRight.xyz * Corner.x + Push.CameraUp.xyz * Corner.y) * Radius;

    uint Flags = uint(Particle.EmissiveAndFlags.w + 0.5);
    float3 Radiance = Particle.EmissiveAndFlags.rgb;
    if ((Flags & ParticleFlagLit) != 0u) {
        Radiance += Particle.Color.rgb * ParticleLight(Globals);
    }

    Out.Position = mul(Globals.CameraRelativeViewProj, float4(Position, 1.0));
    Out.Corner = Corner;
    Out.RadianceAndOpacity = float4(Radiance, saturate(Particle.Color.a));
    Out.DepthFadeAndBlend = float3(
        dot(Position, Push.CameraForward.xyz),
        max(Radius, 0.05),
        (Flags & ParticleFlagAdditive) != 0u ? 1.0 : 0.0);
    return Out;
}

[shader("fragment")]
float4 FragmentMain(ParticleVertexOutput Input) : SV_Target0 {
    float RadiusSquared = dot(Input.Corner, Input.Corner);
    if (RadiusSquared >= 1.0) {
        discard;
    }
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

    float Falloff = 1.0 - RadiusSquared;
    float Alpha = Input.RadianceAndOpacity.a * Falloff * Falloff * Fade;
    if (Alpha <= 1e-4) {
        discard;
    }
    float Transmittance = Input.DepthFadeAndBlend.z > 0.5 ? 1.0 : 1.0 - Alpha;
    return float4(Input.RadianceAndOpacity.rgb * Alpha, Transmittance);
}
