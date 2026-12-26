// Every look at the sky goes through here, so its clouds change the background, the light and the reflections alike.
// The sky maps hold the clear sky at an intensity of one, and irradiance over pi.

static const float MaxSkyRadiance = 16.0;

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

ClosedClouds EvaluateClosedClouds(GpuSceneGlobals Globals) {
    const float3 Luma = float3(0.2126, 0.7152, 0.0722);
    const float3 Above = SampleClearIrradiance(Globals, float3(0.0, 1.0, 0.0)) + Globals.CloudSunlightAndCover.rgb;
    // Drops scatter every colour alike, so the blue of the sky mostly mixes away inside the clouds.
    const float3 Mixed = lerp(Above, dot(Above, Luma).xxx, 0.6);
    ClosedClouds Clouds;
    Clouds.LevelIrradiance = Mixed * Globals.CloudTransmittance;
    Clouds.Dimming = Globals.CloudTransmittance;
    return Clouds;
}

// A closed sky is three times as bright overhead as at the horizon (CIE standard overcast sky). Below the horizon the
// picture of the sky stays, in the light that is left.
float3 DimByClouds(GpuSceneGlobals Globals, float3 Clear, float3 Direction) {
    const float Cover = Globals.CloudSunlightAndCover.w;
    if (Cover <= 0.0) {
        return Clear;
    }
    const ClosedClouds Clouds = EvaluateClosedClouds(Globals);
    const float3 Above = Clouds.LevelIrradiance * ((9.0 / 7.0) * (1.0 + 2.0 * saturate(Direction.y)) / 3.0);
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
    return DimByClouds(Globals,
                       BindlessCubemaps[NonUniformResourceIndex(Globals.PrefilteredCubeBindless)]
                               .SampleLevel(Direction, Lod)
                               .rgb *
                           Globals.SunColorAndIblIntensity.w,
                       Direction);
}

// For a ray that gathers light: a soft look, with the glare of the sun cut.
float3 SampleSkyRadiance(GpuSceneGlobals Globals, float3 Direction) {
    const float IblIntensity = Globals.SunColorAndIblIntensity.w;
    float3 Clear = Globals.SkyHorizonColor.rgb * (0.5 * IblIntensity);
    if (Globals.SkyCubeBindless != 0xFFFFFFFFu) {
        uint Width;
        uint Height;
        BindlessCubemaps[NonUniformResourceIndex(Globals.SkyCubeBindless)].GetDimensions(Width, Height);
        const float SkyLod = log2(float(Width) / 32.0);
        const float3 Sky =
            BindlessCubemaps[NonUniformResourceIndex(Globals.SkyCubeBindless)].SampleLevel(Direction, SkyLod).rgb;
        Clear = min(Sky, MaxSkyRadiance.xxx) * IblIntensity;
    }
    return DimByClouds(Globals, Clear, Direction);
}

// What a drop of fog receives from all around, over pi.
float3 AverageSkyLight(GpuSceneGlobals Globals) {
    return 0.5 * (SampleSkyIrradiance(Globals, float3(0.0, 1.0, 0.0)) +
                  SampleSkyIrradiance(Globals, float3(0.0, -1.0, 0.0)));
}
