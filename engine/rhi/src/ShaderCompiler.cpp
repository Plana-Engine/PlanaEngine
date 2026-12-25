#include "plana/rhi/ShaderCompiler.h"

#include <slang-com-ptr.h>
#include <slang.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

#include "ShaderCache.h"
#include "plana/core/ByteIo.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"

namespace plana::rhi {

namespace {

SlangStage ToSlangStage(ShaderStage Stage) noexcept {
    switch (Stage) {
        case ShaderStage::Vertex:
            return SLANG_STAGE_VERTEX;
        case ShaderStage::Fragment:
            return SLANG_STAGE_FRAGMENT;
        case ShaderStage::Compute:
            return SLANG_STAGE_COMPUTE;
    }
    return SLANG_STAGE_NONE;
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
    const u32 FieldCount = StructLayout->getFieldCount();
    for (u32 FieldIndex = 0; FieldIndex < FieldCount; ++FieldIndex) {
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

// Reads the files a compile imports and includes, and notes the text each one had. Asking the disk again after the
// compile would note a newer text when the file was saved meanwhile.
class SourceReader final : public ISlangFileSystem {
public:
    // The compile owns it: Slang's reference counts change nothing.
    SLANG_NO_THROW uint32_t SLANG_MCALL addRef() override {
        return 1;
    }
    SLANG_NO_THROW uint32_t SLANG_MCALL release() override {
        return 1;
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL queryInterface(const SlangUUID& Id, void** OutObject) override {
        *OutObject = castAs(Id);
        return *OutObject != nullptr ? SLANG_OK : SLANG_E_NO_INTERFACE;
    }
    SLANG_NO_THROW void* SLANG_MCALL castAs(const SlangUUID& Id) override {
        const bool Known = Id == ISlangUnknown::getTypeGuid() || Id == ISlangCastable::getTypeGuid() ||
            Id == ISlangFileSystem::getTypeGuid();
        return Known ? static_cast<ISlangFileSystem*>(this) : nullptr;
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL loadFile(const char* Path, ISlangBlob** OutBlob) override {
        const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(platform::Utf8ToPath(Path));
        if (!Bytes) {
            return SLANG_E_NOT_FOUND;
        }
        const std::string_view Text = core::AsText(*Bytes);
        Sources.push_back({.Path = Path, .ContentHash = shader_cache::HashText(Text)});
        // Slang makes no blob without bytes, and an empty shader file means the same as an empty line.
        const std::string_view Content = Text.empty() ? std::string_view{"\n"} : Text;
        *OutBlob = slang_createBlob(Content.data(), Content.size());
        return SLANG_OK;
    }

    [[nodiscard]] const std::vector<shader_cache::SourceFile>& GetSources() const noexcept {
        return Sources;
    }

private:
    std::vector<shader_cache::SourceFile> Sources;
};

core::Json StructFieldsToJson(const std::vector<ReflectedStructField>& Fields) {
    core::Json FieldsJson = core::Json::MakeArray();
    for (const auto& Field : Fields) {
        FieldsJson.PushBack({
            {"name", Field.Name},
            {"offset_bytes", Field.OffsetBytes},
            {"size_bytes", Field.SizeBytes},
        });
    }
    return FieldsJson;
}

void ReadStructField(core::JsonObjectReader& Item, ReflectedStructField& Out) {
    Item.ReadRequired("name", Out.Name);
    Item.ReadRequired("offset_bytes", Out.OffsetBytes);
    Item.ReadRequired("size_bytes", Out.SizeBytes);
}

}  // namespace

core::Json ShaderReflection::ToJson() const {
    core::Json BindingsJson = core::Json::MakeArray();
    for (const auto& Binding : Bindings) {
        BindingsJson.PushBack({
            {"name", Binding.Name},
            {"kind", core::EnumName(Binding.Kind)},
            {"set", Binding.Set},
            {"binding", Binding.Binding},
            {"count", Binding.Count},
            {"element_stride_bytes", Binding.ElementStrideBytes},
            {"element_fields", StructFieldsToJson(Binding.ElementFields)},
        });
    }

    core::Json InputsJson = core::Json::MakeArray();
    for (const auto& Input : VertexInputs) {
        InputsJson.PushBack({
            {"name", Input.Name},
            {"semantic", Input.SemanticName},
            {"semantic_index", Input.SemanticIndex},
            {"location", Input.Location},
            {"scalar_count", Input.ScalarCount},
        });
    }

    return core::Json{
        {"entry_point", EntryPoint},
        {"spirv_entry_point", SpirvEntryPoint},
        {"stage", core::EnumName(Stage)},
        {"push_constant_bytes", PushConstantBytes},
        {"push_constant_fields", StructFieldsToJson(PushConstantFields)},
        {"bindings", BindingsJson},
        {"vertex_inputs", InputsJson},
        {"thread_group_size", {ThreadGroupSize[0], ThreadGroupSize[1], ThreadGroupSize[2]}},
    };
}

core::Result<ShaderReflection> ShaderReflection::FromJson(const core::Json& Json) {
    ShaderReflection Parsed;
    std::vector<u32> GroupSize;
    core::JsonObjectReader Reader(Json, "shader_reflection");
    Reader.ReadRequired("entry_point", Parsed.EntryPoint);
    Reader.ReadRequired("spirv_entry_point", Parsed.SpirvEntryPoint);
    Reader.ReadRequired("stage", Parsed.Stage);
    Reader.ReadRequired("push_constant_bytes", Parsed.PushConstantBytes);
    Reader.ReadArray("push_constant_fields", Parsed.PushConstantFields, ReadStructField);
    Reader.ReadArray("bindings", Parsed.Bindings, [](core::JsonObjectReader& Item, ReflectedBinding& Out) {
        Item.ReadRequired("name", Out.Name);
        Item.ReadRequired("kind", Out.Kind);
        Item.ReadRequired("set", Out.Set);
        Item.ReadRequired("binding", Out.Binding);
        Item.ReadRequired("count", Out.Count);
        Item.ReadRequired("element_stride_bytes", Out.ElementStrideBytes);
        Item.ReadArray("element_fields", Out.ElementFields, ReadStructField);
    });
    Reader.ReadArray("vertex_inputs", Parsed.VertexInputs, [](core::JsonObjectReader& Item, ReflectedVertexInput& Out) {
        Item.ReadRequired("name", Out.Name);
        Item.ReadRequired("semantic", Out.SemanticName);
        Item.ReadRequired("semantic_index", Out.SemanticIndex);
        Item.ReadRequired("location", Out.Location);
        Item.ReadRequired("scalar_count", Out.ScalarCount);
    });
    Reader.ReadRequired("thread_group_size", GroupSize);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (GroupSize.size() != Parsed.ThreadGroupSize.size()) {
        return core::Fail(core::ErrorCode::InvalidData, "shader_reflection.thread_group_size: needs 3 numbers");
    }
    std::ranges::copy(GroupSize, Parsed.ThreadGroupSize.begin());
    return Parsed;
}

struct ShaderCompiler::ImplState {
    Slang::ComPtr<slang::IGlobalSession> GlobalSession;
    std::string BuildTag;
    std::filesystem::path CacheDirectory;
    bool Initialized = false;
    u64 CompiledCount = 0;
    u64 CacheHitCount = 0;
    bool CacheWriteFailed = false;
    u64 FailedCount = 0;
};

ShaderCompiler::ShaderCompiler()
    : Impl(std::make_unique<ImplState>()) {}

ShaderCompiler::~ShaderCompiler() {
    Shutdown();
}

core::Result<void> ShaderCompiler::Initialize(const ShaderCompilerConfig& Config) {
    if (Impl->Initialized) {
        return {};
    }
    Impl->CacheDirectory = Config.CacheDirectory;

    SlangGlobalSessionDesc GlobalDescription{};
    GlobalDescription.structureSize = sizeof(SlangGlobalSessionDesc);
    GlobalDescription.apiVersion = SLANG_API_VERSION;

    const SlangResult Result = slang::createGlobalSession(&GlobalDescription, Impl->GlobalSession.writeRef());
    if (SLANG_FAILED(Result) || Impl->GlobalSession == nullptr) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            std::format("slang::createGlobalSession failed (0x{:08X})", static_cast<u32>(Result))
        );
    }

    const char* Tag = Impl->GlobalSession->getBuildTagString();
    Impl->BuildTag = (Tag != nullptr) ? Tag : "unknown";
    Impl->Initialized = true;
    PLANA_LOG_INFO("Initialized Slang compiler (version={})", Impl->BuildTag);
    return {};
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

namespace {

[[nodiscard]] bool ReadShaderSourceFile(
    const ShaderCompileRequest& Request,
    std::string& SourceText,
    std::vector<std::string>& SearchPaths,
    std::string& Diagnostics
) {
    std::ifstream File(Request.SourcePath, std::ios::binary);
    if (!File.is_open()) {
        Diagnostics = "Failed to open shader source file: " + Request.SourcePath;
        PLANA_LOG_ERROR("{}", Diagnostics);
        return false;
    }
    std::ostringstream Stream;
    Stream << File.rdbuf();
    SourceText = Stream.str();

    const std::filesystem::path ParentDirectory = std::filesystem::path(Request.SourcePath).parent_path();
    if (!ParentDirectory.empty()) {
        SearchPaths.push_back(ParentDirectory.string());
    }
    return true;
}

[[nodiscard]] Slang::ComPtr<slang::ISession> CreateSpirvSession(
    slang::IGlobalSession& GlobalSession,
    const std::vector<std::string>& SearchPaths,
    ISlangFileSystem& Files
) {
    std::vector<const char*> RawSearchPaths;
    RawSearchPaths.reserve(SearchPaths.size());
    for (const std::string& PathString : SearchPaths) {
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
    Target.profile = GlobalSession.findProfile("spirv_1_5");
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
    SessionDesc.fileSystem = &Files;

    Slang::ComPtr<slang::ISession> Session;
    if (SLANG_FAILED(GlobalSession.createSession(SessionDesc, Session.writeRef()))) {
        return nullptr;
    }
    return Session;
}

[[nodiscard]] Slang::ComPtr<slang::IComponentType> LoadAndLinkProgram(
    slang::ISession& Session,
    const ShaderCompileRequest& Request,
    const std::string& VirtualPath,
    const std::string& SourceText,
    std::string& Diagnostics
) {
    Slang::ComPtr<slang::IBlob> DiagnosticsBlob;
    slang::IModule* const Module = Session.loadModuleFromSourceString(
        Request.ModuleName.c_str(),
        VirtualPath.c_str(),
        SourceText.c_str(),
        DiagnosticsBlob.writeRef()
    );
    AppendBlobText(DiagnosticsBlob.get(), Diagnostics);
    if (Module == nullptr) {
        PLANA_LOG_ERROR("Slang module load failed ({}): {}", Request.ModuleName, Diagnostics);
        return nullptr;
    }

    DiagnosticsBlob = nullptr;
    Slang::ComPtr<slang::IEntryPoint> EntryPoint;
    const SlangResult EntryPointResult = Module->findAndCheckEntryPoint(
        Request.EntryPoint.c_str(),
        ToSlangStage(Request.Stage),
        EntryPoint.writeRef(),
        DiagnosticsBlob.writeRef()
    );
    AppendBlobText(DiagnosticsBlob.get(), Diagnostics);
    if (SLANG_FAILED(EntryPointResult) || EntryPoint == nullptr) {
        PLANA_LOG_ERROR(
            "Slang entry point '{}' not found in '{}': {}",
            Request.EntryPoint,
            Request.ModuleName,
            Diagnostics
        );
        return nullptr;
    }

    const std::array<slang::IComponentType*, 2> Components = {Module, EntryPoint.get()};
    DiagnosticsBlob = nullptr;
    Slang::ComPtr<slang::IComponentType> Composite;
    const SlangResult ComponentResult = Session.createCompositeComponentType(
        Components.data(),
        static_cast<SlangInt>(Components.size()),
        Composite.writeRef(),
        DiagnosticsBlob.writeRef()
    );
    AppendBlobText(DiagnosticsBlob.get(), Diagnostics);
    if (SLANG_FAILED(ComponentResult) || Composite == nullptr) {
        return nullptr;
    }

    DiagnosticsBlob = nullptr;
    Slang::ComPtr<slang::IComponentType> LinkedProgram;
    const SlangResult LinkResult = Composite->link(LinkedProgram.writeRef(), DiagnosticsBlob.writeRef());
    AppendBlobText(DiagnosticsBlob.get(), Diagnostics);
    if (SLANG_FAILED(LinkResult) || LinkedProgram == nullptr) {
        PLANA_LOG_ERROR("Slang link failed ({}): {}", Request.ModuleName, Diagnostics);
        return nullptr;
    }
    return LinkedProgram;
}

[[nodiscard]] bool ExtractSpirv(
    slang::IComponentType& LinkedProgram,
    const ShaderCompileRequest& Request,
    CompiledShaderBlob& Result
) {
    Slang::ComPtr<slang::IBlob> DiagnosticsBlob;
    Slang::ComPtr<slang::IBlob> SpirvBlob;
    const SlangResult CodeResult =
        LinkedProgram.getEntryPointCode(0, 0, SpirvBlob.writeRef(), DiagnosticsBlob.writeRef());
    AppendBlobText(DiagnosticsBlob.get(), Result.Diagnostics);
    if (SLANG_FAILED(CodeResult) || SpirvBlob == nullptr || SpirvBlob->getBufferSize() == 0 ||
        (SpirvBlob->getBufferSize() % sizeof(u32)) != 0) {
        PLANA_LOG_ERROR("Slang SPIR-V codegen failed ({}): {}", Request.ModuleName, Result.Diagnostics);
        return false;
    }

    const usize WordCount = SpirvBlob->getBufferSize() / sizeof(u32);
    Result.SpirvWords.resize(WordCount);
    std::memcpy(Result.SpirvWords.data(), SpirvBlob->getBufferPointer(), SpirvBlob->getBufferSize());

    const std::string ParsedEntryName = ExtractSpirvOpEntryPointName(Result.SpirvWords);
    Result.Reflection.SpirvEntryPoint = ParsedEntryName.empty() ? Request.EntryPoint : ParsedEntryName;
    return true;
}

void CollectVertexInput(slang::VariableLayoutReflection* Var, usize BaseLocation, ShaderReflection& Reflection) {
    const slang::ParameterCategory Cat = Var->getCategory();
    if (Cat != slang::ParameterCategory::VaryingInput) {
        return;
    }
    slang::TypeReflection* TypeRef = Var->getType();
    u32 Scalars = 1;
    if (TypeRef != nullptr && TypeRef->getKind() == slang::TypeReflection::Kind::Vector) {
        Scalars = static_cast<u32>(TypeRef->getElementCount());
    }
    Reflection.VertexInputs.push_back(
        ReflectedVertexInput{
            .Name = Var->getName() != nullptr ? Var->getName() : "",
            .SemanticName = Var->getSemanticName() != nullptr ? Var->getSemanticName() : "",
            .SemanticIndex = static_cast<u32>(Var->getSemanticIndex()),
            .Location = static_cast<u32>(BaseLocation + Var->getOffset(SLANG_PARAMETER_CATEGORY_VARYING_INPUT)),
            .ScalarCount = Scalars,
        }
    );
}

void CollectVertexInputs(slang::VariableLayoutReflection* EntryPointParam, ShaderReflection& Reflection) {
    slang::TypeLayoutReflection* EntryPointType = EntryPointParam->getTypeLayout();
    if (EntryPointType == nullptr || EntryPointType->getKind() != slang::TypeReflection::Kind::Struct) {
        CollectVertexInput(EntryPointParam, 0, Reflection);
        return;
    }
    const usize BaseLocation = EntryPointParam->getOffset(SLANG_PARAMETER_CATEGORY_VARYING_INPUT);
    const u32 StructFields = EntryPointType->getFieldCount();
    for (u32 FIndex = 0; FIndex < StructFields; ++FIndex) {
        slang::VariableLayoutReflection* Field = EntryPointType->getFieldByIndex(FIndex);
        if (Field != nullptr) {
            CollectVertexInput(Field, BaseLocation, Reflection);
        }
    }
}

void ReflectProgramLayout(
    slang::IComponentType& LinkedProgram,
    const ShaderCompileRequest& Request,
    CompiledShaderBlob& Result
) {
    Slang::ComPtr<slang::IBlob> DiagnosticsBlob;
    slang::ProgramLayout* Layout = LinkedProgram.getLayout(0, DiagnosticsBlob.writeRef());
    AppendBlobText(DiagnosticsBlob.get(), Result.Diagnostics);
    if (Layout == nullptr) {
        return;
    }
    const u32 GlobalParamCount = Layout->getParameterCount();
    for (u32 Index = 0; Index < GlobalParamCount; ++Index) {
        ExtractParameterReflection(Layout->getParameterByIndex(Index), Result.Reflection);
    }

    slang::EntryPointReflection* EntryPointLayout =
        Layout->getEntryPointCount() > 0 ? Layout->getEntryPointByIndex(0) : nullptr;
    if (EntryPointLayout == nullptr) {
        return;
    }
    if (Request.Stage == ShaderStage::Compute) {
        std::array<SlangUInt, 3> GroupDimensions{1, 1, 1};
        EntryPointLayout->getComputeThreadGroupSize(3, GroupDimensions.data());
        Result.Reflection.ThreadGroupSize = {
            static_cast<u32>(GroupDimensions[0]),
            static_cast<u32>(GroupDimensions[1]),
            static_cast<u32>(GroupDimensions[2]),
        };
    }
    const u32 EntryPointParamCount = EntryPointLayout->getParameterCount();
    for (u32 Index = 0; Index < EntryPointParamCount; ++Index) {
        slang::VariableLayoutReflection* EntryPointParam = EntryPointLayout->getParameterByIndex(Index);
        if (EntryPointParam == nullptr) {
            continue;
        }
        ExtractParameterReflection(EntryPointParam, Result.Reflection);
        if (Request.Stage == ShaderStage::Vertex) {
            CollectVertexInputs(EntryPointParam, Result.Reflection);
        }
    }
}

}  // namespace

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
    if (SourceText.empty() && !Request.SourcePath.empty() &&
        !ReadShaderSourceFile(Request, SourceText, OwnedSearchPaths, Result.Diagnostics)) {
        ++Impl->FailedCount;
        return Result;
    }

    const shader_cache::SourceFile MainSource{.Path = VirtualPath, .ContentHash = shader_cache::HashText(SourceText)};
    std::filesystem::path CachePath;
    if (!Impl->CacheDirectory.empty()) {
        CachePath = shader_cache::EntryPath(Impl->CacheDirectory, Request, Impl->BuildTag);
        if (std::optional<shader_cache::Entry> Cached = shader_cache::Load(CachePath, MainSource)) {
            Result.SpirvWords = std::move(Cached->SpirvWords);
            Result.Reflection = std::move(Cached->Reflection);
            Result.Success = true;
            ++Impl->CacheHitCount;
            return Result;
        }
    }

    SourceReader ImportedFiles;
    Slang::ComPtr<slang::ISession> Session = CreateSpirvSession(*Impl->GlobalSession, OwnedSearchPaths, ImportedFiles);
    if (Session == nullptr) {
        Result.Diagnostics = "Failed to create Slang compilation session";
        ++Impl->FailedCount;
        return Result;
    }
    Slang::ComPtr<slang::IComponentType> LinkedProgram =
        LoadAndLinkProgram(*Session, Request, VirtualPath, SourceText, Result.Diagnostics);
    if (LinkedProgram == nullptr || !ExtractSpirv(*LinkedProgram, Request, Result)) {
        ++Impl->FailedCount;
        return Result;
    }
    ReflectProgramLayout(*LinkedProgram, Request, Result);

    Result.Success = true;
    ++Impl->CompiledCount;
    if (!CachePath.empty()) {
        shader_cache::Entry Entry{
            .Sources = {MainSource},
            .SpirvWords = Result.SpirvWords,
            .Reflection = Result.Reflection,
        };
        const std::vector<shader_cache::SourceFile>& Imported = ImportedFiles.GetSources();
        Entry.Sources.insert(Entry.Sources.end(), Imported.begin(), Imported.end());
        if (const core::Result<void> Stored = shader_cache::Store(CachePath, Entry);
            !Stored && !Impl->CacheWriteFailed) {
            Impl->CacheWriteFailed = true;
            PLANA_LOG_WARN("Could not keep a compiled shader: {}", Stored.error().Message);
        }
    }
    return Result;
}

core::Json ShaderCompiler::Inspect() const {
    return core::Json{
        {"subsystem", "plana::rhi::ShaderCompiler"},
        {"initialized", Impl->Initialized},
        {"slang_build_tag", Impl->BuildTag},
        {"compiled_count", Impl->CompiledCount},
        {"cache_directory", platform::PathToUtf8(Impl->CacheDirectory)},
        {"cache_hit_count", Impl->CacheHitCount},
        {"failed_count", Impl->FailedCount},
    };
}

}  // namespace plana::rhi
