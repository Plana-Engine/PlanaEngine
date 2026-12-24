#include "GlbWriter.h"

#include <array>
#include <string>
#include <utility>

#include "plana/core/CanonicalJson.h"

namespace plana::cooker {

namespace {

constexpr u32 ComponentFloat = 5126;
constexpr u32 ComponentU32 = 5125;
constexpr u32 ComponentU16 = 5123;
constexpr u32 GlbMagic = 0x46546C67u;
constexpr u32 GlbVersion = 2;
constexpr u32 JsonChunk = 0x4E4F534Au;
constexpr u32 BinaryChunk = 0x004E4942u;

void AppendBytes(std::vector<u8>& Out, std::span<const u8> Bytes) {
    Out.insert(Out.end(), Bytes.begin(), Bytes.end());
}

}  // namespace

GlbWriter::GlbWriter()
    : Root{{"asset", {{"version", "2.0"}}}} {}

u32 GlbWriter::Append(std::string_view Name, core::Json Element) {
    core::Json& Elements = Root[Name];
    if (!Elements.IsArray()) {
        Elements = core::Json::MakeArray();
    }
    Elements.PushBack(std::move(Element));
    return static_cast<u32>(Elements.Size() - 1u);
}

u32 GlbWriter::AddBufferView(std::span<const u8> Bytes) {
    Binary.resize((Binary.size() + 3u) & ~usize{3u});
    const usize Offset = Binary.size();
    AppendBytes(Binary, Bytes);
    return Append("bufferViews", {{"buffer", 0}, {"byteOffset", Offset}, {"byteLength", Bytes.size()}});
}

u32 GlbWriter::AddAccessor(std::span<const u8> Bytes, u32 ComponentType, std::string_view Type, usize Count) {
    const u32 View = AddBufferView(Bytes);
    return Append(
        "accessors",
        {{"bufferView", View}, {"componentType", ComponentType}, {"type", Type}, {"count", Count}}
    );
}

u32 GlbWriter::AddFloats(std::string_view Type, usize Count, std::span<const f32> Values) {
    return AddAccessor(core::BytesOfArray(Values), ComponentFloat, Type, Count);
}

u32 GlbWriter::AddIndices(std::span<const u32> Indices) {
    return AddAccessor(core::BytesOfArray(Indices), ComponentU32, "SCALAR", Indices.size());
}

u32 GlbWriter::AddJoints(std::span<const u16> JointsOfFour) {
    return AddAccessor(core::BytesOfArray(JointsOfFour), ComponentU16, "VEC4", JointsOfFour.size() / 4u);
}

std::vector<u8> GlbWriter::Finish() && {
    Binary.resize((Binary.size() + 3u) & ~usize{3u});
    if (!Binary.empty()) {
        Append("buffers", {{"byteLength", Binary.size()}});
    }
    std::string Text = core::ToCanonicalJsonText(Root);
    Text.resize((Text.size() + 3u) & ~usize{3u}, ' ');

    const usize TotalBytes = 12u + 8u + Text.size() + (Binary.empty() ? 0u : 8u + Binary.size());
    std::vector<u8> Glb;
    Glb.reserve(TotalBytes);
    AppendBytes(Glb, core::BytesOf(std::array{GlbMagic, GlbVersion, static_cast<u32>(TotalBytes)}));
    AppendBytes(Glb, core::BytesOf(std::array{static_cast<u32>(Text.size()), JsonChunk}));
    AppendBytes(Glb, core::TextBytes(Text));
    if (!Binary.empty()) {
        AppendBytes(Glb, core::BytesOf(std::array{static_cast<u32>(Binary.size()), BinaryChunk}));
        AppendBytes(Glb, Binary);
    }
    return Glb;
}

}  // namespace plana::cooker
