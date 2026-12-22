// The picture's exposed luminance in a coarse grid of screen cells and EV slices (a bilateral grid). Reading it at a
// pixel's own EV keeps light from leaking across an edge.
static const uint LocalExposureSlices = 32u;
static const uint LocalExposureTotalSlice = LocalExposureSlices;
static const uint3 LocalExposureGridSize = uint3(32u, 18u, LocalExposureSlices);
static const float LocalExposureMinEv = -14.0;
static const float LocalExposureEvRange = 20.0;

uint LocalExposureCell(uint2 Tile, uint Slice) {
    return (Slice * LocalExposureGridSize.y + Tile.y) * LocalExposureGridSize.x + Tile.x;
}

float ExposedEv(float3 ExposedColor) {
    return clamp(log2(max(dot(ExposedColor, float3(0.2126, 0.7152, 0.0722)), 1e-6)), LocalExposureMinEv,
                 LocalExposureMinEv + LocalExposureEvRange);
}

float EvToLocalExposureSlice(float Ev) {
    return (Ev - LocalExposureMinEv) / LocalExposureEvRange * float(LocalExposureGridSize.z - 1u);
}
