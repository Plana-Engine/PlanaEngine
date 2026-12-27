// Needs SkyAtmosphere.slang. Clouds are pictures lit at run time, never a volume: a flat layer high up and towers near
// the horizon.

static const float4 NoClouds = float4(0.0, 0.0, 0.0, 1.0);

// From this cover on the gaps close, and the clouds melt into the even sky of a closed cover.
static const float ClosingCover = 0.75;
// The towers stand at their full height from this cover on. Below it they rise from behind the horizon.
static const float FullTowerCover = 0.35;

struct SkyLightOnClouds {
    float3 Above;
    float3 Aside;
    // The horizon below the sun, which glows long after it has set.
    float3 TowardSun;
};

SkyLightOnClouds GatherSkyLight(SkyTextures Textures, float RadiusKm, float3 LightDirection) {
    SkyLightOnClouds Light;
    const float3 Aside = normalize(float3(-LightDirection.z, 0.4, LightDirection.x));
    const float3 TowardSun = normalize(float3(LightDirection.x, 0.02, LightDirection.z + 1e-4));
    Light.Above = SampleSkyTable(Textures, RadiusKm, float3(0.0, 1.0, 0.0), LightDirection);
    Light.Aside = SampleSkyTable(Textures, RadiusKm, Aside, LightDirection);
    Light.TowardSun = SampleSkyTable(Textures, RadiusKm, TowardSun, LightDirection);
    return Light;
}

// Coarser clouds from the pattern itself and the wisps at their edges from a smaller copy of it.
float LayerDepthAt(GpuClouds Clouds, SkyTextures Textures, float2 Place, float Lod) {
    const float Shape = Textures.CloudNoise.SampleLevel(Textures.Repeat, Place, max(Lod, 0.0)).r;
    const float Wisps = Textures.CloudNoise.SampleLevel(Textures.Repeat, Place * 5.0 + 0.37, max(Lod + 2.32, 0.0)).r;
    const float Density = saturate((lerp(Shape, Wisps, 0.3) - lerp(0.72, 0.3, Clouds.Cover)) * 4.0);
    return 5.0 * Density * Density;
}

// Light added by the layer and the share of the sky behind it that is left.
float4 LayerBefore(GpuClouds Clouds, SkyTextures Textures, float RadiusKm, float3 Direction, float3 LightDirection,
                   float PixelAngle, SkyLightOnClouds SkyLight, float Shown) {
    const float ShellKm = GroundRadiusKm + CloudHeightKm;
    const float DistanceKm = DistanceToSphereKm(RadiusKm, Direction.y, ShellKm);
    const float CosView = max((RadiusKm * Direction.y + DistanceKm) / ShellKm, 0.05);
    const float2 Place = Direction.xz * DistanceKm / float(CloudTileKm) + Clouds.PatternOffset;
    const float TexelKm = float(CloudTileKm) / float(CloudNoiseDimension);
    const float Lod = log2(DistanceKm * PixelAngle / (CosView * TexelKm));
    const float Depth = LayerDepthAt(Clouds, Textures, Place, Lod);
    if (Depth <= 0.0) {
        return NoClouds;
    }
    // The cloud between this place and the sun: about as far aside as the layer is thick.
    const float2 TowardLight = LightDirection.xz * 0.5 / float(CloudTileKm);
    const float LightDepth = 0.5 * (Depth + LayerDepthAt(Clouds, Textures, Place + TowardLight, Lod));
    const float CosToLight = dot(Direction, LightDirection);
    // Light that scattered once keeps its direction. The rest spreads evenly, and droplets that throw most of it on
    // let through 1 / (1 + 0.75 * (1 - 0.85) * depth). A quarter of a round cloud faces the sun, however low it stands.
    const float Once = min(LightDepth, 1.0) * exp(-LightDepth) * MiePhase(CosToLight);
    const float Often = (1.0 - exp(-LightDepth)) * max(LightDirection.y, 0.25) / (Pi * (1.0 + 0.1125 * LightDepth));
    // The table of the air ends before the farthest clouds do. They fade into the sky from there on.
    const float Seen = Shown * exp(-max(DistanceKm - AirTableReachKm, 0.0) / AirTableReachKm);
    const float Hidden = Seen * (1.0 - exp(-Depth / CosView));
    const float3 Light =
        Clouds.SunOnLayer * SkyTableLight * (Once + Often) + 0.5 * (SkyLight.Above + SkyLight.Aside);
    // The air in front of the clouds. The table of the sky already holds that of the open parts.
    const float4 Air = SampleAirTable(Textures, RadiusKm, Direction, LightDirection, DistanceKm);
    return float4((Light * Air.a + Air.rgb) * Hidden, 1.0 - Hidden);
}

