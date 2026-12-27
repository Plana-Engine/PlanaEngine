// The C++ mixer as a program that tools/compare/examples/audio.rs can be compared with: a script of commands in, the
// mixed samples and the state of the streams out. tools/compare/build_cpp.py --audio compiles it.
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "plana/audio/AudioEngine.h"

using namespace plana;

static std::vector<u8> Read(const std::string& Path) {
    std::ifstream File(Path, std::ios::binary);
    return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
}

// <headphone filters> <script> <samples out>
int main(int, char** Arguments) {
    audio::AudioEngine Engine;
    if (!Engine.Initialize({.HeadphoneFilters = Read(Arguments[1])})) {
        return 1;
    }
    std::map<int, audio::AudioStreamHandle> Streams;
    std::ifstream Script(Arguments[2]);
    std::ofstream Out(Arguments[3], std::ios::binary);
    std::string Command;
    while (Script >> Command) {
        int Id = 0;
        f32 Value = 0.0f;
        if (Command == "mix") {
            Script >> Id;
            std::vector<f32> Samples(static_cast<usize>(Id) * 2u);
            Engine.MixFrames(static_cast<u32>(Id), Samples);
            Out.write(reinterpret_cast<const char*>(Samples.data()), static_cast<std::streamsize>(Samples.size() * 4u));
            for (const auto& [Name, Stream] : Streams) {
                std::cout << Name << ' ' << Engine.GetStreamCursorFrames(Stream) << ' '
                          << Engine.GetStreamLengthFrames(Stream) << ' ' << Engine.IsAtEnd(Stream) << '\n';
            }
            std::cout << "clock " << Engine.GetClockFrames() << '\n';
        } else if (Command == "open") {
            std::string Path;
            int Category = 0;
            Script >> Id >> Category >> Path;
            const auto Opened = Engine.OpenStreamFromMemory(Read(Path), static_cast<audio::SoundCategory>(Category), Path);
            if (!Opened) {
                std::cerr << Opened.error().Message << '\n';
                return 1;
            }
            Streams[Id] = *Opened;
        } else if (Command == "category") {
            Script >> Id >> Value;
            Engine.SetCategoryGain(static_cast<audio::SoundCategory>(Id), Value);
        } else if (Command == "master") {
            Script >> Value;
            Engine.SetMasterGain(Value);
        } else if (Command == "headphones") {
            Script >> Id;
            Engine.SetHeadphones(Id != 0);
        } else if (Command == "reverb") {
            f32 WetGain = 0.0f;
            Script >> Value >> WetGain;
            Engine.SetEffectsReverb(Value, WetGain);
        } else {
            Script >> Id;
            const audio::AudioStreamHandle Stream = Streams.at(Id);
            u64 Frames = 0;
            if (Command == "play") {
                Script >> Frames;
                Engine.Play(Stream, Frames);
            } else if (Command == "pause") {
                Engine.Pause(Stream);
            } else if (Command == "seek") {
                Script >> Frames;
                Engine.SeekToFrame(Stream, Frames);
            } else if (Command == "set") {
                audio::SpatialMix Mix;
                Script >> Mix.Gain >> Mix.Direction.x >> Mix.Direction.y >> Mix.Direction.z;
                Engine.SetStreamMix(Stream, Mix);
            } else if (Command == "low_pass") {
                Script >> Value;
                Engine.SetStreamLowPass(Stream, Value);
            } else if (Command == "effects") {
                Engine.SetStreamThroughEffects(Stream);
            } else if (Command == "loop") {
                Engine.SetStreamLooping(Stream, true);
            } else if (Command == "close") {
                Engine.CloseStream(Stream);
                Streams.erase(Id);
            } else {
                std::cerr << "unknown command " << Command << '\n';
                return 1;
            }
        }
    }
    return 0;
}
