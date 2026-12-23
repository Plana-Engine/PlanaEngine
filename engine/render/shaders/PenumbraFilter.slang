// What the passes that trace shadow rays share: where a ray starts, and which neighbours a penumbra is averaged over.
static const float StoredPenumbraPixels = 64.0;
static const float FilterShareOfPenumbra = 0.3;
static const float FilterMaxRadiusPixels = 12.0;
static const int FilterTaps = 8;
static const int SearchTaps = 6;

float PixelSizeAt(float ViewZ) {
    return 2.0 * HalfExtentAt(ViewZ).y * Push.DepthInverseResolution.y;
}

// Clears the surface the ray leaves. Far away the depth image is coarser than the fixed part.
float RayStartOffsetM(float ViewZ) {
    const float DepthStepM = (Push.Orthographic != 0u) ? 0.0 : ViewZ * ViewZ / Push.NearPlane * 6.0e-8;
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
        const float2 OnScreen = UvFromViewPosition(P + (Side * cos(Angle) + Up * sin(Angle)) * R);
        const float2 TapUv = (floor(OnScreen / Push.DepthInverseResolution) + 0.5) * Push.DepthInverseResolution;
        const float OffPlaneM = abs(dot(LoadViewPosition(TapUv) - P, N));
        return float3(TapUv, saturate(1.0 - OffPlaneM / (0.01 + 0.003 * P.z)));
    }
};

SurfaceTaps MakeSurfaceTaps(float2 Uv, float RadiusPixels, float Turn) {
    SurfaceTaps Taps;
    Taps.P = LoadViewPosition(Uv);
    Taps.N = ReconstructViewNormal(Uv, Taps.P, Push.DepthInverseResolution);
    Taps.Side = normalize(cross(Taps.N, abs(Taps.N.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
    Taps.Up = cross(Taps.N, Taps.Side);
    Taps.RadiusM = RadiusPixels * PixelSizeAt(Taps.P.z);
    Taps.Turn = Turn;
    return Taps;
}
