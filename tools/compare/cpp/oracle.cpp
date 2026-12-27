// The C++ engine as a program that tools/compare/src/main.rs can be compared with: the same commands, the same output.
// tools/compare/build_cpp.py compiles it against a checkout of the C++ engine; see README.md.
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <filesystem>
#include <sstream>
#include "plana/core/Assert.h"
#include "plana/core/Json.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/PathText.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/showcase/ShowcaseModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"
#include "engine/runtime/src/RuntimeWriteKey.h"
using namespace plana;
using core::Json;
using world::EntityId;

static std::vector<std::string> Asserts;
static constexpr const char* CodeNames[] = {"NotFound","InvalidData","Unsupported","IoFailed","DeviceLost","Refused","Cancelled","Internal"};

template <typename T> static Json Num(std::optional<T> V) { return V ? Json(*V) : Json{}; }

static Json DescribeType(const core::TypeDescriptor& T, std::map<std::string, Json>& Seen);
static Json DescribeField(const core::FieldDescriptor& F, std::map<std::string, Json>& Seen) {
    Json E = Json::MakeArray();
    for (const auto& O : F.EnumOptions) E.PushBack(std::string(O.Name));
    Json A = Json::MakeArray();
    for (const auto& O : F.AllowedStrings) A.PushBack(O);
    Json R{{"key", F.Name}, {"description", F.Description}, {"kind", std::string(core::EnumName(F.Kind))},
        {"element_kind", std::string(core::EnumName(F.ElementKind))}, {"flags", static_cast<u32>(F.Flags)}, {"enum", E},
        {"allowed", A}, {"min", Num(F.Minimum)}, {"max", Num(F.Maximum)}, {"step", F.Step},
        {"slider_min", Num(F.SliderMinimum)}, {"slider_max", Num(F.SliderMaximum)},
        {"when_set", F.ValueWhenSet ? *F.ValueWhenSet : Json{}}, {"schema", F.BuildJsonSchema()}};
    if (F.Replication) {
        R["replicated"] = Json{{"by_owner", F.Replication->Rule.DecidedBy == core::FieldDecider::Owner}, {"precision", F.Replication->Rule.Precision}};
    }
    if (F.DescribeElementType != nullptr) {
        const auto& El = F.DescribeElementType();
        R["element_type"] = El.Name;
        if (!Seen.contains(El.Name)) { Seen[El.Name] = Json{}; Seen[El.Name] = DescribeType(El, Seen); }
    }
    return R;
}
static Json DescribeType(const core::TypeDescriptor& T, std::map<std::string, Json>& Seen) {
    Json Fields = Json::MakeArray();
    for (const auto& F : T.Fields) Fields.PushBack(DescribeField(F, Seen));
    Json Req = Json::MakeArray(), Con = Json::MakeArray();
    for (const auto& O : T.RequiredComponents) Req.PushBack(O);
    for (const auto& O : T.ConflictingComponents) Con.PushBack(O);
    return {{"name", T.Name}, {"description", T.Description}, {"runtime_only", T.RuntimeOnly}, {"root_only", T.RootOnly},
        {"fixed_at_spawn", T.FixedAtSpawn}, {"saved_in_game", T.SavedInGame}, {"moves_entity", static_cast<bool>(T.MovesEntity)}, {"requires", Req}, {"conflicts", Con}, {"fields", Fields}};
}

static void RegisterAll(world::World& W, const std::string& Module) {
    if (Module == "world") return;
    runtime::Runtime::RegisterEngineComponents(W);
    gameplay::GameComponentRegistrar R(W);
    if (Module == "first_person_sample") games::first_person_sample::FirstPersonSampleModule().OnRegisterComponents(R);
    if (Module == "horror_sample") games::horror_sample::HorrorSampleModule().OnRegisterComponents(R);
    if (Module == "showcase") games::showcase::ShowcaseModule().OnRegisterComponents(R);
    if (Module == "third_person_sample") games::third_person_sample::ThirdPersonSampleModule().OnRegisterComponents(R);
}

// In place of the engine's own, which asks the system for random numbers.
static u64 RandomCount = 0;
plana::core::Uuid plana::core::Uuid::NewRandom() { return FromSeed(0x5EED, RandomCount++); }

