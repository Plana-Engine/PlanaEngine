// All the fog before a surface, the same for a surface that blends as for one that does not.
// Reads FogVolume.slang, LocalLighting.slang, PointShadows.slang and SkyLight.slang.

float FogDensityAt(GpuFogParams Fog, float3 P) {
    float HeightTerm = Fog.HeightFog.x * exp(min(-(P.y - Fog.HeightFog.y) * Fog.HeightFog.z, 16.0));
    return max(Fog.AlbedoAndDensity.w + HeightTerm, 0.0);
}

// The froxels end at some distance. Behind it the weather goes on evenly, up to its ceiling.
float4 FadeIntoDistantWeather(GpuSceneGlobals Globals, GpuFogParams Fog, float3 RayDirection, float NearM,
                              float FarM, float4 Volume) {
    const float Density = Fog.WeatherAlbedoAndDensity.w;
    if (Density <= 0.0) {
        return Volume;
    }
    const float CeilingM = Fog.WeatherCeilingM / max(RayDirection.y, 1e-3);
    const float Transmittance = exp(-Density * max(min(FarM, CeilingM) - NearM, 0.0));
    const float3 Glow = AverageSkyLight(Globals) * Fog.WeatherAlbedoAndDensity.rgb;
    return float4(Volume.rgb + Glow * ((1.0 - Transmittance) * Volume.a), Volume.a * Transmittance);
}

float PhaseHenyeyGreenstein(float CosTheta, float G) {
    float G2 = G * G;
    float Denom = max(1.0 + G2 - 2.0 * G * CosTheta, 1e-4);
    return (1.0 - G2) / (4.0 * Pi * Denom * sqrt(Denom));
}

float3 PixelViewDirection(GpuSceneGlobals Globals, float2 PixelPosition) {
    float2 Uv = PixelPosition * Globals.ViewportSizeAndInverse.zw;
    float2 Ndc = float2(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0);
    float HalfFovSlopeY = Globals.CameraParams.z;
    float HalfFovSlopeX = HalfFovSlopeY * Globals.CameraParams.w;
    return float3(Ndc.x * HalfFovSlopeX, Ndc.y * HalfFovSlopeY, -1.0);
}

float BeamShadowDither(float2 Pixel, uint Frame) {
    uint2 P = uint2(Pixel);
    uint State = P.x * 747796405u + P.y * 2891336453u + 2246822519u;
    uint Word = ((State >> ((State >> 28u) + 4u)) ^ State) * 277803737u;
    Word = (Word >> 22u) ^ Word;
    return frac(float(Word) * (1.0 / 4294967296.0) + 0.6180339887 * float(Frame % 64u));
}

void PixelRay(GpuSceneGlobals Globals, GpuFogParams Fog, float2 PixelPosition, float ViewDepth, out float3 RayDirection,
              out float MaxT) {
    float3 ViewDirection = PixelViewDirection(Globals, PixelPosition);
    MaxT = ViewDepth * length(ViewDirection);
    RayDirection = normalize(mul(Fog.ViewToCameraRelative, float4(ViewDirection, 0.0)).xyz);
}

bool SpotConeChord(GpuLocalLight Light, float3 Direction, out float T0, out float T1) {
    T0 = 0.0;
    T1 = 0.0;
    float3 Apex = Light.PositionAndRange.xyz;
    float Range = Light.PositionAndRange.w;
    float3 Axis = normalize(Light.DirectionAndCosOuter.xyz);
    float CosOuter = clamp(Light.DirectionAndCosOuter.w, 0.05, 0.9999);
    float Cos2 = CosOuter * CosOuter;
    float3 Co = -Apex;
    float Dv = dot(Direction, Axis);
    float Cov = dot(Co, Axis);
    float Low = -1e30;
    float High = 1e30;
    if (abs(Dv) > 1e-6) {
        float Ta = -Cov / Dv;
        float Tb = (Range - Cov) / Dv;
        Low = min(Ta, Tb);
        High = max(Ta, Tb);
    } else if (Cov < 0.0 || Cov > Range) {
        return false;
    }
    float Qa = Dv * Dv - Cos2;
    float Qb = 2.0 * (Dv * Cov - dot(Direction, Co) * Cos2);
    float Qc = Cov * Cov - dot(Co, Co) * Cos2;
    if (abs(Qa) < 1e-6) {
        if (abs(Qb) < 1e-8) {
            if (Qc < 0.0) {
                return false;
            }
        } else if (Qb > 0.0) {
            Low = max(Low, -Qc / Qb);
        } else {
            High = min(High, -Qc / Qb);
        }
    } else {
        float Disc = Qb * Qb - 4.0 * Qa * Qc;
        if (Disc < 0.0) {
            if (Qa < 0.0) {
                return false;
            }
        } else {
            float SqrtDiscriminant = sqrt(Disc);
            float R0 = (-Qb - SqrtDiscriminant) / (2.0 * Qa);
            float R1 = (-Qb + SqrtDiscriminant) / (2.0 * Qa);
            float RLow = min(R0, R1);
            float RHigh = max(R0, R1);
            if (Qa < 0.0) {
                Low = max(Low, RLow);
                High = min(High, RHigh);
            } else if (min(High, RLow) - Low >= High - max(Low, RHigh)) {
                High = min(High, RLow);
            } else {
                Low = max(Low, RHigh);
            }
        }
    }
    T0 = Low;
    T1 = High;
    return T1 > T0;
}

