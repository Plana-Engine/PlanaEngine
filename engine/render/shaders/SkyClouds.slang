// Needs SkyAtmosphere.slang.

// Coarser clouds from the pattern itself and the wisps at their edges from a smaller copy of it.
float CloudDepthAt(GpuCloudLayer Clouds, float2 Place, float Lod) {
    const uint Noise = NonUniformResourceIndex(Clouds.NoiseBindless);
    const float Shape = BindlessTextures[Noise].SampleLevel(Place, Lod).r;
    const float Wisps = BindlessTextures[Noise].SampleLevel(Place * 5.0 + 0.37, Lod + 2.32).r;
    const float Density = saturate((lerp(Shape, Wisps, 0.3) - lerp(0.72, 0.3, Clouds.Coverage)) * 4.0);
    return 10.0 * Density * Density;
}

// Light added by the clouds and the share of the sky behind them that is left. PixelAngle is the width of the pixel or
// texel drawn.
float4 CloudsBefore(GpuCloudLayer Clouds, uint SkyTable, uint AirTable, float RadiusKm, float3 Direction,
                    float3 LightDirection, float PixelAngle) {
    if (Clouds.Coverage <= 0.0 || Direction.y <= 0.0) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    const float ShellKm = GroundRadiusKm + CloudHeightKm;
    const float DistanceKm = DistanceToSphereKm(RadiusKm, Direction.y, ShellKm);
    const float CosView = max((RadiusKm * Direction.y + DistanceKm) / ShellKm, 0.05);
    const float2 Place = Direction.xz * DistanceKm / CloudTileKm + Clouds.PatternOffset;
    const float TexelKm = CloudTileKm / float(CloudNoiseDimension);
    const float Lod = log2(max(DistanceKm * PixelAngle / (CosView * TexelKm), 1.0));
    const float Depth = CloudDepthAt(Clouds, Place, Lod);
    if (Depth <= 0.0) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    // The cloud between this place and the sun: about as far aside as the layer is thick.
    const float2 TowardLight = LightDirection.xz * 0.5 / CloudTileKm;
    const float LightDepth = 0.5 * (Depth + CloudDepthAt(Clouds, Place + TowardLight, Lod));
    const float CosToLight = dot(Direction, LightDirection);
    // Light that scattered once keeps its direction. The rest spreads evenly, and droplets that throw most of it on
    // let through 1 / (1 + 0.75 * (1 - 0.85) * depth). A quarter of a round cloud faces the sun, however low it stands.
    const float Once = min(LightDepth, 1.0) * exp(-LightDepth) * MiePhase(CosToLight);
    const float Often = (1.0 - exp(-LightDepth)) * max(LightDirection.y, 0.25) / (Pi * (1.0 + 0.1125 * LightDepth));
    const float SunLight = Once + Often;
    const float3 Aside = normalize(float3(-LightDirection.z, 0.4, LightDirection.x));
    const float3 SkyLight = 0.5 * (SampleSkyTable(SkyTable, RadiusKm, float3(0.0, 1.0, 0.0), LightDirection) +
                                   SampleSkyTable(SkyTable, RadiusKm, Aside, LightDirection));
    // The table of the air ends before the farthest clouds do. They fade into the sky from there on.
    const float Seen = exp(-max(DistanceKm - AirTableReachKm, 0.0) / AirTableReachKm);
    const float Left = 1.0 - Seen * (1.0 - exp(-Depth / CosView));
    const float3 Light = (Clouds.SunShare * SkyTableLight * SunLight + SkyLight) * (1.0 - Left);
    // The air in front of the clouds. The table of the sky already holds that of the open parts.
    const float4 Air = SampleAirTable(AirTable, RadiusKm, Direction, LightDirection, DistanceKm);
    return float4(Light * Air.a + Air.rgb * (1.0 - Left), Left);
}
