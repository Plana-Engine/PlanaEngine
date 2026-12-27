import Fullscreen;

struct PresentBindings {
    SamplerState LinearClamp;
    Texture2D Picture;
};
[[vk::binding(0, 3)]] ParameterBlock<PresentBindings> Pass;

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    return float4(Pass.Picture.SampleLevel(Pass.LinearClamp, Input.Uv, 0.0).rgb, 1.0);
}
