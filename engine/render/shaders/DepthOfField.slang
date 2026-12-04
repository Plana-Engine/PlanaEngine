// Physically based thin-lens Bokeh depth of field (single-pass scatter-as-gather on a golden-angle
// spiral). Circle of confusion comes from focus distance, f-stop, and the focal length implied by
// the camera FOV; near-field samples bleed over in-focus pixels while far-field samples are
// clamped so sharp foreground silhouettes do not leak onto the blurred background.

struct DofPushConstants {
    uint HdrTextureBindless;
    uint DepthTextureBindless;
    float2 InverseResolution;
    float NearPlane;
    float FarPlane;
    float FocusDistance;
    float CocPixelScale; // CocDiameterPixels(D) = CocPixelScale * |FocusDistance - D| / D
    float MaxCocRadiusPixels;
    float RadiusStepScale;
    float Reserved0;
    float Reserved1;
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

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
        BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Uv, 0.0).r;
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
        BindlessTextures[NonUniformResourceIndex(Push.HdrTextureBindless)].SampleLevel(Uv, 0.0);
    float CenterDepth = SampleViewDepth(Uv);
    float CenterSize = ComputeCocRadiusPixels(CenterDepth);

    float3 Accumulated = Center.rgb;
    float Total = 1.0;
    float Step = max(Push.RadiusStepScale, 0.25);
    float Radius = Step;
    float Angle = 0.0;

    // Bounded loop: the spiral radius grows by Step / Radius per tap.
    for (int Tap = 0; Tap < 160 && Radius < Push.MaxCocRadiusPixels; ++Tap) {
        float2 TapUv = Uv + float2(cos(Angle), sin(Angle)) * Push.InverseResolution * Radius;
        float3 TapColor =
            BindlessTextures[NonUniformResourceIndex(Push.HdrTextureBindless)].SampleLevel(TapUv, 0.0).rgb;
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