float InverseSquareIntegral(float3 Direction, float3 Apex, float Ta, float Tb) {
    float Tc = dot(Direction, Apex);
    float H = max(sqrt(max(dot(Apex, Apex) - Tc * Tc, 0.0)), 0.02);
    return (atan((Tb - Tc) / H) - atan((Ta - Tc) / H)) / H;
}

float3 SpotBeam(GpuSceneGlobals Globals, GpuFogParams Fog, GpuLocalLight Light, float3 RayDirection, float T0,
                float T1, uint Segments, bool UseShadow, float Noise) {
    float3 Apex = Light.PositionAndRange.xyz;
    float StepLength = (T1 - T0) / float(Segments);
    float3 Sum = float3(0.0, 0.0, 0.0);
    for (uint Segment = 0u; Segment < Segments; ++Segment) {
        float Ta = T0 + float(Segment) * StepLength;
        float Tm = Ta + StepLength * 0.5;
        float3 P = RayDirection * Tm;
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        float3 ToLight = Apex - P;
        float3 Unattenuated = Radiance * max(dot(ToLight, ToLight), 0.01);
        float Density = FogDensityAt(Fog, P);
        float Shadow = 1.0;
        if (UseShadow) {
            float Offset = frac(Noise + 0.6180339887 * float(Segment));
            Shadow = 0.0;
            for (uint Tap = 0u; Tap < Fog.BeamShadowTaps; ++Tap) {
                float Ts = Ta + StepLength * ((float(Tap) + Offset) / float(Fog.BeamShadowTaps));
                Shadow += SampleLocalShadowAtPoint(Globals, Light, RayDirection * Ts);
            }
            Shadow /= float(Fog.BeamShadowTaps);
        }
        float Weight =
            Density * Shadow * exp(-Density * Tm) * PhaseHenyeyGreenstein(dot(L, RayDirection), Fog.HeightFog.w);
        Sum += Unattenuated * (Weight * InverseSquareIntegral(RayDirection, Apex, Ta, Ta + StepLength));
    }
    return Sum * (Light.SpotParams.z * Fog.LightScales.y) * Fog.AlbedoAndDensity.rgb;
}

float3 AllBeams(GpuSceneGlobals Globals, GpuFogParams Fog, float3 RayDirection, float MaxT, float Noise) {
    float3 Scatter = float3(0.0, 0.0, 0.0);
    for (uint Beam = 0u; Beam < Fog.BeamCount; ++Beam) {
        uint LightIndex = Fog.BeamLightIndices[Beam >> 2u][Beam & 3u];
        if (LightIndex >= Globals.LocalLightCount) {
            continue;
        }
        GpuLocalLight Light = LoadLocalLight(Globals, LightIndex);
        float T0;
        float T1;
        if (!SpotConeChord(Light, RayDirection, T0, T1)) {
            continue;
        }
        T0 = max(T0, Fog.DepthParams.x);
        T1 = min(T1, MaxT);
        if (T1 > T0) {
            if (Light.SpotParams.w >= 0.0 && Globals.LocalShadowCount > 0u) {
                Scatter +=
                    SpotBeam(Globals, Fog, Light, RayDirection, T0, T1, Fog.BeamShadowSegments, true, Noise);
            } else {
                Scatter += SpotBeam(Globals, Fog, Light, RayDirection, T0, T1, 3u, false, 0.5);
            }
        }
    }
    return Scatter;
}

float4 FogAndBeamsInFrontOf(GpuSceneGlobals Globals, GpuFogParams Fog, float2 PixelPosition, float SurfaceDepth) {
    const float ViewDepth = min(SurfaceDepth, Fog.DepthParams.y);
    float4 Volume = FogInFrontOf(Fog, Lighting.FogIntegrated, PixelPosition, ViewDepth);
    if (SurfaceDepth > ViewDepth) {
        float3 Direction;
        float VolumeEndM;
        PixelRay(Globals, Fog, PixelPosition, ViewDepth, Direction, VolumeEndM);
        Volume = FadeIntoDistantWeather(Globals, Fog, Direction, VolumeEndM, VolumeEndM * (SurfaceDepth / ViewDepth),
                                        Volume);
    }
    float3 Scatter = max(Volume.rgb, float3(0.0, 0.0, 0.0));
    if (Fog.BeamCount > 0u && Globals.LocalLightCount > 0u) {
        float3 RayDirection;
        float MaxT;
        PixelRay(Globals, Fog, PixelPosition, ViewDepth, RayDirection, MaxT);
        Scatter += AllBeams(Globals, Fog, RayDirection, MaxT, BeamShadowDither(PixelPosition, Fog.FrameIndex));
    }
    if (any(isnan(Scatter)) || any(isinf(Scatter))) {
        Scatter = float3(0.0, 0.0, 0.0);
    }
    return float4(Scatter, saturate(Volume.a));
}

// Light added in front of a surface, and the share of the surface's own light that is left.
float4 FogAndAirInFrontOf(GpuSceneGlobals Globals, float2 PixelPosition, float ViewDepth) {
    float4 Volume = float4(0.0, 0.0, 0.0, 1.0);
    if (Globals.HasFogParams != 0u) {
        Volume = FogAndBeamsInFrontOf(Globals, Scene.FogParams[0], PixelPosition, ViewDepth);
    }
    return FogBeforeAir(Volume, AirInFrontOf(Globals, PixelPosition, ViewDepth));
}
