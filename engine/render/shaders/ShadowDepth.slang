import PbrCommon;
import MeshPlacement;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMeshCopy> MeshCopyBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];

[[vk::push_constant]] ConstantBuffer<ShadowPushConstants> Push;

struct ShadowVertexInput {
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float2 Uv0 : TEXCOORD0;
    [[vk::location(2)]] float3 Normal : NORMAL;
};

struct ShadowVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
    [[vk::location(1)]] nointerpolation uint MaterialIndex : TEXCOORD1;
    [[vk::location(2)]] float AlphaTint : TEXCOORD2;
};

struct ShadowWithCasterVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
    [[vk::location(1)]] nointerpolation uint MaterialIndex : TEXCOORD1;
    [[vk::location(2)]] float AlphaTint : TEXCOORD2;
    [[vk::location(3)]] nointerpolation float CharacterId : TEXCOORD3;
};

struct PlacedInstance {
    GpuInstanceData Instance;
    MeshRoot Root;
};

PlacedInstance LoadInstance(uint InstanceIndex, uint CopyIndex) {
    PlacedInstance Placed;
    Placed.Instance = InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][InstanceIndex];
    Placed.Root = RootOf(Placed.Instance);
    if (Placed.Instance.FirstCopy != 0xFFFFFFFFu) {
        GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
        const GpuMeshCopy Copy = MeshCopyBuffers[NonUniformResourceIndex(Globals.MeshCopyBufferBindless)]
                                                [Placed.Instance.FirstCopy + CopyIndex];
        Placed.Root = PlaceCopy(Placed.Instance, Copy);
    }
    return Placed;
}

GpuMaterialData LoadMaterial(GpuSceneGlobals Globals, uint MaterialIndex) {
    return MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][MaterialIndex];
}

ShadowVertexOutput TransformShadowVertex(ShadowVertexInput Input, uint VertexId, PlacedInstance Placed) {
    const GpuInstanceData Instance = Placed.Instance;
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    float3 WorldRelativePosition = mul(Instance.CameraRelativeModel, float4(Input.Position, 1.0)).xyz;
    const GpuMaterialData Material = LoadMaterial(Globals, Instance.MaterialIndex);
    if (MovesInWind(Material)) {
        const float3 Normal = DirectionTransform(Instance.CameraRelativeModel).TransformNormal(Input.Normal);
        WorldRelativePosition = BendInWind(
            WorldRelativePosition, Placed.Root.Position, Normal / max(length(Normal), 1e-6), Material,
            HoldPlantInWind(Globals, CurrentWind(Globals), Placed.Root.Position));
    }
    float VertexAlpha = 1.0;
    const uint ExtraColorFlags = InstanceFlagHasExtra | InstanceFlagColor0;
    if ((Instance.Flags & ExtraColorFlags) == ExtraColorFlags && Globals.ExtraVertexBufferBindless != 0xFFFFFFFFu) {
        GpuExtraVertex Extra =
            ExtraVertexBuffers[NonUniformResourceIndex(Globals.ExtraVertexBufferBindless)]
                              [Instance.ExtraVertexBase + VertexId];
        VertexAlpha = UnpackRgba8Unorm(Extra.Color0Rgba8).a;
    }

    ShadowVertexOutput Out;
    Out.Position = mul(Push.LightViewProj, float4(WorldRelativePosition, 1.0));
    Out.Uv = Input.Uv0 * Instance.UvScale;
    Out.MaterialIndex = Instance.MaterialIndex;
    Out.AlphaTint = Instance.TintColor.a * VertexAlpha;
    return Out;
}

[shader("vertex")]
ShadowVertexOutput VertexMain(ShadowVertexInput Input,
                              uint VertexId : SV_VertexID,
                              uint InstanceId : SV_InstanceID,
                              uint BaseInstance : SV_StartInstanceLocation) {
    return TransformShadowVertex(Input, VertexId, LoadInstance(BaseInstance, InstanceId));
}

[shader("vertex")]
ShadowWithCasterVertexOutput VertexMainWithCaster(ShadowVertexInput Input,
                                                  uint VertexId : SV_VertexID,
                                                  uint InstanceId : SV_InstanceID,
                                                  uint BaseInstance : SV_StartInstanceLocation) {
    const PlacedInstance Placed = LoadInstance(BaseInstance, InstanceId);
    const ShadowVertexOutput Shadow = TransformShadowVertex(Input, VertexId, Placed);
    ShadowWithCasterVertexOutput Out;
    Out.Position = Shadow.Position;
    Out.Uv = Shadow.Uv;
    Out.MaterialIndex = Shadow.MaterialIndex;
    Out.AlphaTint = Shadow.AlphaTint;
    Out.CharacterId = float(Placed.Instance.GetShadowCharacter());
    return Out;
}

void DiscardMaskedTexel(float2 Uv, uint MaterialIndex, float AlphaTint) {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    GpuMaterialData Material = LoadMaterial(Globals, MaterialIndex);
    if ((Material.MaterialFlags & MaterialFlagAlphaMask) != 0u) {
        float Alpha = Material.BaseColorFactor.a * AlphaTint *
                      BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)]
                          .Sample(Uv)
                          .a;
        if (IsCutOut(Material, BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)], Uv, Alpha)) {
            discard;
        }
    }
}

[shader("fragment")]
void FragmentMain(ShadowVertexOutput Input) {
    DiscardMaskedTexel(Input.Uv, Input.MaterialIndex, Input.AlphaTint);
}

// Also fills the caster map (ShadowTap.slang).
[shader("fragment")]
float FragmentMainWithCaster(ShadowWithCasterVertexOutput Input) : SV_Target0 {
    DiscardMaskedTexel(Input.Uv, Input.MaterialIndex, Input.AlphaTint);
    return Input.CharacterId / 255.0;
}
