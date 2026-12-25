import GpuTypes;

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
    // Positions are relative to the camera, so this keeps the line's place on screen and moves it in front of the
    // surface that it lies on.
    static const float SurfaceClearance = 0.998;
    Output.Position = mul(Push.CameraRelativeViewProj, float4(Input.Position * SurfaceClearance, 1.0));
    Output.Color = Input.Color;
    return Output;
}

[shader("fragment")]
float4 FragmentMain(LineVertexOutput Input) : SV_Target0 {
    return Input.Color;
}
