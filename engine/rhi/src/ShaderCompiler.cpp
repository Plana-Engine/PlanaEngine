#include "plana/rhi/ShaderCompiler.h"

#include <slang-com-ptr.h>
#include <slang.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <utility>

#include "plana/core/Log.h"

namespace plana::rhi {

namespace {

const char* DescriptorKindToString(ShaderDescriptorKind Kind) noexcept {
    switch (Kind) {
        case ShaderDescriptorKind::UniformBuffer:
            return "UniformBuffer";
        case ShaderDescriptorKind::StorageBuffer:
            return "StorageBuffer";
        case ShaderDescriptorKind::SampledTexture:
            return "SampledTexture";
        case ShaderDescriptorKind::StorageTexture:
            return "StorageTexture";
        case ShaderDescriptorKind::CombinedTextureSampler:
            return "CombinedTextureSampler";
        case ShaderDescriptorKind::Sampler:
            return "Sampler";
        case ShaderDescriptorKind::Unknown:
        default:
            return "Unknown";
    }
}

const char* StageToString(ShaderStage Stage) noexcept {
    switch (Stage) {
        case ShaderStage::Vertex:
            return "Vertex";
        case ShaderStage::Fragment:
            return "Fragment";
        case ShaderStage::Compute:
            return "Compute";
        default:
            return "Unknown";
    }
}

SlangStage ToSlangStage(ShaderStage Stage) noexcept {
    switch (Stage) {
        case ShaderStage::Vertex:
            return SLANG_STAGE_VERTEX;
        case ShaderStage::Fragment:
            return SLANG_STAGE_FRAGMENT;
        case ShaderStage::Compute:
            return SLANG_STAGE_COMPUTE;
        default:
            return SLANG_STAGE_NONE;
    }
}

ShaderDescriptorKind MapBindingType(slang::BindingType BindingKind) noexcept {
    switch (BindingKind) {
        case slang::BindingType::ConstantBuffer:
            return ShaderDescriptorKind::UniformBuffer;
        case slang::BindingType::RawBuffer:
        case slang::BindingType::TypedBuffer:
        case slang::BindingType::MutableRawBuffer:
        case slang::BindingType::MutableTypedBuffer:
            return ShaderDescriptorKind::StorageBuffer;
        case slang::BindingType::Texture:
            return ShaderDescriptorKind::SampledTexture;
        case slang::BindingType::MutableTexture:
            return ShaderDescriptorKind::StorageTexture;
        case slang::BindingType::CombinedTextureSampler:
            return ShaderDescriptorKind::CombinedTextureSampler;
        case slang::BindingType::Sampler:
            return ShaderDescriptorKind::Sampler;
        default:
            return ShaderDescriptorKind::Unknown;
    }
}

std::string ExtractSpirvOpEntryPointName(const std::vector<u32>& Words) {
    // SPIR-V header is 5 words: Magic, Version, Generator, Bound, Schema.
    if (Words.size() < 6 || Words[0] != 0x07230203u) {
        return {};
    }
    usize Cursor = 5;
    while (Cursor < Words.size()) {
        const u32 InstructionWord = Words[Cursor];
        const u32 WordCount = InstructionWord >> 16u;
        const u32 OpCode = InstructionWord & 0xFFFFu;
        if (WordCount == 0 || Cursor + WordCount > Words.size()) {
            break;
        }
        // OpEntryPoint == 15: [Word0, ExecutionModel, EntryPointId, NameLiteral...]
        if (OpCode == 15u && WordCount >= 4u) {
            const auto* RawChars = reinterpret_cast<const char*>(&Words[Cursor + 3]);
            const usize MaxBytes = (WordCount - 3u) * sizeof(u32);
            usize StringLength = 0;
            while (StringLength < MaxBytes && RawChars[StringLength] != '\0') {
                ++StringLength;
            }
            return {RawChars, StringLength};
        }
        Cursor += WordCount;
    }
    return {};
}

void AppendBlobText(slang::IBlob* Blob, std::string& OutDiagnostics) {
    if (Blob == nullptr || Blob->getBufferSize() == 0) {
        return;
    }
    const auto* Ptr = static_cast<const char*>(Blob->getBufferPointer());
    if (!OutDiagnostics.empty()) {
        OutDiagnostics.push_back('\n');
    }
    OutDiagnostics.append(Ptr, Blob->getBufferSize());
}

void ExtractStructFields(slang::TypeLayoutReflection* StructLayout, std::vector<ReflectedStructField>& OutFields) {
    const unsigned FieldCount = StructLayout->getFieldCount();
    for (unsigned FieldIndex = 0; FieldIndex < FieldCount; ++FieldIndex) {
        slang::VariableLayoutReflection* Field = StructLayout->getFieldByIndex(FieldIndex);
        if (Field == nullptr) {
            continue;
        }
        const char* FieldName = Field->getName() != nullptr ? Field->getName() : "";
        const usize Offset = Field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM);
        const usize Size =
            Field->getTypeLayout() != nullptr ? Field->getTypeLayout()->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) : 0u;
        OutFields.push_back(
            ReflectedStructField{
                .Name = FieldName,
                .OffsetBytes = static_cast<u32>(Offset),
                .SizeBytes = static_cast<u32>(Size),
            }
        );
    }
}

