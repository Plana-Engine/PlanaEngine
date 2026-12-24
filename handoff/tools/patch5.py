exec(open("scratch/patch2.py",encoding="utf8").read().split('S="engine')[0])
S="engine/render/shaders/"
p=S+"PbrLit.slang"; s=open(p,encoding="utf8").read()
a='[shader("fragment")]\nfloat4 FragmentMainNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) : SV_Target0 {'
assert s.count(a)==1
s=s.replace(a,'float4 EvaluateNormalRoughness(PbrVertexOutput Input, bool IsFrontFace) {')
i=s.index("float4 EvaluateNormalRoughness("); j=s.index("    return float4(N, Roughness);\n}\n",i)+len("    return float4(N, Roughness);\n}\n")
s=s[:j]+'''
[shader("fragment")]
float4 FragmentMainNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) : SV_Target0 {
    GpuInstanceData Instance =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][Input.InstanceIndex];
    float4 NormalRoughness = EvaluateNormalRoughness(Input, IsFrontFace);
    if ((Instance.Flags & InstanceFlagLightSource) != 0u) {
        NormalRoughness.a += LightSourceRoughnessOffset;
    }
    return NormalRoughness;
}
'''+s[j:]
open(p,"w",encoding="utf8",newline="\n").write(s)
ed(S+"PbrCommon.slang",("public static const uint InstanceFlagLightSource = 524288u;","public static const uint InstanceFlagLightSource = 524288u;\n// The prepass adds this to the roughness of a mesh that a light shines from.\npublic static const float LightSourceRoughnessOffset = 2.0;"))
ed("tools/cooker/src/GltfMeshCooker.cpp",("    std::vector<PendingPrimitiveMorph> PrimitiveMorphChunks;\n\n","    std::vector<PendingPrimitiveMorph> PrimitiveMorphChunks;\n    EmissionSum Emission;\n\n"),
("                PrimitiveMorphChunks,\n                MeshUsesToon","                PrimitiveMorphChunks,\n                Emission,\n                MeshUsesToon"),
("    if (MeshIn.Vertices.empty() || MeshIn.Indices.empty()) {\n        return {};\n    }\n",'''    if (MeshIn.Vertices.empty() || MeshIn.Indices.empty()) {
        return {};
    }

    if (Emission.SquaredLuminanceM2 > 0.0f) {
        const f32 LuminanceM2 = glm::dot(Emission.NitsM2, LuminanceWeights);
        MeshIn.Emission = {
            .NitsM2 = {Emission.NitsM2.x, Emission.NitsM2.y, Emission.NitsM2.z},
            .AreaM2 = LuminanceM2 * LuminanceM2 / Emission.SquaredLuminanceM2,
        };
    }
'''))
