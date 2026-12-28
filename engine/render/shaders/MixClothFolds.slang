import Fullscreen;
import GpuTypes;

struct MixClothFoldsBindings {
    Texture2D Atlas;
    StructuredBuffer<uint> EntryStart;
    StructuredBuffer<uint> Entry;
    StructuredBuffer<GpuFoldWeight> Weight;
};
[[vk::binding(0, 3)]] ParameterBlock<MixClothFoldsBindings> Pass;

[[vk::push_constant]] ConstantBuffer<MixClothFoldsPushConstants> Push;

// The slope of the folds along the tangent and the bitangent, and how deep in a fold; what cook_cloth_folds of the
// cooker wrote as bytes, where 128 is 0.
float3 DecodeFolds(float3 Stored) {
    return (Stored * 255.0 - 128.0) / 127.0;
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    static const uint GroupCount = 7u;
    const uint2 Texel = uint2(Input.Position.xy);
    const uint2 Tile = Texel / FoldTileTexels;
    const uint2 InTile = Texel % FoldTileTexels;
    const uint TileIndex = Tile.y * FoldShownTilesPerRow + Tile.x;

    float3 Folds[GroupCount];
    // Of the strength of the folds: the mean square, the mean, and the sum of the squared parts.
    float3 Strength[GroupCount];
    for (uint Group = 0u; Group < GroupCount; ++Group) {
        Folds[Group] = float3(0.0);
        Strength[Group] = float3(0.0);
    }
    const uint End = Pass.EntryStart[TileIndex + 1u];
    for (uint Index = Pass.EntryStart[TileIndex]; Index < End; ++Index) {
        const uint Entry = Pass.Entry[Index];
        const GpuFoldWeight Example = Pass.Weight[Push.FirstWeight + (Entry >> 24u)];
        if (Example.Weight <= 0.0) {
            continue;
        }
        const uint Stored = Entry & 0xFFFFFFu;
        const uint2 Place = uint2(Stored % FoldAtlasTilesPerRow, Stored / FoldAtlasTilesPerRow) * FoldTileTexels;
        const float4 Sampled = Pass.Atlas.Load(int3(int2(Place + InTile), 0));
        const float Part = Example.Weight * Sampled.a;
        Folds[Example.Group] += DecodeFolds(Sampled.rgb) * Example.Weight;
        Strength[Example.Group] += float3(Part * Sampled.a, Part, Part * Part);
    }

    float Strongest = 1e-6;
    for (uint Group = 1u; Group < GroupCount; ++Group) {
        Strongest = max(Strongest, Strength[Group].x);
    }
    // The rest pose; the other examples hold what differs from it.
    float3 Mixed = Folds[0];
    for (uint Group = 1u; Group < GroupCount; ++Group) {
        // Averaging examples whose folds lie side by side makes them weaker than each is. How alike neighbors are was
        // measured: 0.7.
        const float Left = lerp(Strength[Group].z, Strength[Group].y * Strength[Group].y, 0.7);
        const float Restored = clamp(sqrt(Strength[Group].x / (Left + 1e-6)), 1.0, 1.5);
        Mixed += Folds[Group] * (Restored * Strength[Group].x / Strongest);
    }
    Mixed.xy *= min(1.0, 0.95 / max(length(Mixed.xy), 1e-4));
    return float4((Mixed.xy * 127.0 + 128.0) / 255.0, saturate(Mixed.z), 1.0);
}
