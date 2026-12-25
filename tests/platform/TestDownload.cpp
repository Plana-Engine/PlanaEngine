#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/Archive.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/HttpDownload.h"
#include "plana/platform/Process.h"
#include "plana/platform/Sha256.h"

using namespace plana;

TEST_CASE("SHA-256 matches the published test vectors", "[platform]") {
    CHECK(platform::Sha256Hex({}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(
        platform::Sha256Hex(core::TextBytes("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) ==
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"
    );
}

TEST_CASE("Only https addresses are downloaded", "[platform]") {
    const test::ScopedTemporaryDirectory Folder("download_http");
    const core::Result<std::string> Text = platform::FetchUrlText("http://127.0.0.1/list.json");
    REQUIRE_FALSE(Text);
    CHECK(Text.error().Message.find("https") != std::string::npos);
    CHECK_FALSE(platform::FetchUrlSize("file:///etc/hosts"));
    CHECK_FALSE(platform::DownloadUrl("ftp://127.0.0.1/a", Folder.Path / "a", {}));
    CHECK_FALSE(std::filesystem::exists(Folder.Path / "a"));
}

TEST_CASE("An archive that cannot be unpacked is named", "[platform]") {
    const test::ScopedTemporaryDirectory Folder("unpack_damaged");
    std::ofstream(Folder.Path / "damaged.tar.gz") << "not an archive";
    const core::Result<void> Unpacked = platform::UnpackArchive(Folder.Path / "damaged.tar.gz", Folder.Path / "out");
    REQUIRE_FALSE(Unpacked);
    CHECK(Unpacked.error().Message.starts_with("cannot unpack damaged.tar.gz"));
}

#if !defined(_WIN32)
TEST_CASE("Running a program to its end gives its last error line or stops it", "[platform][process]") {
    const auto Run = [](std::string Script, const std::stop_token& Stop) {
        return platform::RunToEnd({.ExecutablePath = "/bin/sh", .Arguments = {"-c", std::move(Script)}}, {}, Stop);
    };
    CHECK(Run("echo fine >&2", {}));
    const core::Result<void> Failed = Run("echo first >&2; echo the reason >&2; echo; exit 4", {});
    REQUIRE_FALSE(Failed);
    CHECK(Failed.error().Message == "the reason");
    const core::Result<void> Silent = Run("exit 4", {});
    REQUIRE_FALSE(Silent);
    CHECK(Silent.error().Message == "exit code 4");

    std::stop_source Stop;
    i32 Calls = 0;
    const core::Result<void> Stopped =
        platform::RunToEnd({.ExecutablePath = "/bin/sh", .Arguments = {"-c", "sleep 60"}}, {}, Stop.get_token(), [&] {
            if (++Calls == 3) {
                Stop.request_stop();
            }
        });
    REQUIRE_FALSE(Stopped);
    CHECK(Stopped.error().Code == core::ErrorCode::Cancelled);
}
#endif