struct Driver {
    platform::VirtualFileSystem Vfs;
    std::unique_ptr<world::World> W;
    std::map<std::string, world::World::Snapshot> Snapshots;
    world::SceneEditSet Edits;
    world::SceneEditSet Kept;
    Json Clip;
    std::string Module;

    EntityId At(const Json& N) const {
        const auto All = W->GetAliveEntitiesSorted();
        const i64 I = N.AsI64().value_or(-1);
        if (All.empty() || I < 0) return {};
        return All[static_cast<usize>(I) % All.size()];
    }
    std::vector<EntityId> Many(const Json& N) const {
        std::vector<EntityId> R;
        if (W->GetAliveEntitiesSorted().empty()) return R;
        for (const Json& E : N.Elements()) R.push_back(At(E));
        return R;
    }
    void Fill(Json& V) const {
        if (V.IsObject()) { const Json Copy = V; for (const auto& [K, X] : Copy.Members()) Fill(V[K]); return; }
        if (V.IsArray()) { for (Json& X : V.Elements()) Fill(X); return; }
        if (const std::string* T = V.AsString(); T && T->size() > 1 && (*T)[0] == '@') {
            const int I = std::atoi(T->c_str() + 1);
            V = W->GetUuid(At(Json(I))).ToString();
        }
    }
    static Json Fail(const core::Error& E) {
        return {{"code", std::string(CodeNames[static_cast<usize>(E.Code)])}, {"error", E.Message}};
    }
    static Json Done(const core::Result<void>& R) { return R ? Json("ok") : Fail(R.error()); }
    Json Dump(core::FieldFilter F) const {
        Json R = Json::MakeArray();
        for (const EntityId E : W->GetAliveEntitiesSorted()) {
            Json P = Json::MakeArray();
            for (const auto* Pool : W->GetEntityComponentPools(E)) P.PushBack(Pool->GetTypeDescriptor().Name);
            R.PushBack({{"index", E.Index}, {"generation", E.Generation}, {"data", W->SerializeEntity(E, F)}, {"pools", P}});
        }
        return R;
    }
    static core::FieldFilter Filter(const Json& Op) {
        const std::string F = Op.StringOr("filter", "All");
        return F == "Saved" ? core::FieldFilter::Saved : F == "Editable" ? core::FieldFilter::Editable
            : F == "InFile" ? core::FieldFilter::InFile : core::FieldFilter::All;
    }
    static std::vector<std::string> Texts(const Json& V) {
        std::vector<std::string> R;
        for (const Json& E : V.Elements()) R.push_back(*E.AsString());
        return R;
    }
    Json Ids(const std::vector<EntityId>& Es) const {
        Json R = Json::MakeArray();
        for (const EntityId E : Es) R.PushBack(W->GetUuid(E).ToString());
        return R;
    }
    static core::PrefabPath Path(const Json& Op) { return core::PrefabPath(core::PathText{Op.StringOr("path")}); }
    template <typename T> void Insert(EntityId E, const Json& V) {
        T Value{};
        (void)T::DescribeType().PatchFromJson(&Value, V, core::FieldFilter::All);
        W->GetCommands().Insert(E, Value);
    }

