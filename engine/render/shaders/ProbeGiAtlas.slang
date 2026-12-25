import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];

#include "ProbeGi.slang"

[[vk::push_constant]] ConstantBuffer<GiPushConstants> Push;

[shader("vertex")]
float4 VertexMain(uint VertexId : SV_VertexID) : SV_Position {
    const float2 Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    return float4(Uv * 2.0 - 1.0, 0.0, 1.0);
}

// The buffer index that an atlas pixel shows. The outer ring repeats the texels across the octahedron's edges.
uint AtlasSourceIndex(uint2 Pixel, uint TexelCount) {
    const uint TileSize = TexelCount + 2u;
    const uint2 Tile = Pixel / TileSize;
    const uint Probe = Tile.y * GiAtlasProbesPerRow + Tile.x;
    if (Probe >= Push.TotalProbes) {
        discard;
    }
    const uint2 Texel = GiWrapTexel(int2(Pixel - Tile * TileSize) - 1, int(TexelCount));
    return (Probe * TexelCount + Texel.y) * TexelCount + Texel.x;
}

[shader("fragment")]
float4 IrradianceMain(float4 Position : SV_Position) : SV_Target0 {
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    const uint Index = AtlasSourceIndex(uint2(Position.xy), GiIrradianceTexels);
    return GiFloat4Buffers[NonUniformResourceIndex(Globals.GiIrradianceBindless)][Index] * Push.Exposure;
}

[shader("fragment")]
float2 DistanceMain(float4 Position : SV_Position) : SV_Target0 {
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    const uint Index = AtlasSourceIndex(uint2(Position.xy), GiDistanceTexels);
    return GiFloat2Buffers[NonUniformResourceIndex(Globals.GiDistanceBindless)][Index];
}
