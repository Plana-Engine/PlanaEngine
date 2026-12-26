import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4> FroxelReadBuffers[];
#include "FogVolume.slang"
[[vk::binding(1, 0)]] StructuredBuffer<GpuFogParams> FogParamsBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];

[[vk::push_constant]] ConstantBuffer<PrecipitationPushConstants> Push;

#include "LocalLighting.slang"
#include "PointShadows.slang"
#include "LightAtPoint.slang"
#include "SkyCover.slang"

static const float2 QuadCorners[6] = {
    float2(-1.0, -1.0), float2(1.0, -1.0), float2(1.0, 1.0),
    float2(-1.0, -1.0), float2(1.0, 1.0), float2(-1.0, 1.0),
};

struct DropVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Corner : TEXCOORD0;
    [[vk::location(1)]] nointerpolation float4 RadianceAndOpacity : COLOR0;
    [[vk::location(2)]] nointerpolation float ViewDepth : TEXCOORD1;
    [[vk::location(3)]] nointerpolation float4 SeedAndAge : TEXCOORD2;
};

struct DropFragmentOutput {
    float4 Color : SV_Target0;
    float4 Reactive : SV_Target1;
};

float3 HashDrop(uint Index) {
    uint3 V = uint3(Index, Index * 3u + 1u, Index * 7u + 5u) * 1664525u + 1013904223u;
    V.x += V.y * V.z;
    V.y += V.z * V.x;
    V.z += V.x * V.y;
    V ^= V >> 16u;
    V.x += V.y * V.z;
    V.y += V.z * V.x;
    V.z += V.x * V.y;
    return float3(V >> 8u) * (1.0 / 16777216.0);
}

DropVertexOutput HiddenDrop() {
    DropVertexOutput Out;
    Out.Position = float4(2.0, 2.0, 2.0, 1.0);
    Out.Corner = float2(0.0, 0.0);
    Out.RadianceAndOpacity = float4(0.0, 0.0, 0.0, 0.0);
    Out.ViewDepth = 1.0;
    Out.SeedAndAge = float4(0.0, 0.0, 0.0, 0.0);
    return Out;
}

// Where a drop has just hit the scene. Each splash starts anew at another place when its short life ends.
DropVertexOutput MakeSplash(GpuSceneGlobals Globals, uint Index, float2 Corner) {
    static const float LifeSec = 0.16;
    if (Globals.SkyCoverBindless == InvalidBindlessIndex) {
        return HiddenDrop();
    }
    const float Turn = Globals.PatternOriginAndTime.w / LifeSec + HashDrop(Index).x;
    const float3 Seed = HashDrop(Index + (uint(Turn) % 4096u) * 8192u);
    const float BoxM = Push.TravelAndBoxM.w;
    const float2 Across = (frac(Seed.xy - Globals.PatternOriginAndTime.xz / BoxM) - 0.5) * BoxM;
    const float3 Fall = normalize(Push.VelocityAndStreakSec.xyz);
    const float3 Ground = FindRainedOnPoint(Globals, float3(Across.x, 0.0, Across.y), Fall);
    const float DistanceM = length(Ground);
    const float Fade = saturate((0.5 * BoxM - DistanceM) / (0.4 * BoxM));
    const float RadiusM = Push.RadiusM * (0.5 + 0.9 * Seed.z * Seed.z);
    const float3 Side = normalize(cross(float3(0.0, 1.0, 0.0), -Ground / max(DistanceM, 1e-3)));
    const float3 Position = Ground * (1.0 - 0.02 / max(DistanceM, 0.1)) + Side * (Corner.x * RadiusM) +
                            float3(0.0, (Corner.y + 1.0) * RadiusM, 0.0);
    const float ViewDepth = -mul(Globals.CameraRelativeView, float4(Position, 1.0)).z;
    if (Fade <= 0.0 || ViewDepth <= Globals.CameraParams.x) {
        return HiddenDrop();
    }
    DropVertexOutput Out;
    Out.Position = mul(Globals.CameraRelativeViewProj, float4(Position, 1.0));
    Out.Corner = Corner;
    Out.RadianceAndOpacity = float4(LightAtPoint(Globals, Ground), Push.Opacity * Fade);
    Out.ViewDepth = ViewDepth;
    Out.SeedAndAge = float4(Seed, frac(Turn));
    return Out;
}

// Droplets thrown up from the middle of the lower edge, on their arcs.
float SplashShape(float2 Corner, float3 Seed, float Age) {
    static const uint DropletCount = 5u;
    float Shape = 0.0;
    [unroll]
    for (uint Droplet = 0u; Droplet < DropletCount; ++Droplet) {
        const float Turn = frac(Seed.x * 7.0 + float(Droplet) * 0.618);
        const float Reach = (float(Droplet) + 0.5) / float(DropletCount) * 2.0 - 1.0;
        const float Rise = 0.8 + 1.0 * Turn;
        const float2 Place = float2(Reach * 0.85 * Age, Rise * 4.0 * Age * (1.0 - Age) - 0.95);
        const float SizeShare = 0.11 + 0.07 * Turn;
        Shape = max(Shape, saturate(1.5 * (1.0 - length(Corner - Place) / SizeShare)));
    }
    return Shape * (1.0 - Age * Age);
}

