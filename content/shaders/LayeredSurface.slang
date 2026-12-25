// One scanned base made wet, dirty, worn or repainted without another texture.
//
// custom_params of the material: x wetness, y dirt, z wear, each 0-1; w kind (the Kind* values below).
// shader_params of an entity's MaterialOverride: x wetness, y dirt, z wear, each added to the material's; w moves the
// pattern by that many meters, so that two copies of a prop differ.
// The base color's alpha is the scan's height, 0 low to 1 high. custom_texture is the layer noise: r broad patches,
// g fine grain, b spots, a vertical streaks, each spread evenly over 0-1, so that a threshold is a coverage.
// The vertex color's alpha is 1 in the open and falls to 0 where a model is sheltered: dirt gathers there.
// The layers lie in world space: neighbouring walls continue each other, but a moving object slides through them.

import SurfaceMaterial;

// The engine's texture table; a surface shader cannot see the declaration in PbrLit.slang.
[[vk::binding(0, 0)]] Sampler2D SurfaceTextures[];

static const float KindMineral = 0.0; // concrete, plaster, brick, stone, soil: wear chips the raised parts pale
static const float KindPainted = 1.0; // the scan is the rust, base_color the paint over it: wear peels the paint
static const float KindWood = 2.0; // wear takes the varnish off and greys the wood
static const float KindCloth = 3.0; // cloth, leather: wear fades and rubs the raised threads pale
static const float KindBareMetal = 4.0; // as KindPainted, with steel in place of paint

static const float3 DryDirtColor = float3(0.085, 0.069, 0.052);
static const float WaterRoughness = 0.05;
static const float WetAlbedoShare = 0.3;

struct LayerNoise {
    float Broad;
    float Fine;
    float Spots;
    float Streaks;
};

struct Layers {
    float3 Color;
    float3 N;
    float Metallic;
    float Roughness;
    float Ao;
    float Height;
};

float4 SampleNoise(SurfaceEvaluationInput Input, float2 PositionM, float PeriodM) {
    return SurfaceTextures[NonUniformResourceIndex(Input.Material.CustomBindlessIndex)].Sample(PositionM / PeriodM);
}

// A sum of evenly spread values bunches around the middle; this spreads it out again, so that amounts stay coverages.
float Spread(float Sum) {
    return smoothstep(0.12, 0.88, Sum);
}

// Periods divide the 1024 m after which the wrapped position repeats.
LayerNoise ProjectNoise(SurfaceEvaluationInput Input, float2 PlaneM) {
    const float4 Farthest = SampleNoise(Input, PlaneM + 11.3, 32.0);
    const float4 Far = SampleNoise(Input, PlaneM + 0.37, 4.0);
    // Turned, so that its repeat every 0.8 m does not line up with the walls and the scan.
    const float4 Near = SampleNoise(Input, float2(3.0 * PlaneM.x - 4.0 * PlaneM.y, 4.0 * PlaneM.x + 3.0 * PlaneM.y), 4.0);
    LayerNoise Noise;
    Noise.Broad = Spread(0.3 * Farthest.r + 0.5 * Far.r + 0.2 * Near.r);
    Noise.Fine = Near.g;
    Noise.Spots = Near.b;
    Noise.Streaks = Spread(0.75 * Far.a + 0.25 * Farthest.r);
    return Noise;
}

LayerNoise EvaluateNoise(SurfaceEvaluationInput Input) {
    const float3 P = Input.WrappedWorldPosition + Input.ShaderParams.w;
    float3 Weight = pow(abs(Input.GeomNormal), 6.0);
    Weight /= Weight.x + Weight.y + Weight.z;
    LayerNoise Noise = {0.0, 0.0, 0.0, 0.0};
    const float2 Planes[3] = {float2(P.z, -P.y), P.xz, float2(P.x, -P.y)};
    const float Weights[3] = {Weight.x, Weight.y, Weight.z};
    [unroll]
    for (int Axis = 0; Axis < 3; ++Axis) {
        const LayerNoise One = ProjectNoise(Input, Planes[Axis]);
        Noise.Broad += One.Broad * Weights[Axis];
        Noise.Fine += One.Fine * Weights[Axis];
        Noise.Spots += One.Spots * Weights[Axis];
        Noise.Streaks += One.Streaks * Weights[Axis];
    }
    return Noise;
}

