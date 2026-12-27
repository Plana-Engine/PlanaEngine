import Fullscreen;
import GpuTypes;

struct SelectionOutlineBindings {
    SamplerState LinearClamp;
    Texture2D Mask;
};
[[vk::binding(0, 3)]] ParameterBlock<SelectionOutlineBindings> Pass;

[[vk::push_constant]] ConstantBuffer<SelectionOutlinePushConstants> Push;

float MaskAt(float2 Uv) {
    return Pass.Mask.SampleLevel(Pass.LinearClamp, Uv, 0.0).r;
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    if (MaskAt(Input.Uv) > 0.5) {
        discard;
    }

    const float2 Directions[8] = {
        float2(1.0, 0.0),          float2(-1.0, 0.0),
        float2(0.0, 1.0),          float2(0.0, -1.0),
        float2(0.70710678, 0.70710678),  float2(-0.70710678, 0.70710678),
        float2(0.70710678, -0.70710678), float2(-0.70710678, -0.70710678),
    };

    float MaxInner = 0.0;
    float SumOuter = 0.0;
    [unroll]
    for (int Index = 0; Index < 8; ++Index) {
        const float2 Direction = Directions[Index] * Push.InverseResolution;
        MaxInner = max(MaxInner, MaskAt(Input.Uv + Direction * 1.15));
        SumOuter += MaskAt(Input.Uv + Direction * Push.ThicknessPixels);
    }

    float Coverage = saturate(max(MaxInner, SumOuter * 0.25));
    if (Coverage <= 0.01) {
        discard;
    }

    return float4(Push.OutlineColor.rgb, Push.OutlineColor.a * Coverage);
}
