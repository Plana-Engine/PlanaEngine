// The integrated volumetric fog (Volumetrics.slang): its parameters and reads of the froxel buffers, shared by the
// fog apply pass and the transparent surfaces and particles drawn after it (which fog themselves at their own depth).
//
// Textually included after a `StructuredBuffer<float4> FroxelReadBuffers[]` declaration.

// Matches GpuFogParams in RendererGpuTypes.h.
struct GpuFogParams {
    float4x4 ViewToCameraRelative;
    float4x4 PreviousViewProjFromCurrent;
    uint GridX;
    uint GridY;
    uint GridZ;
    uint TilePixels;
    float4 DepthParams;      // near, far, log(far / near), 1 / log(far / near)
    float4 AlbedoAndDensity; // scattering albedo rgb, uniform extinction per meter
    float4 HeightFog;        // density, camera-relative base y, falloff, anisotropy g
    float4 LightScales;      // sun scale, local light scale, temporal blend, history valid (0 / 1)
    float4 AmbientAndJitter; // ambient in-scatter radiance rgb, slice jitter [0, 1)
    uint BeamCount;
    uint BeamSteps;
    uint FrameIndex;
    uint Flags; // bits 0..1: beam method, bit 2: StableFroxels, bit 3: XY jitter
    uint4 BeamLightIndices[16];
};

static const uint FogFlagStableFroxels = 1u << 2u;

uint FroxelIndex(GpuFogParams Fog, uint X, uint Y, uint Z) {
    return (Z * Fog.GridY + Y) * Fog.GridX + X;
}

// View depth of a continuous slice coordinate (0 = near, GridZ = far).
float SliceToDepth(GpuFogParams Fog, float Slice) {
    return Fog.DepthParams.x * exp(Slice / float(Fog.GridZ) * Fog.DepthParams.z);
}

float DepthToSlice(GpuFogParams Fog, float Depth) {
    return log(max(Depth, Fog.DepthParams.x) / Fog.DepthParams.x) * Fog.DepthParams.w * float(Fog.GridZ);
}

// Trilinear read of a froxel buffer. Coordinate is in froxel units with cell centers at i + 0.5.
float4 SampleFroxels(GpuFogParams Fog, uint BufferBindless, float3 Coordinate) {
    float3 C = Coordinate - 0.5;
    float3 MaxC = float3(float(Fog.GridX - 1u), float(Fog.GridY - 1u), float(Fog.GridZ - 1u));
    C = clamp(C, float3(0.0, 0.0, 0.0), MaxC);
    uint3 I0 = uint3(floor(C));
    uint3 I1 = min(I0 + 1u, uint3(Fog.GridX - 1u, Fog.GridY - 1u, Fog.GridZ - 1u));
    float3 F = C - float3(I0);
    float4 R = float4(0.0, 0.0, 0.0, 0.0);
    [unroll]
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        uint3 CornerBits = uint3(Corner & 1u, (Corner >> 1u) & 1u, (Corner >> 2u) & 1u);
        uint3 I =
            uint3(CornerBits.x != 0u ? I1.x : I0.x, CornerBits.y != 0u ? I1.y : I0.y, CornerBits.z != 0u ? I1.z : I0.z);
        float3 W3 = float3(CornerBits.x != 0u ? F.x : 1.0 - F.x, CornerBits.y != 0u ? F.y : 1.0 - F.y,
                           CornerBits.z != 0u ? F.z : 1.0 - F.z);
        R += FroxelReadBuffers[NonUniformResourceIndex(BufferBindless)][FroxelIndex(Fog, I.x, I.y, I.z)] *
             (W3.x * W3.y * W3.z);
    }
    return R;
}

// Integrated (in-scatter, transmittance) in front of a continuous slice coordinate; Xy in froxel units.
float4 SampleIntegratedVolume(GpuFogParams Fog, uint IntegratedBindless, float2 Xy, float Slice) {
    // Integrated value z holds the column up to slice boundary z + 1.
    if (Slice < 1.0) {
        float4 First = SampleFroxels(Fog, IntegratedBindless, float3(Xy, 0.5));
        return lerp(float4(0.0, 0.0, 0.0, 1.0), First, Slice);
    }
    return SampleFroxels(Fog, IntegratedBindless, float3(Xy, Slice - 0.5));
}

// (in-scatter, transmittance) of the fog between the camera and ViewDepth at pixel PixelPosition. StableFroxels
// reads a rotated 4-tap box about half a tile wide, all at the same slice: hides the trilinear tile grid.
float4 FogInFrontOf(GpuFogParams Fog, uint IntegratedBindless, float2 PixelPosition, float ViewDepth) {
    float Slice = clamp(DepthToSlice(Fog, ViewDepth), 0.0, float(Fog.GridZ));
    float2 Xy = PixelPosition / float(Fog.TilePixels);
    if ((Fog.Flags & FogFlagStableFroxels) != 0u) {
        return 0.25 * (SampleIntegratedVolume(Fog, IntegratedBindless, Xy + float2(0.375, 0.125), Slice) +
                       SampleIntegratedVolume(Fog, IntegratedBindless, Xy + float2(-0.125, 0.375), Slice) +
                       SampleIntegratedVolume(Fog, IntegratedBindless, Xy + float2(-0.375, -0.125), Slice) +
                       SampleIntegratedVolume(Fog, IntegratedBindless, Xy + float2(0.125, -0.375), Slice));
    }
    return SampleIntegratedVolume(Fog, IntegratedBindless, Xy, Slice);
}
