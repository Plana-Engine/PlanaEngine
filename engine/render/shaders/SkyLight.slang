// Every look at the sky goes through here, so its clouds change the background, the light and the reflections alike.
// The sky maps hold the clear sky at an intensity of one, and irradiance over pi.

float3 SampleClearIrradiance(GpuSceneGlobals Globals, float3 N) {
    if (Globals.IrradianceCubeBindless == 0xFFFFFFFFu) {
        return Globals.SkyHorizonColor.rgb * (0.5 * Globals.SunColorAndIblIntensity.w);
    }
    return BindlessCubemaps[NonUniformResourceIndex(Globals.IrradianceCubeBindless)].SampleLevel(N, 0.0).rgb *
           Globals.SunColorAndIblIntensity.w;
}

struct ClosedClouds {
    float3 LevelIrradiance; // on level ground, over pi
    float Dimming;          // of the light on level ground, against a clear sky
};

static const float3 LightningColor = float3(0.86, 0.92, 1.0);

// The eye bears only so much more light than it is used to.
float LightningFlash(float Daylight, float Light) {
    static const float MostTimesDaylight = 25.0;
    return Light / (1.0 + Light / max(MostTimesDaylight * Daylight, 1e-6));
}

ClosedClouds EvaluateClosedClouds(GpuSceneGlobals Globals) {
    const float3 Luma = float3(0.2126, 0.7152, 0.0722);
    const float3 Above = SampleClearIrradiance(Globals, float3(0.0, 1.0, 0.0)) + Globals.CloudSunlightAndCover.rgb;
    const float3 Mixed = lerp(Above, Globals.CloudColor.rgb * dot(Above, Luma), 0.75);
    ClosedClouds Clouds;
    Clouds.LevelIrradiance = Mixed * Globals.CloudTransmittance;
    const float Flash = LightningFlash(dot(Clouds.LevelIrradiance, Luma), Globals.LightningDirectionAndLight.w);
    Clouds.LevelIrradiance += LightningColor * Flash;
    Clouds.Dimming = Globals.CloudTransmittance;
    return Clouds;
}

float CloudNoise(float2 Place) {
    const float2 Cell = floor(Place);
    const float2 F = Place - Cell;
    const float2 S = F * F * (3.0 - 2.0 * F);
    float Corners[4];
    [unroll]
    for (uint Index = 0u; Index < 4u; ++Index) {
        const float2 Corner = Cell + float2(float(Index & 1u), float(Index >> 1u));
        const float3 Mixed = frac(Corner.xyx * float3(0.1031, 0.1030, 0.0973));
        const float3 Folded = Mixed + dot(Mixed, Mixed.yzx + 33.33);
        Corners[Index] = frac((Folded.x + Folded.y) * Folded.z);
    }
    return lerp(lerp(Corners[0], Corners[1], S.x), lerp(Corners[2], Corners[3], S.x), S.y);
}

// How bright the underside of closed clouds is toward Direction, about 1 on average.
float CloudRelief(GpuSceneGlobals Globals, float3 Direction) {
    const float Closed = smoothstep(0.75, 1.0, Globals.CloudSunlightAndCover.w);
    const float Seen = Closed * smoothstep(0.0, 0.18, Direction.y);
    if (Seen <= 0.0) {
        return 1.0;
    }
    // Closed clouds hang lower than single ones, so the same wind carries them past faster.
    static const float UndersideHeightKm = 1.5;
    const float2 Place = (Direction.xz / (Direction.y + 0.12) - Globals.CloudTravelKm.xy / UndersideHeightKm) * 1.1;
    const float2 Bent = Place + 0.9 * float2(CloudNoise(Place * 0.8 + 7.0), CloudNoise(Place * 0.8 + 31.0));
    float Height = 0.0;
    float Share = 0.52;
    float2 Octave = Bent;
    [unroll]
    for (uint Index = 0u; Index < 5u; ++Index) {
        Height += CloudNoise(Octave) * Share;
        Octave = float2(0.8 * Octave.x - 0.6 * Octave.y, 0.6 * Octave.x + 0.8 * Octave.y) * 2.07 + 11.0;
        Share *= 0.5;
    }
    // The less light comes through, the darker the thick parts stand out against the thin ones.
    const float Thickest = lerp(0.28, 0.68, saturate(Globals.CloudTransmittance * 2.5));
    return lerp(1.0, lerp(Thickest, 1.34, smoothstep(0.28, 0.76, Height)), Seen);
}

