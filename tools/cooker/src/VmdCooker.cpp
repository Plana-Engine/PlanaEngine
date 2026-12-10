#include "plana/cooker/VmdCooker.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "SkeletonJointOrder.h"
#include "plana/asset/AssetFormat.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/HumanoidAutoMapper.h"
#include "plana/cooker/SourceConventions.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

constexpr f32 VmdFramesPerSecond = 30.0f;
constexpr usize VmdBoneNameBytes = 15;
constexpr usize VmdIkNameBytes = 20;
// Longest stretch of dropped samples, which bounds the key reduction cost on long, nearly linear stretches.
constexpr usize MaxReducedSpan = 120;
// Tick times and cut times both come from integer frames; this only absorbs float rounding.
constexpr f32 CutTimeEpsilon = 1e-5f;

// ------------------------------------------------------------------------------------------------ VMD parsing

struct VmdBoneKey {
    std::string Name;
    u32 Frame = 0;
    std::array<f32, 3> Position{};
    std::array<f32, 4> Rotation{0.0f, 0.0f, 0.0f, 1.0f};  // x, y, z, w
    std::array<u8, 64> Interp{};
};

struct VmdMorphKey {
    std::string Name;
    u32 Frame = 0;
    f32 Weight = 0.0f;
};

struct VmdCameraKey {
    u32 Frame = 0;
    f32 Distance = 0.0f;
    std::array<f32, 3> Target{};
    std::array<f32, 3> Rotation{};
    std::array<u8, 24> Interp{};
    u32 FovDegrees = 30;
};

struct VmdLightKey {
    u32 Frame = 0;
    std::array<f32, 3> Color{};
    std::array<f32, 3> Direction{};
};

struct VmdIkKey {
    std::string Name;
    u32 Frame = 0;
    bool Enabled = true;
};

struct VmdMotion {
    std::vector<VmdBoneKey> Bones;
    std::vector<VmdMorphKey> Morphs;
    std::vector<VmdCameraKey> Cameras;
    std::vector<VmdLightKey> Lights;
    std::vector<VmdIkKey> Iks;
};

class ByteReader final {
public:
    explicit ByteReader(std::span<const u8> InBytes)
        : Bytes(InBytes) {}

    [[nodiscard]] bool Has(usize Count) const noexcept {
        return Offset + Count <= Bytes.size();
    }
    [[nodiscard]] bool AtEnd() const noexcept {
        return Offset >= Bytes.size();
    }

    template <typename T>
    [[nodiscard]] T Read() {
        T Value{};
        if (Has(sizeof(T))) {
            std::memcpy(&Value, Bytes.data() + Offset, sizeof(T));
        }
        Offset += sizeof(T);
        return Value;
    }

    template <usize N>
    void ReadInto(std::array<f32, N>& Out) {
        for (f32& Value : Out) {
            Value = Read<f32>();
        }
    }

    template <usize N>
    void ReadBytes(std::array<u8, N>& Out) {
        if (Has(N)) {
            std::memcpy(Out.data(), Bytes.data() + Offset, N);
        }
        Offset += N;
    }

    // Fixed-size name field: the bytes before the first NUL.
    [[nodiscard]] std::string ReadName(usize FieldBytes) {
        std::string Name;
        if (Has(FieldBytes)) {
            const auto* const First = reinterpret_cast<const char*>(Bytes.data() + Offset);
            Name.assign(First, std::find(First, First + FieldBytes, '\0'));
        }
        Offset += FieldBytes;
        return Name;
    }

    void Skip(usize Count) noexcept {
        Offset += Count;
    }

    [[nodiscard]] usize Remaining() const noexcept {
        return Has(0) ? Bytes.size() - Offset : 0u;
    }

private:
    std::span<const u8> Bytes;
    usize Offset = 0;
};

// Reads a section count and checks that Count records of RecordBytes fit (a section may be missing at the end).
[[nodiscard]] core::Result<u32> ReadSectionCount(ByteReader& Reader, usize RecordBytes) {
    if (Reader.AtEnd()) {
        return 0u;
    }
    if (!Reader.Has(sizeof(u32))) {
        return core::Fail(core::ErrorCode::InvalidData, "truncated section count");
    }
    const u32 Count = Reader.Read<u32>();
    if (static_cast<u64>(Count) * RecordBytes > Reader.Remaining()) {
        return core::Fail(core::ErrorCode::InvalidData, "section is larger than the file");
    }
    return Count;
}

