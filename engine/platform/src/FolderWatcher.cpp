#include "plana/platform/FolderWatcher.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <map>
#include <optional>
#include <system_error>
#include <utility>

#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/platform/FileUtility.h"

#if defined(_WIN32)
#include <Windows.h>

#include <array>
#include <cstddef>
#include <string_view>
#else
#include <sys/inotify.h>
#include <unistd.h>

#include <array>
#include <cstring>
#endif

namespace plana::platform {

namespace {

using Clock = std::chrono::steady_clock;

constexpr std::chrono::milliseconds LookIntervalWithoutNotices{500};

[[nodiscard]] bool IsBelow(const std::filesystem::path& File, const std::filesystem::path& Folder) {
    const auto [FolderEnd, FileRest] = std::ranges::mismatch(Folder, File);
    return FolderEnd == Folder.end() && FileRest != File.end();
}

}  // namespace

#if defined(_WIN32)

namespace {

constexpr usize NoticeBytes = usize{64} * 1024u;
// Some programs keep a file open after they saved it.
constexpr std::chrono::seconds LongestWaitForWriter{1};

[[nodiscard]] bool IsOpenForWriting(const std::filesystem::path& File) {
    // Refused while another program holds the file open for writing, because this does not share that.
    const HANDLE Handle = CreateFileW(
        File.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (Handle == INVALID_HANDLE_VALUE) {
        return GetLastError() == ERROR_SHARING_VIOLATION;
    }
    CloseHandle(Handle);
    return false;
}

}  // namespace

struct FolderWatcher::WatchedFolder {
    explicit WatchedFolder(std::filesystem::path InRoot)
        : Root(std::move(InRoot))
        , Directory(CreateFileW(
              Root.c_str(),
              FILE_LIST_DIRECTORY,
              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
              nullptr,
              OPEN_EXISTING,
              FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
              nullptr
          )) {
        Ask();
    }
    WatchedFolder(const WatchedFolder&) = delete;
    WatchedFolder& operator=(const WatchedFolder&) = delete;
    ~WatchedFolder() {
        if (Asked) {
            DWORD Ignored = 0;
            CancelIoEx(Directory, &Request);
            GetOverlappedResult(Directory, &Request, &Ignored, TRUE);
        }
        if (Directory != INVALID_HANDLE_VALUE) {
            CloseHandle(Directory);
        }
    }

    [[nodiscard]] bool IsTold() const noexcept {
        return Asked;
    }

    void TakeInto(FolderChanges& Out) {
        const Clock::time_point Now = Clock::now();
        DWORD Bytes = 0;
        while (Asked && GetOverlappedResult(Directory, &Request, &Bytes, FALSE) != 0) {
            if (Bytes == 0) {
                Out.AnyFile = true;
            } else {
                ReadNotices(Now, Out);
            }
            Ask();
        }
        if (Asked && GetLastError() != ERROR_IO_INCOMPLETE) {
            Asked = false;
            Out.AnyFile = true;
        }
        std::erase_if(Written, [&](const auto& Entry) {
            if (Now - Entry.second < LongestWaitForWriter && IsOpenForWriting(Entry.first)) {
                return false;
            }
            Out.Files.push_back(Entry.first);
            return true;
        });
    }

    std::filesystem::path Root;

private:
    void Ask() {
        Request = {};
        Asked = Directory != INVALID_HANDLE_VALUE &&
            ReadDirectoryChangesW(
                Directory,
                Notices.data(),
                static_cast<DWORD>(sizeof(Notices)),
                TRUE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE |
                    FILE_NOTIFY_CHANGE_SIZE,
                nullptr,
                &Request,
                nullptr
            ) != 0;
    }

    void ReadNotices(Clock::time_point Now, FolderChanges& Out) {
        const auto* Bytes = reinterpret_cast<const std::byte*>(Notices.data());
        for (;;) {
            const auto* Notice = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(Bytes);
            std::filesystem::path Changed =
                Root / std::wstring_view(Notice->FileName, Notice->FileNameLength / sizeof(wchar_t));
            std::error_code Ignored;
            if (!std::filesystem::is_directory(Changed, Ignored)) {
                Written.insert_or_assign(std::move(Changed), Now);
            } else if (Notice->Action != FILE_ACTION_MODIFIED) {
                // A folder moved in brings files that are not named.
                Out.AnyFile = true;
            }
            if (Notice->NextEntryOffset == 0) {
                return;
            }
            Bytes += Notice->NextEntryOffset;
        }
    }

    HANDLE Directory = INVALID_HANDLE_VALUE;
    OVERLAPPED Request{};
    alignas(DWORD) std::array<std::byte, NoticeBytes> Notices{};
    bool Asked = false;
    std::map<std::filesystem::path, Clock::time_point> Written;
};

#else

struct FolderWatcher::WatchedFolder {
    explicit WatchedFolder(std::filesystem::path InRoot)
        : Root(std::move(InRoot))
        , Notifier(inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) {
        Told = Notifier >= 0 && AddFolder(Root);
    }
    WatchedFolder(const WatchedFolder&) = delete;
    WatchedFolder& operator=(const WatchedFolder&) = delete;
    ~WatchedFolder() {
        if (Notifier >= 0) {
            close(Notifier);
        }
    }