// The texture of generate_cloud_towers.py: the facing in red and green, how open a place is to the sky in blue, and
// how much of the light behind it the cloud stops in alpha.
float4 TowersBefore(GpuClouds Clouds, SkyTextures Textures, float RadiusKm, float3 Direction, float3 LightDirection,
                    float PixelAngle, SkyLightOnClouds SkyLight, float Shown) {
    const float2 Flat = Direction.xz / max(length(Direction.xz), 1e-5);
    const float RowsAngle = 2.0 * Pi * float(CloudTowersHeight) / float(CloudTowersWidth * CloudTowerRepeats);
    const float Risen = smoothstep(0.0, FullTowerCover, Clouds.Cover);
    const float Row = asin(saturate(Direction.y)) / RowsAngle + 1.0 - Risen;
    if (Row >= 1.0) {
        return NoClouds;
    }
    const float Column = atan2(Flat.x, -Flat.y) / (2.0 * Pi) * float(CloudTowerRepeats);
    const float TexelAngle = RowsAngle / float(CloudTowersHeight);
    const float Lod = log2(max(PixelAngle / TexelAngle, 1.0));
    // Half a texel of the coarsest mip read, so that the top never mixes with the feet on the other end.
    const float HalfTexel = 0.5 * exp2(ceil(Lod)) / float(CloudTowersHeight);
    const float2 Uv = float2(Column, clamp(1.0 - Row, HalfTexel, 1.0 - HalfTexel));
    const float4 Tower = TableTexture(Clouds.TowersBindless).SampleLevel(Uv, Lod);
    const float Hidden = Tower.a * Shown;
    if (Hidden <= 0.0) {
        return NoClouds;
    }
    const float2 Facing = Tower.rg * 2.0 - 1.0;
    const float3 Right = float3(-Flat.y, 0.0, Flat.x);
    const float3 Normal = normalize(Right * Facing.x + float3(0.0, Facing.y, 0.0) -
                                    float3(Flat.x, 0.0, Flat.y) * sqrt(saturate(1.0 - dot(Facing, Facing))));
    const float Open = Tower.b;
    const float3 Sun = SkyTableLight * lerp(Clouds.SunOnTowerFeet, Clouds.SunOnTowerTops, saturate(Row));
    // Droplets carry some light around the edge between day and shade.
    const float Facing01 = saturate((dot(Normal, LightDirection) + 0.25) / 1.25);
    // Light that wandered through the tower leaves on its shaded side too.
    const float Lit = lerp(0.3, 1.0, Facing01) * lerp(0.55, 1.0, Open) / Pi;
    // The thin rim lets the light of a sun behind the cloud through, which draws it as a bright line.
    const float Depth = -log(max(1.0 - Tower.a, 0.01));
    const float Rim = min(Depth, 1.0) * exp(-Depth) * MiePhase(dot(Direction, LightDirection));
    // The glow is a narrow band, seen most by the side turned to it. A little wanders through to the far side.
    const float Glow = 0.14 + 0.1 * dot(Normal.xz, normalize(LightDirection.xz + float2(0.0, 1e-4)));
    const float3 Below = lerp(SkyLight.Aside, SkyLight.TowardSun, Glow);
    const float3 Around = lerp(Below, 0.5 * (SkyLight.Above + SkyLight.Aside), 0.5 + 0.5 * Normal.y);
    const float3 Light = Sun * (Lit + Rim) + Around * lerp(0.6, 1.0, Open);
    const float4 Air = SampleAirTable(Textures, RadiusKm, Direction, LightDirection,
                                      CloudTowerDistanceKm);
    return float4((Light * Air.a + Air.rgb) * Hidden, 1.0 - Hidden);
}

// Light added by the clouds and the share of the sky behind them that is left. PixelAngle is the width of the pixel or
// texel drawn.
float4 CloudsBefore(GpuClouds Clouds, SkyTextures Textures, float RadiusKm, float3 Direction,
                    float3 LightDirection, float PixelAngle) {
    const float Shown = 1.0 - smoothstep(ClosingCover, 1.0, Clouds.Cover);
    if (Clouds.Cover <= 0.0 || Shown <= 0.0 || Direction.y <= 0.0) {
        return NoClouds;
    }
    const SkyLightOnClouds SkyLight = GatherSkyLight(Textures, RadiusKm, LightDirection);
    const float4 Layer =
        LayerBefore(Clouds, Textures, RadiusKm, Direction, LightDirection, PixelAngle, SkyLight, Shown);
    if (Clouds.TowersBindless == 0xFFFFFFFFu) {
        return Layer;
    }
    const float4 Towers =
        TowersBefore(Clouds, Textures, RadiusKm, Direction, LightDirection, PixelAngle, SkyLight, Shown);
    return float4(Layer.rgb * Towers.a + Towers.rgb, Layer.a * Towers.a);
}
