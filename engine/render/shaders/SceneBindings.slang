// What passes share, by how often it changes. Set 3 is each pass's own.
module SceneBindings;

import PbrCommon;

public struct TableBindings {
    public SamplerState LinearClamp;
    public SamplerState MaterialSampler;
    public Texture2D Textures[TableTextureCount];
    public StructuredBuffer<uint> LeftOutMips;
};
[[vk::binding(0, 0)]] public ParameterBlock<TableBindings> Table;

// A texture of an asset, by its place in the table. The GPU may have only its smaller mips: sizes and mips are counted
// here as if it had all of them.
public struct TableTexture {
    uint Index;

    public __init(uint Index) { this.Index = Index; }

    uint LeftOutMips() {
        return Table.LeftOutMips[NonUniformResourceIndex(Index)];
    }

    public float4 Sample(float2 Uv) {
        return Table.Textures[NonUniformResourceIndex(Index)].Sample(Table.MaterialSampler, Uv);
    }
    public float4 SampleBias(float2 Uv, float Bias) {
        return Table.Textures[NonUniformResourceIndex(Index)].SampleBias(Table.MaterialSampler, Uv, Bias);
    }
    public float4 SampleLevel(float2 Uv, float Lod) {
        return Table.Textures[NonUniformResourceIndex(Index)].SampleLevel(Table.MaterialSampler, Uv,
                                                                            max(Lod - float(LeftOutMips()), 0.0));
    }
    public float4 SampleGrad(float2 Uv, float2 UvDx, float2 UvDy) {
        return Table.Textures[NonUniformResourceIndex(Index)].SampleGrad(Table.MaterialSampler, Uv, UvDx, UvDy);
    }
    // For a map that must not repeat at its edges.
    public float4 SampleClamped(float2 Uv) {
        return Table.Textures[NonUniformResourceIndex(Index)].SampleLevel(Table.LinearClamp, Uv, 0.0);
    }
    public float CalculateLevelOfDetail(float2 Uv) {
        return Table.Textures[NonUniformResourceIndex(Index)].CalculateLevelOfDetail(Table.MaterialSampler, Uv) +
               float(LeftOutMips());
    }
    public float4 Load(uint2 Texel) {
        return Table.Textures[NonUniformResourceIndex(Index)].Load(int3(int2(Texel >> LeftOutMips()), 0));
    }
    public void GetDimensions(out float Width, out float Height) {
        uint2 Size;
        GetDimensions(Size.x, Size.y);
        Width = float(Size.x);
        Height = float(Size.y);
    }
    public void GetDimensions(out uint Width, out uint Height) {
        Table.Textures[NonUniformResourceIndex(Index)].GetDimensions(Width, Height);
        Width <<= LeftOutMips();
        Height <<= LeftOutMips();
    }
};

// Smaller mips average leaves and gaps into a grey under the cutoff, so far plants would thin out until they vanish.
// Cloth keeps its edge: beside it the texture often holds a color that is not meant to be seen.
public bool IsCutOut(GpuMaterialData Material, TableTexture Albedo, float2 Uv, float Alpha) {
    static const float LeafGainPerMip = 0.25;
    if ((Material.MaterialFlags & MaterialFlagAlphaMask) == 0u) {
        return false;
    }
    const float Gain =
        Material.Translucency > 0.0 ? 1.0 + LeafGainPerMip * Albedo.CalculateLevelOfDetail(Uv) : 1.0;
    return Alpha * Gain < Material.GetAlphaCutoff();
}

public struct SceneBindings {
    public StructuredBuffer<GpuSceneGlobals> Globals;
    public StructuredBuffer<GpuInstanceData> Instances;
    public StructuredBuffer<GpuMaterialData> Materials;
    public StructuredBuffer<GpuExtraVertex> ExtraVertices;
    public StructuredBuffer<GpuMeshCopy> MeshCopies;
    public StructuredBuffer<GpuDeformedVertex> DeformedVertices;
    public StructuredBuffer<GpuPlantLean> PlantLeans;
    public StructuredBuffer<GpuLocalLight> LocalLights;
    public StructuredBuffer<uint> ClusterGrid;
    public StructuredBuffer<uint> ClusterLightIndices;
    public StructuredBuffer<GpuLocalShadow> LocalShadows;
    public StructuredBuffer<GpuDecal> Decals;
    public StructuredBuffer<uint> DecalClusterGrid;
    public StructuredBuffer<uint> DecalClusterIndices;
    public StructuredBuffer<GpuReflectionProbe> ReflectionProbes;
    public StructuredBuffer<GpuGiVolume> GiVolumes;
    public StructuredBuffer<GpuFogParams> FogParams;
    public StructuredBuffer<float> Exposure;
};
[[vk::binding(0, 1)]] public ParameterBlock<SceneBindings> Scene;

// What earlier passes made of the light. The globals say which of it this frame has.
public struct LightingBindings {
    public SamplerState LinearClamp;
    public SamplerState NearestClamp;
    public SamplerState MaterialSampler;
    public SamplerComparisonState ShadowCompare;
    public Texture2DArray ShadowArray;
    public Texture2DArray CascadeCasterMaps;
    public Texture2DArray LocalShadowAtlas;
    public Texture2DArray LocalCasterMaps;
    public TextureCube IrradianceCube;
    public TextureCube PrefilteredCube;
    public TextureCube SkyCube;
    public TextureCubeArray ProbeIrradianceCubes;
    public TextureCubeArray ProbePrefilteredCubes;
    public Texture2D BrdfLut;
    public Texture2D AreaLightTable;
    public Texture2D SkyTable;
    public Texture2D AirTable;
    public Texture2D CloudNoise;
    public Texture2D SkyCover;
    public Texture2D ToonRampAtlas;
    public Texture2D ToonMatCap;
    public Texture2D WaterRipple;
    public Texture2D GroundMarks;
    public Texture2D GroundMarkHeights;
    public Texture2DArray SeaWaves;
    public Texture2D SeaGround;
    public Texture2D SeaArrivalLower;
    public Texture2D SeaArrivalHigher;
    public Texture2D GiIrradianceAtlas;
    public Texture2D GiDistanceAtlas;
    public StructuredBuffer<float4> GiProbeState;
    // Images of this view. Passes that help to make one of them find an empty image in its place.
    public StructuredBuffer<float4> FogIntegrated;
    public Texture2D PrepassDepth;
    public Texture2D ScreenOcclusion;
    public Texture2D SunVisibility;
    public Texture2D RectLightDiffuse;
    public Texture2D RectLightSpecular;
    public Texture2D GiLookup;
    public Texture2D ScreenReflection;
    public Texture2D ReflectionDepth;
    public Texture2D ToonHairDepth;
    public Texture2D ToonFaceDepth;
    public Texture2D ToonLidDepth;
    public Texture2D SceneBehindColor;
};
[[vk::binding(0, 2)]] public ParameterBlock<LightingBindings> Lighting;

public struct RayBindings {
    public RaytracingAccelerationStructure Tlas;
    public StructuredBuffer<GpuMeshVertex> Vertices;
    public StructuredBuffer<uint> Indices;
};
[[vk::binding(0, 4)]] public ParameterBlock<RayBindings> Rays;