// Grows from nothing at Amount 0 to everything at 1, first where Order is high. An edge is at least a pixel wide.
float Reveal(float Order, float Amount, float MinSoftness) {
    const float Softness = max(MinSoftness, fwidth(Order));
    return saturate((Order - 1.0 + Amount * (1.0 + Softness)) / Softness);
}

// M. Mikkelsen, "Bump mapping unparametrized surfaces on the GPU" (2010).
float3 BumpNormal(float3 N, float3 P, float HeightM) {
    const float3 Dx = ddx(P);
    const float3 Dy = ddy(P);
    const float3 AcrossX = cross(Dy, N);
    const float3 AcrossY = cross(N, Dx);
    const float Area = dot(Dx, AcrossX);
    const float3 Slope = sign(Area) * (ddx(HeightM) * AcrossX + ddy(HeightM) * AcrossY);
    // An edge thinner than a pixel would only glitter.
    const float Seen = saturate(1.6 - length(Dx) / 0.0025);
    return normalize(max(abs(Area), 1e-12) * N - Slope * Seen);
}

float Luminance(float3 Color) {
    return dot(Color, float3(0.2126, 0.7152, 0.0722));
}

// The ridges a brush leaves: thin lines, down a wall and across a floor.
float BrushStrokes(SurfaceEvaluationInput Input, float3 P) {
    const float3 N = abs(Input.GeomNormal);
    const float2 Across = N.y > max(N.x, N.z) ? P.zx : float2(N.x > N.z ? P.z : P.x, P.y);
    return SampleNoise(Input, float2(Across.x, Across.y / 32.0), 1.0).g;
}

