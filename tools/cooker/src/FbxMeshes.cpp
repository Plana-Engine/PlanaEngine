#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <utility>

#include "FbxScene.h"

namespace plana::cooker {

namespace {

constexpr usize InfluencesPerVertex = 4;

struct SkinInfluences {
    std::array<u16, InfluencesPerVertex> Joints{};
    std::array<f32, InfluencesPerVertex> Weights{};
};

// A mesh vertex in the rest pose: where it is, and what moves it.
struct RestVertex {
    ufbx_matrix GeometryToRest{};
    ufbx_matrix NormalToRest{};
    SkinInfluences Skin;
};

// ufbx_generate_indices joins corners whose bytes are the same.
struct Corner {
    std::array<f32, 3> Normal{};
    std::array<f32, 2> Uv0{};
    std::array<f32, 2> Uv1{};
    std::array<f32, 4> Color{};
    u32 Vertex = 0;
};

[[nodiscard]] std::array<f32, 3> ToFloats(const ufbx_vec3& Value) {
    return {static_cast<f32>(Value.x), static_cast<f32>(Value.y), static_cast<f32>(Value.z)};
}

// FBX puts V = 0 at the bottom of the image, glTF at the top.
[[nodiscard]] std::array<f32, 2> ToGltfUv(const ufbx_vec2& Uv) {
    return {static_cast<f32>(Uv.x), static_cast<f32>(1.0 - Uv.y)};
}

[[nodiscard]] RestVertex MakeRigidVertex(const ufbx_matrix& GeometryToRest, u32 Joint) {
    RestVertex Out{
        .GeometryToRest = GeometryToRest,
        .NormalToRest = ufbx_matrix_for_normals(&GeometryToRest),
    };
    Out.Skin.Joints[0] = static_cast<u16>(Joint);
    Out.Skin.Weights[0] = 1.0f;
    return Out;
}

class MeshWriter {
public:
    MeshWriter(const FbxNodes& InNodes, const ufbx_node& InNode, GlbWriter& InGlb)
        : Nodes(InNodes)
        , Node(InNode)
        , Mesh(*InNode.mesh)
        , Glb(InGlb)
        , Morphs(ListFbxMorphs(Mesh)) {
        PlaceVertices();
    }

    void Write() {
        core::Json Primitives = core::Json::MakeArray();
        for (const ufbx_mesh_part& Part : Mesh.material_parts) {
            if (Part.num_triangles > 0u) {
                Primitives.PushBack(WritePart(Part));
            }
        }
        if (Primitives.IsEmpty()) {
            return;
        }
        core::Json Out{{"name", ToText(Node.name)}, {"primitives", std::move(Primitives)}};
        if (!Morphs.empty()) {
            core::Json Names = core::Json::MakeArray();
            core::Json Weights = core::Json::MakeArray();
            for (const FbxMorph& Morph : Morphs) {
                Names.PushBack(Morph.Name);
                Weights.PushBack(static_cast<f32>(Morph.Channel->weight));
            }
            Out["weights"] = std::move(Weights);
            Out["extras"] = core::Json{{"targetNames", std::move(Names)}};
        }
        const u32 MeshIndex = Glb.Append("meshes", std::move(Out));
        core::Json& NodeJson = Glb.Root["nodes"][static_cast<usize>(Node.typed_id - 1u)];
        NodeJson["mesh"] = MeshIndex;
        if (IsSkinned) {
            NodeJson["skin"] = 0;
        }
    }

private:
    void PlaceVertices() {
        Vertices.resize(Mesh.num_vertices);
        const ufbx_node* Joint = &Node;
        while (Joint != nullptr && !Nodes.IsJoint[Joint->typed_id]) {
            Joint = Joint->parent;
        }
        const ufbx_skin_deformer* const Skin = Mesh.skin_deformers.count > 0 ? Mesh.skin_deformers[0] : nullptr;
        IsSkinned = Joint != nullptr || Skin != nullptr;

        // A mesh hanging on a joint (an eye on the head) follows it. Any other mesh is placed by its node, whose scale
        // its vertices take.
        const f64 Scale = Nodes.RestScale[Node.typed_id];
        ufbx_matrix Placement{};
        Placement.m00 = Scale;
        Placement.m11 = Scale;
        Placement.m22 = Scale;
        const RestVertex Rigid = MakeRigidVertex(
            IsSkinned ? Nodes.RestWorld[Node.typed_id] : Placement,
            Joint != nullptr ? Nodes.JointOfNode[Joint->typed_id] : 0u
        );
        if (Skin == nullptr) {
            std::ranges::fill(Vertices, Rigid);
            return;
        }
        for (usize Vertex = 0; Vertex < Vertices.size(); ++Vertex) {
            Vertices[Vertex] = PlaceSkinnedVertex(*Skin, Vertex, Rigid);
        }
    }