// The element struct of a `StructuredBuffer<T>` or `StructuredBuffer<T>[]` parameter, or null for anything else.
slang::TypeLayoutReflection* FindStructuredBufferElement(slang::TypeLayoutReflection* TypeLayout) {
    if (TypeLayout != nullptr && TypeLayout->getKind() == slang::TypeReflection::Kind::Array) {
        TypeLayout = TypeLayout->getElementTypeLayout();
    }
    if (TypeLayout == nullptr || TypeLayout->getKind() != slang::TypeReflection::Kind::Resource ||
        (TypeLayout->getResourceShape() & SLANG_RESOURCE_BASE_SHAPE_MASK) != SLANG_STRUCTURED_BUFFER) {
        return nullptr;
    }
    slang::TypeLayoutReflection* Element = TypeLayout->getElementTypeLayout();
    if (Element == nullptr || Element->getKind() != slang::TypeReflection::Kind::Struct) {
        return nullptr;
    }
    return Element;
}

void ExtractParameterReflection(slang::VariableLayoutReflection* Param, ShaderReflection& OutReflection) {
    if (Param == nullptr) {
        return;
    }
    slang::TypeLayoutReflection* TypeLayout = Param->getTypeLayout();
    if (TypeLayout == nullptr) {
        return;
    }

    const char* ParamName = Param->getName() != nullptr ? Param->getName() : "";
    const slang::ParameterCategory Category = Param->getCategory();

    if (Category == slang::ParameterCategory::PushConstantBuffer) {
        slang::TypeLayoutReflection* ElementLayout = TypeLayout->getElementTypeLayout();
        if (ElementLayout == nullptr) {
            ElementLayout = TypeLayout;
        }
        const usize TotalSize = ElementLayout->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM);
        OutReflection.PushConstantBytes = std::max(OutReflection.PushConstantBytes, static_cast<u32>(TotalSize));

        ExtractStructFields(ElementLayout, OutReflection.PushConstantFields);
        return;
    }

    const SlangInt RangeCount = TypeLayout->getBindingRangeCount();
    for (SlangInt RangeIndex = 0; RangeIndex < RangeCount; ++RangeIndex) {
        const slang::BindingType RangeType = TypeLayout->getBindingRangeType(RangeIndex);
        const ShaderDescriptorKind Kind = MapBindingType(RangeType);
        if (Kind == ShaderDescriptorKind::Unknown) {
            continue;
        }
        const SlangInt RawCount = TypeLayout->getBindingRangeBindingCount(RangeIndex);
        const u32 BindingCount = (RawCount < 0) ? 0u : static_cast<u32>(RawCount);
        const u32 SetIndex = static_cast<u32>(Param->getBindingSpace());
        const u32 BindingIndex = static_cast<u32>(Param->getBindingIndex());

        ReflectedBinding Binding{
            .Name = ParamName,
            .Kind = Kind,
            .Set = SetIndex,
            .Binding = BindingIndex,
            .Count = BindingCount,
        };
        if (slang::TypeLayoutReflection* Element = FindStructuredBufferElement(TypeLayout)) {
            Binding.ElementStrideBytes = static_cast<u32>(Element->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM));
            ExtractStructFields(Element, Binding.ElementFields);
        }
        OutReflection.Bindings.push_back(std::move(Binding));
    }
}

}  // namespace

