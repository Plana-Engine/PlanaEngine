exec(open("scratch/patch2.py",encoding="utf8").read().split('S="engine')[0])
S="engine/render/shaders/"; R="engine/render/"
ed(S+"GpuTypes.slang",("    Vec3 EmissionScale = {1.0f, 1.0f, 1.0f};\n","    // What the material's nits are multiplied by, and the glowing area in square meters of a mesh that a light shines\n    // from.\n    Vec4 EmissionScaleAndSourceArea = {1.0f, 1.0f, 1.0f, 0.0f};\n"),
("    // Half width, half height and number of lit sides of a rectangle, and whether a mesh in the scene is the source.","    // Half width, half height and number of lit sides of a rectangle, and the glowing area in square meters of the mesh\n    // the light shines from (0 for none)."))
ed(S+"PbrLit.slang",("Instance.EmissionScale","Instance.EmissionScaleAndSourceArea.rgb",2))
ed(S+"PbrCommon.slang",("Light.RectSizeAndSource.w > 0.5;\n}\n",'''Light.RectSizeAndSource.w > 0.0;
}

// How much of a glowing mesh's highlight reflection rays show; the light itself adds the rest. A ray finds a large source
// on a smooth surface and misses a small one on a rough surface, so the two chances are weighed against each other
// (balance heuristic, Veach 1997): the density of the reflection rays times the solid angle of the source, whose visible
// area is a quarter of its surface on average.
public float TracedHighlightShare(float SourceAreaM2, float DistanceM, float Roughness, float NdotV) {
    float Alpha = max(Roughness * Roughness, 1e-4);
    float RayDensity = 1.0 / (4.0 * Pi * Alpha * Alpha * max(NdotV, 1e-2));
    float Expected = RayDensity * SourceAreaM2 * 0.25 / max(DistanceM * DistanceM, 1e-4);
    return Expected / (1.0 + Expected);
}
'''))
s=open(S+"PbrCommon.slang",encoding="utf8").read(); import re
i=s.index("// How much of a glowing"); print(s.index("static const float Pi") if "static const float Pi" in s else "Pi?")
ed(S+"LocalLighting.slang",('''            const bool CoatReflects = Surface.ClearcoatFactor > 0.0;
            Surface.HighlightShare = CoatReflects ? 1.0 : 1.0 - ReflectedShare;
            Surface.ClearcoatHighlightShare = 1.0 - ReflectedShare;
''','''            float Distance = length(Light.PositionAndRange.xyz - P);
            if (Surface.ClearcoatFactor > 0.0) {
                Surface.ClearcoatHighlightShare -=
                    ReflectedShare * TracedHighlightShare(Light.RectSizeAndSource.w, Distance,
                                                          Surface.ClearcoatRoughness, Surface.ClearcoatNdotV);
            } else {
                Surface.HighlightShare -= ReflectedShare * TracedHighlightShare(Light.RectSizeAndSource.w, Distance,
                                                                                Surface.Roughness, Surface.NdotV);
            }
'''))
s=open(S+"RayHitShading.slang",encoding="utf8").read()
s=s.replace(", and SeesLightSources to whether its rays may find the glow of a mesh that already lights the\n// scene as a light.",".")
s=s.replace("* Instance.EmissionScale * Globals","* Instance.EmissionScaleAndSourceArea.rgb * Globals")
s=s.replace("    if (!SeesLightSources && (Instance.Flags & InstanceFlagLightSource) != 0u) {\n        Emissive = float3(0.0, 0.0, 0.0);\n    }","    if ((Instance.Flags & InstanceFlagLightSource) != 0u) {\n        Emissive *= LightSourceShare;\n    }")
a="uint PrimitiveIndex, float2 Barycentrics, out bool OutBackFace) {"; assert a in s
s=s.replace(a,"uint PrimitiveIndex, float2 Barycentrics, float LightSourceShare, out bool OutBackFace) {")
s=s.replace("float3 ShadeHit(","// LightSourceShare is how much of the glow of a mesh the ray brings when a light already shines from that mesh.\nfloat3 ShadeHit(")
open(S+"RayHitShading.slang","w",encoding="utf8",newline="\n").write(s)
ed(S+"ProbeGiTrace.slang",("\nstatic const bool SeesLightSources = false;",""),("Query.CommittedTriangleBarycentrics(),\n                                       BackFace)","Query.CommittedTriangleBarycentrics(),\n                                       0.0, BackFace)"))
ed(S+"ScreenReflectionRays.slang",("\nstatic const bool SeesLightSources = true;",""),
('''    Out.Color.rgb = ShadeHit(Globals, Ray.Direction, ReflectionTextureLod,
                             Query.CommittedInstanceID() + Query.CommittedGeometryIndex(),
                    Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(), BackFace);''','''    const uint InstanceIndex = Query.CommittedInstanceID() + Query.CommittedGeometryIndex();
    const float SourceArea = InstanceBuffers[NonUniformResourceIndex(Globals.InstanceBufferBindless)][InstanceIndex]
                                 .EmissionScaleAndSourceArea.w;
    const float SourceShare = TracedHighlightShare(SourceArea, Out.HitDistance, Reflection.Roughness, Reflection.NdotV);
    Out.Color.rgb = ShadeHit(Globals, Ray.Direction, ReflectionTextureLod, InstanceIndex,
                             Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(), SourceShare,
                             BackFace);'''))
