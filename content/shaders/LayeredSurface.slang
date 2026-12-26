// One scanned base made wet, dirty, worn or repainted without another texture.
//
// custom_params of the material: x wetness, y dirt, z wear, each 0-1; w kind (the Kind* values below).
// Its roughness says how matt a paint is: about 0.4 is a gloss for metal, 1 a wall paint.
// shader_params of an entity's MaterialOverride: x wetness, y dirt, z wear, each added to the material's; w moves the
// pattern by that many meters, so that two copies of a prop differ.
// The base color's alpha is the scan's height, 0 low to 1 high. custom_texture is the layer noise: r broad patches,
// g fine grain, b spots, a vertical streaks, each spread evenly over 0-1, so that a threshold is a coverage.
// Two optional masks of a model: the vertex color's alpha falls from 1 to 0 where dirt gathers, in corners and where
// water runs down; custom_mask_texture, made by scripts/content/bake_surface_aging.py, places wear, stains and dirt.
// The layers lie in world space: neighbouring walls continue each other, but a moving object slides through them.

import SurfaceMaterial;

// The engine's texture table; a surface shader cannot see the declaration in PbrLit.slang.
[[vk::binding(0, 0)]] Sampler2D SurfaceTextures[];

static const float KindMineral = 0.0; // concrete, plaster, brick, stone, soil: wear chips the raised parts pale
static const float KindPainted = 1.0; // the scan is the rust, base_color the paint over it: wear peels the paint
static const float KindWood = 2.0; // wear takes the varnish off and greys the wood
static const float KindCloth = 3.0; // cloth, leather: wear fades and rubs the raised threads pale
static const float KindBareMetal = 4.0; // as KindPainted, with steel in place of paint
// As KindPainted, over plaster: a thin skin in front of a wall, which falls off where it is worn most (alpha_mode Mask).
static const float KindPlaster = 5.0;

static const float3 DryDirtColor = float3(0.085, 0.069, 0.052);
static const float3 MossColor = float3(0.040, 0.046, 0.020);
static const float WaterRoughness = 0.05;
static const float WetAlbedoShare = 0.3;

struct LayerNoise {
    float Broad;
    float Fine;
    float Spots;
    float Streaks;
};

// Baked for one model: x where wear starts first, y how much rusty water ran over a wall or where a floor cracks,
// z how much dirt lies on it.
struct BakedAging {
    bool IsBaked;
    float Rust;
    float RunOff;
    float Dirt;
    float Foot; // the damp, mossy band where things stand on the ground
};

BakedAging SampleAging(SurfaceEvaluationInput Input, bool IsAged) {
    BakedAging Aging = {false, 0.0, 0.0, 0.0, 0.0};
    if (IsAged && Input.Material.CustomMaskBindlessIndex != 0xFFFFFFFFu && Input.Uv1.x >= 0.0) {
        const float3 Baked = SurfaceTextures[NonUniformResourceIndex(Input.Material.CustomMaskBindlessIndex)]
                                 .Sample(Input.Uv1).rgb;
        Aging.IsBaked = true;
        Aging.Rust = Baked.r;
        Aging.RunOff = Baked.g;
        Aging.Dirt = min(2.0 * Baked.b, 1.0);
        Aging.Foot = saturate(2.0 * Baked.b - 1.0);
    }
    return Aging;
}

struct Layers {
    float3 Color;
    float3 N;
    float Metallic;
    float Roughness;
    float Ao;
    float Height;
    float Fallen; // 1 where the surface is gone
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
    const float Stroke = SampleNoise(Input, float2(N.x > N.z ? P.z : P.x, P.y / 32.0), 1.0).g;
    return N.y > max(N.x, N.z) ? 0.5 : Stroke;
}

float2 Hash(float2 Cell) {
    const float3 Mixed = frac(Cell.xyx * float3(0.1031, 0.1030, 0.0973));
    const float3 Stirred = Mixed + dot(Mixed, Mixed.yzx + 33.33);
    return frac((Stirred.xx + Stirred.yz) * Stirred.zy);
}