nlohmann::json ShaderReflection::ToJson() const {
    nlohmann::json FieldsJson = nlohmann::json::array();
    for (const auto& Field : PushConstantFields) {
        FieldsJson.push_back({
            {"name", Field.Name},
            {"offset_bytes", Field.OffsetBytes},
            {"size_bytes", Field.SizeBytes},
        });
    }

    nlohmann::json BindingsJson = nlohmann::json::array();
    for (const auto& Binding : Bindings) {
        BindingsJson.push_back({
            {"name", Binding.Name},
            {"kind", DescriptorKindToString(Binding.Kind)},
            {"set", Binding.Set},
            {"binding", Binding.Binding},
            {"count", Binding.Count},
        });
    }

    nlohmann::json InputsJson = nlohmann::json::array();
    for (const auto& Input : VertexInputs) {
        InputsJson.push_back({
            {"name", Input.Name},
            {"semantic", Input.SemanticName},
            {"semantic_index", Input.SemanticIndex},
            {"location", Input.Location},
            {"scalar_count", Input.ScalarCount},
        });
    }

    return nlohmann::json{
        {"entry_point", EntryPoint},
        {"spirv_entry_point", SpirvEntryPoint},
        {"stage", StageToString(Stage)},
        {"push_constant_bytes", PushConstantBytes},
        {"push_constant_fields", FieldsJson},
        {"bindings", BindingsJson},
        {"vertex_inputs", InputsJson},
        {"thread_group_size", {ThreadGroupSize[0], ThreadGroupSize[1], ThreadGroupSize[2]}},
    };
}

struct ShaderCompiler::ImplState {
    Slang::ComPtr<slang::IGlobalSession> GlobalSession;
    std::string BuildTag;
    bool Initialized = false;
    u64 CompiledCount = 0;
    u64 FailedCount = 0;
};

ShaderCompiler::ShaderCompiler()
    : Impl(std::make_unique<ImplState>()) {}

ShaderCompiler::~ShaderCompiler() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][ShaderCompiler] Exception during destructor Shutdown\n", stderr);
    }
}

bool ShaderCompiler::Initialize() {
    if (Impl->Initialized) {
        return true;
    }

    SlangGlobalSessionDesc GlobalDescription{};
    GlobalDescription.structureSize = sizeof(SlangGlobalSessionDesc);
    GlobalDescription.apiVersion = SLANG_API_VERSION;

    const SlangResult Result = slang::createGlobalSession(&GlobalDescription, Impl->GlobalSession.writeRef());
    if (SLANG_FAILED(Result) || Impl->GlobalSession == nullptr) {
        PLANA_LOG_ERROR("ShaderCompiler", "slang::createGlobalSession failed (0x{:08X})", static_cast<u32>(Result));
        return false;
    }

    const char* Tag = Impl->GlobalSession->getBuildTagString();
    Impl->BuildTag = (Tag != nullptr) ? Tag : "unknown";
    Impl->Initialized = true;
    PLANA_LOG_INFO("ShaderCompiler", "Initialized Slang compiler (version={})", Impl->BuildTag);
    return true;
}

void ShaderCompiler::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }
    Impl->GlobalSession = nullptr;
    Impl->Initialized = false;
}