ed(S+"ScreenReflections.slang",("float4 SampleNormalRoughness(float2 Uv) {\n    return BindlessTextures[NonUniformResourceIndex(Push.NormalRoughnessBindless)].SampleLevel(Uv, 0.0);\n}",'''float4 SampleNormalRoughness(float2 Uv) {
    float4 Stored = BindlessTextures[NonUniformResourceIndex(Push.NormalRoughnessBindless)].SampleLevel(Uv, 0.0);
    return float4(Stored.xyz, Stored.a >= LightSourceRoughnessOffset ? Stored.a - LightSourceRoughnessOffset : Stored.a);
}

bool IsLightSourceAt(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.NormalRoughnessBindless)].SampleLevel(Uv, 0.0).a >=
           LightSourceRoughnessOffset;
}'''),
("    if (!Hit.Hit) {\n        return NoReflection();","    // The image shows the whole glow of a light's mesh; only a ray can tell how much of it the light leaves over.\n    if (!Hit.Hit || IsLightSourceAt(Hit.Uv)) {\n        return NoReflection();"),
("    float Roughness;\n};","    float Roughness;\n    float NdotV;\n};"),("    Ray.Roughness = 1.0;\n","    Ray.Roughness = 1.0;\n    Ray.NdotV = 1.0;\n"),("    Ray.Roughness = Roughness;\n","    Ray.Roughness = Roughness;\n    Ray.NdotV = dot(N, V);\n"))
ed(R+"include/plana/render/RenderScene.h",("    // Set for the mesh a light shines from: the materials' nits times this give the light its lumens.\n    std::optional<core::Vec3> LightSourceEmissionScale;\n","    // What the materials' nits are multiplied by. Not 1 for the mesh a light shines from, which also has a glowing area.\n    core::Vec3 EmissionScale{1.0f, 1.0f, 1.0f};\n    f32 LightSourceAreaM2 = 0.0f;\n"),
("    bool HasSourceMesh = false;\n","    // Glowing area of the mesh the light shines from; 0 without such a mesh.\n    f32 SourceAreaM2 = 0.0f;\n"))
ed(R+"src/RendererScene.cpp",("Light.HasSourceMesh ? 1.0f : 0.0f,","Light.SourceAreaM2,"),("        if (Object.LightSourceEmissionScale) {\n            Instance.EmissionScale = *Object.LightSourceEmissionScale;\n            InstanceFlags |= interop::InstanceFlagLightSource;\n        }\n","        Instance.EmissionScaleAndSourceArea = core::Vec4{Object.EmissionScale, Object.LightSourceAreaM2};\n        if (Object.LightSourceAreaM2 > 0.0f) {\n            InstanceFlags |= interop::InstanceFlagLightSource;\n        }\n"))
ed(R+"src/RendererShadowsAndProbes.cpp",(".HasSourceMesh,",".SourceAreaM2 > 0.0f,"))
ed(R+"src/RendererGpuTypes.h",("== 272, \"GpuInstanceData must be 272","== 276, \"GpuInstanceData must be 276"))
ed("tests/render/TestGpuStructLayout.cpp",("GpuInstanceData, EmissionScale)","GpuInstanceData, EmissionScaleAndSourceArea)"))
# cooked emission
ed("engine/asset/include/plana/asset/AssetFormat.h",("struct MeshHeaderBinaryDescription {",'''// What a mesh gives off, from its materials and their emission textures.
struct MeshEmissionBinary {
    // The nits of the whole surface added up over its area in square meters.
    std::array<f32, 3> NitsM2{0.0f, 0.0f, 0.0f};
    // The area that would give the same light at one even brightness.
    f32 AreaM2 = 0.0f;
};
static_assert(sizeof(MeshEmissionBinary) == 16, "MeshEmissionBinary must be 16 bytes");

struct MeshHeaderBinaryDescription {'''))
ed("engine/asset/include/plana/asset/AssetTypes.h",("    // The nits of the whole surface added up over its area in square meters; zero when nothing glows.\n    core::Vec3 EmissionNitsM2{0.0f, 0.0f, 0.0f};\n","    // None when nothing glows.\n    std::optional<MeshEmissionBinary> Emission;\n"))
ed("engine/asset/src/AssetManager.cpp",('''    if (const std::span<const u8> Emission = Reader.OptionalBytes(ChunkMeshEmission); !Emission.empty()) {
        Reader.Check(Emission.size() == sizeof(core::Vec3), "the mesh emission is not three numbers");
        std::memcpy(&Mesh.EmissionNitsM2, Emission.data(), std::min(Emission.size(), sizeof(core::Vec3)));
    }
''','''    if (!Reader.OptionalBytes(ChunkMeshEmission).empty()) {
        Mesh.Emission = Reader.Header<MeshEmissionBinary>(ChunkMeshEmission);
    }
'''))
C="tools/cooker/"
ed(C+"include/plana/cooker/GltfCooker.h",("    core::Vec3 EmissionNitsM2{0.0f, 0.0f, 0.0f};\n","    asset::MeshEmissionBinary Emission{};\n"))
ed(C+"src/MeshCooker.cpp",("    if (EmissionNitsM2 != core::Vec3{0.0f}) {\n        Add(asset::ChunkMeshEmission, core::BytesOf(EmissionNitsM2));","    if (Emission.AreaM2 > 0.0f) {\n        Add(asset::ChunkMeshEmission, core::BytesOf(Emission));"),("    const core::Vec3& EmissionNitsM2,\n","    const asset::MeshEmissionBinary& Emission,\n"),("Input.EmissionNitsM2","Input.Emission"))
s=open(C+"src/GltfCookJob.h",encoding="utf8").read()
a=s.index("    // The nits of the primitive's material added"); b=s.index("    void ReadPrimitiveAttributes(\n")
s=s[:a]+'''    void AddEmission(
        const fastgltf::Primitive& Primitive,
        std::span<const asset::PbrStaticVertex> Vertices,
        std::span<const u32> Indices,
        EmissionSum& Sum
    );
'''+s[b:]
s=s.replace("// One CookGltfFile call. The stages run",'''// The emission of a mesh added up over its area, triangle by triangle.
struct EmissionSum {
    core::Vec3 NitsM2{0.0f, 0.0f, 0.0f};
    f32 SquaredLuminanceM2 = 0.0f;
};

// One CookGltfFile call. The stages run''',1).replace("        std::vector<PendingPrimitiveMorph>& PrimitiveMorphChunks,\n        bool& MeshUsesToonMaterial\n","        std::vector<PendingPrimitiveMorph>& PrimitiveMorphChunks,\n        EmissionSum& Emission,\n        bool& MeshUsesToonMaterial\n",1)
open(C+"src/GltfCookJob.h","w",encoding="utf8",newline="\n").write(s)
p=C+"src/GltfMeshCooker.cpp"; s=open(p,encoding="utf8").read()
s=s.replace("    MeshIn.EmissionNitsM2 += SumEmission(Primitive, PrimitiveVertices, PrimitiveIndices);\n","    AddEmission(Primitive, PrimitiveVertices, PrimitiveIndices, Emission);\n")
s=s.replace("// The mean color of an sRGB image inside a triangle, sampled about once per texel.\ncore::Vec3 AverageOverTriangle(const DecodedImageRgba& Image, core::Vec2 A, core::Vec2 B, core::Vec2 C) {\n    if (Image.PixelsRgba8.empty()) {\n        return core::Vec3{1.0f};\n    }",'''constexpr core::Vec3 LuminanceWeights{0.2126f, 0.7152f, 0.0722f};

// The emission of a triangle of 1 square meter with this sRGB texture, sampled about once per texel.
EmissionSum SampleTriangle(const DecodedImageRgba& Image, core::Vec3 Nits, core::Vec2 A, core::Vec2 B, core::Vec2 C) {''')
s=s.replace("    core::Vec3 Sum{0.0f};\n    u32 Count = 0;","    EmissionSum Sum;\n    const f32 SampleShare = 2.0f / static_cast<f32>(Steps * (Steps + 1u));")
s=s.replace("            Sum += SrgbTexelToLinear(Image, A + (B - A) * WeightB + (C - A) * WeightC);\n            ++Count;\n","            const core::Vec3 Sample = Nits * SrgbTexelToLinear(Image, A + (B - A) * WeightB + (C - A) * WeightC);\n            const f32 Luminance = glm::dot(Sample, LuminanceWeights);\n            Sum.NitsM2 += Sample * SampleShare;\n            Sum.SquaredLuminanceM2 += Luminance * Luminance * SampleShare;\n").replace("    return Sum / static_cast<f32>(Count);\n","    return Sum;\n")
i=s.index("core::Vec3 GltfCookJob::SumEmission("); j=s.index("void GltfCookJob::ReadPrimitiveAttributes(")
s=s[:i]+'''void GltfCookJob::AddEmission(
    const fastgltf::Primitive& Primitive,
    std::span<const asset::PbrStaticVertex> Vertices,
    std::span<const u32> Indices,
    EmissionSum& Sum
) {
    if (!Primitive.materialIndex.has_value()) {
        return;
    }
    const fastgltf::Material& Material = Gltf.materials[*Primitive.materialIndex];
    const core::Vec3 Nits =
        core::Vec3{Material.emissiveFactor[0], Material.emissiveFactor[1], Material.emissiveFactor[2]} *
        static_cast<f32>(Material.emissiveStrength);
    if (Nits == core::Vec3{0.0f}) {
        return;
    }
    const DecodedImageRgba* Image = Material.emissiveTexture.has_value()
        ? TryGetDecodedGltfTextureImage(Material.emissiveTexture->textureIndex)
        : nullptr;
    const f32 Luminance = glm::dot(Nits, LuminanceWeights);
    const f32 Sides = Material.doubleSided ? 2.0f : 1.0f;
    for (usize First = 0; First + 2 < Indices.size(); First += 3) {
        const asset::PbrStaticVertex& A = Vertices[Indices[First]];
        const asset::PbrStaticVertex& B = Vertices[Indices[First + 1]];
        const asset::PbrStaticVertex& C = Vertices[Indices[First + 2]];
        const core::Vec3 Origin = glm::make_vec3(A.Position.data());
        const core::Vec3 Normal =
            glm::cross(glm::make_vec3(B.Position.data()) - Origin, glm::make_vec3(C.Position.data()) - Origin);
        const f32 AreaM2 = 0.5f * glm::length(Normal) * Sides;
        const EmissionSum Triangle = (Image == nullptr || Image->PixelsRgba8.empty())
            ? EmissionSum{.NitsM2 = Nits, .SquaredLuminanceM2 = Luminance * Luminance}
            : SampleTriangle(
                  *Image,
                  Nits,
                  glm::make_vec2(A.Uv0.data()),
                  glm::make_vec2(B.Uv0.data()),
                  glm::make_vec2(C.Uv0.data())
              );
        Sum.NitsM2 += Triangle.NitsM2 * AreaM2;
        Sum.SquaredLuminanceM2 += Triangle.SquaredLuminanceM2 * AreaM2;
    }
}

'''+s[j:]
s=s.replace("    std::vector<PendingPrimitiveMorph>& PrimitiveMorphChunks,\n    bool& MeshUsesToonMaterial\n","    std::vector<PendingPrimitiveMorph>& PrimitiveMorphChunks,\n    EmissionSum& Emission,\n    bool& MeshUsesToonMaterial\n",1)
open(p,"w",encoding="utf8",newline="\n").write(s)
# extraction
p="engine/render_extract/src/RenderExtract.cpp"; s=open(p,encoding="utf8").read()
def r(a,b,c=1):
    global s; assert s.count(a)==c,(a,s.count(a)); s=s.replace(a,b)
