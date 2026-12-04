#include "plana/agent/AgentAuth.h"

#include <array>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <system_error>

namespace plana::agent {

namespace {

std::string GetEnvironmentVar(std::string_view Name) {
    const std::string NameString(Name);
#if defined(_WIN32)
    char* Buffer = nullptr;
    usize Length = 0;
    if (_dupenv_s(&Buffer, &Length, NameString.c_str()) == 0 && Buffer != nullptr) {
        std::string Result(Buffer);
        std::free(Buffer);
        return Result;
    }
    return {};
#else
    const char* Value = std::getenv(NameString.c_str());
    return Value != nullptr ? std::string(Value) : std::string{};
#endif
}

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
    if (std::string Override = GetEnvironmentVar(AgentTokenDirectoryEnvironmentVar); !Override.empty()) {
        return {Override};
    }
#if defined(_WIN32)
    if (std::string LocalAppData = GetEnvironmentVar("LOCALAPPDATA"); !LocalAppData.empty()) {
        return std::filesystem::path(LocalAppData) / "PlanaEngine" / "agent";
    }
#else
    if (std::string RuntimeDirectory = GetEnvironmentVar("XDG_RUNTIME_DIR"); !RuntimeDirectory.empty()) {
        return std::filesystem::path(RuntimeDirectory) / "plana" / "agent";
    }
    if (std::string Home = GetEnvironmentVar("HOME"); !Home.empty()) {
        return std::filesystem::path(Home) / ".local" / "state" / "plana" / "agent";
    }
#endif
    std::error_code Ec;
    return std::filesystem::temp_directory_path(Ec) / "plana_agent";
}

std::filesystem::path GetAgentTokenFilePath(const std::filesystem::path& Directory, u16 Port) {
    return Directory / (std::to_string(Port) + ".token");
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
    for (int Word = 0; Word < 8; ++Word) {
        u32 Bits = Device();
        for (int Nibble = 0; Nibble < 8; ++Nibble) {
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
        Diff |=
            static_cast<u32>(static_cast<unsigned char>(Expected[Index]) ^ static_cast<unsigned char>(Provided[Index]));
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
    if (std::string FromEnvironment = TrimWhitespace(GetEnvironmentVar(AgentTokenEnvironmentVar));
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
