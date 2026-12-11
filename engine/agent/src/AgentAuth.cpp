#include "plana/agent/AgentAuth.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/platform/Process.h"

namespace plana::agent {

namespace {

std::string TrimWhitespace(const std::string& Text) {
    const usize First = Text.find_first_not_of(" \t\r\n");
    if (First == std::string::npos) {
        return {};
    }
    const usize Last = Text.find_last_not_of(" \t\r\n");
    return Text.substr(First, Last - First + 1);
}

}  // namespace

std::filesystem::path GetDefaultAgentTokenDirectory() {
    if (std::string Override = platform::ReadEnvironmentVariable(AgentTokenDirectoryEnvironmentVar);
        !Override.empty()) {
        return {Override};
    }
#if defined(_WIN32)
    if (std::string LocalAppData = platform::ReadEnvironmentVariable("LOCALAPPDATA"); !LocalAppData.empty()) {
        return std::filesystem::path(LocalAppData) / "PlanaEngine" / "agent";
    }
#else
    if (std::string RuntimeDirectory = platform::ReadEnvironmentVariable("XDG_RUNTIME_DIR");
        !RuntimeDirectory.empty()) {
        return std::filesystem::path(RuntimeDirectory) / "plana" / "agent";
    }
    if (std::string Home = platform::ReadEnvironmentVariable("HOME"); !Home.empty()) {
        return std::filesystem::path(Home) / ".local" / "state" / "plana" / "agent";
    }
#endif
    std::error_code Ec;
    return std::filesystem::temp_directory_path(Ec) / "plana_agent";
}

std::filesystem::path GetAgentTokenFilePath(const std::filesystem::path& Directory, u16 Port) {
    return Directory / (std::to_string(Port) + ".token");
}

std::vector<u16> ListAnnouncedAgentPorts(const std::filesystem::path& Directory) {
    std::vector<std::pair<std::filesystem::file_time_type, u16>> Found;
    std::error_code Ec;
    for (const std::filesystem::directory_entry& Entry : std::filesystem::directory_iterator(Directory, Ec)) {
        const std::filesystem::path& FilePath = Entry.path();
        if (FilePath.extension() != ".token") {
            continue;
        }
        const std::string Stem = FilePath.stem().string();
        u16 Port = 0;
        const std::from_chars_result Parsed = std::from_chars(Stem.data(), Stem.data() + Stem.size(), Port);
        if (Parsed.ec != std::errc{} || Parsed.ptr != Stem.data() + Stem.size() || Port == 0) {
            continue;
        }
        std::error_code TimeError;
        const std::filesystem::file_time_type WriteTime = Entry.last_write_time(TimeError);
        if (!TimeError) {
            Found.emplace_back(WriteTime, Port);
        }
    }
    std::ranges::sort(Found, std::ranges::greater{});
    std::vector<u16> Ports;
    Ports.reserve(Found.size());
    for (const auto& [WriteTime, Port] : Found) {
        Ports.push_back(Port);
    }
    return Ports;
}

std::string GenerateAgentAuthToken() {
    static constexpr std::array<char, 16> HexDigits = {
        '0',
        '1',
        '2',
        '3',
        '4',
        '5',
        '6',
        '7',
        '8',
        '9',
        'a',
        'b',
        'c',
        'd',
        'e',
        'f',
    };
    std::random_device Device;
    std::string Token;
    Token.reserve(64);
    for (i32 Word = 0; Word < 8; ++Word) {
        u32 Bits = Device();
        for (i32 Nibble = 0; Nibble < 8; ++Nibble) {
            Token.push_back(HexDigits[Bits & 0xFu]);
            Bits >>= 4u;
        }
    }
    return Token;
}

bool AgentTokensEqual(std::string_view Expected, std::string_view Provided) noexcept {
    if (Expected.empty() || Expected.size() != Provided.size()) {
        return false;
    }
    u32 Diff = 0;
    for (usize Index = 0; Index < Expected.size(); ++Index) {
        Diff |= static_cast<u32>(static_cast<u8>(Expected[Index]) ^ static_cast<u8>(Provided[Index]));
    }
    return Diff == 0u;
}

bool WriteAgentTokenFile(const std::filesystem::path& FilePath, std::string_view Token) {
    std::error_code Ec;
    std::filesystem::create_directories(FilePath.parent_path(), Ec);
    // Remove first so a stale file from a crashed instance on the same port never keeps wider permissions.
    std::filesystem::remove(FilePath, Ec);
    {
        std::ofstream Out(FilePath, std::ios::binary | std::ios::trunc);
        if (!Out) {
            return false;
        }
        // Restrict before the secret is written so the token is never readable by other accounts.
        std::filesystem::permissions(
            FilePath,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
            std::filesystem::perm_options::replace,
            Ec
        );
        Out.write(Token.data(), static_cast<std::streamsize>(Token.size()));
        if (!Out) {
            return false;
        }
    }
    return true;
}

std::string ReadAgentTokenFile(const std::filesystem::path& FilePath) {
    std::ifstream In(FilePath, std::ios::binary);
    if (!In) {
        return {};
    }
    std::string Text{std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
    return TrimWhitespace(Text);
}

std::string ResolveClientAgentToken(
    std::string_view ExplicitToken,
    const std::filesystem::path& TokenDirectory,
    u16 Port
) {
    if (!ExplicitToken.empty()) {
        return std::string(ExplicitToken);
    }
    if (std::string FromEnvironment = TrimWhitespace(platform::ReadEnvironmentVariable(AgentTokenEnvironmentVar));
        !FromEnvironment.empty()) {
        return FromEnvironment;
    }
    const std::filesystem::path Directory = TokenDirectory.empty() ? GetDefaultAgentTokenDirectory() : TokenDirectory;
    return ReadAgentTokenFile(GetAgentTokenFilePath(Directory, Port));
}

bool LooksLikeHttpRequest(std::string_view Buffer) noexcept {
    while (!Buffer.empty() && (Buffer.front() == '\r' || Buffer.front() == '\n')) {
        Buffer.remove_prefix(1);
    }
    static constexpr std::array<std::string_view, 9> Methods = {
        "GET ",
        "POST ",
        "PUT ",
        "HEAD ",
        "DELETE ",
        "OPTIONS ",
        "PATCH ",
        "CONNECT ",
        "TRACE ",
    };
    for (const std::string_view Method : Methods) {
        if (Buffer.starts_with(Method)) {
            return true;
        }
    }
    return false;
}

}  // namespace plana::agent
