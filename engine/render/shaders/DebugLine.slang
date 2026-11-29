struct LinePushConstants {
    float4x4 CameraRelativeViewProj;
};

[[vk::push_constant]] ConstantBuffer<LinePushConstants> Push;

struct LineVertexInput {
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float4 Color : COLOR0;
};

struct LineVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float4 Color : COLOR0;
};

[shader("vertex")]
LineVertexOutput VertexMain(LineVertexInput Input) {
    LineVertexOutput Output;
    Output.Position = mul(Push.CameraRelativeViewProj, float4(Input.Position, 1.0));
    Output.Color = Input.Color;
    return Output;
}

[shader("fragment")]
float4 FragmentMain(LineVertexOutput Input) : SV_Target0 {
    return Input.Color;
}
