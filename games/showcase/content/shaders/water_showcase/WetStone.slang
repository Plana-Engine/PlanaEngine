import SurfaceMaterial;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

float4 SampleMaterialTexture(uint Bindless, float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Bindless)].Sample(Uv);
}

// Stone and ground beside water. Vertex color alpha: how wet it is. The custom texture is a moss tile (alpha: height).
// ShaderParams: x how much moss grows, y stone brightness, z texture repeats per meter on steep ground whose own UVs are
// laid out from above (0: the UVs are fine everywhere).
public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    float4 Moss(SurfaceEvaluationInput Input, float2 Uv) {
        return SampleMaterialTexture(Input.Material.CustomBindlessIndex, Uv);
    }

    float4 MossOnPlanes(SurfaceEvaluationInput Input, float3 P, float3 Weight) {
        return Moss(Input, P.zy) * Weight.x + Moss(Input, P.xz) * Weight.y + Moss(Input, P.xy) * Weight.z;
    }

    // Ground UVs seen from above stretch on a steep bank; there the texture comes in from the side.
    void CoverBank(inout SurfaceEvaluationInput Input) {
        // The slope itself: the vertex normals are smoothed over the edge of the bank.
        const float3 Face = abs(normalize(cross(ddx(Input.CameraRelativePosition), ddy(Input.CameraRelativePosition))));
        const float Steep = Input.ShaderParams.z > 0.0 ? 1.0 - smoothstep(0.62, 0.80, Face.y) : 0.0;
        if (Steep == 0.0) {
            return;
        }
        const float3 P = Input.WrappedWorldPosition * Input.ShaderParams.z;
        const float FromX = smoothstep(0.35, 0.65, Face.x / (Face.x + Face.z + 1e-4));
        const float3 Albedo = lerp(SampleMaterialTexture(Input.Material.AlbedoBindlessIndex, P.xy).rgb,
                                   SampleMaterialTexture(Input.Material.AlbedoBindlessIndex, P.zy).rgb, FromX);
        const float3 Orm = lerp(SampleMaterialTexture(Input.Material.OrmBindlessIndex, P.xy).rgb,
                                SampleMaterialTexture(Input.Material.OrmBindlessIndex, P.zy).rgb, FromX);
        const float2 TiltZ = SampleMaterialTexture(Input.Material.NormalBindlessIndex, P.xy).xy * 2.0 - 1.0;
        const float2 TiltX = SampleMaterialTexture(Input.Material.NormalBindlessIndex, P.zy).xy * 2.0 - 1.0;
        const float3 Tilt = lerp(float3(TiltZ.x, TiltZ.y, 0.0), float3(0.0, TiltX.y, TiltX.x), FromX);
        Input.BaseColor.rgb = lerp(Input.BaseColor.rgb, Albedo, Steep);
        Input.Ao = lerp(Input.Ao, Orm.r, Steep);
        Input.Roughness = lerp(Input.Roughness, Orm.g, Steep);
        Input.ShadingNormal = normalize(lerp(Input.ShadingNormal, normalize(Input.GeomNormal + Tilt), Steep));
    }

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        CoverBank(Input);
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        const float3 P = Input.WrappedWorldPosition;
        const float OverWater = Input.Uv1.x;
        const float Luminance = dot(Input.BaseColor.rgb, float3(0.25, 0.65, 0.10));
        float3 Color = lerp(Luminance.xxx, Input.BaseColor.rgb, 0.7) * float3(0.92, 1.0, 0.96) * Input.ShaderParams.y;
        float Rough = saturate(Input.Roughness);
        // Water collects in the smooth, upward parts first, so the edge of a wet patch follows the stone.
        const float Wet = smoothstep(0.25, 0.75, Input.VertexColor.a + (0.75 - Rough) * 0.45);

        // Moss sits on what faces up, thins out where water runs and ends along the relief of the stone.
        const float3 N = Input.ShadingNormal;
        const float3 Weight = pow(abs(Input.GeomNormal), 4.0);
        const float3 Planes = Weight / (Weight.x + Weight.y + Weight.z);
        const float Patch = MossOnPlanes(Input, P * 0.17 + 0.3, Planes).g * 5.0;
        const float Running = smoothstep(0.55, 0.95, Input.VertexColor.a);
        const float Growth = lerp(N.y, Input.GeomNormal.y, 0.5) * 0.9 + Patch * 0.55 + Luminance * 0.5 +
                             Input.ShaderParams.x - 1.0 - Running * 1.7;
        const float4 Tile = MossOnPlanes(Input, P * 1.3, Planes);
        const float Cover = smoothstep(0.0, 0.22, Growth + (Tile.a - 0.5) * 0.45);

        const float3 Up = abs(Input.GeomNormal.y) < 0.95 ? float3(0.0, 1.0, 0.0) : float3(0.0, 0.0, 1.0);
        const float3 Right = normalize(cross(Up, Input.GeomNormal));
        const float3 Forward = cross(Input.GeomNormal, Right);
        const float Step = 0.004;
        const float SlopeX = MossOnPlanes(Input, (P + Right * Step) * 1.3, Planes).a - Tile.a;
        const float SlopeY = MossOnPlanes(Input, (P + Forward * Step) * 1.3, Planes).a - Tile.a;
        const float3 MossNormal = normalize(Input.GeomNormal - Right * SlopeX * 3.0 - Forward * SlopeY * 3.0);

        // A wet stone is damp almost everywhere and shines only where a film of water stands or runs down.
        const float Film = MossOnPlanes(Input, float3(P.x, P.y * 0.42, P.z) * 0.55 + 0.7, Planes).a;
        const float Grain = MossOnPlanes(Input, P * 2.7, Planes).a;
        const float Shine = Wet * smoothstep(0.62, 0.86, Film + Running * 0.13 + (Grain - 0.58) * 0.55);
        // The scan is smooth up close; a fine grain keeps damp stone from looking like polished plastic.
        const float GrainX = MossOnPlanes(Input, (P + Right * 0.0022) * 2.7, Planes).a - Grain;
        const float GrainY = MossOnPlanes(Input, (P + Forward * 0.0022) * 2.7, Planes).a - Grain;
        const float3 Stone = normalize(N - (Right * GrainX + Forward * GrainY) * lerp(2.6, 0.9, Shine));

        // Just above the pool the stone is soaked and grows a dark film of algae.
        const float Soaked = (1.0 - smoothstep(0.015, 0.075, OverWater + (Grain - 0.58) * 0.07)) * smoothstep(-0.08, 0.0, OverWater);
        Color *= lerp(1.0, lerp(0.46, 0.36, Shine), Wet) * lerp(float3(1.0, 1.0, 1.0), float3(0.52, 0.56, 0.44), Soaked);
        Out.BaseColor = float4(lerp(Color, Tile.rgb * lerp(1.0, 0.62, Wet), Cover), 1.0);
        Out.Roughness = lerp(lerp(lerp(Rough, max(Rough * 0.85, 0.46), Wet), clamp(Rough * 0.42, 0.20, 0.34), Shine), lerp(0.95, 0.6, Wet), Cover);
        Out.ShadingNormal = normalize(lerp(Stone, MossNormal, Cover));
        Out.Ao = Input.Ao * lerp(1.0, saturate(0.35 + Tile.a), Cover);
        // Under water light meets the stone without a film of air: no gloss, only its deeper wet color.
        const float Submerged = smoothstep(0.0, -0.03, OverWater);
        Out.BaseColor.rgb = lerp(Out.BaseColor.rgb, pow(Out.BaseColor.rgb, 1.08), Submerged);
        Out.Roughness = lerp(Out.Roughness, 1.0, Submerged);
        Out.ShadingNormal = normalize(lerp(Out.ShadingNormal, Input.GeomNormal, Submerged * 0.4));
        return Out;
    }
};
