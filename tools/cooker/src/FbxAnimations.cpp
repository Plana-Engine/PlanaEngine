#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "CookerFiles.h"
#include "FbxScene.h"
#include "plana/core/Log.h"

namespace plana::cooker {

namespace {

// Below this a channel only repeats the rest pose, or its first key.
constexpr f64 SameValue = 1e-6;
constexpr f64 LongestClipSec = 1800.0;

// Values of one node over a clip, Width numbers per key.
template <usize Width>
struct Track {
    std::vector<f32> Values;
    bool LeavesRest = false;
    bool Changes = false;

    void Add(const std::array<f64, Width>& Value, const std::array<f64, Width>& Rest) {
        for (usize Index = 0; Index < Width; ++Index) {
            const auto Key = static_cast<f32>(Value[Index]);
            LeavesRest = LeavesRest || std::abs(Value[Index] - Rest[Index]) > SameValue;
            Changes = Changes || (Values.size() >= Width && std::abs(Key - Values[Index]) > SameValue);
            Values.push_back(Key);
        }
    }
};

[[nodiscard]] std::array<f64, 3> ToArray(const ufbx_vec3& Value, f64 Scale) {
    return {Value.x * Scale, Value.y * Scale, Value.z * Scale};
}

[[nodiscard]] std::array<f64, 4> ToArray(const ufbx_quat& Value) {
    return {Value.x, Value.y, Value.z, Value.w};
}

// Samples a clip at the file's own frame rate, where its keys usually are.
class ClipWriter {
public:
    ClipWriter(const FbxNodes& InNodes, const ufbx_anim_stack& InStack, GlbWriter& InGlb)
        : Nodes(InNodes)
        , Stack(InStack)
        , Glb(InGlb) {
        const f64 FileRateHz = Nodes.Scene.settings.frames_per_second;
        const f64 RateHz = FileRateHz >= 1.0 ? std::min(FileRateHz, 60.0) : 30.0;
        const f64 DurationSec = Stack.time_end - Stack.time_begin;
        const auto LastKey = static_cast<usize>(std::ceil(DurationSec * RateHz - SameValue));
        for (usize Key = 0; Key <= LastKey; ++Key) {
            Times.push_back(static_cast<f32>(std::min(static_cast<f64>(Key) / RateHz, DurationSec)));
        }
    }

    void Write(std::string_view Name) {
        for (const ufbx_node* const Node : Nodes.Scene.nodes) {
            if (Node->is_root) {
                continue;
            }
            WriteTransform(*Node);
            if (Node->mesh != nullptr) {
                WriteMorphWeights(*Node);
            }
        }
        if (!Channels.IsEmpty()) {
            Glb.Append(
                "animations",
                {{"name", Name}, {"samplers", std::move(Samplers)}, {"channels", std::move(Channels)}}
            );
        }
    }

private:
    void WriteTransform(const ufbx_node& Node) {
        const f64 ParentScale = Nodes.RestScale[Node.parent->typed_id];
        const f64 ScaleRatio = ParentScale / Nodes.RestScale[Node.typed_id];
        const ufbx_transform& Rest = Nodes.RestLocal[Node.typed_id];
        Track<3> Translation;
        Track<4> Rotation;
        Track<3> Scale;
        ufbx_quat LastRotation = Rest.rotation;
        for (const f32 Time : Times) {
            const ufbx_transform Local = ufbx_evaluate_transform(Stack.anim, &Node, Stack.time_begin + f64{Time});
            LastRotation = ufbx_quat_fix_antipodal(Local.rotation, LastRotation);
            Translation.Add(ToArray(Local.translation, ParentScale), ToArray(Rest.translation, 1.0));
            Rotation.Add(ToArray(LastRotation), ToArray(Rest.rotation));
            Scale.Add(ToArray(Local.scale, ScaleRatio), ToArray(Rest.scale, 1.0));
        }
        AddChannel(Node, "translation", "VEC3", Translation, 3u, 1u);
        AddChannel(Node, "rotation", "VEC4", Rotation, 4u, 1u);
        AddChannel(Node, "scale", "VEC3", Scale, 3u, 1u);
    }

    void WriteMorphWeights(const ufbx_node& Node) {
        const std::vector<FbxMorph> Morphs = ListFbxMorphs(*Node.mesh);
        Track<1> Weights;
        for (const f32 Time : Times) {
            for (const FbxMorph& Morph : Morphs) {
                const f64 Weight = ufbx_evaluate_blend_weight(Stack.anim, Morph.Channel, Stack.time_begin + f64{Time});
                Weights.Add({Weight}, {Morph.Channel->weight});
            }
        }
        // Keys of a mesh hold all its morphs, so comparing with the first one says nothing about change.
        Weights.Changes = true;
        AddChannel(Node, "weights", "SCALAR", Weights, 1u, Morphs.size());
    }

    template <usize Width>
    void AddChannel(
        const ufbx_node& Node,
        std::string_view Path,
        std::string_view Type,
        const Track<Width>& Keys,
        usize ValuesPerElement,
        usize ElementsPerKey
    ) {
        if (!Keys.LeavesRest) {
            return;
        }
        const usize KeyCount = Keys.Changes ? Times.size() : 1u;
        const usize ElementCount = KeyCount * ElementsPerKey;
        const u32 Input = Glb.AddFloats("SCALAR", KeyCount, std::span(Times).first(KeyCount));
        const u32 Output =
            Glb.AddFloats(Type, ElementCount, std::span(Keys.Values).first(ElementCount * ValuesPerElement));
        Channels.PushBack({{"sampler", Samplers.Size()}, {"target", {{"node", Node.typed_id - 1u}, {"path", Path}}}});
        Samplers.PushBack({{"input", Input}, {"output", Output}, {"interpolation", "LINEAR"}});
    }

    const FbxNodes& Nodes;
    const ufbx_anim_stack& Stack;
    GlbWriter& Glb;
    std::vector<f32> Times;
    core::Json Samplers = core::Json::MakeArray();
    core::Json Channels = core::Json::MakeArray();
};

// Blender writes Armature|Walk. A file of one clip is named after the clip; Mixamo and Maya call every such clip the
// same.
[[nodiscard]] std::string ClipNameOf(const ufbx_scene& Scene, usize Stack, const std::filesystem::path& FbxFile) {
    constexpr std::array<std::string_view, 3> NamesThatSayNothing{"", "mixamo.com", "Take 001"};
    std::string Name = ToText(Scene.anim_stacks[Stack]->name);
    Name.erase(0, Name.rfind('|') + 1u);
    if (Scene.anim_stacks.count == 1u && std::ranges::contains(NamesThatSayNothing, std::string_view(Name))) {
        return PathToUtf8(FbxFile.stem());
    }
    return Name;
}

}  // namespace

void WriteFbxAnimations(const FbxNodes& Nodes, const std::filesystem::path& FbxFile, GlbWriter& Glb) {
    for (usize Stack = 0; Stack < Nodes.Scene.anim_stacks.count; ++Stack) {
        const ufbx_anim_stack& Clip = *Nodes.Scene.anim_stacks[Stack];
        const std::string Name = ClipNameOf(Nodes.Scene, Stack, FbxFile);
        const f64 DurationSec = Clip.time_end - Clip.time_begin;
        if (!(DurationSec > 0.0 && DurationSec <= LongestClipSec)) {
            PLANA_LOG_WARN("Clip '{}' of '{}' is left out: it is {} s long", Name, PathToUtf8(FbxFile), DurationSec);
            continue;
        }
        ClipWriter(Nodes, Clip, Glb).Write(Name);
    }
}

}  // namespace plana::cooker
