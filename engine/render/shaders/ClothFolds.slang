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
    const float2 InMap = (frac(Uv) - Instance.ClothFoldsFirstUv) / Instance.ClothFoldsUvSize;
    if (any(InMap != saturate(InMap))) {
        return Folds;
    }
    const TableTexture Map = TableTexture(Instance.ClothFoldsBindlessIndex);
    float Width, Height;
    Map.GetDimensions(Width, Height);
    // Halves that share their texels have a layer each, first the one with the mirrored texture.
    const float LayerCount = round(Height / Width);
    const float Layer = (TangentSign > 0.0) ? LayerCount - 1.0 : 0.0;
    const float HalfTexel = 0.5 / Width;
    const float2 InLayer = clamp(InMap, HalfTexel, 1.0 - HalfTexel);
    const float3 Sampled =
        Map.SampleLevel(float2(InLayer.x, (InLayer.y + Layer) / LayerCount), 0.0).rgb;
    const float2 Slope = (Sampled.xy * 255.0 - 128.0) / 127.0 * Instance.ClothFoldStrength;
    Folds.N = normalize(N * sqrt(saturate(1.0 - dot(Slope, Slope))) + T * Slope.x + B * Slope.y);
    Folds.Depth = Sampled.z * Instance.ClothFoldStrength;
    return Folds;
}
