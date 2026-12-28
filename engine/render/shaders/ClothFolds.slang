// The folds of a garment as its pose makes them.
struct ClothFolds {
    float3 N;
    // How deep in a fold, 0 to 1.
    float Depth;
};

ClothFolds SampleClothFolds(GpuInstanceData Instance, float2 Uv, float TangentSign, float3 T, float3 B, float3 N) {
    ClothFolds Folds = {N, 0.0};
    if (Instance.ClothFoldsBindlessIndex == InvalidBindlessIndex) {
        return Folds;
    }
    const TableTexture Places = TableTexture(Instance.ClothFoldPlacesBindlessIndex);
    uint TilesPerRow, PlaceRows;
    Places.GetDimensions(TilesPerRow, PlaceRows);
    // Halves that share their texels have a layer each, first the one with the mirrored texture.
    const uint FirstRow = (TangentSign > 0.0) ? PlaceRows - TilesPerRow : 0u;
    const float2 InTiles = frac(Uv) * float(TilesPerRow);
    const uint2 Tile = min(uint2(InTiles), TilesPerRow - 1u);
    const float2 PlaceBytes = Places.Load(Tile + uint2(0u, FirstRow)).rg * 255.0;
    const uint Place = uint(round(PlaceBytes.x + PlaceBytes.y * 256.0));
    if (Place == 0u) {
        return Folds;
    }
    const uint2 Shown = uint2((Place - 1u) % FoldShownTilesPerRow, (Place - 1u) / FoldShownTilesPerRow);
    const TableTexture Map = TableTexture(Instance.ClothFoldsBindlessIndex);
    float2 MapSize;
    Map.GetDimensions(MapSize.x, MapSize.y);
    // A rim of one texel around each tile is that of its neighbors.
    const float2 InMap =
        float2(Shown * FoldTileTexels) + 1.0 + (InTiles - float2(Tile)) * float(FoldTileInnerTexels);
    const float3 Sampled = Map.SampleLevel(InMap / MapSize, 0.0).rgb;
    const float2 Slope = (Sampled.xy * 255.0 - 128.0) / 127.0 * Instance.ClothFoldStrength;
    Folds.N = normalize(N * sqrt(saturate(1.0 - dot(Slope, Slope))) + T * Slope.x + B * Slope.y);
    Folds.Depth = Sampled.z * Instance.ClothFoldStrength;
    return Folds;
}
