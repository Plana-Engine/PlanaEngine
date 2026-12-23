import PbrCommon;

// Fills a tile of the local shadow atlas, and of its caster map, with the same tile of the still layer or with nothing.

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

[[vk::push_constant]] ConstantBuffer<ShadowTileFillPushConstants> Push;

static const uint NoLayer = 0xFFFFFFFFu;

[shader("vertex")]
float4 VertexMain(uint VertexId : SV_VertexID) : SV_Position {
    const float2 Uv = float2((VertexId << 1) & 2, VertexId & 2);
    return float4(Uv * 2.0 - 1.0, 0.0, 1.0);
}

float LoadLayerDepth(int2 Texel) {
    if (Push.LayerDepthBindless == NoLayer) {
        return 1.0;
    }
    return BindlessTextures[NonUniformResourceIndex(Push.LayerDepthBindless)].Load(int3(Texel, 0)).r;
}

[shader("fragment")]
float FragmentMain(float4 Position : SV_Position) : SV_Depth {
    return LoadLayerDepth(int2(Position.xy));
}

struct TileWithCaster {
    float Caster : SV_Target0;
    float Depth : SV_Depth;
};

[shader("fragment")]
TileWithCaster FragmentMainWithCaster(float4 Position : SV_Position) {
    const int2 Texel = int2(Position.xy);
    TileWithCaster Out;
    Out.Depth = LoadLayerDepth(Texel);
    Out.Caster = 0.0;
    if (Push.LayerCasterBindless != NoLayer) {
        Out.Caster = BindlessTextures[NonUniformResourceIndex(Push.LayerCasterBindless)].Load(int3(Texel, 0)).r;
    }
    return Out;
}
