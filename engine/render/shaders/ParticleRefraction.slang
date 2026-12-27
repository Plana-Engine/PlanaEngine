import GpuTypes;

struct ParticleRefractionBindings {
    SamplerState LinearClamp;
    Texture2D Shift;
    Texture2D Hdr;
};
[[vk::binding(0, 3)]] ParameterBlock<ParticleRefractionBindings> Pass;

[[vk::push_constant]] ConstantBuffer<ParticleRefractionPushConstants> Push;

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

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    float2 Shift = Pass.Shift.SampleLevel(Pass.LinearClamp, Input.Uv, 0.0).rg;
    float2 Uv = saturate(Input.Uv + Shift * Push.AspectScale);
    return Pass.Hdr.SampleLevel(Pass.LinearClamp, Uv, 0.0);
}
