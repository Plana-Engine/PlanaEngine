import PbrCommon;

struct SkyboxPushConstants {
    uint GlobalsBufferBindless;
    uint Reserved0;
    uint Reserved1;
    uint Reserved2;
};

[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];

[[vk::push_constant]] ConstantBuffer<SkyboxPushConstants> Push;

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
    float3 RayDir = normalize(FarWorld.xyz / max(abs(FarWorld.w), 1e-6));

    float3 SkyColor;
    if (Globals.SkyCubeBindless != 0xFFFFFFFFu) {
        SkyColor =
            BindlessCubemaps[NonUniformResourceIndex(Globals.SkyCubeBindless)].SampleLevel(RayDir, 0.0).rgb;
    } else {
        SkyColor = EvaluateAnalyticalSky(RayDir, Globals.SunDirectionAndIntensity.xyz,
                                         Globals.SkyZenithColor.rgb, Globals.SkyHorizonColor.rgb,
                                         Globals.GroundAlbedoColor.rgb);
    }

    float4 CurrClip = mul(Globals.UnjitteredViewProj, float4(RayDir * 500.0, 1.0));
    float4 PrevClip = mul(Globals.PreviousUnjitteredViewProj, float4(RayDir * 500.0, 1.0));
    float2 Velocity = float2(2.0, 2.0);
    if (CurrClip.w > 1e-3 && PrevClip.w > 1e-3) {
        float2 CurrUv = float2((CurrClip.x / CurrClip.w) * 0.5 + 0.5,
                               0.5 - (CurrClip.y / CurrClip.w) * 0.5);
        float2 PrevUv = float2((PrevClip.x / PrevClip.w) * 0.5 + 0.5,
                               0.5 - (PrevClip.y / PrevClip.w) * 0.5);
        Velocity = CurrUv - PrevUv;
    }

    SkyboxFragmentOutput Out;
    Out.Color = float4(SkyColor * max(Globals.SunColorAndIblIntensity.w, 0.1), 1.0);
    Out.Velocity = Velocity;
    return Out;
}