[[nodiscard]] core::Result<VmdMotion> ParseVmd(std::span<const u8> Bytes) {
    ByteReader Reader(Bytes);
    if (!Reader.Has(30)) {
        return core::Fail(core::ErrorCode::InvalidData, "not a VMD file (too short)");
    }
    const std::string Signature = Reader.ReadName(30);
    usize ModelNameBytes = 0;
    if (Signature.starts_with("Vocaloid Motion Data 0002")) {
        ModelNameBytes = 20;
    } else if (Signature.starts_with("Vocaloid Motion Data file")) {
        ModelNameBytes = 10;
    } else {
        return core::Fail(core::ErrorCode::InvalidData, "not a VMD file (bad signature)");
    }
    if (!Reader.Has(ModelNameBytes)) {
        return core::Fail(core::ErrorCode::InvalidData, "truncated VMD header");
    }
    Reader.Skip(ModelNameBytes);

    VmdMotion Out{};
    core::Result<u32> Count = ReadSectionCount(Reader, 111);
    if (!Count) {
        return core::Fail(std::move(Count).error());
    }
    Out.Bones.resize(*Count);
    for (VmdBoneKey& Key : Out.Bones) {
        Key.Name = Reader.ReadName(VmdBoneNameBytes);
        Key.Frame = Reader.Read<u32>();
        Reader.ReadInto(Key.Position);
        Reader.ReadInto(Key.Rotation);
        Reader.ReadBytes(Key.Interp);
    }
    Count = ReadSectionCount(Reader, 23);
    if (!Count) {
        return core::Fail(std::move(Count).error());
    }
    Out.Morphs.resize(*Count);
    for (VmdMorphKey& Key : Out.Morphs) {
        Key.Name = Reader.ReadName(VmdBoneNameBytes);
        Key.Frame = Reader.Read<u32>();
        Key.Weight = Reader.Read<f32>();
    }
    Count = ReadSectionCount(Reader, 61);
    if (!Count) {
        return core::Fail(std::move(Count).error());
    }
    Out.Cameras.resize(*Count);
    for (VmdCameraKey& Key : Out.Cameras) {
        Key.Frame = Reader.Read<u32>();
        Key.Distance = Reader.Read<f32>();
        Reader.ReadInto(Key.Target);
        Reader.ReadInto(Key.Rotation);
        Reader.ReadBytes(Key.Interp);
        Key.FovDegrees = Reader.Read<u32>();
        Reader.Skip(1);  // Perspective flag.
    }
    Count = ReadSectionCount(Reader, 28);
    if (!Count) {
        return core::Fail(std::move(Count).error());
    }
    Out.Lights.resize(*Count);
    for (VmdLightKey& Key : Out.Lights) {
        Key.Frame = Reader.Read<u32>();
        Reader.ReadInto(Key.Color);
        Reader.ReadInto(Key.Direction);
    }
    Count = ReadSectionCount(Reader, 9);
    if (!Count) {
        return core::Fail(std::move(Count).error());
    }
    Reader.Skip(static_cast<usize>(*Count) * 9u);  // Self shadow keys: not used.
    Count = ReadSectionCount(Reader, 9);
    if (!Count) {
        return core::Fail(std::move(Count).error());
    }
    for (u32 Index = 0; Index < *Count; ++Index) {
        if (!Reader.Has(9)) {
            return core::Fail(core::ErrorCode::InvalidData, "truncated IK key");
        }
        const u32 Frame = Reader.Read<u32>();
        Reader.Skip(1);  // Model visibility.
        const u32 States = Reader.Read<u32>();
        if (static_cast<u64>(States) * (VmdIkNameBytes + 1u) > Reader.Remaining()) {
            return core::Fail(core::ErrorCode::InvalidData, "truncated IK states");
        }
        for (u32 State = 0; State < States; ++State) {
            VmdIkKey Key{};
            Key.Name = Reader.ReadName(VmdIkNameBytes);
            Key.Frame = Frame;
            Key.Enabled = Reader.Read<u8>() != 0u;
            Out.Iks.push_back(std::move(Key));
        }
    }
    return Out;
}

// ------------------------------------------------------------------------------------------------ curves

// MMD interpolation curve: cubic bezier from (0, 0) to (1, 1) with control points (X1, Y1), (X2, Y2) in 0..127.
// Returns the curve's y at x = T.
[[nodiscard]] f32 EvaluateBezier(u8 X1, u8 Y1, u8 X2, u8 Y2, f32 T) noexcept {
    if (X1 == Y1 && X2 == Y2) {
        return T;
    }
    const f64 Ax = static_cast<f64>(X1) / 127.0;
    const f64 Ay = static_cast<f64>(Y1) / 127.0;
    const f64 Bx = static_cast<f64>(X2) / 127.0;
    const f64 By = static_cast<f64>(Y2) / 127.0;
    const auto Curve = [](f64 P1, f64 P2, f64 S) {
        const f64 Inverse = 1.0 - S;
        return (3.0 * Inverse * Inverse * S * P1) + (3.0 * Inverse * S * S * P2) + (S * S * S);
    };
    // x(s) is monotonic for control points inside the unit square: bisection is exact enough and deterministic.
    f64 Low = 0.0;
    f64 High = 1.0;
    const f64 Target = std::clamp(static_cast<f64>(T), 0.0, 1.0);
    for (u32 Iteration = 0; Iteration < 40u; ++Iteration) {
        const f64 Mid = 0.5 * (Low + High);
        if (Curve(Ax, Bx, Mid) < Target) {
            Low = Mid;
        } else {
            High = Mid;
        }
    }
    return static_cast<f32>(Curve(Ay, By, 0.5 * (Low + High)));
}

// Bone interpolation block: curve C (0 = X, 1 = Y, 2 = Z, 3 = rotation) has x1 = [C], y1 = [C + 4], x2 = [C + 8],
// y2 = [C + 12].
[[nodiscard]] f32 BoneCurve(const std::array<u8, 64>& Interp, usize Curve, f32 T) noexcept {
    return EvaluateBezier(Interp[Curve], Interp[Curve + 4u], Interp[Curve + 8u], Interp[Curve + 12u], T);
}

// Camera interpolation block: curve C (X, Y, Z, rotation, distance, FOV) is [x1, x2, y1, y2] at C * 4.
[[nodiscard]] f32 CameraCurve(const std::array<u8, 24>& Interp, usize Curve, f32 T) noexcept {
    const usize Base = Curve * 4u;
    return EvaluateBezier(Interp[Base], Interp[Base + 2u], Interp[Base + 1u], Interp[Base + 3u], T);
}

[[nodiscard]] core::Quat ToQuat(const std::array<f32, 4>& Xyzw) noexcept {
    return core::Quat{Xyzw[3], Xyzw[0], Xyzw[1], Xyzw[2]};
}

// Finds the keys around Frame in keys sorted by frame: returns (first, second, fraction).
template <typename KeyT>
[[nodiscard]] std::tuple<const KeyT*, const KeyT*, f32> FindSegment(const std::vector<const KeyT*>& Keys, f32 Frame) {
    if (Frame <= static_cast<f32>(Keys.front()->Frame)) {
        return {Keys.front(), Keys.front(), 0.0f};
    }
    if (Frame >= static_cast<f32>(Keys.back()->Frame)) {
        return {Keys.back(), Keys.back(), 0.0f};
    }
    const auto Upper = std::ranges::upper_bound(Keys, Frame, {}, [](const KeyT* Key) {
        return static_cast<f32>(Key->Frame);
    });
    const KeyT* const Next = *Upper;
    const KeyT* const Previous = *std::prev(Upper);
    const f32 Span = static_cast<f32>(Next->Frame - Previous->Frame);
    return {Previous, Next, (Span > 0.0f) ? (Frame - static_cast<f32>(Previous->Frame)) / Span : 0.0f};
}

