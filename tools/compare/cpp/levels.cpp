// Draws levels of the games as examples/levels.rs does with the Rust engine: compare_levels.py calls both.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/showcase/ShowcaseModule.h"
#include "plana/games/template_3d/Template3dModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/InputFrame.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"

using namespace plana;

namespace {

template <typename Value>
Value Check(core::Result<Value> Result) {
    if (!Result) {
        std::fprintf(stderr, "ERROR %s\n", Result.error().Message.c_str());
        std::exit(1);
    }
    if constexpr (!std::is_void_v<Value>) {
        return std::move(*Result);
    }
}

std::unique_ptr<gameplay::IGameModule> MakeGame(const std::string& Name) {
    if (Name == "showcase") return std::make_unique<games::showcase::ShowcaseModule>();
    if (Name == "third_person_sample") return std::make_unique<games::third_person_sample::ThirdPersonSampleModule>();
    if (Name == "first_person_sample") return std::make_unique<games::first_person_sample::FirstPersonSampleModule>();
    if (Name == "horror_sample") return std::make_unique<games::horror_sample::HorrorSampleModule>();
    if (Name == "template_3d") return std::make_unique<games::template_3d::Template3dModule>();
    return nullptr;
}

std::string Text(const core::Json& Value) {
    const std::string* const Found = Value.AsString();
    return Found != nullptr ? *Found : "";
}

core::DVec3 Vector(const core::Json& Value) {
    return {*Value[usize{0}].AsF64(), *Value[1].AsF64(), *Value[2].AsF64()};
}

struct View {
    core::DVec3 From;
    core::DVec3 To;
    u64 Cuts = 0;
};

// Where a camera that moves through Path is: it goes straight from one place to the next, unless that one is a cut.
View PlaceOnPath(const core::Json& Path, u32 Tick) {
    View Found;
    const core::Json* Last = nullptr;
    for (const core::Json& Place : Path.Elements()) {
        const u32 PlaceTick = *Place["tick"].AsU32();
        const bool IsCut = Place["cut"].AsBool().value_or(false);
        if (PlaceTick > Tick) {
            if (!IsCut) {
                const u32 Start = *(*Last)["tick"].AsU32();
                const f64 Share = static_cast<f64>(Tick - Start) / static_cast<f64>(PlaceTick - Start);
                Found.From += (Vector(Place["from"]) - Found.From) * Share;
                Found.To += (Vector(Place["to"]) - Found.To) * Share;
            }
            break;
        }
        Last = &Place;
        Found = {Vector(Place["from"]), Vector(Place["to"]), Found.Cuts + (IsCut ? 1u : 0u)};
    }
    return Found;
}

// What the player does in this tick.
void Play(runtime::Runtime& Engine, const core::Json& Level, u32 Tick) {
    const auto Pair = [](const core::Json& Value) {
        return Value.IsArray() ? core::Vec2{*Value[usize{0}].AsF32(), *Value[1].AsF32()} : core::Vec2{0.0f, 0.0f};
    };
    for (const core::Json& Act : Level["play"].Elements()) {
        if (Tick >= *Act["first"].AsU32() && Tick < *Act["end"].AsU32()) {
            platform::InputFrame Frame{};
            Frame.InjectedMove = Pair(Act["move"]);
            Frame.LookDelta = Pair(Act["look"]);
            Frame.Injected = true;
            Engine.GetPlatform().InjectInput(Frame);
        }
    }
}

void PlaceCamera(render::RenderScene& Scene, const core::Json& Level, u32 Width, u32 Height, u32 Tick) {
    Scene.Camera.AspectRatio = static_cast<f32>(Width) / static_cast<f32>(Height);
    if (Level["path"].IsArray()) {
        const View Seen = PlaceOnPath(Level["path"], Tick);
        Scene.CameraCutKey += Seen.Cuts << 32u;
        Scene.Camera.WorldOrigin = core::WorldPosition64{Seen.From.x, Seen.From.y, Seen.From.z};
        Scene.Camera.Forward = glm::normalize(core::Vec3(Seen.To - Seen.From));
        Scene.Camera.Up = core::Axis::Up;
    } else if (Level["from"].IsArray() && Level["to"].IsArray()) {
        const core::DVec3 From = Vector(Level["from"]);
        Scene.Camera.WorldOrigin = core::WorldPosition64{From.x, From.y, From.z};
        Scene.Camera.Forward = glm::normalize(core::Vec3(Vector(Level["to"]) - From));
        Scene.Camera.Up = core::Axis::Up;
    }
    if (const auto Degrees = Level["fov_y_deg"].AsF32()) {
        Scene.Camera.Orthographic = false;
        Scene.Camera.FovYRadians = glm::radians(*Degrees);
    }
}

// Leaves out effects, to find out which one makes a difference.
void TurnOffEffects(render::RenderScene& Scene, const core::Json& Level) {
    render::RenderPostProcessSettings& Post = Scene.PostProcess;
    for (const core::Json& Effect : Level["without"].Elements()) {
        const std::string Name = Text(Effect);
        if (Name == "anti_aliasing") Post.AntiAliasing = render::AntiAliasingMode::None;
        if (Name == "reflections") Post.ScreenReflections.Quality = render::ScreenReflectionQuality::Off;
        if (Name == "gi") Post.Gi.Enabled = false;
        if (Name == "occlusion") Post.AmbientOcclusion.Enabled = false;
        if (Name == "ray_traced_shadows") Post.RayTracedShadows = false;
        if (Name == "local_lights") Scene.LocalLights.clear();
        if (Name == "decals") Scene.Decals.clear();
        if (Name == "particles") Scene.ParticleEmitters.clear();
        if (Name == "volumetrics") Scene.Volumetrics.Enabled = false;
        if (Name == "reflection_probes") Scene.ReflectionProbes.clear();
    }
}

// The middle of what each pass took on the graphics card, over all frames that were drawn.
class PassTimes {
public:
    void Add(const render::Renderer& Renderer) {
        std::map<std::string, f64> Frame;
        for (const rhi::GpuPassTiming& Timing : Renderer.GetDevice().GetLastGpuPassTimings()) {
            Frame[Timing.Name] += Timing.DurationMs;
        }
        Frame["(frame)"] = Renderer.GetDevice().GetLastGpuFrameTimeMs();
        for (const auto& [Name, Ms] : Frame) {
            Passes[Name].push_back(Ms);
        }
    }

