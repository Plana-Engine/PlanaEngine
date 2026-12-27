// What the passes that trace shadow rays share: where a ray starts, and which neighbours a penumbra is averaged over.
// The including file declares LoadTraced: what the rays found in rgb, and the stored width of the penumbra in a.
static const float StoredPenumbraPixels = 64.0;
static const float FilterShareOfPenumbra = 0.3;
static const float FilterMaxRadiusPixels = 12.0;
static const int FilterTaps = 8;
static const int SearchTaps = 6;

float PixelSizeAt(float ViewZ) {
    return 2.0 * HalfExtentAt(ViewZ).y * Push.Screen.InverseResolution.y;
}

// Clears the surface the ray leaves. Far away the depth image is coarser than the fixed part.
float RayStartOffsetM(float ViewZ) {
    const float DepthStepM = (Push.Screen.Orthographic != 0u) ? 0.0 : ViewZ * ViewZ / Push.Screen.NearPlane * 6.0e-8;
    return 0.005 + 4.0 * DepthStepM;
}

// The taps lie on the surface, so that a slanted one is filtered as wide as its penumbra looks there.
struct SurfaceTaps {
    float3 P;
    float3 N;
    float3 Side;
    float3 Up;
    float RadiusM;
    float Turn;

    // Where to read, and how much it counts.
    float3 Get(int Tap) {
        const float R = sqrt((float(Tap) + 0.5) / float(FilterTaps)) * RadiusM;
        const float Angle = Turn + float(Tap) * 2.3999632297;
        const float2 OnScreen = UvFromScreenView(P + (Side * cos(Angle) + Up * sin(Angle)) * R);
        const float2 TapUv = (floor(OnScreen / Push.Screen.InverseResolution) + 0.5) * Push.Screen.InverseResolution;
        const float OffPlaneM = abs(dot(LoadScreenView(TapUv) - P, N));
        return float3(TapUv, saturate(1.0 - OffPlaneM / (0.01 + 0.003 * P.z)));
    }
};

SurfaceTaps MakeSurfaceTaps(float2 Uv, float RadiusPixels, float Turn) {
    SurfaceTaps Taps;
    Taps.P = LoadScreenView(Uv);
    Taps.N = ReconstructScreenViewNormal(Uv, Taps.P, Push.Screen.InverseResolution);
    Taps.Side = normalize(cross(Taps.N, abs(Taps.N.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
    Taps.Up = cross(Taps.N, Taps.Side);
    Taps.RadiusM = RadiusPixels * PixelSizeAt(Taps.P.z);
    Taps.Turn = Turn;
    return Taps;
}

float StorePenumbra(float PenumbraM, float ViewZ) {
    return saturate(PenumbraM / (max(PixelSizeAt(ViewZ), 1e-6) * StoredPenumbraPixels));
}

// Where the penumbra is wider than the quad, its four rays are four samples of the same edge.
float QuadShare(float PenumbraM, float ViewZ) {
    const float WidestM = max(max(PenumbraM, QuadReadAcrossX(PenumbraM)),
                              max(QuadReadAcrossY(PenumbraM), QuadReadAcrossDiagonal(PenumbraM)));
    return saturate(WidestM / max(2.0 * PixelSizeAt(ViewZ), 1e-6) - 1.0);
}

float3 ShareInQuad(float3 Value, float Share) {
    const float3 Mean =
        0.25 * (Value + QuadReadAcrossX(Value) + QuadReadAcrossY(Value) + QuadReadAcrossDiagonal(Value));
    return lerp(Value, Mean, Share);
}

// How far to average around a pixel, or 0 where the rays of the neighbours found the same.
float FindFilterRadiusPixels(float2 Uv, float4 Center, float Turn, float SmallestDifference) {
    float3 Lowest = Center.rgb;
    float3 Highest = Center.rgb;
    float PenumbraSum = Center.a;
    float BlockedCount = (Center.a > 0.0) ? 1.0 : 0.0;
    for (int Tap = 0; Tap < SearchTaps; ++Tap) {
        const float Angle = Turn + float(Tap) * (2.0 * Pi / float(SearchTaps));
        const float ReachPixels = ((Tap & 1) != 0) ? 6.0 : 2.5;
        const float4 Traced =
            LoadTraced(Uv + float2(cos(Angle), sin(Angle)) * ReachPixels * Push.Screen.InverseResolution);
        Lowest = min(Lowest, Traced.rgb);
        Highest = max(Highest, Traced.rgb);
        PenumbraSum += Traced.a;
        BlockedCount += (Traced.a > 0.0) ? 1.0 : 0.0;
    }
    const float PenumbraPixels = PenumbraSum / max(BlockedCount, 1.0) * StoredPenumbraPixels;
    const float RadiusPixels = min(PenumbraPixels * FilterShareOfPenumbra, FilterMaxRadiusPixels);
    const bool Filters =
        any(Highest - Lowest > SmallestDifference) && RadiusPixels > 0.5 && SampleDeviceDepth(Uv) < 1.0;
    return Filters ? RadiusPixels : 0.0;
}