// Sorts keys by frame; for duplicate frames the later key in the file wins.
template <typename KeyT>
[[nodiscard]] std::vector<const KeyT*> SortedUniqueKeys(const std::vector<const KeyT*>& Keys) {
    std::vector<const KeyT*> Sorted = Keys;
    std::ranges::stable_sort(Sorted, {}, [](const KeyT* Key) {
        return Key->Frame;
    });
    std::vector<const KeyT*> Unique;
    for (const KeyT* Key : Sorted) {
        if (!Unique.empty() && Unique.back()->Frame == Key->Frame) {
            Unique.back() = Key;
        } else {
            Unique.push_back(Key);
        }
    }
    return Unique;
}

// ------------------------------------------------------------------------------------------------ key reduction

enum class SampleMetric : u8 {
    MaxAbsolute,
    QuatAngle,
};

struct BakedTrack {
    u32 Stride = 1;
    std::vector<f32> Times;
    std::vector<f32> Values;
    // Samples that must survive reduction (both sides of a cut).
    std::vector<u8> Protected;

    void Push(f32 Time, std::span<const f32> Sample, bool Keep = false) {
        Times.push_back(Time);
        Values.insert(Values.end(), Sample.begin(), Sample.end());
        Protected.push_back(Keep ? 1u : 0u);
    }
    [[nodiscard]] usize Count() const noexcept {
        return Times.size();
    }
    [[nodiscard]] std::span<const f32> At(usize Index) const noexcept {
        return {Values.data() + (Index * Stride), Stride};
    }
};

[[nodiscard]] f32 SampleError(const BakedTrack& Track, SampleMetric Metric, usize From, usize To, usize Probe) {
    const f32 Span = Track.Times[To] - Track.Times[From];
    const f32 Alpha = (Span > 0.0f) ? (Track.Times[Probe] - Track.Times[From]) / Span : 0.0f;
    const std::span<const f32> A = Track.At(From);
    const std::span<const f32> B = Track.At(To);
    const std::span<const f32> P = Track.At(Probe);
    if (Metric == SampleMetric::QuatAngle) {
        const core::Quat Qa{A[3], A[0], A[1], A[2]};
        const core::Quat Qb{B[3], B[0], B[1], B[2]};
        const core::Quat Qp{P[3], P[0], P[1], P[2]};
        const core::Quat Lerped = core::SlerpShortest(Qa, Qb, Alpha);
        const f32 Dot = std::min(1.0f, std::abs(glm::dot(Lerped, Qp)));
        return 2.0f * std::acos(Dot);
    }
    f32 Worst = 0.0f;
    for (usize Component = 0; Component < A.size(); ++Component) {
        const f32 Lerped = A[Component] + ((B[Component] - A[Component]) * Alpha);
        Worst = std::max(Worst, std::abs(Lerped - P[Component]));
    }
    return Worst;
}

// Drops samples that linear interpolation between the kept neighbors reproduces within Tolerance. A track whose
// every sample matches the first collapses to one key.
[[nodiscard]] BakedTrack ReduceTrack(const BakedTrack& Track, SampleMetric Metric, f32 Tolerance) {
    const usize Count = Track.Count();
    if (Count <= 2u) {
        return Track;
    }
    bool Constant = true;
    for (usize Index = 1; Index < Count && Constant; ++Index) {
        Constant = Track.Protected[Index] == 0u && SampleError(Track, Metric, 0, 0, Index) <= Tolerance;
    }
    BakedTrack Out{.Stride = Track.Stride};
    if (Constant) {
        Out.Push(Track.Times[0], Track.At(0));
        return Out;
    }

    std::vector<u8> Keep(Count, 0u);
    Keep.front() = 1u;
    Keep.back() = 1u;
    usize Anchor = 0;
    for (usize Index = 1; Index + 1u < Count; ++Index) {
        if (Track.Protected[Index] != 0u) {
            Keep[Index] = 1u;
            Anchor = Index;
            continue;
        }
        const usize End = Index + 1u;
        bool Fits = (End - Anchor) <= MaxReducedSpan;
        for (usize Probe = Anchor + 1u; Probe < End && Fits; ++Probe) {
            Fits = SampleError(Track, Metric, Anchor, End, Probe) <= Tolerance;
        }
        if (!Fits) {
            Keep[Index] = 1u;
            Anchor = Index;
        }
    }
    for (usize Index = 0; Index < Count; ++Index) {
        if (Keep[Index] != 0u) {
            Out.Push(Track.Times[Index], Track.At(Index), Track.Protected[Index] != 0u);
        }
    }
    return Out;
}

// ------------------------------------------------------------------------------------------------ model binding

struct BoundBone {
    u32 JointIndex = 0;
    std::string JointName;
    core::Vec3 BindTranslation{0.0f};
    // A joint with no joint above it: the glTF cooker turned its bind pose to face the engine's forward (PMX models
    // converted by scripts/convert_pmx_to_gltf.py face glTF +Z), so its motion takes the same turn.
    bool IsRootJoint = false;
};

struct BoundMorph {
    std::vector<std::pair<u32, f32>> TargetWeights;
};

struct ModelBinding {
    std::unordered_map<std::string, BoundBone> BonesByName;  // Key: CP932 name truncated to the VMD field.
    std::unordered_map<std::string, BoundBone> IkBonesByName;
    std::unordered_map<std::string, BoundMorph> MorphsByName;
    u32 MorphTargetCount = 0;
};

[[nodiscard]] std::string HexToBytes(std::string_view Hex) {
    std::string Bytes;
    const auto Nibble = [](char Ch) -> i32 {
        if (Ch >= '0' && Ch <= '9') {
            return Ch - '0';
        }
        const char Lower = static_cast<char>(std::tolower(static_cast<u8>(Ch)));
        return (Lower >= 'a' && Lower <= 'f') ? (Lower - 'a' + 10) : -1;
    };
    for (usize Index = 0; Index + 1u < Hex.size(); Index += 2u) {
        const i32 High = Nibble(Hex[Index]);
        const i32 Low = Nibble(Hex[Index + 1u]);
        if (High < 0 || Low < 0) {
            return {};
        }
        Bytes.push_back(static_cast<char>((High << 4) | Low));
    }
    return Bytes;
}