// xy how steeply the water stands across and up the wall, z where it is.
float3 Beads(float2 WallM, float CellM, float Share) {
    const float2 Cell = floor(WallM / CellM);
    const float2 Random = Hash(Cell);
    const float2 Size = Hash(Cell + 57.0);
    if (Size.y > Share) {
        return float3(0.0, 0.0, 0.0);
    }
    const float Radius = lerp(0.05, 0.33, Size.x * Size.x * Size.x);
    const float2 FromCenter = (frac(WallM / CellM) - lerp(0.34, 0.66, Random)) * float2(1.0, 0.85) / Radius;
    const float Distance = length(FromCenter);
    return float3(FromCenter * min(Distance, 1.0), 1.0) * smoothstep(1.0, 0.85, Distance);
}

// A thread of water that a heavy drop drew on its way down, one to a column.
float3 Runs(float2 WallM, float ColumnM, float Share) {
    const float Column = floor(WallM.x / ColumnM);
    const float Shift = Hash(float2(Column, 5.0)).x;
    const float Row = floor(WallM.y / 0.7 + Shift);
    const float2 Random = Hash(float2(Column, Row));
    const float Up = frac(WallM.y / 0.7 + Shift) - 0.05;
    const float Length = lerp(0.15, 0.85, Random.y);
    const float2 FromColumnM = float2((frac(WallM.x / ColumnM) - lerp(0.25, 0.75, Random.x)) * ColumnM, Up * 0.7);
    const float Path = 0.0014 * sin(WallM.y * 27.0 + 40.0 * Random.x);
    if (frac(7.0 * Random.x) > Share || Up < -0.02 || Up > Length) {
        return float3(0.0, 0.0, 0.0);
    }
    const float HalfWidthM = 0.0027 * smoothstep(Length, 0.0, Up) + 0.003 * smoothstep(0.02, 0.0, abs(Up));
    const float Across = (FromColumnM.x - Path) / max(HalfWidthM, 1e-5);
    return float3(Across * min(abs(Across), 1.0), 0.0, 1.0) * smoothstep(1.0, 0.8, abs(Across));
}

// Hairline cracks that split a floor into plates, 0 to 1.
float Cracks(float2 FloorM, LayerNoise Noise) {
    const float2 Bent = FloorM / 1.3 + 0.16 * (float2(Noise.Fine, Noise.Broad) - 0.5);
    const float2 Cell = floor(Bent);
    float Nearest = 8.0;
    float Second = 8.0;
    for (int Y = -1; Y <= 1; ++Y) {
        for (int X = -1; X <= 1; ++X) {
            const float2 Other = Cell + float2(X, Y);
            const float Distance = length(Other + Hash(Other) - Bent);
            Second = min(Second, max(Nearest, Distance));
            Nearest = min(Nearest, Distance);
        }
    }
    const float Width = 0.006 + 0.022 * Noise.Fine * Noise.Fine;
    return smoothstep(Width, 0.3 * Width, Second - Nearest);
}

bool IsCoated(float Kind) {
    return Kind == KindPainted || Kind == KindBareMetal || Kind == KindPlaster;
}