    Json Run(Json Op) {
        Fill(Op);
        const std::string Name = Op.StringOr("op");
        const EntityId E = At(Op["e"]);
        if (Name == "spawn") return W->GetUuid(W->Spawn(Op.StringOr("name"))).ToString();
        if (Name == "spawn_uuid") {
            const auto Id = core::Uuid::Parse(Op.StringOr("uuid"));
            return W->SpawnWithUuid(Op.StringOr("name"), Id ? *Id : core::Uuid{}).IsValid();
        }
        if (Name == "despawn") { if (W->IsAlive(E)) W->Despawn(E); return "ok"; }
        if (Name == "patch") return Done(W->ApplyEntityComponentsJson(E, Op["components"], Filter(Op)));
        if (Name == "check") return Done(W->ValidateEntityComponentsJson(E, Op["components"], Filter(Op)));
        if (Name == "remove") return Done(W->RemoveEntityComponentsByName(E, Texts(Op["names"])));
        if (Name == "restore_engine") return Done(W->RestoreEngineStateJson(runtime::RuntimeWrite, E, Op["components"]));
        if (Name == "sync") { W->SyncTransforms(); return "ok"; }
        if (Name == "clear") { W->Clear(); return "ok"; }
        if (Name == "cmd_despawn") { W->GetCommands().Despawn(E); return "ok"; }
        if (Name == "cmd_insert") {
            const std::string T = Op.StringOr("type");
            const Json& V = Op["value"];
            if (T == "Transform") Insert<world::TransformComponent>(E, V);
            if (T == "ChildOf") Insert<world::ChildOfComponent>(E, V);
            if (T == "Camera") Insert<world::CameraComponent>(E, V);
            if (T == "Projection") Insert<world::ProjectionComponent>(E, V);
            if (T == "Visibility") Insert<world::VisibilityComponent>(E, V);
            if (T == "DepthOfField") Insert<world::DepthOfFieldComponent>(E, V);
            return "ok";
        }
        if (Name == "cmd_remove") {
            const std::string T = Op.StringOr("type");
            auto& C = W->GetCommands();
            if (T == "Transform") C.Remove<world::TransformComponent>(E);
            if (T == "ChildOf") C.Remove<world::ChildOfComponent>(E);
            if (T == "Camera") C.Remove<world::CameraComponent>(E);
            if (T == "Projection") C.Remove<world::ProjectionComponent>(E);
            if (T == "Visibility") C.Remove<world::VisibilityComponent>(E);
            if (T == "DepthOfField") C.Remove<world::DepthOfFieldComponent>(E);
            return "ok";
        }
        if (Name == "cmd_spawn" || Name == "spawn_now") {
            world::PrefabSpawnOptions O{};
            O.Position.X = Op["x"].AsF64().value_or(0.0);
            O.Name = Op.StringOr("name");
            if (Op.Contains("scale")) { const f32 S = *Op["scale"].AsF32(); O.Scale = core::Vec3{S, S, S}; }
            if (Op.Contains("parent")) O.Parent = W->MakeRef(At(Op["parent"]));
            if (Name == "cmd_spawn") return W->GetCommands().SpawnPrefab(Path(Op), std::move(O)).Id.ToString();
            world::PendingPrefabSpawn S{.Prefab = Path(Op), .RootUuid = core::Uuid::FromName(Op.StringOr("root")), .Options = std::move(O)};
            return Done(world::SpawnPrefabNow(*W, S));
        }
        if (Name == "apply") { W->ApplyCommands(); return "ok"; }
        if (Name == "load_scene") return Done(world::SceneSerializer::FromJson(*W, Op["scene"]));
        if (Name == "load_scene_with_edits") return Done(world::SceneSerializer::FromJson(*W, Op["scene"], Kept));
        if (Name == "load_scene_file") return Done(world::SceneSerializer::LoadSceneFile(*W, Vfs, Op.StringOr("path")));
        if (Name == "hot_reload") {
            const Json* Prev = Op.Find("previous");
            return Done(world::SceneSerializer::HotReloadFromJson(*W, Op["scene"], Prev));
        }
        if (Name == "scene") return world::SceneSerializer::ToJson(*W);
        if (Name == "file_form") { Json D = Op["scene"]; world::SceneSerializer::ToFileForm(*W, D, Op.StringOr("prefix")); return D; }
        if (Name == "resolve_names") {
            Json D = Op["scene"]; const auto R = world::SceneSerializer::ResolveFileNames(*W, D, Op.StringOr("prefix"));
            return R ? D : Fail(R.error());
        }
        if (Name == "dump") return Dump(Filter(Op));
        if (Name == "inspect") return W->Inspect();
        if (Name == "snapshot") {
            auto S = W->CaptureSnapshot();
            if (!S) return Fail(S.error());
            Snapshots.insert_or_assign(Op.StringOr("slot"), *std::move(S));
            return "ok";
        }
        if (Name == "restore") {
            const auto F = Snapshots.find(Op.StringOr("slot"));
            return F == Snapshots.end() ? Json("none") : Done(W->RestoreSnapshot(F->second));
        }
        if (Name == "write_file") { return Done(Vfs.WriteTextAtomic(Op.StringOr("path"), Op.Contains("text") ? Op.StringOr("text") : core::ToCanonicalJsonText(Op["json"]))); }
        if (Name == "prefab_reload") return Done(W->GetPrefabs().Reload(*W, Path(Op), Op["json"]));
        if (Name == "read_prefab") {
            const auto T = world::ReadPrefabFile(*W, Vfs, Path(Op));
            if (!T) return Fail(T.error());
            Json R = Json::MakeArray();
            for (const auto& P : T->Entities) R.PushBack({{"uuid", P.LocalUuid.ToString()}, {"parent", P.LocalParentUuid.ToString()}, {"name", P.Name}, {"components", P.Components}});
            Json B = Json::MakeArray();
            for (const auto& P : T->Bases) B.PushBack(P.GetPath());
            return {{"entities", R}, {"bases", B}, {"module", T->RequiredGameModule}};
        }
        if (Name == "make_prefab_file") {
            const auto File = Vfs.ReadJson(Op.StringOr("path"));
            if (!File) return Fail(File.error());
            auto Whole = world::ReadWholePrefabJson(*W, Vfs, Path(Op), *File);
            if (!Whole) return Fail(Whole.error());
            const auto Made = world::MakePrefabFileJson(*W, Vfs, Path(Op), *Whole);
            return Made ? Json{{"whole", *Whole}, {"file", *Made}} : Fail(Made.error());
        }
        if (Name == "check_variants") return Done(world::CheckPrefabVariants(*W, Vfs, Path(Op), Op["json"]));
        if (Name == "members") {
            Json R = Json::MakeArray();
            for (const auto& M : world::ListPrefabInstanceMembers(*W, E)) R.PushBack(M.ToString());
            return R;
        }
        if (Name == "descendants") return Ids(W->CollectWithDescendants(Many(Op["roots"])));
        if (Name == "unique_name") return W->MakeUniqueName(Op.StringOr("name"));
        if (Name == "check_parent") { const auto P = core::Uuid::Parse(Op.StringOr("parent")); return Done(W->ValidateParent(E, P ? *P : core::Uuid{})); }
        if (Name == "rules") return W->FindAllComponentRuleErrors();
        if (Name == "recheck") return W->RecheckComponentRules();
        if (Name == "rule_errors") return W->FindComponentRuleErrors(E, Op["components"], Texts(Op["names"]));
        if (Name == "build_prefab") { const auto P = world::BuildPrefabFromEntities(*W, E); return P ? *P : Fail(P.error()); }
        if (Name == "copy") { auto P = world::CopyEntities(*W, Many(Op["roots"])); if (!P) return Fail(P.error()); Clip = *P; return *P; }
        if (Name == "set_clip") { Clip = Op["clip"]; return "ok"; }
        if (Name == "paste" || Name == "duplicate") {
            const auto P = Name == "paste" ? world::PasteEntities(*W, Clip, E) : world::DuplicateEntities(*W, Many(Op["roots"]));
            return P ? Json{{"roots", Ids(P->Roots)}, {"all", Ids(P->All)}} : Fail(P.error());
        }
        if (Name == "instance_of") {
            const auto P = world::FindPrefabInstanceOf(*W, E);
            return P ? Json{{"root", W->GetUuid(P->Root).ToString()}, {"prefab", P->Prefab.GetPath()}, {"local", P->LocalUuid.ToString()}, {"count", P->LiveInstanceCount}} : Json{};
        }
        if (Name == "part_stays") return Done(world::CheckPartStaysInInstance(*W, E, Op["components"], Texts(Op["names"])));
        if (Name == "parts_can_go") return Done(world::CheckPartsCanGo(*W, Many(Op["roots"])));
        if (Name == "moved_links") {
            std::map<core::Uuid, core::Uuid> M;
            for (const Json& P : Op["moved"].Elements()) M[W->GetUuid(At(P[usize{0}]))] = W->GetUuid(At(P[usize{1}]));
            Json R = Json::MakeArray();
            for (const auto& F : world::FindMovedLinks(*W, M)) R.PushBack({{"e", W->GetUuid(F.Entity).ToString()}, {"components", F.Components}});
            return R;
        }
        if (Name == "rec_spawn") { if (W->IsAlive(E)) Edits.RecordSpawn(*W, E); return "ok"; }
        if (Name == "rec_fields") { if (W->IsAlive(E)) Edits.RecordFields(*W, E, Op.StringOr("component"), Texts(Op["names"])); return "ok"; }
        if (Name == "rec_name") { if (W->IsAlive(E)) Edits.RecordName(*W, E); return "ok"; }
        if (Name == "rec_removed") { if (W->IsAlive(E)) Edits.RecordComponentRemoved(*W, E, Op.StringOr("component")); return "ok"; }
        if (Name == "rec_destroyed") {
            if (!W->IsAlive(E)) return "ok";
            const auto Gone = W->CollectWithDescendants(E);
            world::RecordDespawnedWith(Edits, *W, E, Gone);
            W->Despawn(E);
            return "ok";
        }
        if (Name == "edits_discard") { Edits.DiscardEntityEdits(W->GetUuid(E)); return "ok"; }
        if (Name == "edits_forget") {
            world::World Saved(1);
            RegisterAll(Saved, Module);
            Saved.GetPrefabs().SetFileSystem(&Vfs);
            const auto Loaded = world::SceneSerializer::FromJson(Saved, Op["scene"]);
            if (Loaded) Edits.ForgetUnchanged(Saved, W->GetUuid(E));
            return Done(Loaded);
        }
        if (Name == "edits") return Edits.ToJson();
        if (Name == "edits_inspect") return Edits.Inspect();
        if (Name == "edits_from") {
            auto R = world::SceneEditSet::FromJson(Op["json"]);
            if (!R) return Fail(R.error());
            Edits = *std::move(R);
            return "ok";
        }
        if (Name == "edits_apply") {
            Json S = Op.Contains("scene") ? Op["scene"] : world::SceneSerializer::ToJson(*W);
            Json Sk = Json::MakeArray();
            for (const auto& U : Edits.ApplyTo(S)) Sk.PushBack(U.ToString());
            return {{"scene", S}, {"skipped", Sk}};
        }
        if (Name == "edits_put") {
            const auto P = world::PutEditsIntoScene(*W, Vfs, Op["scene"], Edits);
            Json Sk = Json::MakeArray();
            for (const auto& U : P.Skipped) Sk.PushBack(U.ToString());
            Kept = P.InstanceEdits;
            return {{"scene", P.Scene}, {"skipped", Sk}, {"instance", P.InstanceEdits.ToJson()}};
        }
        if (Name == "take_instance") { Kept = world::TakeInstanceEdits(*W, Vfs, Edits); return {{"taken", Kept.ToJson()}, {"left", Edits.ToJson()}}; }
        if (Name == "apply_instance") return Done(world::ApplyInstanceEdits(*W, Kept));
        if (Name == "patch_backs") {
            const auto P = world::TakePrefabFileChanges(*W, Vfs, Edits);
            if (!P) return Fail(P.error());
            Json R = Json::MakeArray();
            for (const auto& B : *P) R.PushBack({{"prefab", B.Prefab.GetPath()}, {"file", B.NewFile}, {"count", B.InstanceCount}, {"overruled", B.OverruledCount}});
            return {{"files", R}, {"left", Edits.ToJson()}};
        }
        if (Name == "request") return Done(W->SendRequestJson(Op.StringOr("type"), Op["fields"]));
        if (Name == "waiting") return W->WaitingRequestsToJson();
        if (Name == "end_tick") {
            Json R = Json::MakeArray();
            for (const auto& U : W->EndRequestTick()) R.PushBack({{"type", std::string(U.TypeName)}, {"count", U.Count}});
            return R;
        }
        return "unknown op";
    }
};

