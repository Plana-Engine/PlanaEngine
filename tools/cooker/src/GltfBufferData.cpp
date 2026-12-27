#include "GltfBufferData.h"

#include <format>
#include <variant>

namespace plana::cooker {

namespace {

// Elements of ElementBytes lie StrideBytes apart, the first one OffsetBytes into the view.
[[nodiscard]] core::Result<void> CheckElementsFit(
    const fastgltf::Asset& Gltf,
    usize ViewIndex,
    usize OffsetBytes,
    usize Count,
    usize ElementBytes,
    usize StrideBytes
) {
    const core::Result<std::span<const std::byte>> View = FindViewBytes(Gltf, ViewIndex);
    if (!View) {
        return core::Fail(View.error());
    }
    if (Count == 0u) {
        return {};
    }
    const bool FirstFits = OffsetBytes <= View->size() && ElementBytes <= View->size() - OffsetBytes;
    if (!FirstFits || (StrideBytes > 0u && Count - 1u > (View->size() - OffsetBytes - ElementBytes) / StrideBytes)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} elements reach past the end of buffer view {}", Count, ViewIndex)
        );
    }
    return {};
}

[[nodiscard]] core::Result<void> CheckAccessor(const fastgltf::Asset& Gltf, const fastgltf::Accessor& Accessor) {
    const usize ElementBytes = fastgltf::getElementByteSize(Accessor.type, Accessor.componentType);
    if (Accessor.bufferViewIndex.has_value()) {
        const usize ViewIndex = *Accessor.bufferViewIndex;
        const usize StrideBytes = ViewIndex < Gltf.bufferViews.size()
            ? Gltf.bufferViews[ViewIndex].byteStride.value_or(ElementBytes)
            : ElementBytes;
        if (core::Result<void> Fits =
                CheckElementsFit(Gltf, ViewIndex, Accessor.byteOffset, Accessor.count, ElementBytes, StrideBytes);
            !Fits) {
            return Fits;
        }
    }
    if (!Accessor.sparse.has_value()) {
        return {};
    }
    const fastgltf::SparseAccessor& Sparse = *Accessor.sparse;
    const usize IndexBytes = fastgltf::getElementByteSize(fastgltf::AccessorType::Scalar, Sparse.indexComponentType);
    if (core::Result<void> Fits = CheckElementsFit(
            Gltf,
            Sparse.indicesBufferView,
            Sparse.indicesByteOffset,
            Sparse.count,
            IndexBytes,
            IndexBytes
        );
        !Fits) {
        return Fits;
    }
    return CheckElementsFit(
        Gltf,
        Sparse.valuesBufferView,
        Sparse.valuesByteOffset,
        Sparse.count,
        ElementBytes,
        ElementBytes
    );
}

}  // namespace

std::span<const std::byte> LoadedBytes(const fastgltf::DataSource& Source) {
    return std::visit(
        [](const auto& Data) -> std::span<const std::byte> {
            if constexpr (requires { Data.bytes.data(); }) {
                return {reinterpret_cast<const std::byte*>(Data.bytes.data()), Data.bytes.size()};
            } else {
                return {};
            }
        },
        Source
    );
}

core::Result<std::span<const std::byte>> FindViewBytes(const fastgltf::Asset& Gltf, usize ViewIndex) {
    if (ViewIndex >= Gltf.bufferViews.size() || Gltf.bufferViews[ViewIndex].bufferIndex >= Gltf.buffers.size()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("buffer view {} does not exist", ViewIndex));
    }
    const fastgltf::BufferView& View = Gltf.bufferViews[ViewIndex];
    const std::span<const std::byte> Buffer = LoadedBytes(Gltf.buffers[View.bufferIndex].data);
    if (View.byteOffset > Buffer.size() || View.byteLength > Buffer.size() - View.byteOffset) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("buffer view {} reaches past the end of its buffer", ViewIndex)
        );
    }
    return Buffer.subspan(View.byteOffset, View.byteLength);
}

core::Result<void> CheckAccessorsFitTheirData(const fastgltf::Asset& Gltf) {
    for (usize Index = 0; Index < Gltf.accessors.size(); ++Index) {
        if (core::Result<void> Fits = CheckAccessor(Gltf, Gltf.accessors[Index]); !Fits) {
            return core::Fail(std::move(Fits).error().WithContext(std::format("accessor {}", Index)));
        }
    }
    return {};
}

}  // namespace plana::cooker
