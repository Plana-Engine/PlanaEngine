import GpuTypes;

struct DepthOfFieldBindings {
    SamplerState LinearClamp;
    SamplerState NearestClamp;
    Texture2D Depth;
    Texture2D Hdr;
};
[[vk::binding(0, 3)]] ParameterBlock<DepthOfFieldBindings> Pass;

[[vk::push_constant]] ConstantBuffer<DofPushConstants> Push;

struct FullscreenOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
FullscreenOutput VertexMain(uint VertexId : SV_VertexID) {
    FullscreenOutput Out;
    Out.Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    Out.Position = float4(Out.Uv * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

float SampleViewDepth(float2 Uv) {
    float DeviceDepth =
        Pass.Depth.SampleLevel(Pass.NearestClamp, Uv, 0.0).r;
    return (Push.NearPlane * Push.FarPlane) /
           max(Push.FarPlane - DeviceDepth * (Push.FarPlane - Push.NearPlane), 1e-6);
}

float ComputeCocRadiusPixels(float ViewDepth) {
    float Diameter = Push.CocPixelScale * abs(Push.FocusDistance - ViewDepth) / max(ViewDepth, 1e-3);
    return min(Diameter * 0.5, Push.MaxCocRadiusPixels);
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    static const float GoldenAngle = 2.39996323;

    float2 Uv = Input.Uv;
    float4 Center =
        Pass.Hdr.SampleLevel(Pass.LinearClamp, Uv, 0.0);
    float CenterDepth = SampleViewDepth(Uv);
    float CenterSize = ComputeCocRadiusPixels(CenterDepth);

    float3 Accumulated = Center.rgb;
    float Total = 1.0;
    float Step = max(Push.RadiusStepScale, 0.25);
    float Radius = Step;
    float Angle = 0.0;

    for (int Tap = 0; Tap < 160 && Radius < Push.MaxCocRadiusPixels; ++Tap) {
        float2 TapUv = Uv + float2(cos(Angle), sin(Angle)) * Push.InverseResolution * Radius;
        float3 TapColor =
            Pass.Hdr.SampleLevel(Pass.LinearClamp, TapUv, 0.0).rgb;
        float TapDepth = SampleViewDepth(TapUv);
        float TapSize = ComputeCocRadiusPixels(TapDepth);
        if (TapDepth > CenterDepth) {
            TapSize = clamp(TapSize, 0.0, CenterSize * 2.0);
        }
        float Coverage = smoothstep(Radius - 0.5, Radius + 0.5, TapSize);
        Accumulated += lerp(Accumulated / Total, TapColor, Coverage);
        Total += 1.0;
        Radius += Step / Radius;
        Angle += GoldenAngle;
    }

    return float4(Accumulated / Total, Center.a);
}
