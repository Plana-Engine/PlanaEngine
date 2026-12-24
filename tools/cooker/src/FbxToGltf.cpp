#include "FbxToGltf.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <memory>
#include <system_error>
#include <utility>

#include "CookerFiles.h"
#include "FbxScene.h"
#include "plana/core/AsciiText.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"

namespace plana::cooker {

namespace {

struct FreeScene {
    void operator()(ufbx_scene* Scene) const noexcept {
        ufbx_free_scene(Scene);
    }
};
using ScenePtr = std::unique_ptr<ufbx_scene, FreeScene>;

[[nodiscard]] core::Result<ScenePtr> LoadFbxScene(const std::filesystem::path& FbxFile) {
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(FbxFile);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    ufbx_load_opts Options{};
    Options.target_axes = ufbx_axes_right_handed_y_up;
    Options.target_unit_meters = 1.0;
    Options.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
    Options.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_MODIFY_GEOMETRY;
    Options.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_COMPENSATE;
    Options.use_blender_pbr_material = true;
    Options.generate_missing_normals = true;
    Options.normalize_normals = true;
    Options.clean_skin_weights = true;
    ufbx_error Error{};
    ScenePtr Scene(ufbx_load_memory(Bytes->data(), Bytes->size(), &Options, &Error));
    if (Scene == nullptr) {
        std::array<char, 512> Text{};
        ufbx_format_error(Text.data(), Text.size(), &Error);
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' is not a readable FBX file: {}", PathToUtf8(FbxFile), Text.data())
        );
    }
    return Scene;
}

[[nodiscard]] f64 ScaleOf(const ufbx_matrix& Matrix) {
    const f64 Volume = std::abs(ufbx_matrix_determinant(&Matrix));
    return Volume > 1e-18 ? std::cbrt(Volume) : 1.0;
}

[[nodiscard]] ufbx_matrix WithoutScale(ufbx_matrix Matrix, f64 Scale) {
    for (usize Column = 0; Column < 3u; ++Column) {
        ufbx_vec3& Axis = Matrix.cols[Column];
        Axis = ufbx_vec3{Axis.x / Scale, Axis.y / Scale, Axis.z / Scale};
    }
    return Matrix;
}

// The bind pose, by node: from the skins, or, in a file of motion alone, from its bind pose object.
void PlaceBoundJoints(FbxNodes& Nodes, std::vector<const ufbx_matrix*>& OutBindWorld) {
    OutBindWorld.assign(Nodes.Scene.nodes.count, nullptr);
    for (const ufbx_skin_cluster* const Cluster : Nodes.Scene.skin_clusters) {
        if (Cluster->bone_node != nullptr) {
            const ufbx_matrix*& Bind = OutBindWorld[Cluster->bone_node->typed_id];
            Bind = Bind != nullptr ? Bind : &Cluster->bind_to_world;
            Nodes.IsJoint[Cluster->bone_node->typed_id] = true;
        }
    }
    if (Nodes.Scene.skin_clusters.count > 0) {
        return;
    }
    for (const ufbx_pose* const Pose : Nodes.Scene.poses) {
        if (!Pose->is_bind_pose) {
            continue;
        }
        for (const ufbx_bone_pose& Bone : Pose->bone_poses) {
            OutBindWorld[Bone.bone_node->typed_id] = &Bone.bone_to_world;
        }
    }
}

}  // namespace

std::string ToText(ufbx_string Text) {
    return {Text.data, Text.length};
}

FbxNodes::FbxNodes(const ufbx_scene& InScene)
    : Scene(InScene)
    , RestWorld(InScene.nodes.count)
    , RestScale(InScene.nodes.count, 1.0)
    , RestLocal(InScene.nodes.count, ufbx_identity_transform)
    , IsJoint(InScene.nodes.count, false)
    , JointOfNode(InScene.nodes.count, 0u) {
    std::vector<const ufbx_matrix*> BindWorld;
    PlaceBoundJoints(*this, BindWorld);
    for (const ufbx_node* const Node : Scene.nodes) {
        if (Node->bone != nullptr || (Scene.meshes.count == 0 && !Node->is_root)) {
            IsJoint[Node->typed_id] = true;
        }
    }
    // Everything above a joint is a joint too: motion on it moves the character.
    for (usize Index = Scene.nodes.count; Index-- > 0u;) {
        const ufbx_node* const Parent = Scene.nodes[Index]->parent;
        if (IsJoint[Index] && Parent != nullptr && !Parent->is_root) {
            IsJoint[Parent->typed_id] = true;
        }
    }
    // ufbx lists parents before their children.
    for (const ufbx_node* const Node : Scene.nodes) {
        const u32 Id = Node->typed_id;
        if (BindWorld[Id] != nullptr && IsJoint[Id]) {
            RestWorld[Id] = *BindWorld[Id];
        } else if (Node->parent != nullptr) {
            RestWorld[Id] = ufbx_matrix_mul(&RestWorld[Node->parent->typed_id], &Node->node_to_parent);
        } else {
            RestWorld[Id] = Node->node_to_parent;
        }
        RestScale[Id] = ScaleOf(RestWorld[Id]);
        if (Node->parent != nullptr) {
            const u32 Parent = Node->parent->typed_id;
            const ufbx_matrix ParentWorld = WithoutScale(RestWorld[Parent], RestScale[Parent]);
            const ufbx_matrix World = WithoutScale(RestWorld[Id], RestScale[Id]);
            const ufbx_matrix ToParent = ufbx_matrix_invert(&ParentWorld);
            const ufbx_matrix Local = ufbx_matrix_mul(&ToParent, &World);
            RestLocal[Id] = ufbx_matrix_to_transform(&Local);
        }
        if (IsJoint[Id]) {
            JointOfNode[Id] = static_cast<u32>(Joints.size());
            Joints.push_back(Id);
        }
    }
}