bool ShaderCompiler::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
CompiledShaderBlob ShaderCompiler::Compile(const ShaderCompileRequest& Request) {
    CompiledShaderBlob Result{};
    Result.Reflection.EntryPoint = Request.EntryPoint;
    Result.Reflection.Stage = Request.Stage;

    if (!IsInitialized()) {
        Result.Diagnostics = "ShaderCompiler is not initialized";
        ++Impl->FailedCount;
        return Result;
    }

    std::string SourceText = Request.SourceCode;
    std::string VirtualPath = Request.SourcePath.empty() ? (Request.ModuleName + ".slang") : Request.SourcePath;
    std::vector<std::string> OwnedSearchPaths = Request.SearchPaths;

    if (SourceText.empty() && !Request.SourcePath.empty()) {
        std::ifstream File(Request.SourcePath, std::ios::binary);
        if (!File.is_open()) {
            Result.Diagnostics = "Failed to open shader source file: " + Request.SourcePath;
            PLANA_LOG_ERROR("ShaderCompiler", "{}", Result.Diagnostics);
            ++Impl->FailedCount;
            return Result;
        }
        std::ostringstream Stream;
        Stream << File.rdbuf();
        SourceText = Stream.str();

        const std::filesystem::path ParentDirectory = std::filesystem::path(Request.SourcePath).parent_path();
        if (!ParentDirectory.empty()) {
            OwnedSearchPaths.push_back(ParentDirectory.string());
        }
    }

    std::vector<const char*> RawSearchPaths;
    RawSearchPaths.reserve(OwnedSearchPaths.size());
    for (const std::string& PathString : OwnedSearchPaths) {
        RawSearchPaths.push_back(PathString.c_str());
    }

    std::array<slang::CompilerOptionEntry, 2> TargetOptions{};
    TargetOptions[0].name = slang::CompilerOptionName::VulkanUseEntryPointName;
    TargetOptions[0].value.kind = slang::CompilerOptionValueKind::Int;
    TargetOptions[0].value.intValue0 = 1;

    TargetOptions[1].name = slang::CompilerOptionName::EmitSpirvDirectly;
    TargetOptions[1].value.kind = slang::CompilerOptionValueKind::Int;
    TargetOptions[1].value.intValue0 = 1;

    slang::TargetDesc Target{};
    Target.structureSize = sizeof(slang::TargetDesc);
    Target.format = SLANG_SPIRV;
    Target.profile = Impl->GlobalSession->findProfile("spirv_1_5");
    Target.forceGLSLScalarBufferLayout = true;
    Target.compilerOptionEntries = TargetOptions.data();
    Target.compilerOptionEntryCount = static_cast<u32>(TargetOptions.size());

    slang::SessionDesc SessionDesc{};
    SessionDesc.structureSize = sizeof(slang::SessionDesc);
    SessionDesc.targets = &Target;
    SessionDesc.targetCount = 1;
    SessionDesc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
    SessionDesc.searchPaths = RawSearchPaths.empty() ? nullptr : RawSearchPaths.data();
    SessionDesc.searchPathCount = static_cast<SlangInt>(RawSearchPaths.size());

    Slang::ComPtr<slang::ISession> Session;
    if (SLANG_FAILED(Impl->GlobalSession->createSession(SessionDesc, Session.writeRef())) || Session == nullptr) {
        Result.Diagnostics = "Failed to create Slang compilation session";
        ++Impl->FailedCount;
        return Result;
    }

    Slang::ComPtr<slang::IBlob> DiagnosticsBlob;
    slang::IModule* Module = Session->loadModuleFromSourceString(
        Request.ModuleName.c_str(),
        VirtualPath.c_str(),
        SourceText.c_str(),
        DiagnosticsBlob.writeRef()
    );
    AppendBlobText(DiagnosticsBlob.get(), Result.Diagnostics);
    if (Module == nullptr) {
        PLANA_LOG_ERROR("ShaderCompiler", "Slang module load failed ({}): {}", Request.ModuleName, Result.Diagnostics);
        ++Impl->FailedCount;
        return Result;
    }

    DiagnosticsBlob = nullptr;
    Slang::ComPtr<slang::IEntryPoint> EntryPoint;
    const SlangResult EntryPointResult = Module->findAndCheckEntryPoint(
        Request.EntryPoint.c_str(),
        ToSlangStage(Request.Stage),
        EntryPoint.writeRef(),
        DiagnosticsBlob.writeRef()
    );
    AppendBlobText(DiagnosticsBlob.get(), Result.Diagnostics);
    if (SLANG_FAILED(EntryPointResult) || EntryPoint == nullptr) {
        PLANA_LOG_ERROR(
            "ShaderCompiler",
            "Slang entry point '{}' not found in '{}': {}",
            Request.EntryPoint,
            Request.ModuleName,
            Result.Diagnostics
        );
        ++Impl->FailedCount;
        return Result;
    }

    const std::array<slang::IComponentType*, 2> Components = {Module, EntryPoint.get()};
    DiagnosticsBlob = nullptr;
    Slang::ComPtr<slang::IComponentType> Composite;
    const SlangResult ComponentResult = Session->createCompositeComponentType(
        Components.data(),
        static_cast<SlangInt>(Components.size()),
        Composite.writeRef(),
        DiagnosticsBlob.writeRef()
    );
    AppendBlobText(DiagnosticsBlob.get(), Result.Diagnostics);
    if (SLANG_FAILED(ComponentResult) || Composite == nullptr) {
        ++Impl->FailedCount;
        return Result;
    }

    DiagnosticsBlob = nullptr;
    Slang::ComPtr<slang::IComponentType> LinkedProgram;
    const SlangResult LinkResult = Composite->link(LinkedProgram.writeRef(), DiagnosticsBlob.writeRef());
    AppendBlobText(DiagnosticsBlob.get(), Result.Diagnostics);
    if (SLANG_FAILED(LinkResult) || LinkedProgram == nullptr) {
        PLANA_LOG_ERROR("ShaderCompiler", "Slang link failed ({}): {}", Request.ModuleName, Result.Diagnostics);
        ++Impl->FailedCount;
        return Result;
    }

    DiagnosticsBlob = nullptr;
    Slang::ComPtr<slang::IBlob> SpirvBlob;
    const SlangResult CodeResult =
        LinkedProgram->getEntryPointCode(0, 0, SpirvBlob.writeRef(), DiagnosticsBlob.writeRef());
    AppendBlobText(DiagnosticsBlob.get(), Result.Diagnostics);
    if (SLANG_FAILED(CodeResult) || SpirvBlob == nullptr || SpirvBlob->getBufferSize() == 0 ||
        (SpirvBlob->getBufferSize() % sizeof(u32)) != 0) {
        PLANA_LOG_ERROR(
            "ShaderCompiler",
            "Slang SPIR-V codegen failed ({}): {}",
            Request.ModuleName,
            Result.Diagnostics
        );
        ++Impl->FailedCount;
        return Result;
    }

    const usize WordCount = SpirvBlob->getBufferSize() / sizeof(u32);
    Result.SpirvWords.resize(WordCount);
    std::memcpy(Result.SpirvWords.data(), SpirvBlob->getBufferPointer(), SpirvBlob->getBufferSize());

    const std::string ParsedEntryName = ExtractSpirvOpEntryPointName(Result.SpirvWords);
    Result.Reflection.SpirvEntryPoint = ParsedEntryName.empty() ? Request.EntryPoint : ParsedEntryName;

    // Extract Slang reflection layout (global + entry-point parameters, vertex inputs, compute WG).
    DiagnosticsBlob = nullptr;
    slang::ProgramLayout* Layout = LinkedProgram->getLayout(0, DiagnosticsBlob.writeRef());
    AppendBlobText(DiagnosticsBlob.get(), Result.Diagnostics);
    if (Layout != nullptr) {
        const unsigned GlobalParamCount = Layout->getParameterCount();
        for (unsigned Index = 0; Index < GlobalParamCount; ++Index) {
            ExtractParameterReflection(Layout->getParameterByIndex(Index), Result.Reflection);
        }

        if (Layout->getEntryPointCount() > 0) {
            slang::EntryPointReflection* EntryPointLayout = Layout->getEntryPointByIndex(0);
            if (EntryPointLayout != nullptr) {
                if (Request.Stage == ShaderStage::Compute) {
                    std::array<SlangUInt, 3> GroupDimensions{1, 1, 1};
                    EntryPointLayout->getComputeThreadGroupSize(3, GroupDimensions.data());
                    Result.Reflection.ThreadGroupSize = {
                        static_cast<u32>(GroupDimensions[0]),
                        static_cast<u32>(GroupDimensions[1]),
                        static_cast<u32>(GroupDimensions[2]),
                    };
                }

                const unsigned EntryPointParamCount = EntryPointLayout->getParameterCount();
                for (unsigned Index = 0; Index < EntryPointParamCount; ++Index) {
                    slang::VariableLayoutReflection* EntryPointParam = EntryPointLayout->getParameterByIndex(Index);
                    if (EntryPointParam == nullptr) {
                        continue;
                    }
                    ExtractParameterReflection(EntryPointParam, Result.Reflection);

                    if (Request.Stage == ShaderStage::Vertex) {
                        auto CollectVarying = [&](slang::VariableLayoutReflection* Var, usize BaseLocation) {
                            const slang::ParameterCategory Cat = Var->getCategory();
                            if (Cat != slang::ParameterCategory::VaryingInput) {
                                return;
                            }
                            slang::TypeReflection* TypeRef = Var->getType();
                            u32 Scalars = 1;
                            if (TypeRef != nullptr && TypeRef->getKind() == slang::TypeReflection::Kind::Vector) {
                                Scalars = static_cast<u32>(TypeRef->getElementCount());
                            }
                            Result.Reflection.VertexInputs.push_back(
                                ReflectedVertexInput{
                                    .Name = Var->getName() != nullptr ? Var->getName() : "",
                                    .SemanticName = Var->getSemanticName() != nullptr ? Var->getSemanticName() : "",
                                    .SemanticIndex = static_cast<u32>(Var->getSemanticIndex()),
                                    .Location = static_cast<u32>(
                                        BaseLocation + Var->getOffset(SLANG_PARAMETER_CATEGORY_VARYING_INPUT)
                                    ),
                                    .ScalarCount = Scalars,
                                }
                            );
                        };

                        slang::TypeLayoutReflection* EntryPointType = EntryPointParam->getTypeLayout();
                        if (EntryPointType != nullptr &&
                            EntryPointType->getKind() == slang::TypeReflection::Kind::Struct) {
                            const usize BaseLocation =
                                EntryPointParam->getOffset(SLANG_PARAMETER_CATEGORY_VARYING_INPUT);
                            const unsigned StructFields = EntryPointType->getFieldCount();
                            for (unsigned FIndex = 0; FIndex < StructFields; ++FIndex) {
                                slang::VariableLayoutReflection* Field = EntryPointType->getFieldByIndex(FIndex);
                                if (Field != nullptr) {
                                    CollectVarying(Field, BaseLocation);
                                }
                            }
                        } else {
                            CollectVarying(EntryPointParam, 0);
                        }
                    }
                }
            }
        }
    }

    Result.Success = true;
    ++Impl->CompiledCount;
    return Result;
}

nlohmann::json ShaderCompiler::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::rhi::ShaderCompiler"},
        {"initialized", Impl->Initialized},
        {"slang_build_tag", Impl->BuildTag},
        {"compiled_count", Impl->CompiledCount},
        {"failed_count", Impl->FailedCount},
    };
}

}  // namespace plana::rhi