[[nodiscard]] std::string BytesToHex(std::string_view Bytes) {
    static constexpr std::string_view Digits = "0123456789abcdef";
    std::string Hex;
    for (const char Ch : Bytes) {
        const auto Byte = static_cast<u8>(Ch);
        Hex.push_back(Digits[Byte >> 4u]);
        Hex.push_back(Digits[Byte & 0x0Fu]);
    }
    return Hex;
}

struct GltfNode {
    std::string Name;
    std::optional<core::Vec3> Translation;
    std::vector<u32> Children;
};

struct RigBone {
    std::optional<i64> Node;
    std::string NameSjis;
};

struct RigMorph {
    std::string NameSjis;
    std::optional<u32> Target;
    std::vector<std::pair<u32, f32>> TargetWeights;
};

void ReadRigMorph(core::JsonObjectReader& Item, RigMorph& Out) {
    Item.Read("name_sjis", Out.NameSjis);
    Item.Read("target", Out.Target);
    Item.ReadObject("target_weights", [&Item, &Out](core::JsonObjectReader& Weights) {
        for (const std::string& Target : Weights.Keys()) {
            u32 TargetIndex = 0;
            const char* const TargetEnd = Target.data() + Target.size();
            const std::from_chars_result Parsed = std::from_chars(Target.data(), TargetEnd, TargetIndex);
            if (Target.empty() || Parsed.ec != std::errc{} || Parsed.ptr != TargetEnd) {
                Item.Fail("target_weights", std::format("key \"{}\" is not a target index", Target));
                return;
            }
            f32 Weight = 0.0f;
            Weights.Read(Target, Weight);
            Out.TargetWeights.emplace_back(TargetIndex, Weight);
        }
    });
}

// The glTF parts BindModel needs; other glTF keys are ignored. Malformed entries fail the cook with the entry named
// ("model.extras.mmd.morphs[2].target_weights: ..."), instead of throwing or being dropped quietly.
struct BindModelSource {
    std::vector<GltfNode> Nodes;
    std::vector<std::vector<u32>> SkinJoints;
    std::vector<std::vector<f32>> MeshWeights;
    bool HasRig = false;
    std::vector<RigBone> Bones;
    std::vector<RigMorph> Morphs;
};

[[nodiscard]] core::Result<BindModelSource> ReadBindModelSource(const core::Json& Gltf) {
    BindModelSource Out;
    core::JsonObjectReader Root(Gltf, "model", core::JsonObjectReader::UnknownKeys::Allow);
    Root.ReadArray("nodes", Out.Nodes, [](core::JsonObjectReader& Node, GltfNode& Parsed) {
        Node.Read("name", Parsed.Name);
        Node.Read("translation", Parsed.Translation);
        Node.Read("children", Parsed.Children);
    });
    Root.ReadArray("skins", Out.SkinJoints, [](core::JsonObjectReader& Skin, std::vector<u32>& Joints) {
        Skin.Read("joints", Joints);
    });
    Root.ReadArray("meshes", Out.MeshWeights, [](core::JsonObjectReader& Mesh, std::vector<f32>& Weights) {
        Mesh.Read("weights", Weights);
    });
    Root.ReadObject("extras", [&Out](core::JsonObjectReader& Extras) {
        Extras.ReadObject("mmd", [&Out](core::JsonObjectReader& Mmd) {
            Out.HasRig = Mmd.Has("bones");
            Mmd.ReadArray("bones", Out.Bones, [](core::JsonObjectReader& Bone, RigBone& Parsed) {
                Bone.Read("node", Parsed.Node);
                Bone.Read("name_sjis", Parsed.NameSjis);
            });
            Mmd.ReadArray("morphs", Out.Morphs, ReadRigMorph);
        });
    });
    if (std::string Error; !Root.Finish(Error)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }
    if (!Out.HasRig) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "model has no extras.mmd rig table (convert it with scripts/convert_pmx_to_gltf.py)"
        );
    }
    return Out;
}

[[nodiscard]] core::Result<ModelBinding> BindModel(std::string_view GltfJson) {
    const core::Json Gltf = core::Json::Parse(GltfJson).value_or(core::Json());
    if (!Gltf.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "model is not valid glTF JSON");
    }
    core::Result<BindModelSource> ReadSource = ReadBindModelSource(Gltf);
    if (!ReadSource) {
        return core::Fail(std::move(ReadSource).error());
    }
    BindModelSource& Source = *ReadSource;
    ModelBinding Out{};
    const usize NodeCount = Source.Nodes.size();
    // Joint indices must match the skeleton the glTF cooker writes for this model, so use its ordering rule.
    std::vector<i32> NodeParents(NodeCount, -1);
    for (usize NodeIndex = 0; NodeIndex < NodeCount; ++NodeIndex) {
        for (const u32 Child : Source.Nodes[NodeIndex].Children) {
            if (Child < NodeCount) {
                NodeParents[Child] = static_cast<i32>(NodeIndex);
            }
        }
    }
    std::vector<std::vector<usize>> SkinJoints;
    SkinJoints.reserve(Source.SkinJoints.size());
    for (const std::vector<u32>& Joints : Source.SkinJoints) {
        // Out-of-range entries keep their slot so skins[0] positions still line up.
        SkinJoints.emplace_back(Joints.begin(), Joints.end());
    }
    const core::Result<VrmExtractedMetadata> VrmMeta = ExtractVrmAndMorphMetadata(Gltf);
    if (!VrmMeta) {
        return core::Fail(VrmMeta.error().Code, "model " + VrmMeta.error().Message);
    }
    const SkeletonJointOrder Order = BuildSkeletonJointOrder(
        {.NodeParents = NodeParents, .SkinJoints = SkinJoints, .ExtraJointNodes = VrmMeta->ExplicitBoneNodeIndices}
    );
    if (std::string LimitError = SkeletonJointLimitError(Order); !LimitError.empty()) {
        return core::Fail(core::ErrorCode::Unsupported, "model " + LimitError);
    }

    for (const RigBone& Bone : Source.Bones) {
        if (!Bone.Node || *Bone.Node < 0 || std::cmp_greater_equal(*Bone.Node, NodeCount)) {
            continue;
        }
        const auto Node = static_cast<usize>(*Bone.Node);
        const auto JointIt = Order.JointOfNode.find(Node);
        if (JointIt == Order.JointOfNode.end()) {
            continue;
        }
        const GltfNode& NodeEntry = Source.Nodes[Node];
        BoundBone Bound{.JointIndex = JointIt->second, .JointName = NodeEntry.Name, .IsRootJoint = true};
        usize Hops = 0;
        for (i32 Ancestor = NodeParents[Node]; Ancestor >= 0 && Hops < NodeCount;
             Ancestor = NodeParents[static_cast<usize>(Ancestor)], ++Hops) {
            if (Order.IsJointNode[static_cast<usize>(Ancestor)] != 0u) {
                Bound.IsRootJoint = false;
                break;
            }
        }
        if (NodeEntry.Translation) {
            Bound.BindTranslation = *NodeEntry.Translation;
        }
        const std::string Name = HexToBytes(Bone.NameSjis);
        if (Name.empty()) {
            continue;
        }
        Out.BonesByName.try_emplace(Name.substr(0, VmdBoneNameBytes), Bound);
        Out.IkBonesByName.try_emplace(Name.substr(0, VmdIkNameBytes), Bound);
    }

    if (!Source.MeshWeights.empty()) {
        Out.MorphTargetCount = static_cast<u32>(Source.MeshWeights.front().size());
    }
    for (RigMorph& Morph : Source.Morphs) {
        const std::string Name = HexToBytes(Morph.NameSjis);
        if (Name.empty()) {
            continue;
        }
        BoundMorph Bound{};
        if (Morph.Target) {
            Bound.TargetWeights.emplace_back(*Morph.Target, 1.0f);
        } else {
            Bound.TargetWeights = std::move(Morph.TargetWeights);
        }
        std::erase_if(Bound.TargetWeights, [&](const std::pair<u32, f32>& Entry) {
            return Entry.first >= Out.MorphTargetCount;
        });
        if (!Bound.TargetWeights.empty()) {
            Out.MorphsByName.try_emplace(Name.substr(0, VmdBoneNameBytes), std::move(Bound));
        }
    }
    return Out;
}

