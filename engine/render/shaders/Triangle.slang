import Common;

struct TriangleVertexInput {
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float3 Color : COLOR0;
};

struct TriangleVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float3 Color : COLOR0;
};

[shader("vertex")]
TriangleVertexOutput VertexMain(TriangleVertexInput Input) {
    TriangleVertexOutput Output;
    Output.Position = float4(Input.Position, 1.0);
    Output.Color = Input.Color;
    return Output;
}

[shader("fragment")]
float4 FragmentMain(TriangleVertexOutput Input) : SV_Target0 {
    return float4(Input.Color, 1.0);
}