// A closed sky glows where it meets the land, as light comes in below the edge of the clouds. Below the horizon the
// picture of the sky stays, in the light that is left.
float3 DarkenByClouds(GpuSceneGlobals Globals, float3 Clear, float3 Direction) {
    const float Cover = Globals.CloudSunlightAndCover.w;
    if (Cover <= 0.0) {
        return Clear;
    }
    const ClosedClouds Clouds = EvaluateClosedClouds(Globals);
    float3 Above = Clouds.LevelIrradiance * (0.85 + 0.75 * pow(1.0 - saturate(Direction.y), 4.0));
    // The sun behind the clouds: a wide glow in its own colour, lowest where the sky meets the land.
    const float TowardSun = saturate(dot(Direction, normalize(Globals.DirectionToSunAndIntensity.xyz)) * 0.5 + 0.5);
    Above *= 0.9 + 0.5 * pow(TowardSun, 6.0);
    Above += Globals.CloudSunlightAndCover.rgb * (Clouds.Dimming * 0.6 * pow(TowardSun, 12.0));
    if (Globals.LightningDirectionAndLight.w > 0.0) {
        // The clouds light up around the lightning.
        const float Toward = saturate(dot(Direction, Globals.LightningDirectionAndLight.xyz) * 0.5 + 0.5);
        Above *= 0.6 + 1.4 * pow(Toward, 8.0);
    }
    const float3 Closed = lerp(Clear * Clouds.Dimming, Above, smoothstep(-0.06, 0.04, Direction.y));
    return lerp(Clear, Closed, Cover);
}

float3 SampleSkyIrradiance(GpuSceneGlobals Globals, float3 N) {
    const float3 Clear = SampleClearIrradiance(Globals, N);
    const float Cover = Globals.CloudSunlightAndCover.w;
    if (Cover <= 0.0) {
        return Clear;
    }
    static const float WallShare = 0.4;
    const ClosedClouds Clouds = EvaluateClosedClouds(Globals);
    const float3 Ground = SampleClearIrradiance(Globals, float3(0.0, -1.0, 0.0)) * Clouds.Dimming;
    const float FromAbove = N.y >= 0.0 ? lerp(WallShare, 1.0, N.y) : WallShare * (1.0 + N.y);
    const float3 Closed = Clouds.LevelIrradiance * FromAbove + Ground * (0.5 - 0.5 * N.y);
    return lerp(Clear, Closed, Cover);
}

float3 SampleSkyReflection(GpuSceneGlobals Globals, float3 Direction, float Lod) {
    const float Relief = lerp(CloudRelief(Globals, Direction), 1.0, saturate(0.5 * Lod));
    return Relief *
           DarkenByClouds(Globals,
                       BindlessCubemaps[NonUniformResourceIndex(Globals.PrefilteredCubeBindless)]
                               .SampleLevel(Direction, Lod)
                               .rgb *
                           Globals.SunColorAndIblIntensity.w,
                       Direction);
}

// For a ray that gathers light: a soft look, with the glare of the sun cut.
float3 SampleSkyRadiance(GpuSceneGlobals Globals, float3 Direction) {
    const float SkyIntensity = Globals.SunColorAndIblIntensity.w;
    float3 Clear = Globals.SkyHorizonColor.rgb * (0.5 * SkyIntensity);
    if (Globals.SkyCubeBindless != 0xFFFFFFFFu) {
        uint Width;
        uint Height;
        BindlessCubemaps[NonUniformResourceIndex(Globals.SkyCubeBindless)].GetDimensions(Width, Height);
        const float SkyLod = log2(float(Width) / 32.0);
        const float3 Sky =
            BindlessCubemaps[NonUniformResourceIndex(Globals.SkyCubeBindless)].SampleLevel(Direction, SkyLod).rgb;
        Clear = min(Sky, LargestSkyRadiance(Globals.SkyTableBindless, 16.0)) * SkyIntensity;
    }
    return DarkenByClouds(Globals, Clear, Direction);
}

// What a drop of fog receives from all around, over pi.
float3 AverageSkyLight(GpuSceneGlobals Globals) {
    return 0.5 * (SampleSkyIrradiance(Globals, float3(0.0, 1.0, 0.0)) +
                  SampleSkyIrradiance(Globals, float3(0.0, -1.0, 0.0)));
}