void WearDown(SurfaceEvaluationInput Input, LayerNoise Noise, BakedAging Aging, float Wear, inout Layers Surface) {
    const float Kind = Input.Material.CustomParams.w;
    const float3 P = Input.WrappedWorldPosition;
    if (IsCoated(Kind)) {
        const float3 Tone = Input.VertexColor.rgb;
        // One paint goes over all pieces and nearly hides their own tones.
        const float3 Coat = Input.Material.BaseColorFactor.rgb * lerp(float3(1.0, 1.0, 1.0), Tone, 0.15);
        const float3 Under = Surface.Color / max(Input.Material.BaseColorFactor.rgb, float3(1e-3, 1e-3, 1e-3));
        const float Patches = Spread(0.5 * Noise.Broad + 0.14 * Noise.Fine + 0.14 * Noise.Spots + 0.22 * (1.0 - Surface.Height));
        const float Damp = 0.16 * (1.0 - Input.VertexColor.a);
        const bool Plaster = Kind == KindPlaster;
        const float Grain = Plaster ? 0.1 * (Noise.Fine - 0.5) + 0.12 * (Noise.Spots - 0.5) : 0.035 * (Noise.Fine - 0.5);
        const float Order = Aging.IsBaked ? saturate(Aging.Rust + Grain) : min(0.84 * Patches + Damp, 1.0);
        const float Loss = Plaster ? min(1.2 * Wear, 1.0) : Wear;
        const float Peeled = Reveal(Order, Loss, 0.025);
        const float BesideRim = Peeled * (1.0 - Reveal(Order, Loss - 0.02, 0.07));
        // Rust bleeds around a chip and runs down from it.
        const float Wall = 1.0 - abs(Input.GeomNormal.y);
        const float Bleeding = Reveal(Order, Loss, 0.16);
        const float Thin = SampleNoise(Input, float2(P.x + P.z, 0.07 * P.y), 0.5).g;
        const float Running = Wall * smoothstep(0.15, 0.8, 1.0 - Input.VertexColor.a) *
                              Reveal(Spread(0.35 * Noise.Streaks + 0.65 * Thin), Wear, 0.4);
        const float Washed = Aging.IsBaked ? 0.8 * Aging.RunOff * smoothstep(0.1, 0.5, Wear)
                                           : saturate(max(Bleeding, 0.8 * Running));
        const float Stained = Washed * (1.0 - Peeled);
        const bool Steel = Kind == KindBareMetal;
        const float Matt = Input.Material.PbrFactors.y;
        const float Scuff = abs(Noise.Fine - 0.5) * 2.0;
        // New paint is smooth and glossy; sun and rain turn old paint pale, dull and thin.
        const float Weathered = Steel ? 0.0 : smoothstep(0.05, 0.5, Wear) * lerp(0.6, 1.0, Noise.Broad);
        const float Strokes = Steel ? 0.5 : BrushStrokes(Input, P);
        const float CoatGrey = Luminance(Coat);
        const float3 Chalk = lerp(Coat, float3(CoatGrey, CoatGrey, CoatGrey), 0.45) * 1.25 + 0.03;
        float3 CoatColor = lerp(Coat * lerp(0.94, 1.05, Strokes) * lerp(0.93, 1.05, Noise.Broad), Chalk * lerp(0.85, 1.15, Noise.Fine), 0.75 * Weathered);
        CoatColor = lerp(CoatColor, CoatColor * Under / max(max(Under.r, Under.g), 1e-3), 0.9 * Stained);
        const float FreshRoughness = Steel ? lerp(0.24, 0.42, Noise.Broad) : Matt * lerp(0.42, 0.62, Noise.Broad);
        const float Sheen = FreshRoughness + 0.06 * Scuff + (Steel ? 0.0 : 0.3 * Matt * (Strokes - 0.5));
        const float CoatRoughness = lerp(Sheen, 0.74, Weathered) + 0.2 * Stained;
        // Thick gloss levels out the scan's relief, until it wears thin; a matt coat follows it.
        const float Relief = Steel ? 0.06 : lerp(lerp(-0.25, 0.8, Matt), 0.55, Weathered);
        const float3 CoatN = normalize(lerp(Input.GeomNormal, Surface.N, Relief));
        const float3 EdgeN = BumpNormal(normalize(lerp(CoatN, Surface.N, Peeled)), P,
                                         lerp(0.00022 * Strokes * (1.0 - Weathered), -0.0013, Peeled));
        // Rust is dark where it is oldest, and paint shows its thickness at the rim.
        // The middle of a patch rusted first: it is dark and scaly, the rim is fresh and orange.
        const float Age = saturate((Order - (1.0 - Loss)) / 0.16 + 0.9 * (Noise.Fine - 0.5));
        const float3 Fresh = Under * lerp(0.42, 1.25, Spread(0.6 * Noise.Fine + 0.4 * Noise.Spots)) * (1.0 - 0.6 * BesideRim);
        const float3 Rust = Plaster ? Under * lerp(0.8, 1.2, Noise.Fine) : Aging.IsBaked ? lerp(Fresh * 1.25, Under * float3(0.38, 0.4, 0.45), 0.75 * Age) : Fresh;
        const float Lip = Steel ? 0.0 : Reveal(Order, Loss + 0.012, 0.02) * (1.0 - Peeled);
        CoatColor = lerp(CoatColor, CoatColor * 1.25 + 0.05, 0.6 * Lip * smoothstep(0.0, 0.1, Wear));
        Surface.Color = lerp(CoatColor, Rust, Peeled);
        Surface.N = EdgeN;
        Surface.Roughness = lerp(CoatRoughness, max(Surface.Roughness, 0.7), Peeled);
        Surface.Metallic = Steel ? (1.0 - Peeled) * (1.0 - 0.7 * Stained) : 0.0;
        Surface.Ao = lerp(lerp(1.0, Surface.Ao, Steel ? 0.0 : 0.8 * Matt), Surface.Ao, Peeled);
        if (Plaster) {
            // Broken plaster is pale and crumbles away toward its edge.
            const float Broken = saturate(Aging.Rust + 0.05 * (Noise.Fine - 0.5));
            Surface.Fallen = Reveal(Broken, 1.05 * Wear, 0.004);
            const float Crumbling = Reveal(Broken, 1.05 * Wear + 0.02, 0.02) * step(0.001, Wear);
            Surface.Color = lerp(Surface.Color, Under * lerp(0.9, 1.7, Noise.Fine), Crumbling);
            Surface.N = BumpNormal(Surface.N, P, -0.006 * Crumbling);
            Surface.Roughness = lerp(Surface.Roughness, 0.95, Crumbling);
        }
        return;
    }
    if (Wear <= 0.0) {
        return;
    }
    // Rusty water from the metal above.
    const float Wall = 1.0 - abs(Input.GeomNormal.y);
    const float Rusty = 0.85 * Wall * Aging.RunOff * smoothstep(0.1, 0.5, Wear);
    Surface.Color *= lerp(float3(1.0, 1.0, 1.0), float3(0.78, 0.42, 0.2), Rusty);
    if (Kind == KindWood) {
        const float Order = Aging.IsBaked ? saturate(Aging.Rust + 0.2 * (Noise.Fine + Surface.Height - 1.0))
                                          : Spread(0.5 * Noise.Broad + 0.3 * Noise.Fine + 0.2 * Surface.Height);
        const float Bare = Reveal(Order, Aging.IsBaked ? min(1.35 * Wear, 1.0) : Wear, 0.3);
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
    const float Order = Aging.IsBaked ? saturate(Aging.Rust + 0.16 * (Surface.Height - 0.5) + 0.06 * (Noise.Fine - 0.5))
                                      : Spread(0.45 * Noise.Broad + 0.15 * Noise.Fine + 0.4 * Surface.Height);
    const float Chipped = Reveal(Order, 0.78 * Wear, 0.12);
    const float BesideRim = Chipped * (1.0 - Reveal(Order, 0.78 * Wear - 0.02, 0.1));
    const float Grey = Luminance(Surface.Color);
    const float3 Inside = lerp(Surface.Color, float3(Grey, Grey * 0.97, Grey * 0.91), 0.25) *
                          lerp(0.8, 1.3, Noise.Fine) * (1.0 - 0.45 * BesideRim) + 0.01;
    Surface.Color = lerp(Surface.Color, Inside, Chipped);
    Surface.Roughness = lerp(Surface.Roughness, 0.92, Chipped);
    Surface.N = BumpNormal(Surface.N, P, -0.0018 * Chipped);
    Surface.Height = lerp(Surface.Height, Surface.Height * 0.5, Chipped);
    if (Input.GeomNormal.y > 0.7) {
        const float Lines = Aging.IsBaked ? smoothstep(0.25, 0.7, Aging.RunOff + 0.3 * (Noise.Fine - 0.5))
                                          : Cracks(P.xz + Input.ShaderParams.w, Noise);
        const float Crack = Lines * smoothstep(0.2, 0.6, Wear);
        Surface.Color *= 1.0 - 0.8 * Crack;
        Surface.Ao *= 1.0 - 0.6 * Crack;
        Surface.N = BumpNormal(Surface.N, P, -0.003 * Crack);
        Surface.Height *= 1.0 - Crack;
    }
}

void Soil(SurfaceEvaluationInput Input, LayerNoise Noise, BakedAging Aging, float Dirt, inout Layers Surface) {
    const float Up = saturate(Input.GeomNormal.y);
    const float Wall = 1.0 - abs(Input.GeomNormal.y);
    // Dirt settles in the low parts, runs down walls and thins out where feet and rain rub it off.
    const float Low = 1.0 - Surface.Height * Surface.Ao;
    const float Sheltered = 1.0 - Input.VertexColor.a;
    const float Order = Spread(0.35 * Low + 0.35 * lerp(Noise.Broad, Noise.Streaks, 0.8 * Wall) + 0.3 * Noise.Fine);
    float Film = Reveal(Order, saturate(Dirt * lerp(lerp(0.45, 0.8, Up), 2.2, Sheltered)), 0.9);
    float Crust = Reveal(Order, saturate(Dirt * lerp(lerp(0.25, 0.6, Up), 1.6, Sheltered)), lerp(0.5, 0.6, Up));
    if (Aging.IsBaked) {
        // Porous walls hold more of it than paint and metal.
        const float Held = Input.Material.CustomParams.w == KindPlaster ? 2.2 : IsCoated(Input.Material.CustomParams.w) ? 2.8 : lerp(3.2, 2.1, Up);
        Film = saturate(Held * Aging.Dirt * smoothstep(0.0, 0.5, Dirt) * lerp(0.7, 1.2, Noise.Fine));
        // On smooth paint a film shows first, and only corners cake.
        Crust = smoothstep(IsCoated(Input.Material.CustomParams.w) ? 0.42 : 0.32, 0.9, Aging.Dirt + 0.3 * (Noise.Fine - 0.5)) * smoothstep(0.1, 0.6, Dirt);
    }
    const float3 Stain = lerp(float3(1.0, 1.0, 1.0), float3(0.42, 0.35, 0.28), Film);
    const float3 DirtColor = DryDirtColor * lerp(0.45, 1.6, Spread(0.6 * Noise.Fine + 0.4 * Noise.Spots)) * lerp(1.0, 1.7, Up);
    Surface.Color = lerp(Surface.Color * Stain, DirtColor, Crust * lerp(Input.Material.CustomParams.w == KindCloth ? 0.25 : 0.7, 0.85, Up));
    Surface.Roughness = lerp(Surface.Roughness, 0.93, max(0.55 * Film, Crust));
    Surface.Metallic *= 1.0 - max(0.5 * Film, Crust);
    const float3 Caked = normalize(lerp(Surface.N, Input.GeomNormal, 0.35 * Crust));
    Surface.N = BumpNormal(Caked, Input.WrappedWorldPosition, 0.0011 * Crust * lerp(0.6, 1.0, Noise.Fine));
    // A little dirt is there already where things stand on the ground: damp, dark and mossy, alike on every material.
    const float Foot = Aging.Foot * smoothstep(0.0, 0.25, Dirt);
    const float Moss = smoothstep(0.35, 0.8, Foot * lerp(0.5, 1.5, Noise.Fine));
    Surface.Color *= lerp(float3(1.0, 1.0, 1.0), float3(0.4, 0.37, 0.33), smoothstep(0.0, 0.5, Foot));
    Surface.Color = lerp(Surface.Color, MossColor * lerp(0.4, 1.7, Noise.Fine), 0.75 * Moss);
    Surface.Roughness = lerp(Surface.Roughness, lerp(0.62, 0.95, Moss), smoothstep(0.0, 0.4, Foot));
    Surface.Metallic *= 1.0 - 0.8 * smoothstep(0.0, 0.5, Foot);
}

// The model of the engine's wet decals, after S. Lagarde, "Water drop 3a and 3b" (2013): water in the pores darkens,
// then a film smooths, then the low parts of a floor stand under water.
void Wet(SurfaceEvaluationInput Input, LayerNoise Noise, BakedAging Aging, float Wetness, inout Layers Surface) {
    const float Up = saturate((Input.GeomNormal.y - 0.8) / 0.15);
    const float Wall = 1.0 - abs(Input.GeomNormal.y);
    const float Pattern = lerp(Noise.Broad, Noise.Streaks, 0.35 * Wall);
    // Water takes the same ways as the dirt that it carries.
    const float Course = Aging.IsBaked ? lerp(Pattern, Aging.Dirt, 0.6) : Pattern;
    const float Soaked = Reveal(Spread(0.75 * Course + 0.25 * (1.0 - Surface.Height)), min(Wetness * 1.6, 1.0), 0.45);
    const float Kind = Input.Material.CustomParams.w;
    const bool Coated = IsCoated(Kind);
    const float Porosity = Coated ? saturate((Surface.Roughness - 0.35) / 0.4) * (1.0 - Surface.Metallic) : 0.95;
    // Light that bounces within the wet pores takes on more of the color each time.
    const float3 SoakedColor = pow(max(Surface.Color, float3(1e-4, 1e-4, 1e-4)), 1.3) * 1.3;
    Surface.Color = lerp(Surface.Color, lerp(Surface.Color, SoakedColor * WetAlbedoShare, Porosity), Soaked);
    const float Film = Soaked * smoothstep(0.35, 0.9, Wetness);
    Surface.Roughness = lerp(Surface.Roughness, lerp(0.4, lerp(0.16, 0.32, Up), Film), Film);
    Surface.N = normalize(lerp(Surface.N, Input.GeomNormal, 0.55 * Film));
    // Paint and metal do not soak: the water stands on them in beads and runs down.
    const float Sealed = Wall * (1.0 - Porosity) * smoothstep(0.1, 0.5, Wetness);
    const float3 P = Input.WrappedWorldPosition;
    const float2 WallM = float2(abs(Input.GeomNormal.x) > abs(Input.GeomNormal.z) ? P.z : P.x, P.y);
    const float Seen = saturate(1.6 - length(fwidth(P)) / 0.0025);
    Surface.Color *= 1.0 - 0.3 * Sealed;
    if (Sealed * Seen > 0.0) {
        const float3 Thread = Runs(WallM, 0.058, 0.8 * Wetness);
        const float Crowd = Wetness * lerp(0.5, 1.3, Noise.Broad);
        const float3 Drops = Beads(WallM, 0.021, 0.8 * Crowd) + Beads(WallM + 3.7, 0.0105, 0.95 * Crowd) +
                             0.8 * Beads(WallM + 9.1, 0.0052, Crowd);
        const float3 Water = Thread.z > 0.05 ? Thread : Drops;
        const float3 AcrossWall = abs(Input.GeomNormal.x) > abs(Input.GeomNormal.z) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
        const float3 Tilt = AcrossWall * Water.x + float3(0.0, 1.0, 0.0) * Water.y;
        Surface.N = normalize(Surface.N + 0.95 * Sealed * Seen * Tilt);
        Surface.Roughness = lerp(Surface.Roughness, WaterRoughness, saturate(Water.z) * Sealed * Seen);
        // A drop is a lens: it gathers the light from above at its lower rim.
        Surface.Color *= lerp(1.0, lerp(2.6, 0.25, saturate(0.5 + 0.8 * Water.y)), saturate(Water.z) * Sealed * Seen);
    }
    const float Level = min(Spread(0.7 * Noise.Broad + 0.3 * (1.0 - Surface.Height)) + 0.25 * (1.0 - Input.VertexColor.a), 1.0);
    const float Standing = Up * Reveal(Level, saturate((Wetness - 0.4) / 0.6) * 0.75, 0.05);
    Surface.N = normalize(lerp(Surface.N, Input.GeomNormal, Standing));
    Surface.Roughness = lerp(Surface.Roughness, WaterRoughness, Standing);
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
        Surface.Fallen = 0.0;
        Surface.Height = Input.BaseColor.a / max(Input.Material.BaseColorFactor.a * Input.VertexColor.a, 1e-3);

        // Breaks up the repeat of the scan over a large wall.
        Surface.Color *= lerp(0.86, 1.14, Noise.Broad);
        Surface.Roughness += 0.1 * (Noise.Broad - 0.5);
        // A darker board or slab is denser and shines a little more.
        Surface.Roughness -= 0.3 * (1.0 - Luminance(Input.VertexColor.rgb));

        const BakedAging Aging = SampleAging(Input, any(Amounts > 0.0));
        WearDown(Input, Noise, Aging, Amounts.z, Surface);
        if (Amounts.y > 0.0) {
            Soil(Input, Noise, Aging, Amounts.y, Surface);
        }
        if (Amounts.x > 0.0) {
            Wet(Input, Noise, Aging, Amounts.x, Surface);
        }

        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor = float4(saturate(Surface.Color), 1.0 - Surface.Fallen);
        Out.ShadingNormal = Surface.N;
        Out.Metallic = Surface.Metallic;
        Out.Roughness = Surface.Roughness;
        Out.Ao = Surface.Ao;
        return Out;
    }
};
