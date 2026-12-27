// The triangle over the whole target that every fullscreen pass draws.
module Fullscreen;

public struct FullscreenOutput {
    public float4 Position : SV_Position;
    // From the top left corner.
    [[vk::location(0)]] public float2 Uv : TEXCOORD0;
};

FullscreenOutput CornerAtDepth(uint VertexId, float Depth) {
    FullscreenOutput Out;
    Out.Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    Out.Position = float4(Out.Uv.x * 2.0 - 1.0, 1.0 - Out.Uv.y * 2.0, Depth, 1.0);
    return Out;
}

[shader("vertex")]
public FullscreenOutput VertexMain(uint VertexId : SV_VertexID) {
    return CornerAtDepth(VertexId, 0.0);
}

// Behind everything, for the sky.
[shader("vertex")]
public FullscreenOutput FarVertexMain(uint VertexId : SV_VertexID) {
    return CornerAtDepth(VertexId, 1.0);
}