// ------------------------------------------------------------------------------------------------ clip assembly

class ClipBuilder final {
public:
    explicit ClipBuilder(asset::AnimationAssetData& InClip)
        : Clip(InClip) {}

    void AddChannel(
        const BakedTrack& Track,
        asset::AnimationTargetProperty Property,
        asset::AnimationInterpolation Interpolation,
        u32 TargetIndex,
        std::string_view TargetName
    ) {
        asset::AnimationChannelBinaryDescription Channel{};
        Channel.TargetJointIndex = TargetIndex;
        Channel.TargetProperty = Property;
        Channel.Interpolation = Interpolation;
        Channel.SampleCount = static_cast<u32>(Track.Count());
        Channel.FirstTimeIndex = static_cast<u32>(Clip.KeyframeTimes.size());
        Channel.FirstValueIndex = static_cast<u32>(Clip.KeyframeValues.size());
        Channel.ValueArity = static_cast<u16>(Track.Stride);
        if (!TargetName.empty()) {
            Channel.ChannelFlags |= asset::AnimationChannelFlags::HasTargetName;
            Channel.TargetNameIndex = NameIndex(TargetName);
        }
        Clip.KeyframeTimes.insert(Clip.KeyframeTimes.end(), Track.Times.begin(), Track.Times.end());
        Clip.KeyframeValues.insert(Clip.KeyframeValues.end(), Track.Values.begin(), Track.Values.end());
        Clip.Channels.push_back(Channel);
    }

private:
    [[nodiscard]] u16 NameIndex(std::string_view Name) {
        const auto Found = std::ranges::find(Clip.ChannelTargetNames, Name);
        if (Found != Clip.ChannelTargetNames.end()) {
            return static_cast<u16>(std::distance(Clip.ChannelTargetNames.begin(), Found));
        }
        Clip.ChannelTargetNames.emplace_back(Name);
        return static_cast<u16>(Clip.ChannelTargetNames.size() - 1u);
    }

    asset::AnimationAssetData& Clip;
};

// Sample times of the bake: every tick from 0 through the last key.
[[nodiscard]] std::vector<f32> TickTimes(u32 LastFrame, f32 RateHz) {
    const f64 Duration = static_cast<f64>(LastFrame) / VmdFramesPerSecond;
    const auto Ticks = static_cast<u64>(std::ceil((Duration * static_cast<f64>(RateHz)) - 1e-6));
    std::vector<f32> Times;
    Times.reserve(Ticks + 1u);
    for (u64 Tick = 0; Tick <= Ticks; ++Tick) {
        Times.push_back(static_cast<f32>(std::min(Duration, static_cast<f64>(Tick) / static_cast<f64>(RateHz))));
    }
    return Times;
}

