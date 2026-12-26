#define _CRT_SECURE_NO_WARNINGS
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"

using namespace plana;
using C = std::chrono::steady_clock;
namespace fs = std::filesystem;
static double Ms(C::time_point A) {
    return std::chrono::duration<double, std::milli>(C::now() - A).count();
}
static std::string Read(const fs::path& P) {
    std::ifstream I(P, std::ios::binary);
    std::stringstream B;
    B << I.rdbuf();
    return B.str();
}
static void Write(const fs::path& P, const std::string& T) {
    std::ofstream(P, std::ios::binary | std::ios::trunc) << T;
}

TEST_CASE("zz reload", "[.zz]") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const fs::path Repo = fs::path(PLANA_TEST_CONTENT_DIR).lexically_normal().parent_path();
    std::printf("ZZ repo %s\n", Repo.string().c_str());
    const fs::path Temp = fs::temp_directory_path() / "plana_zz_reload";
    fs::remove_all(Temp);
    fs::create_directories(Temp);
    const fs::path Shaders = Temp / "shaders", Game = Temp / "game";
    fs::copy(Repo / "engine/render/shaders", Shaders, fs::copy_options::recursive);
    fs::create_directories(Game / "scenes");
    fs::create_directories(Game / "decals");
    fs::create_directories(Game / "materials");
    const char* SceneName = std::getenv("ZZ_SCENE");
    const fs::path Scene = Game / "scenes/zz.scene.json";
    fs::copy_file(Repo / (SceneName ? SceneName : "content/scenes/default_sandbox.scene.json"), Scene);

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "zz";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.Window.Width = 640;
    Config.Window.Height = 360;
    Config.ContentRootDirectory = PLANA_TEST_CONTENT_DIR;
    Config.GameContentRootDirectory = Game.string();
    Config.InitialScenePath = "game://scenes/zz.scene.json";
    Config.EnableHotReload = true;
    Config.EnableShaderHotReload = true;
    Config.EnableAssetRecook = true;
    Config.ShaderSearchDirectory = Shaders.string();
    if (const char* Poll = std::getenv("ZZ_POLL")) {
        Config.HotReloadPollIntervalMs = static_cast<u32>(std::atoi(Poll));
    }
    for (int Start = 0; Start < 2; ++Start) {
        runtime::Runtime E;
        auto T = C::now();
        REQUIRE(E.Initialize(Config));
        REQUIRE(E.StepFrame());
        std::printf("ZZ start_%s %.0f\n", Start == 0 ? "first" : "again", Ms(T));
        E.Shutdown();
    }
    runtime::Runtime E;
    REQUIRE(E.Initialize(Config));
    for (int I = 0; I < 30; ++I) {
        REQUIRE(E.StepFrame());
    }
    {
        auto T = C::now();
        for (int I = 0; I < 100; ++I) {
            (void)E.StepFrame();
        }
        std::printf("ZZ frame %.2f\n", Ms(T) / 100);
    }

    const auto Case = [&](const char* Name, const std::function<void(int)>& Edit, const std::function<u64()>& Count) {
        std::vector<double> Total, Stall;
        for (int I = 0; I < 5; ++I) {
            const auto Settle = C::now();
            while (Ms(Settle) < 1200 + 37 * I) {
                REQUIRE(E.StepFrame());
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const u64 Before = Count();
            Edit(I);
            const auto T = C::now();
            double Longest = 0;
            while (Count() == Before && Ms(T) < 40000) {
                const auto F = C::now();
                REQUIRE(E.StepFrame());
                Longest = std::max(Longest, Ms(F));
                if (Count() == Before) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            }
            Total.push_back(Ms(T));
            Stall.push_back(Longest);
        }
        std::printf("ZZ %s first %.1f", Name, Total.front());
        std::ranges::sort(Total);
        std::ranges::sort(Stall);
        std::printf(" min %.1f median %.1f max %.1f stall_median %.1f\n", Total[0], Total[2], Total[4], Stall[2]);
    };
    const auto Events = [&] {
        return E.GetStats().HotReloadEventsApplied;
    };
    const auto ShaderCount = [&] {
        return E.GetStats().ShaderHotReloadsApplied;
    };
    core::Json SceneJson = *core::Json::Parse(Read(Scene));
    Case(
        "scene_json",
        [&](int I) {
            SceneJson["scene_name"] = "zz" + std::to_string(I);
            Write(Scene, core::ToCompactJsonText(SceneJson));
        },
        Events
    );
    const std::string Png = Read(Repo / "content/decals/painted_arrow.png"),
                      Png2 = Read(Repo / "content/decals/grime_stain.png");
    Case(
        "texture",
        [&](int I) {
            Write(Game / "decals/zz.png", I % 2 ? Png : Png2);
        },
        [&]() -> u64 {
            return E.Inspect()["hot_reload"]["asset_cooking"]["cooked"].AsU64().value_or(0);
        }
    );
    const auto Shader = [&](const char* File, const char* From, const std::string& To) {
        return [=, &Shaders, Text = Read(Shaders / File)](int I) {
            std::string New = Text;
            const auto At = New.find(From);
            REQUIRE(At != std::string::npos);
            std::string With = To;
            With.replace(
                With.find('@'),
                1,
                std::to_string(I + static_cast<int>(C::now().time_since_epoch().count() % 100000))
            );
            New.replace(At, std::string(From).size(), With);
            Write(Shaders / File, New);
        };
    };
    Case(
        "shader_ToneMap",
        Shader("ToneMap.slang", "return float4(Srgb, 1.0);", "return float4(Srgb * (1.0 + 1e-9 * @.0), 1.0);"),
        ShaderCount
    );
    Case(
        "shader_PbrCommon_comment",
        Shader("PbrCommon.slang", "module PbrCommon;", "module PbrCommon; // @"),
        ShaderCount
    );
    E.Shutdown();
    fs::remove_all(Temp);
}

#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"

template <typename Module>
static void TimeSwap(const char* Name, const char* Scene) {
    Module Game;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "zz";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.Window.Width = 640;
    Config.Window.Height = 360;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = Scene;
    Config.EnableHotReload = true;
    runtime::Runtime E;
    auto T = C::now();
    REQUIRE(E.Initialize(Config, &Game));
    REQUIRE(E.StepFrame());
    std::printf("ZZ swap_%s start %.0f\n", Name, Ms(T));
    for (int I = 0; I < 10; ++I) {
        REQUIRE(E.StepFrame());
    }
    for (int I = 0; I < 4; ++I) {
        T = C::now();
        REQUIRE(E.RebuildWorld());
        const double Swap = Ms(T);
        T = C::now();
        REQUIRE(E.StepFrame());
        const double First = Ms(T);
        T = C::now();
        REQUIRE(E.StepFrame());
        std::printf("ZZ swap_%s swap %.1f first_frame %.1f next_frame %.1f\n", Name, Swap, First, Ms(T));
    }
    E.Shutdown();
}

TEST_CASE("zz swap", "[.zz]") {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    TimeSwap<games::third_person_sample::ThirdPersonSampleModule>(
        "third_person",
        "game://scenes/third_person_sample.scene.json"
    );
    TimeSwap<games::horror_sample::HorrorSampleModule>("horror", "game://scenes/horror_sample.scene.json");
}
