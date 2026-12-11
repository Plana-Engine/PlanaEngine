// Clustered projected decals for the PBR and Toon shading paths.
//
// Textually included by PbrLit.slang after LocalLighting.slang (cluster lookup) and its Bindless resource
// declarations (DecalBuffers, ClusterUintBuffers). Every entry point checks Globals.DecalCount first, so a scene
// without decals runs none of this code.

// The pixel's decals laid over each other in cluster order (lowest SortOrder first): the surface becomes
// lerp(surface, Color, Coverage) and its roughness lerp(roughness, Roughness, RoughnessWeight).
struct DecalBlend {
    float3 Color;
    float Coverage;
    float Roughness;
    float RoughnessWeight;
};

DecalBlend NoDecals() {
    DecalBlend Blend;
    Blend.Color = float3(0.0, 0.0, 0.0);
    Blend.Coverage = 0.0;
    Blend.Roughness = 0.0;
    Blend.RoughnessWeight = 0.0;
    return Blend;
}

// Offset and count of the pixel's cluster in DecalClusterIndexBindless; every decal while a reflection probe is
// captured (no cluster grid, as for local lights).
uint2 LoadDecalCluster(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 CameraRelativePosition) {
    if (Globals.ClusterTilesX == 0u) {
        return uint2(0u, Globals.DecalCount);
    }
    float ViewDepth = -mul(Globals.CameraRelativeView, float4(CameraRelativePosition, 1.0)).z;
    uint OffsetSlot = ComputeLocalLightCluster(Globals, FragmentCoordinate, ViewDepth) * 2u;
    return uint2(ClusterUintBuffers[NonUniformResourceIndex(Globals.DecalClusterGridBindless)][OffsetSlot],
                 ClusterUintBuffers[NonUniformResourceIndex(Globals.DecalClusterGridBindless)][OffsetSlot + 1u]);
}

GpuDecal LoadDecal(GpuSceneGlobals Globals, uint Slot) {
    uint Index = Slot;
    if (Globals.ClusterTilesX != 0u) {
        Index = ClusterUintBuffers[NonUniformResourceIndex(Globals.DecalClusterIndexBindless)][Slot];
    }
    return DecalBuffers[NonUniformResourceIndex(Globals.DecalBufferBindless)][Index];
}

// Decals covering camera-relative position P on a surface with geometric normal GeomN. PositionDx / PositionDy are
// the screen derivatives of P, taken before any branch, so the decal texture picks its mip level without implicit
// derivatives inside the loop.
DecalBlend EvaluateDecals(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 GeomN,
                          float3 PositionDx, float3 PositionDy) {
    DecalBlend Blend = NoDecals();
    uint2 OffsetCount = LoadDecalCluster(Globals, FragmentCoordinate, P);
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        GpuDecal Decal = LoadDecal(Globals, OffsetCount.x + Item);
        float3 FromCenter = P - Decal.Center.xyz;
        float3 Local = float3(dot(FromCenter, Decal.RightAndTexture.xyz), dot(FromCenter, Decal.Up.xyz),
                              dot(FromCenter, Decal.Forward.xyz));
        if (any(abs(Local) > 1.0)) {
            continue;
        }
        // Surfaces turned away from the projection fade out between the fade start and end angles.
        float Facing = dot(GeomN, -normalize(Decal.Forward.xyz));
        float Fade = saturate((Facing - Decal.Params.w) / max(Decal.Params.z - Decal.Params.w, 1e-4));
        // The last quarter of the depth at both ends of the box fades too, so the cut is never a hard line.
        Fade *= saturate((1.0 - abs(Local.z)) * 4.0);
        float4 Texel = float4(1.0, 1.0, 1.0, 1.0);
        float Slot = Decal.RightAndTexture.w;
        if (Slot >= 0.5) {
            float2 Uv = float2(0.5 + 0.5 * Local.x, 0.5 - 0.5 * Local.y);
            float2 UvDx =
                float2(0.5 * dot(PositionDx, Decal.RightAndTexture.xyz), -0.5 * dot(PositionDx, Decal.Up.xyz));
            float2 UvDy =
                float2(0.5 * dot(PositionDy, Decal.RightAndTexture.xyz), -0.5 * dot(PositionDy, Decal.Up.xyz));
            Texel = BindlessTextures[NonUniformResourceIndex(uint(Slot) - 1u)].SampleGrad(Uv, UvDx, UvDy);
        }
        float Shape = saturate(Texel.a * Fade);
        // "Over" the decals below: the same result as lerping the surface toward each decal in turn.
        float Coverage = Shape * saturate(Decal.ColorAndOpacity.a);
        float NewCoverage = Coverage + Blend.Coverage * (1.0 - Coverage);
        if (NewCoverage > 0.0) {
            Blend.Color = (Blend.Color * Blend.Coverage * (1.0 - Coverage) +
                           Texel.rgb * Decal.ColorAndOpacity.rgb * Coverage) /
                          NewCoverage;
        }
        Blend.Coverage = NewCoverage;
        float RoughnessCoverage = Shape * saturate(Decal.Params.y);
        float NewRoughnessWeight = RoughnessCoverage + Blend.RoughnessWeight * (1.0 - RoughnessCoverage);
        if (NewRoughnessWeight > 0.0) {
            Blend.Roughness = (Blend.Roughness * Blend.RoughnessWeight * (1.0 - RoughnessCoverage) +
                               Decal.Params.x * RoughnessCoverage) /
                              NewRoughnessWeight;
        }
        Blend.RoughnessWeight = NewRoughnessWeight;
    }
    return Blend;
}