    // The skin's own bind may differ from the skeleton's one rest pose; blending each joint's placement covers both.
    [[nodiscard]] RestVertex PlaceSkinnedVertex(
        const ufbx_skin_deformer& Skin,
        usize Vertex,
        const RestVertex& Rigid
    ) const {
        if (Vertex >= Skin.vertices.count) {
            return Rigid;
        }
        const ufbx_skin_vertex& Source = Skin.vertices[Vertex];
        const usize Count = std::min<usize>(Source.num_weights, InfluencesPerVertex);
        f64 Total = 0.0;
        for (usize Index = 0; Index < Count; ++Index) {
            Total += Skin.weights[Source.weight_begin + Index].weight;
        }
        if (Total <= 0.0) {
            return Rigid;
        }
        RestVertex Out;
        for (usize Index = 0; Index < Count; ++Index) {
            const ufbx_skin_weight& Weight = Skin.weights[Source.weight_begin + Index];
            const ufbx_skin_cluster& Cluster = *Skin.clusters[Weight.cluster_index];
            const u32 Bone = Cluster.bone_node->typed_id;
            const f64 Share = Weight.weight / Total;
            const ufbx_matrix ToRest = ufbx_matrix_mul(&Nodes.RestWorld[Bone], &Cluster.geometry_to_bone);
            for (usize Element = 0; Element < 12u; ++Element) {
                Out.GeometryToRest.v[Element] += Share * ToRest.v[Element];
            }
            Out.Skin.Joints[Index] = static_cast<u16>(Nodes.JointOfNode[Bone]);
            Out.Skin.Weights[Index] = static_cast<f32>(Share);
        }
        Out.NormalToRest = ufbx_matrix_for_normals(&Out.GeometryToRest);
        return Out;
    }

    [[nodiscard]] Corner ReadCorner(u32 Index) const {
        Corner Out;
        Out.Vertex = Mesh.vertex_indices[Index];
        const ufbx_vec3 Normal = ufbx_get_vertex_vec3(&Mesh.vertex_normal, Index);
        const ufbx_vec3 Rest = ufbx_transform_direction(&Vertices[Out.Vertex].NormalToRest, Normal);
        Out.Normal = ToFloats(ufbx_vec3_normalize(Rest));
        if (Mesh.uv_sets.count > 0) {
            Out.Uv0 = ToGltfUv(ufbx_get_vertex_vec2(&Mesh.uv_sets[0].vertex_uv, Index));
        }
        if (Mesh.uv_sets.count > 1) {
            Out.Uv1 = ToGltfUv(ufbx_get_vertex_vec2(&Mesh.uv_sets[1].vertex_uv, Index));
        }
        if (Mesh.vertex_color.exists) {
            const ufbx_vec4 Color = ufbx_get_vertex_vec4(&Mesh.vertex_color, Index);
            Out.Color = {
                static_cast<f32>(Color.x),
                static_cast<f32>(Color.y),
                static_cast<f32>(Color.z),
                static_cast<f32>(Color.w)
            };
        }
        return Out;
    }

    [[nodiscard]] core::Json WritePart(const ufbx_mesh_part& Part) {
        std::vector<Corner> Corners;
        Corners.reserve(Part.num_triangles * 3u);
        std::vector<u32> FaceIndices(Mesh.max_face_triangles * 3u);
        for (const u32 Face : Part.face_indices) {
            const u32 Triangles =
                ufbx_triangulate_face(FaceIndices.data(), FaceIndices.size(), &Mesh, Mesh.faces[Face]);
            for (const u32 Index : std::span(FaceIndices).first(usize{Triangles} * 3u)) {
                Corners.push_back(ReadCorner(Index));
            }
        }
        std::vector<u32> Indices(Corners.size());
        const ufbx_vertex_stream Stream{
            .data = Corners.data(),
            .vertex_count = Corners.size(),
            .vertex_size = sizeof(Corner),
        };
        Corners.resize(ufbx_generate_indices(&Stream, 1u, Indices.data(), Indices.size(), nullptr, nullptr));

        core::Json Primitive{
            {"attributes", WriteAttributes(Corners)},
            {"indices", Glb.AddIndices(Indices)},
        };
        if (Part.index < Node.materials.count && Node.materials[Part.index] != nullptr) {
            Primitive["material"] = Node.materials[Part.index]->typed_id;
        }
        if (!Morphs.empty()) {
            core::Json Targets = core::Json::MakeArray();
            for (const FbxMorph& Morph : Morphs) {
                Targets.PushBack(WriteMorph(*Morph.Channel->target_shape, Corners));
            }
            Primitive["targets"] = std::move(Targets);
        }
        return Primitive;
    }