void WearDown(SurfaceEvaluationInput Input, LayerNoise Noise, float Wear, inout Layers Surface) {
    const float Kind = Input.Material.CustomParams.w;
    const float3 P = Input.WrappedWorldPosition;
    if (Kind == KindPainted || Kind == KindBareMetal) {
        const float3 Coat = Input.Material.BaseColorFactor.rgb * Input.VertexColor.rgb;
        const float3 Under = Surface.Color / max(Coat, float3(1e-3, 1e-3, 1e-3));
        const float Order = Spread(0.46 * Noise.Broad + 0.12 * Noise.Fine + 0.2 * Noise.Spots + 0.22 * (1.0 - Surface.Height));
        const float Peeled = Reveal(Order, Wear, 0.025);
        const float BesideRim = Peeled * (1.0 - Reveal(Order, Wear - 0.02, 0.07));
        // Rust bleeds around a chip and runs down from it.
        const float Wall = 1.0 - abs(Input.GeomNormal.y);
        const float Bleeding = Reveal(Order, Wear, 0.35);
        const float Running = Wall * Reveal(Spread(0.7 * Noise.Streaks + 0.3 * Noise.Broad), Wear * 0.8, 0.5);
        const float Stained = saturate(max(Bleeding, 0.8 * Running)) * (1.0 - Peeled);
        const bool Steel = Kind == KindBareMetal;
        const float Scuff = abs(Noise.Fine - 0.5) * 2.0;
        // New paint is smooth and glossy; sun and rain turn old paint pale, dull and thin.
        const float Weathered = Steel ? 0.0 : smoothstep(0.05, 0.5, Wear) * lerp(0.6, 1.0, Noise.Broad);
        const float Strokes = Steel ? 0.5 : BrushStrokes(Input, P);
        const float CoatGrey = Luminance(Coat);
        const float3 Chalk = lerp(Coat, float3(CoatGrey, CoatGrey, CoatGrey), 0.45) * 1.25 + 0.03;
        float3 CoatColor = lerp(Coat * lerp(0.95, 1.04, Strokes), Chalk * lerp(0.85, 1.15, Noise.Fine), 0.75 * Weathered);
        CoatColor = lerp(CoatColor, CoatColor * Under / max(max(Under.r, Under.g), 1e-3), 0.7 * Stained);
        const float FreshRoughness = Steel ? lerp(0.24, 0.42, Noise.Broad) : lerp(0.17, 0.26, Noise.Broad);
        const float CoatRoughness = lerp(FreshRoughness + 0.06 * Scuff, 0.74, Weathered) + 0.2 * Stained;
        // Paint levels out the scan's relief, until it wears thin.
        const float3 CoatN = normalize(lerp(Input.GeomNormal, Surface.N, Steel ? 0.06 : lerp(0.12, 0.55, Weathered)));
        const float3 EdgeN = BumpNormal(normalize(lerp(CoatN, Surface.N, Peeled)), P,
                                         lerp(0.00012 * Strokes * (1.0 - Weathered), -0.0009, Peeled));
        Surface.Color = lerp(CoatColor, Under * (1.0 - 0.55 * BesideRim), Peeled);
        Surface.N = EdgeN;
        Surface.Roughness = lerp(CoatRoughness, max(Surface.Roughness, 0.7), Peeled);
        Surface.Metallic = Steel ? (1.0 - Peeled) * (1.0 - 0.7 * Stained) : 0.0;
        Surface.Ao = lerp(1.0, Surface.Ao, Peeled);
        return;
    }
    if (Wear <= 0.0) {
        return;
    }
    if (Kind == KindWood) {
        const float Order = Spread(0.5 * Noise.Broad + 0.3 * Noise.Fine + 0.2 * Surface.Height);
        const float Bare = Reveal(Order, Wear, 0.3);
        const float Grey = Luminance(Surface.Color);
        const float3 BareColor = lerp(Surface.Color, float3(Grey, Grey * 0.95, Grey * 0.87), 0.72) * 1.12;
        Surface.Color = lerp(Surface.Color, BareColor, Bare);
        Surface.Roughness = lerp(Surface.Roughness, max(Surface.Roughness, 0.78), Bare);
        return;
    }
    if (Kind == KindCloth) {
        const float Rubbed = Reveal(Spread(0.55 * Noise.Broad + 0.45 * Surface.Height), Wear, 0.4);
        const float Grey = Luminance(Surface.Color);
        Surface.Color = lerp(Surface.Color, lerp(Surface.Color, float3(Grey, Grey, Grey), 0.35) * 1.2 + 0.015, 0.8 * Rubbed);
        Surface.Roughness = lerp(Surface.Roughness, max(Surface.Roughness, 0.85), Rubbed);
        return;
    }
    const float Order = Spread(0.45 * Noise.Broad + 0.15 * Noise.Fine + 0.4 * Surface.Height);
    const float Chipped = Reveal(Order, 0.65 * Wear, 0.12);
    const float BesideRim = Chipped * (1.0 - Reveal(Order, 0.65 * Wear - 0.02, 0.1));
    const float Grey = Luminance(Surface.Color);
    const float3 Inside = lerp(Surface.Color, float3(Grey, Grey * 0.97, Grey * 0.91), 0.25) *
                          lerp(0.8, 1.3, Noise.Fine) * (1.0 - 0.45 * BesideRim) + 0.01;
    Surface.Color = lerp(Surface.Color, Inside, Chipped);
    Surface.Roughness = lerp(Surface.Roughness, 0.92, Chipped);
    Surface.N = BumpNormal(Surface.N, P, -0.0018 * Chipped);
    Surface.Height = lerp(Surface.Height, Surface.Height * 0.5, Chipped);
}

