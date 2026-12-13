// The tuning domains (the world's tuning resources) and the one way their values change while the engine runs.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <thread>

#include "RuntimeImpl.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Assert.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::runtime {

void Runtime::RegisterCoreTuningDomains() {
    Self->TuningRegistry.Clear();

    world::RegisterWorldTuningDomains(Self->TuningRegistry, Self->ActiveWorld);
}

core::Result<core::Json> Runtime::PatchTuning(std::string_view Domain, const core::Json& Patch) {
    core::Result<core::Json> Patched = Self->TuningRegistry.PatchDomain(Domain, Patch);
    if (Patched) {
        RecordTuningChange(core::Json{{"domain", Domain}, {"patch", Patch}});
    }
    return Patched;
}

core::Result<void> Runtime::ReplaceTuning(std::string_view Domain, const core::Json& FileJson) {
    const world::TuningDomainEntry* const Entry = Self->TuningRegistry.Find(Domain);
    if (Entry == nullptr || !Entry->FromJsonFunction) {
        return core::Fail(core::ErrorCode::NotFound, std::format("tuning '{}' cannot be replaced here", Domain));
    }
    if (core::Result<void> Replaced = Entry->FromJsonFunction(FileJson); !Replaced) {
        return Replaced;
    }
    RecordTuningChange(core::Json{{"domain", Domain}, {"replace", FileJson}});
    return {};
}

}  // namespace plana::runtime
