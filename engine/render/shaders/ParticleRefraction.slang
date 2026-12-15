// Applies the screen shift that Distortion particle sprites added to the refraction target (Particles.slang output 2):
// each pixel of the HDR color is read again from its shifted place (shift in view heights). Runs once after every
// transparent pass, into a second HDR target that TAA reads instead, only on frames with a Distortion emitter.

struct ParticleRefractionPushConstants {
    uint HdrTextureBindless;
    uint ShiftTextureBindless;
    float2 AspectScale; // view height / width, 1
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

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
    float2 Shift = BindlessTextures[NonUniformResourceIndex(Push.ShiftTextureBindless)].SampleLevel(Input.Uv, 0.0).rg;
    float2 Uv = saturate(Input.Uv + Shift * Push.AspectScale);
    return BindlessTextures[NonUniformResourceIndex(Push.HdrTextureBindless)].SampleLevel(Uv, 0.0);
}