void Soil(SurfaceEvaluationInput Input, LayerNoise Noise, float Dirt, inout Layers Surface) {
    const float Up = saturate(Input.GeomNormal.y);
    const float Wall = 1.0 - abs(Input.GeomNormal.y);
    // Dirt settles in the low parts, runs down walls and thins out where feet and rain rub it off.
    const float Low = 1.0 - Surface.Height * Surface.Ao;
    const float Amount = saturate(Dirt * (1.0 + 1.8 * (1.0 - Input.VertexColor.a)));
    const float Order = Spread(0.3 * Low + 0.45 * lerp(Noise.Broad, Noise.Streaks, 0.65 * Wall) +
                               0.25 * Noise.Fine);
    const float Film = Reveal(Order, Amount, 0.6);
    const float Crust = Reveal(Order, Amount * 0.7, 0.4);
    const float3 Stain = lerp(float3(1.0, 1.0, 1.0), float3(0.38, 0.31, 0.24), Film);
    const float3 DirtColor = DryDirtColor * lerp(0.7, 1.35, Noise.Fine);
    Surface.Color = lerp(Surface.Color * Stain, DirtColor, Crust * lerp(Input.Material.CustomParams.w == KindCloth ? 0.25 : 0.5, 0.8, Up));
    Surface.Roughness = lerp(Surface.Roughness, 0.93, max(0.55 * Film, Crust));
    Surface.Metallic *= 1.0 - max(0.5 * Film, Crust);
    Surface.N = normalize(lerp(Surface.N, Input.GeomNormal, 0.35 * Crust));
}

// The model of the engine's wet decals, after S. Lagarde, "Water drop 3a and 3b" (2013): water in the pores darkens,
// then a film smooths, then the low parts of a floor stand under water.
void Wet(SurfaceEvaluationInput Input, LayerNoise Noise, float Wetness, inout Layers Surface) {
    const float Up = saturate((Input.GeomNormal.y - 0.8) / 0.15);
    const float Wall = 1.0 - abs(Input.GeomNormal.y);
    const float Pattern = lerp(Noise.Broad, Noise.Streaks, 0.75 * Wall);
    const float Soaked = Reveal(Spread(0.75 * Pattern + 0.25 * (1.0 - Surface.Height)), min(Wetness * 1.25, 1.0), 0.45);
    const float Porosity = saturate((Surface.Roughness - 0.35) / 0.4) * (1.0 - Surface.Metallic);
    Surface.Color *= lerp(1.0, lerp(1.0, WetAlbedoShare, Porosity), Soaked);
    const float Film = Soaked * smoothstep(0.35, 0.9, Wetness);
    Surface.Roughness = lerp(Surface.Roughness, lerp(0.34, 0.1, Film), Film);
    Surface.N = normalize(lerp(Surface.N, Input.GeomNormal, 0.45 * Film));
    const float Level = Spread(0.55 * Noise.Broad + 0.45 * (1.0 - Surface.Height));
    const float Standing = Up * Reveal(Level, saturate((Wetness - 0.4) / 0.5) * 0.75, 0.03);
    Surface.N = normalize(lerp(Surface.N, Input.GeomNormal, Standing));
    Surface.Roughness = lerp(Surface.Roughness, WaterRoughness, Standing);
    Surface.Metallic *= 1.0 - Standing;
    Surface.Ao = lerp(Surface.Ao, 1.0, Standing);
}

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        const float3 Amounts = saturate(Input.Material.CustomParams.xyz + Input.ShaderParams.xyz);
        const LayerNoise Noise = EvaluateNoise(Input);

        Layers Surface;
        Surface.Color = Input.BaseColor.rgb;
        Surface.N = Input.ShadingNormal;
        Surface.Metallic = Input.Metallic;
        Surface.Roughness = Input.Roughness;
        Surface.Ao = Input.Ao;
        Surface.Height = Input.BaseColor.a / max(Input.Material.BaseColorFactor.a * Input.VertexColor.a, 1e-3);

        // Breaks up the repeat of the scan over a large wall.
        Surface.Color *= lerp(0.86, 1.14, Noise.Broad);
        Surface.Roughness += 0.1 * (Noise.Broad - 0.5);

        WearDown(Input, Noise, Amounts.z, Surface);
        if (Amounts.y > 0.0) {
            Soil(Input, Noise, Amounts.y, Surface);
        }
        if (Amounts.x > 0.0) {
            Wet(Input, Noise, Amounts.x, Surface);
        }

        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor = float4(saturate(Surface.Color), 1.0);
        Out.ShadingNormal = Surface.N;
        Out.Metallic = Surface.Metallic;
        Out.Roughness = Surface.Roughness;
        Out.Ao = Surface.Ao;
        return Out;
    }
};