// The drops fill a box of air around the camera. A drop that leaves on one side comes in on the other, so its place
// follows from its number and how far everything has fallen, and nothing has to be simulated.
[shader("vertex")]
DropVertexOutput VertexMain(uint VertexId : SV_VertexID) {
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    const uint DropIndex = VertexId / 6u;
    const float2 Corner = QuadCorners[VertexId % 6u];
    if (Push.Shape == PrecipitationSplash) {
        return MakeSplash(Globals, DropIndex, Corner);
    }
    const float3 Seed = HashDrop(DropIndex);
    const float3 More = HashDrop(DropIndex + 0x40000000u);
    float3 Center =
        (frac(Seed + (Push.TravelAndBoxM.xyz - Globals.PatternOriginAndTime.xyz) / Push.TravelAndBoxM.w) - 0.5) *
        Push.TravelAndBoxM.w;
    float3 Velocity = Push.VelocityAndStreakSec.xyz;
    if (Push.Shape == PrecipitationSnow) {
        const float Turn = Globals.PatternOriginAndTime.w * (0.6 + More.x * 1.2) + More.y * 2.0 * Pi;
        Center += float3(cos(Turn), 0.3 * sin(Turn * 1.7), sin(Turn)) * (0.06 + 0.12 * More.z);
    }

    const float ViewDepth = -mul(Globals.CameraRelativeView, float4(Center, 1.0)).z;
    const float DistanceM = length(Center);
    const float Fade = saturate((0.5 * Push.TravelAndBoxM.w - DistanceM) / (0.15 * Push.TravelAndBoxM.w)) *
                       saturate((DistanceM - Push.NearestM) / 0.3);
    if (ViewDepth <= Globals.CameraParams.x || Fade <= 0.0) {
        return HiddenDrop();
    }
    const float Open = SampleSkyOpenness(Globals, Center, 0.0);
    if (Open <= 0.5) {
        return HiddenDrop();
    }

    // Too thin for a pixel, a drop is drawn a pixel wide and as much fainter.
    const float PixelM = ViewDepth * 2.0 * Globals.CameraParams.z * Globals.ViewportSizeAndInverse.w;
    const float RadiusM = Push.RadiusM * (0.6 + 0.8 * More.z);
    const float DrawnRadiusM = max(RadiusM, 0.5 * PixelM);
    const float3 Along = Velocity * Push.VelocityAndStreakSec.w;
    const float HalfLengthM = 0.5 * length(Along);
    const float3 ToCamera = -Center / DistanceM;
    const float3 Axis = normalize(Velocity);
    const float3 Side = normalize(cross(Axis, ToCamera));
    const float3 Up = Push.Shape == PrecipitationSnow ? cross(ToCamera, Side) : Axis;
    const float DrawnHalfLengthM = max(HalfLengthM, DrawnRadiusM);
    const float3 Position = Center + Side * (Corner.x * DrawnRadiusM) + Up * (Corner.y * DrawnHalfLengthM);
    const float Coverage = (RadiusM / DrawnRadiusM) * (Push.Shape == PrecipitationSnow ? RadiusM / DrawnRadiusM : 1.0);

    DropVertexOutput Out;
    Out.Position = mul(Globals.CameraRelativeViewProj, float4(Position, 1.0));
    Out.Corner = Corner;
    Out.RadianceAndOpacity = float4(LightAtPoint(Globals, Center), Push.Opacity * Coverage * Fade);
    Out.ViewDepth = ViewDepth;
    Out.SeedAndAge = float4(More, 0.0);
    return Out;
}

[shader("fragment")]
DropFragmentOutput FragmentMain(DropVertexOutput Input) {
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    const float2 Uv = Input.Position.xy * Globals.ViewportSizeAndInverse.zw;
    const float DeviceDepth =
        BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Uv, 0.0).r;
    if (LinearizeSceneDepth(Globals, DeviceDepth) < Input.ViewDepth) {
        discard;
    }
    const float2 Inside = 1.0 - Input.Corner * Input.Corner;
    float Shape = Inside.x * Inside.y;
    if (Push.Shape == PrecipitationSnow) {
        Shape = saturate(1.6 * (1.0 - dot(Input.Corner, Input.Corner)));
    } else if (Push.Shape == PrecipitationSplash) {
        Shape = SplashShape(Input.Corner, Input.SeedAndAge.xyz, Input.SeedAndAge.w);
    }
    const float Alpha = Input.RadianceAndOpacity.a * Shape;
    if (Alpha <= 1e-3) {
        discard;
    }
    float3 Color = Input.RadianceAndOpacity.rgb;
    if (Globals.FogParamsBindless != 0xFFFFFFFFu) {
        const GpuFogParams Fog = FogParamsBuffers[NonUniformResourceIndex(Globals.FogParamsBindless)][0];
        const float4 Volume = FogInFrontOf(Fog, Globals.FogIntegratedBindless, Input.Position.xy, Input.ViewDepth);
        Color = Color * saturate(Volume.a) + max(Volume.rgb, float3(0.0, 0.0, 0.0));
    }
    DropFragmentOutput Out;
    Out.Color = float4(Color * Alpha, 1.0 - Alpha);
    Out.Reactive = float4(Alpha, 0.0, 0.0, 1.0 - Alpha);
    return Out;
}