r("    // This frame's source meshes and what their materials' nits are multiplied by.\n    std::unordered_map<u64, core::Vec3> LightSourceEmissionScales;\n","    std::unordered_map<u64, LightSourceMesh> LightSources;\n")
r("struct RenderExtractContext {","// A mesh that a light shines from this frame.\nstruct LightSourceMesh {\n    core::Vec3 EmissionScale{1.0f, 1.0f, 1.0f};\n    f32 AreaM2 = 0.0f;\n    // The color of the mesh's emission at luminance 1.\n    core::Vec3 Color{1.0f, 1.0f, 1.0f};\n};\n\nstruct RenderExtractContext {")
r("[[nodiscard]] core::Result<core::Vec3> ReadSourceMeshEmission(","[[nodiscard]] core::Result<std::optional<asset::MeshEmissionBinary>> ReadSourceMeshEmission(")
r("        return core::Vec3{0.0f};\n    }\n    const asset::MeshAssetPtr Loaded","        return std::nullopt;\n    }\n    const asset::MeshAssetPtr Loaded")
r("Loaded->EmissionNitsM2 == core::Vec3{0.0f}","!Loaded->Emission"); r("    return Loaded->EmissionNitsM2;","    return Loaded->Emission;")
r("// Ties a light to the mesh it shines from: scales the mesh's emission to the light's lumens and returns the color of\n// that emission at luminance 1. None while the mesh is loading, without a source, or after an error in the scene.\n[[nodiscard]] std::optional<core::Vec3> LinkSourceMesh(","// Ties a light to the mesh it shines from, whose emission is scaled to the light's lumens. Without a source, while the mesh\n// is loading and after an error in the scene it returns a mesh of no area.\n[[nodiscard]] LightSourceMesh LinkSourceMesh(")
r("    if (!SourceMesh.IsSet()) {\n        return std::nullopt;","    if (!SourceMesh.IsSet()) {\n        return {};")
r("    core::Result<core::Vec3> Emission = ","    core::Result<std::optional<asset::MeshEmissionBinary>> Emission = "); r("LightSourceEmissionScales.contains","LightSources.contains")
i=s.index("        return std::nullopt;\n    }\n    const f32 LuminanceM2"); j=s.index("void ExtractLights(")
s=s[:i]+'''        return {};
    }
    if (!Emission->has_value()) {
        return {};
    }
    const asset::MeshEmissionBinary& Glow = **Emission;
    const core::Vec3 NitsM2 = glm::make_vec3(Glow.NitsM2.data());
    const f32 LuminanceM2 = glm::dot(NitsM2, core::Vec3{0.2126f, 0.7152f, 0.0722f});
    const LightSourceMesh Linked{
        .EmissionScale = Color * world::light_units::NitsFromLumens(IntensityLm, LuminanceM2 * Scale * Scale),
        .AreaM2 = Glow.AreaM2 * Scale * Scale,
        .Color = NitsM2 / LuminanceM2,
    };
    Context.LightSources.emplace(Source.Pack64(), Linked);
    return Linked;
}

'''+s[j:]
r("            const std::optional<core::Vec3> SourceColor =\n","            const LightSourceMesh Source =\n",3)
r("SourceColor.value_or(core::Vec3{1.0f})","Source.Color",3); r(".HasSourceMesh = SourceColor.has_value(),",".SourceAreaM2 = Source.AreaM2,",3)
r("            if (const auto Found = Context.LightSourceEmissionScales.find(Object.EntityId);\n                Found != Context.LightSourceEmissionScales.end()) {\n                Object.LightSourceEmissionScale = Found->second;\n","            if (const auto Found = Context.LightSources.find(Object.EntityId); Found != Context.LightSources.end()) {\n                Object.EmissionScale = Found->second.EmissionScale;\n                Object.LightSourceAreaM2 = Found->second.AreaM2;\n")
open(p,"w",encoding="utf8",newline="\n").write(s)
