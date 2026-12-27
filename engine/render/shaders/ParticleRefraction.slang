import Fullscreen;
import GpuTypes;

struct ParticleRefractionBindings {
    SamplerState LinearClamp;
    Texture2D Shift;
    Texture2D Hdr;
};
[[vk::binding(0, 3)]] ParameterBlock<ParticleRefractionBindings> Pass;

[[vk::push_constant]] ConstantBuffer<ParticleRefractionPushConstants> Push;

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    float2 Shift = Pass.Shift.SampleLevel(Pass.LinearClamp, Input.Uv, 0.0).rg;
    float2 Uv = saturate(Input.Uv + Shift * Push.AspectScale);
    return Pass.Hdr.SampleLevel(Pass.LinearClamp, Uv, 0.0);
}