    void Print() {
        for (auto& [Name, All] : Passes) {
            std::ranges::sort(All);
            std::printf("  pass %s: %.2f ms\n", Name.c_str(), All[All.size() / 2]);
        }
    }

private:
    std::map<std::string, std::vector<f64>> Passes;
};

void Draw(const std::string& Root, const std::string& Name, const core::Json& Level, const std::string& Out) {
    const auto Started = std::chrono::steady_clock::now();
    const std::string GameName = Text(Level["game"]);
    const u32 Width = *Level["width"].AsU32();
    const u32 Height = *Level["height"].AsU32();
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "compare-levels";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = Root + "/content";
    if (!GameName.empty()) {
        Config.GameContentRootDirectory = Root + "/games/" + GameName + "/content";
    }
    Config.EnableHotReload = false;
    Config.InitialScenePath = Text(Level["scene"]);
    Config.SaveDirectory = (std::filesystem::temp_directory_path() / "compare_levels_saves_cpp").string();
    const std::unique_ptr<gameplay::IGameModule> Game = MakeGame(GameName);
    runtime::Runtime Engine;
    Check(Engine.Initialize(Config, Game.get()));
    render::Renderer Renderer;
    Check(Renderer.Initialize({
        .Width = Width,
        .Height = Height,
        .EnableValidation = false,
        .EnableReadback = true,
        .Files = &Engine.GetVfs(),
        .Assets = &Engine.GetAssetManager(),
    }));
    const auto Extract = [&] { return Engine.BuildWorldRenderScene({.CommitMotionHistory = true, .WaitForAssets = true}); };
    PassTimes Times;
    const auto DrawFrames = [&](u32 Tick, u32 FrameCount) {
        render::RenderScene Scene = Extract();
        PlaceCamera(Scene, Level, Width, Height, Tick);
        TurnOffEffects(Scene, Level);
        for (u32 Frame = 0; Frame < FrameCount; ++Frame) {
            Renderer.SetRenderScene(Scene);
            Check(Renderer.RenderFrame(true));
            Times.Add(Renderer);
        }
    };
    const auto Save = [&](const std::string& Picture) {
        render::ImageRgba8 Image;
        if (!Renderer.ReadLastFrameImage(Image) || !render::SavePng(Out + "/" + Picture + ".png", Image, "")) {
            std::fprintf(stderr, "ERROR no picture of '%s'\n", Name.c_str());
            std::exit(1);
        }
    };
    // Each tick is drawn, as particles and accumulated light go on from frame to frame.
    const u32 Ticks = Level["ticks"].AsU32().value_or(0);
    const u32 SaveEvery = Level["save_every"].AsU32().value_or(~0u);
    for (u32 Tick = 0; Tick < Ticks; ++Tick) {
        DrawFrames(Tick, 1);
        if (Tick % SaveEvery == SaveEvery - 1) {
            char Number[8];
            std::snprintf(Number, sizeof(Number), "_%04u", Tick);
            Save(Name + Number);
        }
        Play(Engine, Level, Tick);
        (void)Engine.StepFrames(1);
    }
    // The first one has things that moved since the frame before.
    (void)Extract();
    DrawFrames(Ticks, *Level["frames"].AsU32());
    if (Level["settled"].AsBool().value_or(false)) {
        const auto Settling = std::chrono::steady_clock::now();
        Check(Renderer.RenderUntilSettled());
        Check(Renderer.RenderFrame(true));
        const std::chrono::duration<double> Took = std::chrono::steady_clock::now() - Settling;
        std::printf("  settled in %.1f s\n", Took.count());
    }
    Save(Name);
    Times.Print();
    Renderer.Shutdown();
    Engine.Shutdown();
    const std::chrono::duration<double> Took = std::chrono::steady_clock::now() - Started;
    std::printf("%s: %.1f s\n", Name.c_str(), Took.count());
}

}  // namespace

// levels <checkout> <levels.json> <folder for the pictures>
int main(int Count, char** Arguments) {
    if (Count != 4) {
        return 2;
    }
    std::ostringstream Levels;
    Levels << std::ifstream(Arguments[2]).rdbuf();
    const core::Json All = Check(core::Json::Parse(Levels.str()));
    for (const auto& [Name, Level] : All.Members()) {
        Draw(Arguments[1], Name, Level, Arguments[3]);
    }
    return 0;
}
