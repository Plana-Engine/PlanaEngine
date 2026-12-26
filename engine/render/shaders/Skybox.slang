import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];

[[vk::push_constant]] ConstantBuffer<SkyboxPushConstants> Push;

#include "SkyLight.slang"
#include "SkyAtmosphere.slang"
#include "SkyClouds.slang"

static const float SunDiscRadius = 0.00465;
static const float SunDiscSolidAngle = Pi * SunDiscRadius * SunDiscRadius;
static const float LargestDiscLight = 60000.0;

// The sun itself, as bright as its light spread over the disc.
float3 SunDisc(GpuSceneGlobals Globals, float3 Direction) {
    if (Direction.y < cos(HorizonZenithAngle(Globals.CameraRadiusKm))) {
        return float3(0.0, 0.0, 0.0);
    }
    const float Distance = length(Direction - normalize(Globals.DirectionToSunAndIntensity.xyz));
    const float PixelWidth = 2.0 * Globals.CameraParams.z * Globals.ViewportSizeAndInverse.w;
    const float Share = saturate((SunDiscRadius - Distance) / PixelWidth + 0.5);
    const float3 Light = Globals.SunColorAndIblIntensity.rgb * Globals.DirectionToSunAndIntensity.w;
    return Share * min(Light / SunDiscSolidAngle, LargestDiscLight);
}

struct SkyboxVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
SkyboxVertexOutput VertexMain(uint VertexId : SV_VertexID) {
    SkyboxVertexOutput Out;
    Out.Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    Out.Position = float4(Out.Uv * 2.0 - 1.0, 1.0, 1.0);
    return Out;
}

struct SkyboxFragmentOutput {
    float4 Color : SV_Target0;
    float2 Velocity : SV_Target1;
};

[shader("fragment")]
SkyboxFragmentOutput FragmentMain(SkyboxVertexOutput Input) {
    GpuSceneGlobals Globals =
        SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];

    float2 ClipXy = float2(Input.Uv.x * 2.0 - 1.0, 1.0 - Input.Uv.y * 2.0);
    float4 FarWorld = mul(Globals.InverseViewProj, float4(ClipXy, 1.0, 1.0));
    float3 RayDirection = normalize(FarWorld.xyz / max(abs(FarWorld.w), 1e-6));

    float3 SkyColor;
    float CloudOpening = 1.0;
    if (Globals.SkyTableBindless != 0xFFFFFFFFu) {
        const float3 LightDirection = normalize(Globals.DirectionToSunAndIntensity.xyz);
        const float PixelAngle = 2.0 * Globals.CameraParams.z * Globals.ViewportSizeAndInverse.w;
        const float4 Clouds = CloudsBefore(Globals.Clouds, Globals.SkyTableBindless, Globals.CameraRadiusKm,
                                           RayDirection, LightDirection, PixelAngle);
        CloudOpening = Clouds.a;
        SkyColor = SampleSkyTable(Globals.SkyTableBindless, Globals.CameraRadiusKm, RayDirection, LightDirection) *
                       Clouds.a +
                   Clouds.rgb;
    } else if (Globals.SkyCubeBindless != 0xFFFFFFFFu) {
        SkyColor =
            BindlessCubemaps[NonUniformResourceIndex(Globals.SkyCubeBindless)].SampleLevel(RayDirection, 0.0).rgb;
    } else {
        SkyColor = EvaluateAnalyticalSky(RayDirection, Globals.DirectionToSunAndIntensity.xyz,
                                         Globals.DirectionToSunAndIntensity.w > 0.0,
                                         Globals.SkyZenithColor.rgb, Globals.SkyHorizonColor.rgb,
                                         Globals.GroundAlbedoColor.rgb);
    }

    float4 CurrentClip = mul(Globals.UnjitteredViewProj, float4(RayDirection * 500.0, 1.0));
    float4 PreviousClip = mul(Globals.PreviousUnjitteredViewProj, float4(RayDirection * 500.0, 1.0));
    float2 Velocity = float2(2.0, 2.0);
    if (CurrentClip.w > 1e-3 && PreviousClip.w > 1e-3) {
        float2 CurrentUv = float2((CurrentClip.x / CurrentClip.w) * 0.5 + 0.5,
                               0.5 - (CurrentClip.y / CurrentClip.w) * 0.5);
        float2 PreviousUv = float2((PreviousClip.x / PreviousClip.w) * 0.5 + 0.5,
                               0.5 - (PreviousClip.y / PreviousClip.w) * 0.5);
        Velocity = CurrentUv - PreviousUv;
    }

    SkyboxFragmentOutput Out;
    Out.Color = float4(DarkenByClouds(Globals, SkyColor * Globals.SunColorAndIblIntensity.w, RayDirection), 1.0);
    Out.Color.rgb *= CloudRelief(Globals, RayDirection);
    if (Push.ShowsSunDisc != 0u && Globals.SkyTableBindless != 0xFFFFFFFFu) {
        Out.Color.rgb += SunDisc(Globals, RayDirection) * (CloudOpening * (1.0 - Globals.CloudSunlightAndCover.w));
    }
    if (VisualizationModeHidesSky(Globals.VisualizationMode)) {
        Out.Color = float4(0.0, 0.0, 0.0, 1.0);
    }
    Out.Velocity = Velocity;
    return Out;
}