void BakeBones(
    const VmdMotion& Motion,
    const ModelBinding& Binding,
    const std::vector<f32>& Times,
    const VmdCookOptions& Options,
    ClipBuilder& Builder,
    VmdCookStats& Stats
) {
    std::map<std::string, std::vector<const VmdBoneKey*>> KeysByName;
    for (const VmdBoneKey& Key : Motion.Bones) {
        KeysByName[Key.Name].push_back(&Key);
    }
    for (const auto& [Name, RawKeys] : KeysByName) {
        const auto BoneIt = Binding.BonesByName.find(Name);
        if (BoneIt == Binding.BonesByName.end()) {
            Stats.UnmatchedBones.push_back(BytesToHex(Name));
            continue;
        }
        const BoundBone& Bone = BoneIt->second;
        const std::vector<const VmdBoneKey*> Keys = SortedUniqueKeys(RawKeys);
        const bool Moves = std::ranges::any_of(Keys, [](const VmdBoneKey* Key) {
            return Key->Position != std::array<f32, 3>{0.0f, 0.0f, 0.0f};
        });

        BakedTrack Translation{.Stride = 3};
        BakedTrack Rotation{.Stride = 4};
        for (const f32 Time : Times) {
            const auto [Previous, Next, Alpha] = FindSegment(Keys, Time * VmdFramesPerSecond);
            std::array<f32, 3> Offset{};
            for (usize Axis = 0; Axis < 3u; ++Axis) {
                const f32 Curve = BoneCurve(Next->Interp, Axis, Alpha);
                Offset[Axis] = Previous->Position[Axis] + ((Next->Position[Axis] - Previous->Position[Axis]) * Curve);
            }
            const core::Quat Turn = core::SlerpShortest(
                ToQuat(Previous->Rotation),
                ToQuat(Next->Rotation),
                BoneCurve(Next->Interp, 3u, Alpha)
            );
            core::Vec3 Local3 = Bone.BindTranslation + conventions::MmdPositionToGltf(Offset);
            core::Quat LocalTurn = conventions::MmdRotationToGltf(Turn);
            if (Bone.IsRootJoint) {
                Local3 = conventions::TurnToEngineForward(Local3);
                LocalTurn = conventions::TurnToEngineForward(LocalTurn);
            }
            const std::array<f32, 3> Local{Local3.x, Local3.y, Local3.z};
            const std::array<f32, 4> Quat{LocalTurn.x, LocalTurn.y, LocalTurn.z, LocalTurn.w};
            Translation.Push(Time, Local);
            Rotation.Push(Time, Quat);
        }
        Stats.BakedSamples += Times.size() * (Moves ? 2u : 1u);
        if (Moves) {
            const BakedTrack Reduced =
                ReduceTrack(Translation, SampleMetric::MaxAbsolute, Options.TranslationTolerance);
            Stats.KeptSamples += Reduced.Count();
            Builder.AddChannel(
                Reduced,
                asset::AnimationTargetProperty::Translation,
                asset::AnimationInterpolation::Linear,
                Bone.JointIndex,
                Bone.JointName
            );
        }
        const BakedTrack Reduced = ReduceTrack(Rotation, SampleMetric::QuatAngle, Options.RotationTolerance);
        Stats.KeptSamples += Reduced.Count();
        Builder.AddChannel(
            Reduced,
            asset::AnimationTargetProperty::Rotation,
            asset::AnimationInterpolation::Linear,
            Bone.JointIndex,
            Bone.JointName
        );
        ++Stats.BoneChannels;
    }
}

void BakeMorphs(
    const VmdMotion& Motion,
    const ModelBinding& Binding,
    const std::vector<f32>& Times,
    const VmdCookOptions& Options,
    std::string_view MeshTarget,
    ClipBuilder& Builder,
    VmdCookStats& Stats
) {
    std::map<std::string, std::vector<const VmdMorphKey*>> KeysByName;
    for (const VmdMorphKey& Key : Motion.Morphs) {
        KeysByName[Key.Name].push_back(&Key);
    }
    std::vector<std::pair<const BoundMorph*, std::vector<const VmdMorphKey*>>> Bound;
    for (const auto& [Name, RawKeys] : KeysByName) {
        const auto MorphIt = Binding.MorphsByName.find(Name);
        if (MorphIt == Binding.MorphsByName.end()) {
            Stats.UnmatchedMorphs.push_back(BytesToHex(Name));
            continue;
        }
        Bound.emplace_back(&MorphIt->second, SortedUniqueKeys(RawKeys));
    }
    if (Bound.empty() || Binding.MorphTargetCount == 0u) {
        return;
    }
    BakedTrack Weights{.Stride = Binding.MorphTargetCount};
    std::vector<f32> Sample(Binding.MorphTargetCount);
    for (const f32 Time : Times) {
        std::ranges::fill(Sample, 0.0f);
        for (const auto& [Morph, Keys] : Bound) {
            // Morph keys interpolate linearly in MMD.
            const auto [Previous, Next, Alpha] = FindSegment(Keys, Time * VmdFramesPerSecond);
            const f32 Weight = Previous->Weight + ((Next->Weight - Previous->Weight) * Alpha);
            for (const auto& [Target, Scale] : Morph->TargetWeights) {
                Sample[Target] += Weight * Scale;
            }
        }
        Weights.Push(Time, Sample);
    }
    const BakedTrack Reduced = ReduceTrack(Weights, SampleMetric::MaxAbsolute, Options.WeightTolerance);
    Stats.BakedSamples += Times.size();
    Stats.KeptSamples += Reduced.Count();
    Stats.MorphTargets = Binding.MorphTargetCount;
    Builder.AddChannel(
        Reduced,
        asset::AnimationTargetProperty::MorphWeights,
        asset::AnimationInterpolation::Linear,
        0u,
        MeshTarget
    );
}

[[nodiscard]] std::array<f32, asset::AnimationCameraOrbitArity> CameraValues(
    const std::array<f32, 3>& Target,
    const std::array<f32, 3>& Rotation,
    f32 Distance,
    f32 FovDegrees
) {
    const conventions::EngineCameraOrbit Orbit = conventions::MmdCameraToEngine(Target, Rotation, Distance);
    return {
        Orbit.TargetM[0],
        Orbit.TargetM[1],
        Orbit.TargetM[2],
        Orbit.OrbitAnglesRad[0],
        Orbit.OrbitAnglesRad[1],
        Orbit.OrbitAnglesRad[2],
        Orbit.DistanceM,
        FovDegrees,
    };
}

