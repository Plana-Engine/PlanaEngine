#include "plana/platform/SharedLibrary.h"

#include <format>
#include <utility>

#include "plana/platform/FileUtility.h"

#if defined(_WIN32)
#include <Windows.h>
#else
#include <dlfcn.h>
#endif

namespace plana::platform {

SharedLibrary::SharedLibrary(SharedLibrary&& Other) noexcept
    : Handle(std::exchange(Other.Handle, nullptr)) {}

#if defined(_WIN32)

core::Result<SharedLibrary> SharedLibrary::Load(const std::filesystem::path& Path) {
    // By default Windows shows a message box about a broken DLL and waits for a click; the caller gets the error
    // instead.
    DWORD PreviousMode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS, &PreviousMode);
    HMODULE Module = LoadLibraryW(Path.c_str());
    const DWORD Error = GetLastError();
    SetThreadErrorMode(PreviousMode, nullptr);
    if (Module == nullptr) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}' did not load (error {})", PathToUtf8(Path), Error)
        );
    }
    return SharedLibrary(Module);
}

SharedLibrary::~SharedLibrary() {
    if (Handle != nullptr) {
        FreeLibrary(static_cast<HMODULE>(Handle));
    }
}

void* SharedLibrary::FindFunction(const char* Name) const noexcept {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(Handle), Name));
}

#else

core::Result<SharedLibrary> SharedLibrary::Load(const std::filesystem::path& Path) {
    void* Module = dlopen(Path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (Module == nullptr) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' did not load: {}", PathToUtf8(Path), dlerror()));
    }
    return SharedLibrary(Module);
}

SharedLibrary::~SharedLibrary() {
    if (Handle != nullptr) {
        dlclose(Handle);
    }
}

void* SharedLibrary::FindFunction(const char* Name) const noexcept {
    return dlsym(Handle, Name);
}

#endif

}  // namespace plana::platform