    [[nodiscard]] bool IsTold() const noexcept {
        return Told;
    }

    void TakeInto(FolderChanges& Out) {
        alignas(inotify_event) std::array<char, usize{16} * 1024u> Buffer{};
        while (Told) {
            const ssize_t Bytes = read(Notifier, Buffer.data(), Buffer.size());
            if (Bytes <= 0) {
                return;
            }
            for (const char* Next = Buffer.data(); Next < Buffer.data() + Bytes;) {
                inotify_event Event{};
                std::memcpy(&Event, Next, sizeof(Event));
                Read(Event, Event.len > 0 ? Next + sizeof(Event) : "", Out);
                Next += sizeof(Event) + Event.len;
            }
        }
    }

    std::filesystem::path Root;

private:
    // inotify watches one folder, not what is below it.
    [[nodiscard]] bool AddFolder(const std::filesystem::path& Folder) {
        constexpr u32 Events =
            IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_CREATE | IN_ONLYDIR | IN_EXCL_UNLINK;
        const i32 Watch = inotify_add_watch(Notifier, Folder.c_str(), Events);
        if (Watch < 0) {
            return false;
        }
        FolderByWatch.insert_or_assign(Watch, Folder);
        std::error_code Error;
        for (const std::filesystem::directory_entry& Entry : std::filesystem::directory_iterator(Folder, Error)) {
            std::error_code Ignored;
            if (Entry.is_directory(Ignored) && !Entry.is_symlink(Ignored) && !AddFolder(Entry.path())) {
                return false;
            }
        }
        return true;
    }

    void ForgetFolder(const std::filesystem::path& Folder) {
        std::erase_if(FolderByWatch, [&](const auto& Entry) {
            const bool Gone = Entry.second == Folder || IsBelow(Entry.second, Folder);
            if (Gone) {
                inotify_rm_watch(Notifier, Entry.first);
            }
            return Gone;
        });
    }

    void Read(const inotify_event& Event, const char* Name, FolderChanges& Out) {
        if ((Event.mask & IN_Q_OVERFLOW) != 0u) {
            Out.AnyFile = true;
            return;
        }
        const auto Found = FolderByWatch.find(Event.wd);
        if (Found == FolderByWatch.end()) {
            return;
        }
        if ((Event.mask & IN_IGNORED) != 0u) {
            FolderByWatch.erase(Found);
            return;
        }
        std::filesystem::path Changed = Found->second / Name;
        if ((Event.mask & IN_ISDIR) == 0u) {
            // A created file is still being written; its close follows.
            if ((Event.mask & IN_CREATE) == 0u) {
                Out.Files.push_back(std::move(Changed));
            }
            return;
        }
        ForgetFolder(Changed);
        if ((Event.mask & (IN_CREATE | IN_MOVED_TO)) != 0u) {
            // Files may have come with it, or since.
            Told = AddFolder(Changed) || !std::filesystem::exists(Changed);
        }
        Out.AnyFile = true;
    }

    i32 Notifier = -1;
    bool Told = false;
    std::map<i32, std::filesystem::path> FolderByWatch;
};

#endif

FolderWatcher::FolderWatcher() = default;
FolderWatcher::~FolderWatcher() = default;

void FolderWatcher::Watch(const std::filesystem::path& Folder) {
    Folders.push_back(std::make_unique<WatchedFolder>(Folder.lexically_normal()));
    if (!Folders.back()->IsTold()) {
        PLANA_LOG_WARN("The operating system does not tell of changes in '{}'", PathToUtf8(Folder));
    }
}

bool FolderWatcher::IsWatching(const std::filesystem::path& File) const {
    return std::ranges::any_of(Folders, [Normal = File.lexically_normal()](const auto& Folder) {
        return IsBelow(Normal, Folder->Root);
    });
}

void FolderWatcher::Clear() {
    Folders.clear();
}

FolderChanges FolderWatcher::TakeChanges() {
    FolderChanges Changes;
    bool AllTold = true;
    for (const std::unique_ptr<WatchedFolder>& Folder : Folders) {
        Folder->TakeInto(Changes);
        AllTold = AllTold && Folder->IsTold();
    }
    if (const Clock::time_point Now = Clock::now(); !AllTold && Now - LastLook >= LookIntervalWithoutNotices) {
        LastLook = Now;
        Changes.AnyFile = true;
    }
    std::ranges::sort(Changes.Files);
    const auto Repeated = std::ranges::unique(Changes.Files);
    Changes.Files.erase(Repeated.begin(), Repeated.end());
    return Changes;
}

}  // namespace plana::platform