void BakeCamera(
    const VmdMotion& Motion,
    const std::vector<f32>& Times,
    const VmdCookOptions& Options,
    ClipBuilder& Builder,
    asset::AnimationAssetData& Clip,
    VmdCookStats& Stats
) {
    if (Motion.Cameras.empty()) {
        return;
    }
    std::vector<const VmdCameraKey*> Raw;
    Raw.reserve(Motion.Cameras.size());
    for (const VmdCameraKey& Key : Motion.Cameras) {
        Raw.push_back(&Key);
    }
    const std::vector<const VmdCameraKey*> Keys = SortedUniqueKeys(Raw);
    Stats.CameraKeys = static_cast<u32>(Keys.size());

    const auto KeyValues = [](const VmdCameraKey& Key) {
        return CameraValues(Key.Target, Key.Rotation, Key.Distance, static_cast<f32>(Key.FovDegrees));
    };
    // Keys one frame apart are cuts: the view holds the first key until the second key's time, then jumps.
    std::vector<f32> Cuts;
    for (usize Index = 1; Index < Keys.size(); ++Index) {
        if (Keys[Index]->Frame == Keys[Index - 1u]->Frame + 1u) {
            Cuts.push_back(static_cast<f32>(Keys[Index]->Frame) / VmdFramesPerSecond);
        }
    }

    BakedTrack Track{.Stride = asset::AnimationCameraOrbitArity};
    usize NextCut = 0;
    for (const f32 Time : Times) {
        const f32 Frame = Time * VmdFramesPerSecond;
        const auto [Previous, Next, Alpha] = FindSegment(Keys, Frame);
        if (NextCut < Cuts.size() && Time >= Cuts[NextCut] - CutTimeEpsilon) {
            // The sample right at a cut is written twice: the old view, then the new one.
            const f32 CutTime = Cuts[NextCut];
            const auto CutFrame = static_cast<u32>(std::lround(CutTime * VmdFramesPerSecond));
            const auto After = std::ranges::find_if(Keys, [&](const VmdCameraKey* Key) {
                return Key->Frame == CutFrame;
            });
            Track.Push(CutTime, KeyValues(**std::prev(After)), true);
            Track.Push(CutTime, KeyValues(**After), true);
            ++NextCut;
            if (std::abs(Time - CutTime) <= CutTimeEpsilon) {
                continue;
            }
        }
        if (Next->Frame == Previous->Frame + 1u) {
            Track.Push(Time, KeyValues(*Previous));  // Inside a cut segment the old view holds.
            continue;
        }
        std::array<f32, 3> Target{};
        std::array<f32, 3> Rotation{};
        for (usize Axis = 0; Axis < 3u; ++Axis) {
            const f32 Move = CameraCurve(Next->Interp, Axis, Alpha);
            Target[Axis] = Previous->Target[Axis] + ((Next->Target[Axis] - Previous->Target[Axis]) * Move);
            const f32 Turn = CameraCurve(Next->Interp, 3u, Alpha);
            Rotation[Axis] = Previous->Rotation[Axis] + ((Next->Rotation[Axis] - Previous->Rotation[Axis]) * Turn);
        }
        const f32 Distance =
            Previous->Distance + ((Next->Distance - Previous->Distance) * CameraCurve(Next->Interp, 4u, Alpha));
        const f32 Fov = static_cast<f32>(Previous->FovDegrees) +
            ((static_cast<f32>(Next->FovDegrees) - static_cast<f32>(Previous->FovDegrees)) *
             CameraCurve(Next->Interp, 5u, Alpha));
        Track.Push(Time, CameraValues(Target, Rotation, Distance, Fov));
    }
    const BakedTrack Reduced = ReduceTrack(Track, SampleMetric::MaxAbsolute, Options.TranslationTolerance);
    Stats.BakedSamples += Track.Count();
    Stats.KeptSamples += Reduced.Count();
    Builder.AddChannel(
        Reduced,
        asset::AnimationTargetProperty::CameraOrbit,
        asset::AnimationInterpolation::Linear,
        0u,
        "camera"
    );
    Clip.CutTimes = std::move(Cuts);
}

void BakeLights(const VmdMotion& Motion, ClipBuilder& Builder, VmdCookStats& Stats) {
    if (Motion.Lights.empty()) {
        return;
    }
    std::vector<const VmdLightKey*> Raw;
    Raw.reserve(Motion.Lights.size());
    for (const VmdLightKey& Key : Motion.Lights) {
        Raw.push_back(&Key);
    }
    const std::vector<const VmdLightKey*> Keys = SortedUniqueKeys(Raw);
    Stats.LightKeys = static_cast<u32>(Keys.size());
    // MMD light keys interpolate linearly: the keys go in as they are.
    BakedTrack Color{.Stride = 3};
    BakedTrack Rotation{.Stride = 4};
    core::Quat Previous{1.0f, 0.0f, 0.0f, 0.0f};
    for (const VmdLightKey* Key : Keys) {
        const f32 Time = static_cast<f32>(Key->Frame) / VmdFramesPerSecond;
        Color.Push(Time, Key->Color);
        core::Quat LightRotation = conventions::MmdLightTravelToLightRotation(Key->Direction);
        // Each key in the previous one's hemisphere, so the runtime's linear blend takes the short way.
        if (glm::dot(LightRotation, Previous) < 0.0f) {
            LightRotation = -LightRotation;
        }
        Previous = LightRotation;
        const std::array<f32, 4> Sample{LightRotation.w, LightRotation.x, LightRotation.y, LightRotation.z};
        Rotation.Push(Time, Sample);
    }
    Builder.AddChannel(
        Color,
        asset::AnimationTargetProperty::EntityField,
        asset::AnimationInterpolation::Linear,
        0u,
        "DirectionalLight.color"
    );
    Builder.AddChannel(
        Rotation,
        asset::AnimationTargetProperty::EntityField,
        asset::AnimationInterpolation::Linear,
        0u,
        "Transform.rotation"
    );
}

void BakeIk(const VmdMotion& Motion, const ModelBinding& Binding, ClipBuilder& Builder, VmdCookStats& Stats) {
    std::map<std::string, std::vector<const VmdIkKey*>> KeysByName;
    for (const VmdIkKey& Key : Motion.Iks) {
        KeysByName[Key.Name].push_back(&Key);
    }
    for (const auto& [Name, RawKeys] : KeysByName) {
        const auto BoneIt = Binding.IkBonesByName.find(Name);
        if (BoneIt == Binding.IkBonesByName.end()) {
            Stats.UnmatchedBones.push_back(BytesToHex(Name));
            continue;
        }
        BakedTrack Track{.Stride = 1};
        for (const VmdIkKey* Key : SortedUniqueKeys(RawKeys)) {
            const std::array<f32, 1> Value{Key->Enabled ? 1.0f : 0.0f};
            Track.Push(static_cast<f32>(Key->Frame) / VmdFramesPerSecond, Value);
        }
        Builder.AddChannel(
            Track,
            asset::AnimationTargetProperty::IkEnabled,
            asset::AnimationInterpolation::Step,
            BoneIt->second.JointIndex,
            BoneIt->second.JointName
        );
        ++Stats.IkChannels;
    }
}

}  // namespace