    template <usize Width, typename ReadFunction>
    [[nodiscard]] u32 AddPerCorner(std::span<const Corner> Corners, std::string_view Type, ReadFunction Read) {
        std::vector<f32> Values;
        Values.reserve(Corners.size() * Width);
        for (const Corner& Each : Corners) {
            const std::array<f32, Width> Value = Read(Each);
            Values.insert(Values.end(), Value.begin(), Value.end());
        }
        return Glb.AddFloats(Type, Corners.size(), Values);
    }

    [[nodiscard]] core::Json WriteAttributes(std::span<const Corner> Corners) {
        core::Json Attributes{
            {"POSITION",
             AddPerCorner<3>(
                 Corners,
                 "VEC3",
                 [this](const Corner& Each) {
                     return ToFloats(
                         ufbx_transform_position(&Vertices[Each.Vertex].GeometryToRest, Mesh.vertices[Each.Vertex])
                     );
                 }
             )},
            {"NORMAL", AddPerCorner<3>(Corners, "VEC3", [](const Corner& Each) {
                 return Each.Normal;
             })},
        };
        if (Mesh.uv_sets.count > 0) {
            Attributes["TEXCOORD_0"] = AddPerCorner<2>(Corners, "VEC2", [](const Corner& Each) {
                return Each.Uv0;
            });
        }
        if (Mesh.uv_sets.count > 1) {
            Attributes["TEXCOORD_1"] = AddPerCorner<2>(Corners, "VEC2", [](const Corner& Each) {
                return Each.Uv1;
            });
        }
        if (Mesh.vertex_color.exists) {
            Attributes["COLOR_0"] = AddPerCorner<4>(Corners, "VEC4", [](const Corner& Each) {
                return Each.Color;
            });
        }
        if (IsSkinned) {
            std::vector<u16> Joints;
            Joints.reserve(Corners.size() * InfluencesPerVertex);
            for (const Corner& Each : Corners) {
                const SkinInfluences& Skin = Vertices[Each.Vertex].Skin;
                Joints.insert(Joints.end(), Skin.Joints.begin(), Skin.Joints.end());
            }
            Attributes["JOINTS_0"] = Glb.AddJoints(Joints);
            Attributes["WEIGHTS_0"] = AddPerCorner<4>(Corners, "VEC4", [this](const Corner& Each) {
                return Vertices[Each.Vertex].Skin.Weights;
            });
        }
        return Attributes;
    }

    [[nodiscard]] core::Json WriteMorph(const ufbx_blend_shape& Shape, std::span<const Corner> Corners) {
        const auto ReadOffsets = [&](const ufbx_vec3_list& Offsets, ufbx_matrix RestVertex::* ToRest) {
            return AddPerCorner<3>(Corners, "VEC3", [&](const Corner& Each) -> std::array<f32, 3> {
                const u32 Index = ufbx_get_blend_shape_offset_index(&Shape, Each.Vertex);
                if (Index == UFBX_NO_INDEX) {
                    return {};
                }
                const f64 Weight = Shape.offset_weights.count > Index ? Shape.offset_weights[Index] : 1.0;
                const ufbx_vec3 Offset = ufbx_transform_direction(&(Vertices[Each.Vertex].*ToRest), Offsets[Index]);
                return ToFloats(ufbx_vec3{Offset.x * Weight, Offset.y * Weight, Offset.z * Weight});
            });
        };
        core::Json Target{{"POSITION", ReadOffsets(Shape.position_offsets, &RestVertex::GeometryToRest)}};
        if (Shape.num_offsets > 0u && Shape.normal_offsets.count == Shape.num_offsets) {
            Target["NORMAL"] = ReadOffsets(Shape.normal_offsets, &RestVertex::NormalToRest);
        }
        return Target;
    }

    const FbxNodes& Nodes;
    const ufbx_node& Node;
    const ufbx_mesh& Mesh;
    GlbWriter& Glb;
    std::vector<FbxMorph> Morphs;
    std::vector<RestVertex> Vertices;
    bool IsSkinned = false;
};

}  // namespace

std::vector<FbxMorph> ListFbxMorphs(const ufbx_mesh& Mesh) {
    std::vector<FbxMorph> Morphs;
    for (const ufbx_blend_deformer* const Deformer : Mesh.blend_deformers) {
        for (const ufbx_blend_channel* const Channel : Deformer->channels) {
            if (Channel->target_shape != nullptr) {
                Morphs.push_back(FbxMorph{.Channel = Channel, .Name = ToText(Channel->name)});
            }
        }
    }
    return Morphs;
}

void WriteFbxMeshes(const FbxNodes& Nodes, GlbWriter& Glb) {
    for (const ufbx_node* const Node : Nodes.Scene.nodes) {
        if (Node->mesh != nullptr && Node->mesh->num_triangles > 0u) {
            MeshWriter(Nodes, *Node, Glb).Write();
        }
    }
}

}  // namespace plana::cooker