void WriteFbxNodes(const FbxNodes& Nodes, GlbWriter& Glb) {
    const ufbx_scene& Scene = Nodes.Scene;
    core::Json Roots = core::Json::MakeArray();
    for (const ufbx_node* const Node : Scene.nodes) {
        if (Node->is_root) {
            continue;
        }
        const ufbx_transform& Trs = Nodes.RestLocal[Node->typed_id];
        core::Json Out{
            {"name", ToText(Node->name)},
            {"translation", std::array{Trs.translation.x, Trs.translation.y, Trs.translation.z}},
            {"rotation", std::array{Trs.rotation.x, Trs.rotation.y, Trs.rotation.z, Trs.rotation.w}},
            {"scale", std::array{Trs.scale.x, Trs.scale.y, Trs.scale.z}},
        };
        if (Node->children.count > 0) {
            core::Json Children = core::Json::MakeArray();
            for (const ufbx_node* const Child : Node->children) {
                Children.PushBack(Child->typed_id - 1u);
            }
            Out["children"] = std::move(Children);
        }
        Glb.Append("nodes", std::move(Out));
        if (Node->parent->is_root) {
            Roots.PushBack(Node->typed_id - 1u);
        }
    }
    Glb.Append("scenes", {{"nodes", std::move(Roots)}});
    Glb.Root["scene"] = 0;
    if (Nodes.Joints.empty()) {
        return;
    }

    core::Json Joints = core::Json::MakeArray();
    std::vector<f32> InverseBinds;
    InverseBinds.reserve(Nodes.Joints.size() * 16u);
    for (const u32 Joint : Nodes.Joints) {
        Joints.PushBack(Joint - 1u);
        const ufbx_matrix World = WithoutScale(Nodes.RestWorld[Joint], Nodes.RestScale[Joint]);
        const ufbx_matrix Inverse = ufbx_matrix_invert(&World);
        for (usize Column = 0; Column < 4u; ++Column) {
            const ufbx_vec3& Axis = Inverse.cols[Column];
            InverseBinds.insert(
                InverseBinds.end(),
                {static_cast<f32>(Axis.x),
                 static_cast<f32>(Axis.y),
                 static_cast<f32>(Axis.z),
                 Column == 3u ? 1.0f : 0.0f}
            );
        }
    }
    const u32 InverseBindAccessor = Glb.AddFloats("MAT4", Nodes.Joints.size(), InverseBinds);
    Glb.Append("skins", {{"joints", std::move(Joints)}, {"inverseBindMatrices", InverseBindAccessor}});
}

bool IsFbxFile(const std::filesystem::path& File) {
    return core::ToLowerAscii(PathToUtf8(File.extension())) == ".fbx";
}

core::Result<std::vector<u8>> ConvertFbxToGlb(const std::filesystem::path& FbxFile) {
    const core::Result<ScenePtr> Loaded = LoadFbxScene(FbxFile);
    if (!Loaded) {
        return core::Fail(Loaded.error());
    }
    const ufbx_scene& Scene = **Loaded;
    if (Scene.nodes.count < 2u) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is empty", PathToUtf8(FbxFile)));
    }
    const FbxNodes Nodes(Scene);
    GlbWriter Glb;
    WriteFbxNodes(Nodes, Glb);
    WriteFbxMaterials(Scene, FbxFile, Glb);
    WriteFbxMeshes(Nodes, Glb);
    WriteFbxAnimations(Nodes, FbxFile, Glb);
    return std::move(Glb).Finish();
}

std::optional<std::filesystem::path> FindFbxTextureFile(
    const ufbx_texture_file& Texture,
    const std::filesystem::path& FbxFile
) {
    const std::filesystem::path Folder = FbxFile.parent_path();
    std::filesystem::path EmbeddedFolder = FbxFile.filename();
    EmbeddedFolder.replace_extension(".fbm");
    for (const ufbx_string& Named : {Texture.relative_filename, Texture.absolute_filename}) {
        std::string Text = ToText(Named);
        if (Text.empty()) {
            continue;
        }
        std::ranges::replace(Text, '\\', '/');
        const std::filesystem::path AsNamed = Utf8ToPath(Text);
        const std::filesystem::path Name = AsNamed.filename();
        for (const std::filesystem::path& Candidate :
             {Folder / AsNamed, Folder / Name, Folder / "textures" / Name, Folder / EmbeddedFolder / Name}) {
            std::error_code Error;
            if (std::filesystem::is_regular_file(Candidate, Error)) {
                return Candidate.lexically_normal();
            }
        }
    }
    return std::nullopt;
}

core::Result<FbxTextureFiles> ListFbxTextureFiles(const std::filesystem::path& FbxFile) {
    const core::Result<ScenePtr> Loaded = LoadFbxScene(FbxFile);
    if (!Loaded) {
        return core::Fail(Loaded.error());
    }
    FbxTextureFiles Files;
    for (const ufbx_texture_file& Texture : (*Loaded)->texture_files) {
        if (Texture.content.size > 0u) {
            continue;
        }
        std::optional<std::filesystem::path> File = FindFbxTextureFile(Texture, FbxFile);
        if (!File.has_value()) {
            Files.Missing.push_back(ToText(Texture.filename));
        } else if (!std::ranges::contains(Files.Found, *File)) {
            Files.Found.push_back(*std::move(File));
        }
    }
    return Files;
}

}  // namespace plana::cooker