core::Result<BakedVmdMotion> BakeVmdMotion(
    std::span<const u8> VmdBytes,
    std::string_view ModelGltfJson,
    const VmdCookOptions& Options
) {
    core::Result<VmdMotion> Parsed = ParseVmd(VmdBytes);
    if (!Parsed) {
        return core::Fail(std::move(Parsed).error());
    }
    const VmdMotion& Motion = *Parsed;
    core::Result<ModelBinding> Bound = BindModel(ModelGltfJson);
    if (!Bound) {
        return core::Fail(std::move(Bound).error());
    }
    const ModelBinding& Binding = *Bound;
    if (!(Options.SampleRateHz >= 1.0f && Options.SampleRateHz <= 1000.0f)) {
        return core::Fail(core::ErrorCode::InvalidData, "sample rate must be 1..1000 Hz");
    }
    BakedVmdMotion Result{};

    u32 LastFrame = 0;
    for (const VmdBoneKey& Key : Motion.Bones) {
        LastFrame = std::max(LastFrame, Key.Frame);
    }
    for (const VmdMorphKey& Key : Motion.Morphs) {
        LastFrame = std::max(LastFrame, Key.Frame);
    }
    for (const VmdCameraKey& Key : Motion.Cameras) {
        LastFrame = std::max(LastFrame, Key.Frame);
    }
    for (const VmdLightKey& Key : Motion.Lights) {
        LastFrame = std::max(LastFrame, Key.Frame);
    }
    for (const VmdIkKey& Key : Motion.Iks) {
        LastFrame = std::max(LastFrame, Key.Frame);
    }
    const std::vector<f32> Times = TickTimes(LastFrame, Options.SampleRateHz);

    asset::AnimationAssetData& Clip = Result.Clip;
    Clip.ClipName = "vmd";
    Clip.DurationSec = static_cast<f32>(LastFrame) / VmdFramesPerSecond;
    // The converter writes one mesh, glTF mesh 0.
    const std::string MeshTarget = CookedMeshKey(Options.ModelPrefix.empty() ? "model" : Options.ModelPrefix, 0u);
    ClipBuilder Builder(Clip);
    BakeBones(Motion, Binding, Times, Options, Builder, Result.Stats);
    BakeMorphs(Motion, Binding, Times, Options, MeshTarget, Builder, Result.Stats);
    BakeCamera(Motion, Times, Options, Builder, Clip, Result.Stats);
    BakeLights(Motion, Builder, Result.Stats);
    BakeIk(Motion, Binding, Builder, Result.Stats);
    if (Clip.ChannelTargetNames.size() >= 0xFFFFu) {
        return core::Fail(core::ErrorCode::Unsupported, "too many channel targets");
    }
    return Result;
}

bool IsVmdExtension(std::string_view Extension) {
    return ToLowerAscii(Extension) == ".vmd";
}

core::Result<VmdCookSummary> CookVmdFile(
    std::string_view VmdPhysicalPath,
    std::string_view ModelGltfPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const VmdCookOptions& Options
) {
    VmdCookSummary Summary{};
    for (const std::string& Key : {Options.LogicalKey, Options.ModelPrefix}) {
        if (!Key.empty() && !HasContentRoot(Key)) {
            return core::Fail(core::ErrorCode::InvalidData, MissingContentRootError(Key));
        }
    }
    const std::filesystem::path VmdPath = Utf8ToPath(VmdPhysicalPath);
    const std::filesystem::path ModelPath = Utf8ToPath(ModelGltfPhysicalPath);
    const auto ReadAll = [](const std::filesystem::path& Path, std::string& Out) {
        std::ifstream In(Path, std::ios::binary);
        if (!In.is_open()) {
            return false;
        }
        Out.assign(std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>());
        return true;
    };
    std::string VmdText;
    std::string ModelText;
    if (!ReadAll(VmdPath, VmdText)) {
        return core::Fail(core::ErrorCode::IoFailed, "cannot open motion: " + PathToUtf8(VmdPath));
    }
    if (!ReadAll(ModelPath, ModelText)) {
        return core::Fail(core::ErrorCode::IoFailed, "cannot open model: " + PathToUtf8(ModelPath));
    }
    VmdCookOptions Resolved = Options;
    Resolved.ModelPrefix = ResolveModelPrefix(Options.ModelPrefix, ModelPath);
    const std::span<const u8> VmdBytes(reinterpret_cast<const u8*>(VmdText.data()), VmdText.size());
    core::Result<BakedVmdMotion> Baked = BakeVmdMotion(VmdBytes, ModelText, Resolved);
    if (!Baked) {
        return core::Fail(std::move(Baked).error().WithContext(PathToUtf8(VmdPath)));
    }
    Baked->Clip.ClipName = PathToUtf8(VmdPath.stem());

    // The clip depends on the motion, the model binding, and the bake settings.
    std::string HashInput = VmdText;
    HashInput += ModelText;
    HashInput += Resolved.ModelPrefix;
    HashInput += std::to_string(Resolved.SampleRateHz);
    const core::Uuid SourceHash =
        asset::ComputeContentHash128(std::span(reinterpret_cast<const u8*>(HashInput.data()), HashInput.size()));
    const core::Result<CookedAnimation> Cooked = CookAnimationData(Baked->Clip, SourceHash);
    if (!Cooked) {
        return core::Fail(Cooked.error());
    }

    Summary.LogicalKey =
        Options.LogicalKey.empty() ? ("engine://motions/" + PathToUtf8(VmdPath.stem())) : Options.LogicalKey;
    Summary.ContentHash = Cooked->ContentHash;
    Summary.DurationSec = Baked->Clip.DurationSec;
    Summary.CutTimes = Baked->Clip.CutTimes;
    Summary.Stats = std::move(Baked->Stats);
    const core::Result<CookedFile> Written = WriteCookedAsset(
        Utf8ToPath(OutputCookedPhysicalDirectory),
        Summary.LogicalKey,
        asset::AssetKind::Animation,
        Cooked->ContentHash,
        Cooked->ContainerBytes,
        Options.ForceRecook
    );
    if (!Written) {
        return core::Fail(Written.error());
    }
    Summary.SkippedUpToDate = Written->SkippedUpToDate;
    Summary.CookedRelativePath = Written->CookedRelativePath;
    Summary.ManifestPath = Written->ManifestPath;
    return Summary;
}

}  // namespace plana::cooker