int main(int Argc, char** Argv) {
    const std::string Mode = Argv[1], Module = Argv[2];
    core::SetAssertionHandler([](const core::AssertionInfo& Info) {
        Asserts.emplace_back(Info.Message);
        return core::AssertionAction::Ignore;
    });
    if (Mode == "types") {
        world::World W(1);
        RegisterAll(W, Module);
        std::map<std::string, Json> Seen;
        Json Types = Json::MakeArray();
        const EntityId E = W.Spawn("x");
        for (const auto* T : W.GetRegisteredComponents()) {
            Json D = DescribeType(*T, Seen);
            if (!T->RuntimeOnly && T->Name != "Name") {
                const EntityId Bare = W.Spawn("bare");
                (void)W.ApplyEntityComponentsJson(Bare, Json{{T->Name, Json::MakeObject()}}, core::FieldFilter::All);
                Json Fo = Json::MakeArray();
                for (const auto* P : W.GetEntityComponentPools(Bare)) {
                    if (P->GetTypeDescriptor().RuntimeOnly) Fo.PushBack(P->GetTypeDescriptor().Name);
                }
                D["followers"] = Fo;
                D["made"] = *W.SerializeEntity(Bare, core::FieldFilter::All).Find("Components");
                for (Json& F : D["fields"].Elements()) {
                    if (F.Contains("element_type") && F.StringOr("kind") == "Array") {
                        Json One = Json::MakeArray();
                        One.PushBack(Json::MakeObject());
                        (void)W.ApplyEntityComponentsJson(Bare, Json{{T->Name, Json{{F.StringOr("key"), One}}}}, core::FieldFilter::All);
                        const Json Now = W.SerializeEntity(Bare, core::FieldFilter::All);
                        F["element_default"] = (*Now.Find("Components"))[T->Name][F.StringOr("key")];
                    }
                    if (F.StringOr("kind") != "String") continue;
                    const auto R = W.ValidateEntityComponentsJson(Bare, Json{{T->Name, Json{{F.StringOr("key"), "zz"}}}}, core::FieldFilter::All);
                    F["refuses"] = R ? std::string{} : R.error().Message;
                }
            }
            if (const auto* P = W.FindPoolByName(T->Name); P != nullptr) {
                
                
                D["default"] = P->SerializeDefaultJson();
            }
            Types.PushBack(D);
        }
        Json Order = Json::MakeArray();
        for (const auto& P : W.Pools) Order.PushBack(P->GetTypeDescriptor().Name);
        Json El = Json::MakeObject();
        Json Requests = Json::MakeArray(), Tunings = Json::MakeArray(), Resources = Json::MakeArray();
        for (const auto* T : W.GetRequestTypes()) Requests.PushBack(DescribeType(*T, Seen));
        for (const auto& T : W.GetTunings()) {
            Json D = DescribeType(*T.Descriptor, Seen);
            D["tuning"] = std::string(T.Name);
            D["default"] = T.Defaults;
            Tunings.PushBack(D);
        }
        for (const auto& T : W.GetGameResources()) {
            Json D = DescribeType(*T.Descriptor, Seen);
            D["kept_across_scenes"] = T.OnSceneLoad == world::SceneLoad::Keep;
            Resources.PushBack(D);
        }
        for (const auto& [K, V] : Seen) El[K] = V;
        std::ofstream(Argv[3]) << core::ToCanonicalJsonText(Json{{"types", Types}, {"requests", Requests}, {"tunings", Tunings}, {"resources", Resources}, {"resource_values", W.SerializeGameResources(core::FieldFilter::All)}, {"elements", El}, {"order", Order}});
        return 0;
    }
    // run <module> <game content> <ops file> <out file>: each line of the ops file is one case, an array of ops.
    std::ifstream In(Argv[4]);
    std::ofstream Out(Argv[5]);
    std::string Line;
    usize Case = 0;
    while (std::getline(In, Line)) {
        RandomCount = 0;
        Driver D;
        platform::VfsConfig Config{};
        Config.GameContentRoot = Argv[3];
        Config.CustomContentRoot = std::string(Argv[6]);
        D.Vfs.Initialize(Config);
        D.W = std::make_unique<world::World>(1);
        RegisterAll(*D.W, Module);
        D.Module = Module;
        D.W->GetPrefabs().SetFileSystem(&D.Vfs);
        const auto Ops = Json::Parse(Line);
        usize I = 0;
        for (const Json& Op : Ops->Elements()) {
            Asserts.clear();
            Out << Case << ' ' << I << ' ' << std::flush;
            const Json R = D.Run(Op);
            Out << core::ToCompactJsonText(R);
            for (const auto& A : Asserts) Out << " ASSERT " << A;
            Out << '\n' << std::flush;
            ++I;
        }
        ++Case;
    }
    return 0;
}
