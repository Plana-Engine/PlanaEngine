# PlanaEngine Architecture Design Document

> **Vision**: 실사 PBR과 **명조(Wuthering Waves)급 이상의 하이엔드 서브컬처(NPR/PBR 하이브리드) 표현력**을 아우르는 **AI-First AAA 오픈월드 자체 개발 게임 엔진**  
> **Core Stack**: C++23 · Windows-First · Vulkan 1.3 단일 백엔드 (얇은 RHI 경계 + Slang 셰이더)

---

## 1. 설계 철학 (Design Philosophy)

기존 상용 엔진은 사람이 GUI 에디터에서 마우스로 작업하는 것을 전제로 설계되었습니다.
**프라나 엔진**(PlanaEngine)은 처음부터 **AI 에이전트와 인간 개발자가 동일한 일급 인터페이스(First-Class Interface)로 엔진을 제작·제어·검증**할 수 있도록 설계합니다.

동시에 최종 목표가 **하이엔드 서브컬처 및 실사 겸용 AAA 오픈월드**이므로, 소규모 고밀도 공간에서 최상급 캐릭터 셰이딩·2차 물리·조명·시청각 품질을 먼저 확립하되 초기부터 **대규모 월드 스트리밍, 데이터 지향 메모리 레이아웃, 멀티스레드 잡 시스템, GPU-Driven 렌더링**을 수용할 수 있는 뼈대를 갖춥니다.

### 4대 AI-First 원칙 (The 4 Pillars)

1. **선언적이고 Diff 친화적인 데이터 (Declarative & Diff-Friendly)**
   - 씬(Scene), 프리팹(Prefab), 머티리얼, 렌더 그래프 설정뿐 아니라 **차량 핸들링·캐릭터 이동·AI·미션 등 밸런스·튜닝 파라미터의 원본(Source of Truth)**까지 C++ 상수 하드코딩을 지양하고 인간과 LLM이 읽고 수정하기 쉬운 텍스트 기반 포맷(**JSON 기반의 결정적 스키마**)으로 관리합니다.
   - 데이터 변경 시 재컴파일이나 엔진 재시작 없이 실행 중인 런타임에 즉시 반영(**Hot Reload**)하며, Headless 모드에서는 초고속 배치 시뮬레이션으로 AI가 수십 개의 밸런스 조합을 자동 실험할 수 있게 합니다.
     용어 경계로 엔진 시작 시 1회 주입하는 시동 옵션은 **`RuntimeConfig`**, 실행 중 무중단으로 수정하는 밸런스·설정 JSON은 **`Tuning`**(World 튜닝 리소스와 `*TuningStore`, `tuning_patch`), 파일·셰이더·UI·설정 변경을 재시작 없이 즉시 반영하는 메커니즘은 **`Hot Reload`**로 통일합니다.
   - 모든 엔티티와 에셋은 안정적인 ID(UUID/Content Hash)를 가지며, 런타임 성능을 위한 바이너리 포맷은 **Asset Cooker**가 결정적으로 생성하는 캐시로 분리합니다.

2. **Headless-First & 결정적 시뮬레이션 (Headless & Deterministic)**
   - 엔진의 모든 코어 기능(ECS, 물리, AI, 네트워크, 오프스크린 렌더링)은 **창(Window)이나 GUI 없이 Headless 모드**로 실행할 수 있어야 하며, 이 구조가 곧 **멀티플레이 전용 서버(Dedicated Server)**의 기반이 됩니다.
   - 고정 타임스텝(Fixed Timestep), 명시적 난수 시드(Seed), 프레임 단위 스텝 실행(`step N frames`), 엔티티 ID 순 커밋을 통해 **동일 플랫폼·동일 빌드 내 결정성**을 보장하여 AI 에이전트가 버그를 100% 재현하고 자동 검증할 수 있게 합니다.

3. **네이티브 에이전트 제어 평면 (Native Agent Control Plane)**
   - 엔진 내부에 **CLI / 로컬 IPC / MCP(Model Context Protocol) 서버 브리지**를 일급 모듈(`plana::agent`)로 내장합니다.
   - AI 에이전트는 실행 중인(또는 Headless) 엔진에 대해 다음을 직접 수행할 수 있습니다.
     - 월드/엔티티/컴포넌트 계층 조회 및 수정
     - 특정 카메라 위치로 이동 후 오프스크린 프레임/Visualization mode 캡처
     - 프레임 타임·메모리·드로우콜 프로파일링 스냅샷 추출
     - 시나리오 스크립트 실행 및 어설션(Assertion) 검증
   - **주 작업 방식은 플레이하며 개발하기(DevTools AI 채팅)** `[부분]`: 사람은 실행 중인 게임의 DevTools에 늘 떠 있는 AI 채팅 창에서 AI와 대화하고, AI는 이 제어 평면(MCP)으로 게임을 보고 고치며 필요하면 C++를 고쳐 재빌드한 뒤 같은 대화로 이어 갑니다.
     아래 3.6 "DevTools AI 채팅" 항목과 [ROADMAP.md](ROADMAP.md) M9 "Play-time Development"를 따릅니다.

4. **폐쇄 루프 자동 검증 (Closed-Loop Automated Verification)**
   - 코드 변경 시 AI가 스스로 **"빌드 → 유닛 테스트 → Headless 렌더 스냅샷 비교(Golden Image Diff) → 성능 회귀 체크"**를 완결할 수 있는 테스트 하네스를 엔진과 함께 발전시킵니다.

---

## 2. 고수준 시스템 아키텍처 (High-Level Architecture)

```mermaid
flowchart TD
    subgraph Tooling["Game Targets, Tools & AI Control Plane"]
        Games["games/*<br/>(Title-Specific IGameModule)"]
        CLI["plana::cli<br/>(Headless Runner / Dedicated Server / Test)"]
        Agent["plana::agent<br/>(MCP Server / Live IPC)"]
        DevTools["plana::devtools<br/>(Runtime DevTools)"]
        Cooker["tools/cooker<br/>(Offline Asset & Shader Cooker)"]
    end

    subgraph Host["Composition Root"]
        Runtime["plana::runtime<br/>(Frame Loop / Render·Audio·UI Sync / Lifecycle)"]
    end

    subgraph Gameplay["Gameplay Framework, AI & Networking"]
        Game["plana::gameplay<br/>(IGameModule / Events / State)"]
        AI["plana::ai (planned)<br/>(NavMesh / Crowds / Traffic / Utility AI)"]
        Net["plana::net (planned)<br/>(Replication / Prediction / AOI)"]
    end

    subgraph Subsystems["Engine Subsystems"]
        Render["plana::render<br/>(Render Graph / GPU-Driven / PBR / RenderScene)"]
        RenderExtract["plana::render_extract<br/>(World -> RenderScene / Look Components)"]
        Physics["plana::physics<br/>(RigidBody / Character / Ragdoll)"]
        Anim["plana::anim<br/>(Humanoid / Blend / IK / SpringBone)"]
        Audio["plana::audio<br/>(Spatial Audio / Mixing)"]
        Particles["plana::particles<br/>(Effect Files / Emitter Spawning)"]
        UI["plana::ui<br/>(ECS UI / HUD & Menus / 2D draw list)"]
    end

    subgraph Data["World Data & Runtime Assets"]
        World["plana::world<br/>(ECS / World Partition / Streaming / HLOD)"]
        Asset["plana::asset<br/>(Async Runtime Loader / Hot-Reload)"]
    end

    subgraph HAL["Hardware Abstraction & Foundation"]
        RHI["plana::rhi<br/>(Thin Vulkan 1.3 Backend)"]
        Platform["plana::platform<br/>(SDL3 / Headless / Input / FileSystem)"]
        Core["plana::core<br/>(Job System / Math / Reflection / Log)"]
    end

    Games --> Game
    Games -.->|"executable entry"| CLI
    CLI --> Runtime
    CLI --> Agent
    CLI -.->|"optional (!PLANA_HEADLESS_ONLY)"| DevTools
    DevTools --> Runtime
    DevTools --> Agent
    Agent --> Runtime
    Cooker --> Asset

    Runtime --> Game
    Runtime -.->|planned| AI
    Runtime -.->|planned| Net
    Runtime -.->|planned| UI
    Runtime --> Render
    Runtime --> RenderExtract
    RenderExtract --> Render
    Runtime --> Physics
    Runtime --> Anim
    Runtime --> Audio
    Runtime --> Particles

    Game --> Physics
    Game --> Anim
    Game --> Particles
    Game --> Asset
    Game -.->|planned| AI
    AI -.-> Physics
    Net -.-> World

    Render --> RHI
    Render --> Asset
    Physics --> World
    Physics --> Asset
    Anim --> World
    Anim --> Asset
    Audio --> Asset
    Particles --> World
    UI -.-> Asset

    World --> Platform
    Asset --> Platform
    RHI --> Platform
    Platform --> Core
```

도식은 데이터 흐름이 아니라 의존 방향입니다.
화살표 A → B는 "A가 B를 링크해 쓴다"이고, 위가 쓰는 쪽(게임·도구), 아래가 기반(엔진 하위 계층)입니다.
층 사이의 주요 간선만 그립니다(`core`는 모든 모듈이 쓰므로 생략, 점선은 계획된 모듈이나 실행 파일 진입점).
타깃마다의 정확한 의존성은 2.1 표가 기준입니다.

### 2.1 모듈 의존성 표

엔진 모듈 의존성은 [cmake/VerifyModuleDag.cmake](../cmake/VerifyModuleDag.cmake)의 목록 하나가 정하고, 세 겹으로 지킵니다.

- **컴파일러**: 모듈은 기본으로 `PRIVATE` 링크하고, 공개 헤더가 include하는 모듈만 `PUBLIC`으로 링크합니다.
  링크하지 않은 모듈의 헤더는 include 경로에 없어 쓰면 빌드가 실패합니다.
- **CMake 구성 단계**: 엔진·도구 타깃은 목록에 있는 (이미 존재하는) 모듈을 정확히 링크해야 합니다.
  목록에 없는 링크도, 쓰지 않는 허용도 실패입니다.
- **이 표**: 아래 표의 의존성 칸은 같은 목록과 구성 단계에서 대조합니다.
  `(planned)`는 아직 없는 모듈입니다.

| Target | Path | Allowed Engine Dependencies | Holds |
| --- | --- | --- | --- |
| `plana::core` | `engine/core` | *(none)* | Jobs, `WorldPosition64`, `Uuid`, reflection |
| `plana::platform` | `engine/platform` | `core` | Input, VFS, file watching, optional SDL3 |
| `plana::asset` | `engine/asset` | `core`, `platform` | CPU-only async asset loading (no `rhi`) |
| `plana::rhi` | `engine/rhi` | `core`, `platform` | Thin Vulkan 1.3 + VMA + Slang |
| `plana::render` | `engine/render` | `core`, `platform`, `asset`, `rhi` | RenderGraph, bindless PBR/Toon: draws a `RenderScene` on the GPU and reads no world component (that code goes in `render_extract`; no `world`/`physics`/`anim`) |
| `plana::world` | `engine/world` | `core`, `platform` | ECS `World` + resources and requests, `SystemScheduler`, scenes, `Tuning`, components that `render`/`audio` read through snapshots |
| `plana::particles` | `engine/particles` | `core`, `platform`, `world` | Particle effect files (`.particle.json`), `ParticleEffect` component, play and burst requests, emitter spawning (`ParticleSimulation`) into the drawn `ParticleInstances` resource; the GPU simulates the particles |
| `plana::physics` | `engine/physics` | `core`, `platform`, `asset`, `world` | Jolt, double precision |
| `plana::anim` | `engine/anim` | `core`, `platform`, `asset`, `world` | CPU-only humanoid anim/IK, `SpringBone` (no `rhi`/`render`/`physics`) |
| `plana::audio` | `engine/audio` | `core`, `asset` | miniaudio (PIMPL) music streams, offline mixing, sample clock (no sound card in Headless) |
| `plana::ui` | `engine/ui` | `core`, `world` | Game UI world (`UiWorld`: its own `World` and `UiStage` schedule on the UI clock), Yoga layout, text (FreeType SDF glyph atlas, HarfBuzz shaping, string table), the UI draw list; `RegisterUi` only from `runtime` |
| `plana::gameplay` | `engine/gameplay` | `core`, `platform`, `asset`, `world`, `particles`, `physics`, `anim`, `ai` (planned) | `IGameModule` boundary for `games/*`, camera rigs, `Inspect` helpers; its `PUBLIC` links are what game code can include |
| `plana::render_extract` | `engine/render_extract` | `core`, `platform`, `asset`, `render`, `world`, `particles`, `physics`, `anim` | Code that reads world components for drawing goes here, code that only draws goes in `render`; it copies what the owner modules computed and computes nothing others also need (the owner test in 3.5). Render extraction (`Extract` stage): reads the world into the frame's `RenderScene` snapshot, the look components (`Toon`, `Fog`, `PostProcess`) and `RenderTuningParams`, the camera focus pull |
| `plana::runtime` | `engine/runtime` | `core`, `platform`, `asset`, `rhi`, `render`, `world`, `particles`, `physics`, `anim`, `audio`, `gameplay`, `render_extract`, `ui`, `ai`, `net` (planned) | Composition root, engine systems (no `agent`/`devtools`) |
| `plana::launch` | `engine/launch` | `core`, `runtime` | Command-line option table (parse, `--help`), shipping game entry point |
| `plana::agent` | `engine/agent` | `core`, `platform`, `render`, `world`, `gameplay`, `render_extract`, `runtime` | JSON-RPC, TCP IPC, MCP bridge |
| `plana::cooker_lib` | `tools/cooker` | `core`, `platform`, `asset` | Offline glTF/VRM -> `.passet` + `.avatar.json`, WAV/FLAC/MP3/OGG -> `.paudio` (Raw Opus) |
| `plana::devtools` | `tools/devtools` | `core`, `platform`, `asset`, `rhi`, `render`, `world`, `physics`, `anim`, `gameplay`, `render_extract`, `runtime`, `agent` | Dear ImGui DevTools (`!PLANA_HEADLESS_ONLY`) |
| `plana::cli_lib` | `tools/cli` | `core`, `platform`, `rhi`, `render`, `audio`, `gameplay`, `runtime`, `launch`, `agent`, `devtools` (window builds) | Development entry point of `plana` and game executables: agent IPC, MCP, `--rpc`, DevTools, captures, offline movie output |
| `plana::games::third_person_sample` | `games/third_person_sample` | `gameplay` (executable: the module + `cli_lib`, `launch` in `PLANA_SHIPPING`) | Third-person course sample (`ThirdPersonSampleModule`); executable from `plana_project.json` |
| `plana::games::first_person_sample` | `games/first_person_sample` | `gameplay` (executable: the module + `cli_lib`, `launch` in `PLANA_SHIPPING`) | First-person ball-launcher sample (`FirstPersonSampleModule`); executable from `plana_project.json` |

*Content-layer projects (`games/*`) are discovered from their `plana_project.json` and DAG-checked automatically ([cmake/PlanaGameProject.cmake](../cmake/PlanaGameProject.cmake)).
Scheduled M13–M28 targets (`plana::ai`, `plana::net`) already have their allowed dependency edges pre-declared in [cmake/VerifyModuleDag.cmake](../cmake/VerifyModuleDag.cmake).*

---

## 3. 모듈별 핵심 설계 (Subsystem Breakdown)

> **구현 상태 표기**: 이 절은 현재 구현과 목표 설계를 함께 기술하므로 항목마다 상태를 표기합니다.
> `[완료 Mn]` = 해당 마일스톤에서 구현·검증 완료, `[예정 Mn]` = 목표 설계(아직 코드 없음), `[부분]` = 일부만 구현(괄호 안에 범위 명시).
> 하위 항목은 별도 표기가 없으면 상위 항목의 상태를 따릅니다.
> 마일스톤 범위가 바뀌면 [ROADMAP.md](ROADMAP.md)와 함께 갱신합니다.
>
> **이 절에 적는 것**: 모듈의 책임·경계·데이터 흐름과, 여러 모듈에 걸쳐 지켜야 할 원칙만 적습니다.
> 기능이 어떻게 동작하는지(형식, 수치, 순서, 사용법)는 코드와 그 헤더 주석이 원본이며 여기에 옮겨 적지 않습니다.

### 3.1 `plana::core` (기반 계층) `[완료 M0~M3]`
- **잡 시스템 (Job System)**: 코어 수에 맞춰 확장되는 Work-Stealing 태스크 그래프(`Dispatch`, `ParallelFor`, `Wait` 인터페이스).
  구현은 Mutex 보호 Work-Stealing + `JobCounter`이며, 프로파일링에서 병목이 되면 내부 큐만 Lock-Free로 바꿉니다.
  모든 서브시스템(렌더 커맨드 기록, 물리, AI, 스트리밍)이 동일한 잡 시스템을 공유합니다.
- **리플렉션 & 직렬화**: C++23 기반의 경량 타입 리플렉션 매크로/템플릿을 제공하여 직렬화, 인스펙터, `plana::agent` JSON 스키마 노출을 단일 정의로 통합합니다.
  정수 범위 및 부동소수점 유한성(`isfinite`)을 엄격히 검증하며, `PatchFromJson`은 복사본 스테이징 기반 **원자적 롤백(Transactional Patch)**을 보장해 잘못된 JSON 입력 시 대상 객체의 부분 변이를 원천 차단합니다.
- **프로파일링 (`Profiler`)**: `PLANA_ENABLE_TRACY` 옵션으로 토글되는 헤더 격리 래퍼(`PLANA_PROFILE_FRAME`, `PLANA_PROFILE_SCOPE`, `PLANA_PROFILE_THREAD`, `PLANA_PROFILE_PLOT`)를 제공하여 Tracy 미활성 빌드에서는 제로 오버헤드 매크로로 소거합니다.
- **로그 (`plana/core/Log.h`)**: 엔진·도구 로그는 `PLANA_LOG_<심각도>(분류, 형식, 인자...)`로, 게임 코드는 `plana/gameplay/GameLog.h`의 `PLANA_GAME_LOG_*`(분류 `Game`)로 찍습니다.
  분류는 고정 목록 `core::LogCategory`에서 로그를 찍는 파일이 속한 모듈로 고르고(`cmake/CheckArchitecture.cmake`가 검사), 분류별 최소 심각도는 실행 중 `log_set_level`로 바꿉니다.
- **예외 경계 (`exception-boundary`)**: 엔진·도구·게임 코드는 예외를 던지지 않고 실패를 반환값으로 알립니다(규칙은 AGENTS.md).
  예외는 보이지 않는 제어 흐름이라 AI가 코드만 읽고 실패 경로를 따라갈 수 없기 때문입니다.
  `core::Result<T>`의 `core::Error`는 실패 종류(`core::ErrorCode`)와 문장을 담고, 호출마다 맥락을 앞에 붙여(`WithContext`) 맨 위 로그까지 올라가므로 로그 한 줄로 실패 위치를 압니다.
  `try` 허용 파일은 `cmake/CheckArchitecture.cmake`의 `EXCEPTION_TRY_ALLOWLIST`가 원본입니다.
- **수학 계층**: `GLM` 기반의 SIMD 친화적 `float32` 벡터/행렬 타입 별칭 + 오픈월드 좌표용 `double` (`WorldPosition64`) 타입 분리.

### 3.2 `plana::rhi` & `plana::render` (그래픽스)
- **얇은 Vulkan 1.3 백엔드 (`plana::rhi`)** `[완료 M1~M6]`: 멀티 백엔드 추상화 없이 Vulkan 1.3 하나(Dynamic Rendering, Synchronization2, Bindless Descriptor Indexing, Buffer Device Address, Indirect Draw)만 씁니다.
  `Vk*` 타입은 `engine/rhi/src` 밖으로 나가지 않고(AGENTS.md 규칙 `vulkan-in-rhi`), GPU 자원과 Bindless 슬롯은 Timeline Semaphore에 맞춘 지연 삭제 큐로 해제합니다.
  스왑체인 없는 Headless 모드로 Linux CI(Lavapipe)에서도 렌더 회귀 테스트를 돌립니다.
- **셰이더 & 바이너리 규약**: 셰이더는 Slang(→ SPIR-V) 하나입니다.
  C++과 Slang이 함께 쓰는 비트·슬롯 상수와 GPU 구조체는 `plana/render/ShaderInterop.h`에 한 번 정의하고 `[render][guardrails]` 테스트가 Slang 쪽과 이름·값·오프셋을 대조합니다.
  재질 바이너리(`MaterialBinaryDescription`)는 끝에 필드를 덧붙여서만 늘려, 이미 쿠킹한 에셋을 다시 쿠킹하지 않습니다.
- **Render Extraction 격리** `[완료 M2]`: `plana::render`는 `plana::world`를 모릅니다.
  `plana::render_extract`가 `Extract` 단계에서 이번 프레임의 읽기 전용 스냅샷(`RenderScene`)을 만들어 넘깁니다(Bevy의 렌더 추출과 같은 나눔: `render`는 GPU만, `render_extract`는 월드를 읽음).
  그래서 렌더러가 그릴 월드 데이터(메시, 광원, 카메라, 환경)의 컴포넌트는 `plana::world`에, 파티클 이펙트는 `plana::particles`에 있고, 렌더러는 스냅샷 타입만 압니다.
  이 경계가 시뮬레이션과 렌더링을 다른 스레드에서 겹쳐 돌릴 수 있게 하는 전제입니다.
- **Render Graph & GPU 아레나** `[완료 M1~M3]`: `(Texture, Mip, Layer)` 단위로 패스 의존성을 추적해 배리어를 합성하고 쓰지 않는 패스를 지웁니다.
  기하·재질 슬롯은 아레나와 Free-List로 회수합니다.
- **하이브리드 포워드 파이프라인** `[부분: Forward PBR M3 · Depth/Stencil Prepass·Toon 서브프로필 M6 · Clustered 광원 M7 · Thin Normal/Roughness Prepass·SSR 완료 / 포워드 Early-Z 공유 M27 예정]`: G-버퍼 없는 Clustered Forward+ + Depth/Stencil Prepass입니다.
  Bindless 우버 셰이더와 `GpuMaterialData` 분기로 `LitPBR`, Toon 서브프로필(`ToonDefault`·`ToonFace`·`ToonHair`·`ToonEye`), 반투명이 라이팅 경로 하나를 공유하므로, 광원·그림자·IBL·SSR을 한 번 고치면 실사와 Toon이 함께 바뀝니다.
  재질 기능(다중 산란 보정, glTF `ior`·`specular`·`clearcoat`, 디테일 노멀)은 셰이더와 쿠커가 원본입니다.
- **Visualization mode (뷰포트 분석 모드)** `[완료: 22개 모드 / 오버드로·셰이더 복잡도·밉·텍셀 밀도·트리거 볼륨 표시는 후보]`: `"render"` Tuning의 `visualization_mode` 하나가 무엇을 그릴지 고르고, 사람(DevTools `View` 메뉴, `Alt`+숫자)과 AI(`render_capture`의 `visualization_mode`, `tuning_patch`)가 같은 값을 씁니다.
  모드별 색은 그 Tuning 필드 설명이 원본입니다.
- **렌더 설정의 자리**: 값마다 주인이 하나입니다.
  모든 씬이 함께 쓰는 엔진 전체 렌더 설정(톤 매퍼, 안티에일리어싱, 자동 노출, 컬링, 그림자·화면 공간 반사·데칼·메시 LOD 예산, 뷰포트 디버그 보기)은 World 튜닝 리소스 `"render"`(`RenderTuningParams`, `content/config/render.json`) 하나에 있습니다.
  씬마다 다른 룩은 엔티티에 있습니다: 캐릭터 Toon 룩은 환경 엔티티의 `Toon` 컴포넌트, 후처리와 유일한 노출 보정 `exposure_compensation_ev`는 카메라 엔티티의 `PostProcess` 컴포넌트, 안개는 환경 엔티티의 `Fog` 컴포넌트, 하늘 색과 밝기는 `EnvironmentComponent`에 있습니다.
  카메라 렌즈 상태는 카메라 엔티티의 `Projection`·`Exposure`·`DepthOfField` 컴포넌트, 재질 단위 값은 쿠킹된 `MaterialBinaryDescription`에 있습니다.
  렌더러는 이 값을 `RenderScene` 스냅샷으로만 받습니다.
- **파티클** `[완료 M11: 이펙트 파일·GPU 시뮬레이션·텍스처·조명·반투명 정렬·안개·깊이 버퍼 충돌·리본·메시 / 서브 이미터 등은 후보]`: 이펙트는 `.particle.json` 파일이고, 파티클 하나하나는 GPU에만 있는 화면 표시 전용 캐시입니다(저장·네트워크·결정성 대상 아님).
  엔티티는 `ParticleEffectComponent`로 이펙트를 켜 두고, 한 번 재생·버스트는 요청(3.5 "게임 → 엔진 명령")으로 보냅니다.
- **단계적 확장 경로 (고밀도 도심 → 대규모 오픈월드)**: GPU-Driven Frustum Culling + Bindless PBR/CSM/IBL(M3, 완료) → Depth/Stencil Prepass + PBR/Toon 하이브리드 캐릭터 패스(M6, 완료) → Clustered Forward+ 다중 광원·볼류메트릭 산란(M7, 완료) → Thin Normal/Roughness Prepass·SSR(완료) → TOD 캐릭터 라이팅·대기 산란·젖은 노면 반사(M27) → `BC1`~`BC7` VRAM 스트리밍 예산·HLOD(M26) → 날씨 연동 파티클·데칼 VFX(M28).

### 3.3 `plana::world` (실용적 하이브리드 ECS & 오픈월드 스트리밍)
- **실용적 하이브리드 ECS** `[완료 M2]`: 씬에 저장되거나, 월드 좌표가 있거나, 많이 생기고 사라지는 게임 객체는 ECS로 관리합니다.
  Render Graph, 물리 씬 내부, 오디오 믹서, 에셋 캐시처럼 본래 트리·그래프·서비스인 것은 각 서브시스템의 자료구조를 씁니다.
- **`plana::world`가 담는 것**: ECS(`World`, 컴포넌트 풀, `EntityRef`, World 리소스, 요청), `SystemScheduler`, 씬 직렬화와 변경 세트(`SceneEditSet`), `Tuning` 스토어, 그리고 월드를 모르는 모듈(`plana::render`, `plana::audio`)이 스냅샷으로 받을 데이터의 컴포넌트입니다.
  월드를 직접 읽는 모듈(`plana::physics`, `plana::anim`)의 컴포넌트는 그 모듈에 있습니다.
  파티클 이펙트 파일 읽기와 이미터 방출 계산(`ParticleSimulation`)은 `plana::particles`에 있습니다.
- **고정 단계 & 시스템 스케줄러** `[완료]`: 단계는 `Input → PrePhysics → Physics → TransformSync → PostPhysics → Animation → StateTransition → FrameUpdate → Extract → Render` 열 개로 고정이며, 새 기능은 기존 단계 안의 시스템으로 들어갑니다.
  `Input`~`StateTransition`은 고정 틱마다, `FrameUpdate`·`Extract`·`Render`는 렌더 프레임마다 돕니다.
  `FrameUpdate`는 프레임마다 진행되는 것(프레임 변환, 활성 카메라, 초점 당김, 파티클 시간), `Extract`는 지금 월드만 보고 그릴 것을 만드는 것이고, 프레임 밖 캡처(`Runtime::BuildWorldRenderScene`)는 `Extract`만 돌려 화면과 같은 시스템으로 그립니다(Bevy의 PostUpdate·ExtractSchedule 나눔).
  느린 프레임 뒤에는 밀린 틱을 정해진 개수(`RuntimeConfig::MaxTicksPerFrame`)까지만 따라잡고 나머지 시간은 버려, 한 번 느려진 게임이 따라잡느라 더 느려지는 악순환을 막습니다.
  엔진과 게임 로직은 모두 `<module>.<system>` 이름의 시스템이고, 시스템은 뷰 하나(`world::SystemWorld<Reads<...>, Writes<...>, Sends<...>, Takes<...>>`, 게임은 같은 뷰에 게임 규칙을 더한 `gameplay::GameWorld`)를 받는 자유 함수입니다(AGENTS.md 규칙 `scheduled-systems`).
  뷰는 선언한 컴포넌트·리소스·엔진 서비스·요청만 내주고, 스케줄러의 접근 목록도 그 선언에서 나옵니다.
  엔진 시스템의 순서는 `plana::runtime`의 단계 표 하나(`SystemScheduler::SetEngineOrder`)가 정하고 `Inspect`의 `systems.engine_order`에 그대로 보이며, 게임 시스템은 `After`/`Before`로 그 사이에 끼웁니다.
  게임 모듈은 `GameSystemRegistrar`로 고정 틱 단계에만 시스템을 더합니다.
  스케줄러는 월드 종류마다 자기 단계 enum을 받으므로(`world::BasicSystemScheduler<StageType>`), 다른 월드의 단계에 시스템을 올리면 컴파일 오류입니다.
- **상태 배치 규칙(숨은 상태 금지)**: 다음 틱이 다시 읽는 상태는 엔티티에 둡니다(엔진이 계산한 값은 주인 모듈의 `*RuntimeComponent`, 게임 값은 게임 컴포넌트 필드, 큰 상태는 `TypeBuilder::MarkRuntimeOnly()` 컴포넌트).
  엔진 서비스(`world::EngineService`: `PhysicsWorld`, `AudioEngine`, `ParticleSimulation`)는 `World::SetService`로 월드에 걸리지만 반사·저장·지문·`Inspect`·되감기에 들어가지 않으므로, 버려도 결과가 같은 캐시와 컴포넌트에 둘 수 없는 백엔드 객체만 둡니다.
  시스템은 서비스를 뷰에 선언해야만 받습니다.
  다른 모듈이 엔티티별로 읽는 엔진 결과(스키닝 팔레트, 모프 가중치, 아바타)도 서비스 조회 함수가 아니라 `*RuntimeComponent`(`SkinnedMeshRuntime`)에 둡니다.
  엔티티 간 참조는 `world::EntityRef`입니다(AGENTS.md 규칙 `ecs-state-placement`).
- **컴포넌트 분리 기준**: 컴포넌트 하나는 같이 읽고 같이 쓰는 데이터입니다.
  쓰는 시스템이 다르면 다른 컴포넌트, 동시에 켤 수 있는 기능은 기능마다 컴포넌트, 여럿 중 하나를 고르는 상태는 enum 필드로 둡니다.
  켜고 끄는 일은 셋으로 나눕니다.
  기본으로 켜진 성질은 필드입니다(`DirectionalLight`·`PointLight`·`SpotLight`의 `Enabled`).
  골라 켜는 기능은 컴포넌트이고 있으면 켜지며, 지킬 설정이 없으면 `Enabled` 필드를 두지 않습니다(`FreeFlyCamera`; `DepthOfField`가 있으면 보케가 켜짐).
  선택 설정 컴포넌트는 없으면 기본값입니다(`Projection`, `Exposure`).
  끄는 표시 컴포넌트는 두지 않으므로 Bevy와 일부러 다릅니다(`NotShadowCaster` 대신 `Mesh`의 `CastShadows` 필드).
  다른 컴포넌트 없이는 아무 일도 하지 않는 컴포넌트는 등록할 때 `TypeBuilder::Requires<...>()`로 그 컴포넌트를 적습니다(`FootLock` → `SkinnedMesh`, `Animator`; `SkinnedMesh` → `Mesh`; `Projection` → `Camera`).
  엔진은 빠진 것을 대신 붙이지 않고(Bevy required components와 다름), 씬·프리팹 로드, 프리팹 스폰, 에이전트·DevTools 편집이 빠진 것을 모두 적은 오류로 편집 전체를 거절하며, 남은 컴포넌트가 필요로 하는 컴포넌트를 떼는 편집도 거절합니다(`World::FindComponentRuleErrors`).
  같은 일을 하는 두 방법이라 한 엔티티에 함께 둘 수 없는 컴포넌트는 둘 중 한쪽에 `TypeBuilder::ConflictsWith<...>()`로 적고, 같은 검사가 둘을 모두 가진 편집을 두 이름을 적은 오류로 거절합니다(`AnimationGraphPlayer` ↔ `AnimationClipPlayer`).
  게임 코드는 컴포넌트를 붙이거나 떼지 않고 프리팹으로만 엔티티를 만들며, assert가 켜진 빌드는 매 고정 틱 C++ 코드(테스트, 엔진 모듈)가 직접 만든 엔티티도 검사합니다.
  컴포넌트 값으로 외부 상태(GPU 자원, 리그, 물리 바디)를 만드는 서브시스템은 매 틱 캐시 키와 비교해 다시 만들므로 값 교체를 따로 알리지 않습니다.
  사람과 에이전트가 엔티티를 찾고 묶는 데만 쓰는 `Tag`(`world_query`의 `tag` 거름)는 저작 전용(`world::AuthoringOnlyComponent`)이라 게임 시스템의 `GameWorld`가 컴파일 단계에서 거절하므로, 게임 규칙은 라벨에 기대지 않고 자기 컴포넌트를 씁니다.
- **엔티티 생명주기 (Bevy 방식)**: 구조와 이름은 Bevy를 따르고, 쓰기 주인(3.5)·결정성·숨은 흐름 금지가 필요한 곳만 더 엄격합니다.
  - **`Commands` 버퍼와 동기화 지점**: 시스템은 구조 변경을 `World::GetCommands()`가 주는 `world::Commands`에 쌓고(`Commands.Despawn`, M12부터 `Commands.SpawnPrefab`), 동기화 지점에서 `World::ApplyCommands`가 EntityId 순서로 반영합니다.
    동기화 지점은 모두 `SystemScheduler`가 갖습니다: 프레임 시작, 고정 틱 단계마다 그 단계의 시스템이 끝난 뒤, 그리고 시스템처럼 순서를 받는 이름 있는 지점(`SystemScheduler::AddSyncPoint`)이며, `Inspect`의 `systems.sync_points`에 모두 보입니다.
    틱 밖의 저작 변경(에이전트, 되돌리기, 씬 로드)만 `World::Spawn`/`SpawnWithUuid`/`Despawn`을 바로 부릅니다.
    컴포넌트를 붙이고 떼는 것도 `Commands.Insert`/`Remove`로 쌓고(뷰는 `Writes<...>`에 선언한 타입만 받고, 엔진 상태(`*Runtime`)와 저작 전용 컴포넌트는 받지 않음), 동기화 지점은 엔티티마다 쌓인 변경을 한꺼번에 컴포넌트 규칙(`Requires`·`ConflictsWith`)으로 검사해 통과할 때만 반영하며, 그 컴포넌트를 따르는 엔진 상태(`RuntimeOf`)도 함께 붙이고 뗍니다.
  - **스폰**: `Commands.SpawnPrefab`은 넣는 순간 루트 `EntityRef`를 돌려주고(Uuid는 시드 수열이라 리플레이에서도 같음), 프리팹 전체가 같은 틱 물리 앞의 동기화 지점에서 한꺼번에 생기거나, 검사에 하나라도 걸리면 아무것도 생기지 않습니다.
    `games/*`는 엔티티를 프리팹으로만 만듭니다(`GameWorld`에 `Spawn` 없음).
  - **디스폰**: 대상과 모든 자손(`ChildOf` 사슬)을 함께 지웁니다.
    같은 버퍼에 스폰과 그 엔티티의 디스폰이 함께 있으면 순서대로 적용되어 남지 않습니다.
  - **`*RuntimeComponent` 부착**: Bevy required components처럼 `World`가 따르는 컴포넌트(`RuntimeOf`)를 붙이거나 떼는 모든 길(타입 접근, `Commands`, 씬 로드, 프리팹 스폰, 에이전트 patch)에서 기본값 `*RuntimeComponent`를 함께 붙이고 뗍니다.
    주인 모듈은 붙이지 않고 값만 씁니다; 처음 계산할 때 할 일은 컴포넌트 안 필드로 알아챕니다(예: `AnimatorRuntimeComponent::ClockStarted`).
  - **지워진 엔티티 참조**: `EntityId`는 슬롯 번호 + 세대라 지워진 엔티티를 가리키면 `IsAlive`·컴포넌트 조회가 빈 값을 돌려줍니다.
    컴포넌트 안 링크는 `EntityRef`(Uuid)입니다.
  - **알림**: 훅·옵저버는 게임 코드에도 엔진 모듈에도 없고, 새로 들어온 것과 사라진 것은 쿼리와 값 비교로 알아챕니다.
    엔진 모듈의 캐시와 백엔드 객체 표(Jolt 바디, 에셋 임대, 오디오 스트림)는 만든 대상 엔티티의 `EntityId`를 열쇠로 두고, 매 틱 쿼리로 엔티티나 컴포넌트가 사라진 항목을 지웁니다.
- **단일 원본 & 트랜잭션 패치**: 세대형 `EntityId`(씬 초기화 뒤에도 세대 보존), 리플렉션 값 타입 컴포넌트, 선검증 후 원자적으로 적용하는 패치로 오류가 나도 월드 상태를 그대로 둡니다.
- **디버그 드로우 데이터 스트림 격리**: `Physics`·`AI` 등 시뮬레이션 모듈이 `Render`를 역참조하지 않도록 `plana::world`에 GPU 비의존적인 `DebugDrawBuffer`(선분·구·박스 프리미티브 큐)를 두고 `Extract` 단계에서 `RenderScene`과 함께 추출합니다.
  무엇을 그릴지는 `debug_draw` World 튜닝(`world::DebugDrawParams`)이고, 각 모듈이 `Extract` 단계의 자기 시스템(`physics.debug_draw`, `anim.skeleton_debug_draw`, `runtime.locomotion_debug_draw`, `gameplay.player_start_debug_draw`)으로 버퍼를 채우며, 맨 앞의 `render_extract.view`가 이번 프레임의 시점(멀리 있는 것을 거르는 기준)을 정하고 맨 뒤의 `render_extract.extract`가 버퍼를 읽습니다.
- **전역 가시성 (`Inspect()`)**: 모든 주요 서브시스템은 경량 `Inspect() -> JSON` 인터페이스를 제공하여 `plana::agent`가 ECS와 서브시스템 내부 상태를 함께 조회할 수 있게 합니다.
- **프로필 `Tuning` 스토어 (`ProfileTuningStore<Traits>`)**: 프로필형 `Tuning` 도메인은 모두 이 템플릿 하나를 쓰고 `Traits`만 선언합니다.
  코드에는 기본 프로필 값(`Params{}`)만 있고 다른 프로필은 JSON에만 있으며, CTest 정적 설정 감사가 파일의 기본 프로필과 코드 기본값을 비교합니다(AGENTS.md 규칙 `tuning-single-source`).
- **`System`과 서브시스템 이름**: `System`은 `SystemScheduler`에 이름으로 등록되어 한 단계에서 도는 ECS 시스템(`anim.pose`, `gameplay.camera_rig` 같은 함수)에만 씁니다.
  상태와 단계 함수를 가진 엔진 서브시스템 객체는 `*Engine`(`AnimationEngine`, `AudioEngine`, `CameraRigEngine`)이나 `*World`(`PhysicsWorld`)로 부릅니다.
  `Runtime`·`World`의 getter는 `Get` + 돌려주는 타입 이름입니다(`GetPhysicsWorld`, `GetResource`).
- **JSON 동사**: 값(`core::Json`)으로 쓰기는 `ToJson`, 값에서 채우기는 `FromJson`, 일부 키만 바꾸기는 `PatchFromJson`입니다.
  텍스트를 다루면 끝에 `Text`를 붙입니다(`FromJsonText`, `HumanoidAvatarToJsonText`).
  씬 재로드는 엔티티를 UUID로 맞추는 별도 동작이라 `HotReloadFromJson`입니다.
- **`Tuning` 도메인 이름**: 도메인마다 snake_case 이름 하나만 씁니다.
  에이전트 `subsystem_inspect` `tuning` 결과와 `tuning_patch`의 도메인 키, DevTools 제목, 설정 파일 `content/config/<이름>.json`이 모두 이 이름이고, 프로필형 도메인은 `Traits::DomainKey()`가 이름을 정합니다.
  프로필형 도메인의 스토어는 `world::ProfileTuningStore`이고, 형식 이름은 `<이름>TuningStore`(`CharacterTuningStore`), 접근 함수는 `Get<이름>Tuning()`입니다.
- **World 튜닝 리소스 (`world::TuningResource`)**: 게임 전체가 하나만 쓰는 값(`"render"`, `"animation"`, `"spring_bone"`, `"surface_materials"`)은 `TuningName`을 가진 `*TuningParams` 구조체 자체가 World 리소스입니다.
  그 모듈이 컴포넌트 옆에서 `World::RegisterTuning<T>()`로 한 번 등록하고, 같은 이름의 도메인(`RegisterWorldTuningDomains`)이 `tuning_patch`·DevTools·`content/config/<이름>.json`(`{"schema_version", "values"}`)으로만 값을 바꿉니다.
  시스템은 `Reads<T>`로만 읽고(`Writes<T>`는 컴파일 오류), 바뀐 것은 뷰나 World의 `GetResourceRevision<T>()`로 압니다(캐시를 다시 만들 때).
  엔티티마다 다를 수 있는 값은 컴포넌트 필드입니다(자유 비행 카메라 속도는 `FreeFlyCameraComponent`).
- **튜닝 값을 바꾸는 길 하나**: 실행 중 튜닝 값은 `Runtime::PatchTuning`(필드 일부)과 `Runtime::ReplaceTuning`(설정 파일 전체)으로만 바뀝니다.
  에이전트 `tuning_patch`, DevTools 튜닝 창·`View` 메뉴(`EditCopyFunction`이 고친 사본의 필드를 돌려줌), `capture_restore`, AI 채팅 되돌리기, 설정 파일 핫 리로드, 리플레이가 모두 이 둘을 부르고, 둘은 다 검사한 뒤에 쓰며 입력 기록에 그 틱의 변경으로 남깁니다.
- **대규모 좌표계 (Large World Coordinates)** `[부분: WorldPosition64·JPH_DOUBLE_PRECISION·Camera-Relative 렌더링 완료 / Listener-Relative 오디오 M14 · 수십 km 정밀도 검증 M26 예정]`: 월드 공간과 물리는 `double` 좌표(`WorldPosition64`, `JPH_DOUBLE_PRECISION`)로 유지하고, 렌더링·오디오 직전에만 카메라/리스너 기준 상대 `float` 좌표로 바꿉니다.
- **축 규칙 (Axis Convention)**: 오른손 좌표계·`+Y` 위·미터 단위이며, 카메라와 광원(방향광·스포트라이트)을 포함한 모든 엔티티의 정면은 로컬 `-Z`, 오른쪽은 로컬 `+X`입니다(Bevy·Godot와 같음).
  코드는 방향을 축 숫자로 쓰지 않고 `core::Axis::Forward`/`Right`/`Up`, `TransformComponent::GetForward()`/`GetRight()`/`SetLookAt`, `core::YawForward`/`YawOf`로 씁니다.
  요(yaw)가 양수면 위에서 볼 때 왼쪽(반시계)으로 돕니다.
  모델은 glTF처럼 `+Z` 정면으로 만들어지고, 쿠커가 가져올 때 한 번 `+Y` 축으로 180도 돌려 엔진의 `-Z` 정면에 맞춥니다(`tools/cooker/include/plana/cooker/SourceConventions.h`).
  이미 `-Z`를 보는 VRM 0.x 휴머노이드는 돌리지 않습니다(AGENTS.md 규칙 `axis-convention`).
- **트랜스폼 계층 (`ChildOf` / `Transform` / `GlobalTransform`)**: 부모는 `ChildOf` 컴포넌트(Bevy `ChildOf`)이고, 위치가 없는 엔티티도 가질 수 있습니다.
  `Transform`은 부모가 있으면 부모 기준, 없으면 월드 값이고, 월드 포즈는 저장하지 않는 런타임 전용 `GlobalTransform`에 있고, `World::SyncTransforms`만 씁니다(`WorldWriteKey`; 틱 안에서는 시스템으로만: 틱 시작, 물리 뒤, 카메라 리그 뒤, 애니메이션 뒤).
  위치를 바꾸는 쪽은 `Transform`만 쓰고 보여 주는 쪽은 `GlobalTransform`을 읽습니다.
  보이기도 같은 계층을 따릅니다(Bevy `Visibility`·`InheritedVisibility`): 씬·게임은 `Visibility`(`Inherited`·`Visible`·`Hidden`, 없으면 `Inherited`)를 쓰고, 부모의 결과를 적용한 최종값은 같은 순회에서 계산하는 런타임 전용 `GlobalVisibility`에 있으며, 렌더링·애니메이션은 이것만 읽습니다(`World::IsVisible`).
  물리 바디·캐릭터·`Animator`·카메라 리그 같은 루트 전용 컴포넌트는 부모를 가질 수 없고, 엔티티를 지우면 자손도 지워집니다.
  손에 든 무기처럼 본을 따라가는 엔티티도 따로 따라가기 시스템 없이 `ChildOf` + `BoneSocket`(소켓 이름) 하나로 붙어, 계층 규칙이 하나로 유지됩니다.
- **카메라 (`Camera` / `ActiveCamera`)**: Bevy처럼 `Camera`는 시점 여부(`IsActive`, `Order`, 컷 카운터 `CutSerial`)만 갖고, 렌즈는 같은 엔티티의 `Projection`(화각·클립 면), `Exposure`(EV100), `DepthOfField`(초점)에 나뉘어 있으며 없으면 기본값입니다.
  자유 비행 카메라는 `FreeFlyCamera` 컴포넌트로 표시합니다.
  편집기 시점인 뷰어 카메라는 엔티티가 아니라 `Runtime`이 따로 가진 자세라(`Runtime::SetViewerCameraEnabled`) 씬 파일·시뮬레이션·리플레이에 나타나지 않습니다.
  DevTools는 재생 중이 아닐 때 이것을 켜며, 켜져 있으면 화면은 활성 카메라의 `Projection`·`Exposure`로 이 시점에서 그려지고(피사계 심도 없음) 자유 비행 키는 이것만 움직이며 사람의 입력은 게임에 가지 않습니다.
  화면에 쓰는 카메라는 `IsActive`인 카메라 중 `Order`가 가장 큰 하나이고, `Runtime`이 틱 시작·렌더 추출 직전에 `world::SelectActiveCamera`로 골라 `ActiveCamera` World 리소스에 둡니다(`plana/world/ActiveCamera.h`).
  카메라를 고르는 곳은 여기 하나이고, 렌더 추출·애니메이션 LOD·자유 카메라·캡처는 이 리소스만 읽습니다.
- **광원 물리 단위 (Physical Light Units)** `[완료]`: 방향광은 lux, 점·스포트는 루멘, 하늘은 cd/m², 노출은 카메라 EV100입니다.
  `Extract`가 노출을 광원 값에 미리 곱해 넘기므로 렌더러와 셰이더는 단위를 모릅니다.
  장면이 어둡거나 밝으면 광원 값 → 카메라 노출 → 노출 보정(`post_process` 프로필) → Toon·후처리 프로필 순서로 고칩니다.
  셰이더·조명 변경의 전후 비교: [LOOKDEV.md](LOOKDEV.md).
- **월드 파티션 & 스트리밍** `[예정 M26]`: 공간을 2D/3D 그리드 셀(Cell) 단위로 분할하여 플레이어/카메라 이동에 따라 비동기 로드·언로드 및 HLOD(Hierarchical LOD) 전환을 수행합니다.
- **비동기 런타임 에셋 로더 (`plana::asset`) — CPU 전용 경계** `[완료 M3]`:
  - `plana::asset`은 `plana::rhi`에 의존하지 않고(`Asset → Platform, Core`) **CPU 측 비동기 I/O(`VirtualFileSystem::ReadRange` 기반 `ReadChunkAsync`), Content-Addressed 쿠킹 바이너리 파싱, 에셋 핸들·레퍼런스 카운팅 및 RAII `AssetLease` 수명 캐시**만 담당합니다.
  - GPU 업로드(Staging Buffer → VRAM, Mipmap 업로드, Bindless 슬롯 등록)와 GPU 리소스 지연 삭제는 `plana::render`의 GPU 리소스 캐시가 `plana::asset` 로드 완료를 소비해 수행합니다.
    이를 통해 GPU가 없는 Dedicated Server 및 순수 Headless 환경에서도 충돌 메시·에셋 메타데이터·오디오 스트림을 동일 파이프라인으로 로드할 수 있습니다.

### 3.4 `plana::physics`, `plana::anim`, `plana::audio`, `plana::ui`, `plana::ai`
- **물리 (`plana::physics`)** `[완료 M4~M5]`: Jolt Physics를 `.cpp` 안에 PIMPL로 격리하고 `JPH_DOUBLE_PRECISION`을 쓰며, Jolt 작업은 `plana::core::JobSystem` 위에서 돕니다.
  노면 재질, 캐릭터 컨트롤러, 휴머노이드 래그돌을 선언적 `Tuning` JSON + `Hot Reload`로 제공합니다.
  충돌 시 래그돌 전환 판정 같은 장르 규칙은 게임 모듈에 두고, 엔진은 컴포넌트 입력(`CharacterMoveInputComponent` 이동 의도, `HandIkComponent` 목표)과 요청(`RagdollActivateRequest`, `CharacterJumpRequest` 등)만 받고, 시뮬레이션 결과는 `CharacterControllerRuntimeComponent`·`RagdollRuntimeComponent`에 씁니다.
  캐릭터는 Unreal `AddMovementInput`처럼 플레이어 입력 시스템이나 AI가 `CharacterMoveInputComponent`(이동 방향·기준 yaw·속도·웅크리기)를 쓰고 물리는 읽기만 합니다.
  없으면 의도가 없어 멈춰 서고, `CharacterControllerComponent`에는 설정(`Enabled`, `TuningProfile`)만 남습니다.
  다른 게임 로직(탑승, 컷신, 사다리)이 `Transform`을 직접 움직이는 동안은 `CharacterExternalControlComponent` 표시 컴포넌트를 붙여 둡니다.
  차량은 아직 없고, M25(Vehicles)에서 M23 복제·예측 위에 넣습니다.
- **애니메이션 & 2차 물리 (`plana::anim`)** `[완료 M4~M6 · MMD IK·부여 본·강체→SpringBone·VMD 타임라인 재생 M8]`: GPU·물리와 무관한 CPU 전용 계층입니다.
  VRM 1.0 55본 표준 휴머노이드로 리타깃하고, 블렌드 공간·`animation_graph.json` 그래프·모션 매칭, 관성화 상태 전환, 기능별 IK·이동 보정 컴포넌트, SpringBone 2차 물리, 표정·모프를 계산합니다.
  그려지는 메시는 모두 `Mesh`(에셋 경로, 그림자)이고, 스킨 모델이면 뼈대와 휴머노이드 아바타를 갖는 `SkinnedMesh`가 함께 있어야 합니다(없으면 그리지 않고 오류로 알림).
  엔티티별 재질·색·UV는 `MaterialOverride`, 옷 파츠가 몸의 포즈를 따라가는 일은 `LeaderPose`입니다.
  `Extract`는 본 팔레트와 활성 모프 채널만 `RenderScene`으로 추출하고 스키닝은 GPU에서 합니다.
  `Animator`는 재생 속도·시계·상태 전환·상체 레이어·루트 모션처럼 두 재생 방식이 함께 쓰는 값만 갖고, 무엇을 재생할지는 클립 하나를 트는 `AnimationClipPlayer`와 그래프 프로필을 트는 `AnimationGraphPlayer` 중 하나가 정합니다(둘 다 없으면 바인드 포즈).
  게임은 `AnimationGraphPlayer`에 원하는 상태를 쓰고, 일회성 동작은 요청으로 보냅니다(3.5 "게임 → 엔진 명령").
- **애니메이션 단계** `[완료]`: 한 틱의 애니메이션은 이름 있는 시스템 여덟 개가 이 순서로 돕니다.
  `anim.prepare`(요청 받기, 에셋, 이번 틱에 계산할 엔티티) → `anim.state`(시계, 상태 머신, 전환 스냅샷) → `anim.trajectory`(모션 매칭 캐릭터의 예측 경로) → `anim.motion_matching`(쿼리, 검색, 점프 결정) → `anim.pose`(클립·블렌드 공간·모션 매칭 기본 자세, 루트 모션, 관성화, 상체 레이어) → `anim.adjust`(이동 보정, 시선·손 IK) → `anim.spring_bone`(SpringBone 2차 물리) → `anim.finish`(모프·표정, 알림, 본 소켓).
  각 단계는 앞 단계가 이번 틱에 돈 뒤에만 돌고, `anim.adjust`와 `anim.spring_bone`은 꺼도 되어 보정 없는 기본 자세를 볼 수 있습니다.
  SpringBone의 틱 간 흔들림 상태는 `SpringBoneComponent`를 따르는 `SpringBoneRuntimeComponent`에만 있고 `anim.spring_bone`만 이를 진행합니다.
  순서의 기준은 `AnimationStageOrder`(`AnimationEngine.h`)입니다.
- **표준 휴머노이드** `[완료]`: 엔진의 사람 규격은 VRM 1.0 휴머노이드 55본 뼈 규격(`HumanoidBoneId`, `+Y` 위, 엔진 축 규칙대로 `-Z` 정면, T-포즈 기준)이고 쿠커가 VRM·PM·Mixamo·UE·MPFB2·Rigify 뼈 이름을 이 규격으로 매핑합니다.
  샘플 게임·영상·테스트에 보이는 사람은 표준 마네킹 `ual_mannequin` 하나이고, 모든 휴머노이드 클립은 표준 애니메이션 뼈대 `mpfb2_human`에 들어 있어 리타깃으로 재생합니다.
  기본 캐릭터 캡슐(`content/config/character.json`)은 마네킹 키에 맞춥니다.
  검사: `[standard-humanoid]` 테스트.
- **오디오 (`plana::audio`)** `[완료 M8: 백엔드·오프라인 믹싱·오디오 클럭·.paudio·장치 출력 / 예정: 효과음·사운드 큐·3D 음향 · 차폐·잔향 M14 · 스트리밍 M26 · 보이스 가상화 M28]`: miniaudio를 PIMPL로 격리하고 장치 없이 호출 스레드에서 믹싱합니다.
  `audio.update` 시스템이 틱마다 믹싱한 프레임 수만큼 `world::AudioClock`을 진행시켜 클럭과 소리가 구조적으로 어긋나지 않고, 실시간 장치는 출력 링에서 듣기만 하며 틱 클럭이 장치 시계를 따라갑니다.
  `plana::audio`는 `plana::world`·`plana::physics`를 모르고 `plana::runtime`이 추출한 스냅샷만 받습니다.
- **런타임 게임 UI (`plana::ui`)** `[진행 M16]`:
  - **자체 ECS UI**: UI 노드는 엔티티, 배치·스타일·위젯 상태는 컴포넌트입니다.
    화면은 씬과 같은 JSON 형식의 `.ui.json` 파일이고 `Hot Reload`됩니다.
    외부 UI 라이브러리는 쓰지 않고 배치(Yoga)와 글자(FreeType SDF + HarfBuzz 셰이핑)만 라이브러리를 씁니다.
    `Text`는 문자열 표(`UiStringTable`)의 키와 인수만 담아, 화면에 보이는 문자열은 모두 번역 파일(콘텐츠 루트의 `loc/<언어>.json`)에서 옵니다.
    프로젝트의 기본 언어에 모든 키가 있어야 하고, 다른 언어는 없는 키를 기본 언어로 대체합니다.
    색·글꼴·크기는 노드에 두지 않고 `ui/styles.json`의 이름 붙은 스타일로만 고르며(`engine://`가 기본, `game://`가 이름으로 덮어씀), 화면이 없는 이름을 쓰면 불러오기 오류입니다.
    게임 UI와 작업 도구가 같은 기반을 쓰며, DevTools는 `plana::ui`가 텍스트 입력·긴 목록·도킹을 갖출 때까지 Dear ImGui를 씁니다.
  - **게임 월드와 분리**: UI 엔티티는 게임 `World`와 다른 UI 전용 월드에 있어 틱 되감기·세이브·멀티플레이 동기화에 들어가지 않습니다.
    `ui::UiWorld`는 런타임이 렌더러와 함께 만들고(그래픽이 없으면 없음) `ui::RegisterUi`로 컴포넌트·리소스·시스템을 받으며, 자기 `world::World`와 `UiStage` 단계 목록(Focus, Prepare, Layout, PostLayout, Stack)의 스케줄러를 렌더 프레임마다 실시간 UI 시계로 돌립니다.
    길이는 1920×1080 기준 픽셀이고 `UiScale`이 화면 픽셀로 바꾸며, 루트는 창의 `UiSafeArea` 안에 놓입니다.
    UI 그리기 목록은 렌더러의 게임 층으로 가고 DevTools는 도구 층에 그려, DevTools 뷰포트 모드에서는 게임 UI가 뷰포트 그림 위에 합성됩니다.
    UI는 게임 `World`를 직접 바꾸지 않고, 버튼의 `UiActionRequest`가 다음 틱에 게임으로 들어갑니다.
    게임 시스템은 화면 모델(리플렉션되는 `GameResource`)만 쓰고, `.ui.json`의 `UiBind`가 매 프레임 그 필드를 UI 컴포넌트 필드로 복사합니다.
    UI 이미지(`ImageNode`, 패널 스타일 이미지)는 구운 텍스처 키로 이름만 들고, 런타임이 `UiWorldConfig::ResolveImage`에 이어 준 `Renderer::ResolveUiImage`가 텍스처를 올려 무바인딩 번호를 돌려주므로 `plana::ui`는 렌더러를 모릅니다.
  - **그리기 격리 (2D 그리기 목록 하나)**: `plana::ui`는 `plana::render`를 참조하지 않고 2D 그리기 목록(버텍스·인덱스·시저·텍스처 핸들) 읽기 전용 스냅샷을 만들며, `RenderGraph`의 최종 오버레이 패스에서 Vulkan 1.3 + Bindless로 합성합니다(미니맵 등 오프스크린 RenderTarget 바인딩 지원).
    DevTools(ImGui)와 같은 그리기 목록 타입 `core::UiDrawList`(순수 데이터라 `core`에 있어 UI 모듈이 `render`를 링크하지 않음)를 써서 2D 그리기 경로가 하나입니다.
    명령마다 모양 종류(`UiShapeKind`: ImGui의 삼각형, 둥근 모서리·테두리·그라디언트·이미지를 그리는 사각형, 글리프 아틀라스의 SDF 글자)와 그 값을 담고, 새 효과는 새 종류 하나와 오버레이 셰이더 분기 하나로 붙습니다.
  - **AI-First & Headless 검증**: UI 엔티티와 위젯 상태는 씬 엔티티처럼 `Inspect()` JSON과 에이전트 명령으로 조회·패치되고, `PLANA_HEADLESS_ONLY`/CI에서 HUD 포함 오프스크린 Golden Diff를 검증합니다.
- **AI & 군중 (`plana::ai`)** `[예정: 정적 NavMesh·시야 감지·선언적 행동(적 NPC) M15 / 타일 스트리밍 NavMesh M26 / 교통·군중 M28]`: 정적 NavMesh와 장르 중립 선언적 행동(`.behavior.json`)으로 시작해 타일 기반 스트리밍 NavMesh, 차량 교통 그래프(Road Spline Graph), LOD 기반 군중 시뮬레이션(근거리 상세 AI + 원거리 통계적/간소화 시뮬레이션).

### 3.5 `plana::gameplay`, `plana::runtime` & `plana::net` (게임 모듈 분리 · 프레임 조율 · 멀티플레이)
- **정적 링크 엔진/게임 분리** `[부분: IGameModule 경계 M4 완료 · 게임 흐름 상태 M13 완료 · Stage 2 샘플 게임 2종 진행 중 / 세이브 슬롯 M17 · Stage 3~5 게임 · --server 후보]`: `engine/*`는 정적 라이브러리이고, 게임은 `games/<이름>/`에서 `IGameModule`을 구현해 엔진을 한 방향으로만 참조합니다(`games/* → gameplay`).
  게임 실행 파일은 `plana_project.json` 하나에서 `plana_add_game_project()`가 만들고, 범용 러너 `plana.exe`는 게임을 링크하지 않습니다.
  게임 전체에 걸친 설정(고정 틱 주기 `fixed_tick_hz`, 중력 `gravity_mps2`, 물리 한도 `max_physics_bodies`·`max_contacts`, UI 기준 해상도, 지원 언어 `languages`와 그 안의 기본 언어 `default_language`)은 모두 필수 항목이고, 생성된 `main()`이 구조체 하나(`runtime::GameProjectConfig`)로 `RuntimeConfig::Project`까지 넘기며 실행 중에는 바뀌지 않습니다.
  게임 DLL 동적 로드나 모든 게임을 한 바이너리에 넣는 방식은 쓰지 않습니다.
  게임 규칙이 필요한 씬은 그 게임의 `content/scenes/`에 두고 헤더의 `required_game_module`에 그 게임 이름을 적습니다.
  게임 이름은 `games/<이름>/` 폴더 이름 하나이고 `plana_project.json`의 `name`, `IGameModule::GetName()`, 게임 시스템 이름 접두사가 모두 같은 값입니다.
- **게임 흐름 상태**: 게임은 상태 enum 하나(메뉴·플레이·게임 오버)를 `GameComponentRegistrar::RegisterGameState`로 등록하고, 엔진이 현재 상태를 `gameplay::GameStateResource` 리소스에 둡니다(Bevy `States`).
  상태는 마지막 고정 틱 단계 `StateTransition`에서만 `GameStateChangeRequest`(게임 시스템의 `Sends<>`, 에이전트의 `world_send_request`)로 바뀌므로 한 틱의 시스템은 모두 한 상태에서 돕니다.
  게임 시스템은 한 상태에서만(`AddInState`) 또는 들어가고 나갈 때 한 번(`AddOnEnter`·`AddOnExit`) 돌고, `DespawnOnExit` 엔티티는 그 상태를 나갈 때 자식과 함께 사라집니다.
  씬을 다시 불러오는 일(다시 하기)은 `SceneLoadRequest`가 틱 사이에서 하며, 상태는 씬 불러오기를 넘어 남습니다.
- **일시정지**: 멈추는 방법은 하나, 시간이 0인 틱(`FixedTime::IsPaused`)이고, 멈추게 하는 쪽은 둘입니다: 도구(DevTools·에이전트의 `Runtime::SetSimulationPaused`)와 게임(`RegisterGameState`에 일시정지 상태로 등록한 상태에 있는 동안, 예: `Esc` 메뉴).
  둘은 따로 걸려 한쪽이 풀어도 다른 쪽은 남고, 게임이 멈춘 틱(`FixedTime::PausedByGame`)에서는 그 상태의 `AddInState` 시스템만 돌아 메뉴가 스스로 일시정지를 풀 수 있으며 UI는 매 프레임 실시간 시계로 계속 돕니다.
  게임 일시정지는 게임 상태에서 나오므로 입력 기록에는 도구가 준 시간만 남고, 리플레이가 같은 틱에서 다시 멈춥니다.
- **플레이어 참가와 스폰**: 씬 파일은 플레이어(`gameplay::PlayerComponent`)를 담지 않고, 캐릭터가 설 자리(`PlayerStart`)만 담습니다.
  같은 씬을 한 명이든 여럿이든, 다시 하기든 그대로 쓰고 나중에 접속한 플레이어도 같은 길로 들어오게 하려는 구조입니다.
  씬을 불러오면 엔진이 플레이어 슬롯 0을 참가시키고(슬롯 번호에서 정해지는 uuid), 게임은 `GameSystemRegistrar::AddOnPlayerJoined` 시스템(일시정지 중에도 돔)에서 캐릭터를 줍니다.
  스폰하는 길은 하나입니다: `FindPlayerStart`로 빈 자리를 찾고, 다른 스폰과 같은 `Commands::SpawnPrefab`으로 만들고, 게임이 `Player.Controlled`와 카메라 리그의 `Target`을 같은 곳에서 함께 씁니다.
  `PlayerStart`가 없는 씬(무대·룩데브처럼 보기만 하는 씬)은 정상이라 로그 없이 캐릭터를 만들지 않고 플레이어는 아무것도 조종하지 않으며, 다른 자리로 대신 놓지 않습니다.
  "조종하는 것이 없음"은 `Resolve(Controlled)`가 무효라는 한 가지 뜻입니다(비어 있든, 사라진 엔티티를 가리키든).
  씬에 놓인 캐릭터는 아무도 조종하지 않고, 엔진은 씬 캐릭터를 자동으로 조종시키지 않습니다.
  실행 중에 만들어진 엔티티(`RuntimeSpawned`: 프리팹 스폰과 엔진의 플레이어)는 씬 저장에서 빠지고, 그들을 가리키는 링크는 빈 값으로 저장됩니다.
- **게임이 쓰는 엔진 표면**: 게임 코드는 `plana::gameplay`와 그 `PUBLIC` 링크(`core`, `platform`, `asset`, `world`, `physics`, `anim`)의 헤더만 include할 수 있고, 그 밖은 구성 단계에서 실패합니다.
- **상태·명령·조회와 쓰기 주인**: 계속 유지되는 상태는 컴포넌트 필드, 한 번 내리는 명령은 요청(`Request`, 받는 시스템 하나가 가져감), 이번 틱에 일어난 일은 메시지(`Message`, 뒤에 도는 시스템 여럿이 읽음), 값을 묻는 일은 함수입니다.
  컴포넌트 값마다 쓰는 쪽은 한 모듈이고, 다른 쪽은 읽기만 합니다(3.3 "컴포넌트 분리 기준").
  시스템은 `World` 대신 뷰(`world::SystemWorld`, 게임은 `gameplay::GameWorld<Reads<...>, Writes<...>, Sends<...>>`)를 받습니다.
  선언하지 않은 컴포넌트는 컴파일되지 않고 `Reads`는 const로만 오며, 쓰기 열쇠가 있는 컴포넌트를 `Writes`에 적은 뷰는 그 주인 모듈의 열쇠로만 만들어집니다.
  도우미 함수는 더 좁은 뷰를 받고, 넓은 뷰는 그 뷰로 바뀝니다.
  엔진 시스템이 계산해 쓰는 값은 모두 주인 모듈의 `<Name>RuntimeComponent`에 두고, 그 모듈만 가진 쓰기 열쇠로만 쓸 수 있습니다(이름·열쇠·`Transform`과 카메라의 주인 규칙: AGENTS.md 규칙 `write-owner`).
  엔진이 정하는 World 리소스도 같은 열쇠를 답니다(`using WriteKey = ...;`): 시계(`FixedTime`, `FrameTime`)와 런타임이 넘기는 입력(`gameplay::DrawnCameraInput`)은 어느 시스템도 쓰지 못하고, `ActiveCamera`는 `world.select_active_camera`, `DrawnCamera`는 `gameplay.drawn_camera`만 씁니다.
  값 하나에 쓰는 쪽이 하나여야 되감기·리플레이·복제가 "누가 이 값을 바꿨나"를 따지지 않고, 다른 모듈은 요청으로만 그 값을 움직입니다.
  어느 모듈이 계산할지는 한 질문으로 정합니다: **이 값을 그리기 말고 다른 쪽(게임 규칙, DevTools·에이전트 조회, 네트워크, 리플레이, 다른 렌더러)도 알아야 하나?**
  그렇다면 주인 모듈의 시스템이 계산해 자기 컴포넌트·리소스에 둡니다(그릴 카메라는 `gameplay.drawn_camera`, 래그돌이 넓히는 컬링 반경은 `physics::RagdollRuntimeComponent::GetDrawBoundsRadiusM`).
  `render_extract`에는 그리기만을 위한 변환(틱 사이 보간, 거르기, GPU 형식으로 바꾸기)만 둡니다: 기능 모듈에서는 데이터 헤더(`*Component.h`, `*Components.h`)만 include하므로 그 모듈의 시스템·서비스·도우미를 부를 수 없고, 필요한 값은 주인이 계산해 둡니다(`cmake/CheckArchitecture.cmake`).
  플레이어 입력을 캐릭터에 넣는 일은 게임 코드이고(엔진 도우미 `gameplay::ApplyPlayerCharacterInput`을 게임이 자기 시스템으로 등록), 캐릭터 물리는 이동 방향·속도·숙이기만 받으므로 AI와 네트워크가 같은 입구로 캐릭터를 움직입니다.
- **게임 전체 상태**: 엔티티에 속하지 않는 게임 전체 상태(모은 열쇠 수, 추적자 경계 단계, 현재 목표)는 게임 리소스(`world::GameResource`)에 둡니다.
  게임 모듈이 `OnRegisterComponents`에서 `gameplay::GameComponentRegistrar::RegisterGameResource`로 등록하고, 게임 시스템은 컴포넌트처럼 뷰의 `Reads`/`Writes`에 적고 `GetResource`로 읽고 씁니다.
  반사 타입이라 `Inspect`·지문·세이브·되감기가 이름으로 보고, 씬을 불러오면 기본값으로 돌아갑니다.
  `IGameModule` 멤버 변수에는 상태를 두지 않습니다.
  게임 전체가 한 벌만 쓰는 밸런스 값은 `RegisterTuning`으로 등록한 튜닝 리소스(`game://config/<이름>.json`)이고, 게임 모듈에는 초기화·종료 훅이 없습니다(등록 함수, 시스템 등록, `Inspect`뿐).
- **게임 → 엔진 명령** `[완료]`: 게임 코드가 엔진 기능(애니메이션, 물리, 오디오, UI, 파티클)에 명령하는 방법은 하나입니다.
  계속 유지되는 상태(엔티티에 켜 둔 이펙트, 이후 사운드 이미터·애니메이터 파라미터)는 컴포넌트 필드에 쓰고, 한 번 일어나는 일(이펙트 한 번 재생, 버스트, 효과음 한 번, 공격 트리거)은 요청을 `World::SendRequest`로 보냅니다.
  요청은 `<기능><동작>Request` 이름의 반사(reflection) 가능한 일반 데이터 구조체(`particles::ParticlePlayRequest`, `anim::AnimationActionRequest`, `physics::CharacterJumpRequest`)이고, 대상 엔티티는 `EntityRef`로 적으며, 가져가는 엔진 시스템이 등록해 에이전트도 이름으로 보냅니다(`world_send_request`).
  요청 타입마다 가져가는 시스템은 하나뿐이고(뷰의 `Takes<...>`), 보낸 순서대로 고정 틱 안에서 처리되므로 즉시 호출과 달리 결정적이고 리플레이·네트워크로 그대로 옮길 수 있습니다.
  바로 답이 필요한 조회(레이캐스트, 주변 찾기, 지금 애니메이션 상태)는 읽기 전용 함수를 바로 부릅니다.
  `GamePhysics`는 조회만 하고, 물리가 움직이는 엔티티의 순간 이동은 `physics::TeleportRequest`, 속도 바꾸기는 `physics::SetVelocityRequest`로 보냅니다.
  `GamePhysics`에는 즉시 호출하는 명령 퍼사드를 더하지 않습니다.
- **엔진 → 게임 메시지**: 이번 틱에 일어난 일(물리 접촉 `physics::CollisionMessage`, 애니메이션 알림 `anim::AnimationNotifyMessage`)은 쓰는 시스템이 `World::WriteMessage`로 남기고, 읽는 시스템은 `Reads<...>`에 메시지 타입을 적고 `ReadMessages`로 읽습니다(Bevy `Message`).
  스케줄러가 읽는 시스템을 쓰는 시스템 뒤에 두므로 각 메시지를 일어난 틱에 정확히 한 번 보고, 콜백(옵저버)이 아니라 숨은 호출 순서가 생기지 않습니다.
  메시지는 반사 가능한 일반 데이터라 에이전트도 이름으로 읽습니다(`world_read_messages`).
  메시지는 시스템만 쓰고, 에이전트가 반응을 보려면 `sim_step` 입력으로 진짜 사건을 일으킵니다.
- **무중단 `Hot Reload` + Fast Restart** `[부분: 씬·Tuning JSON·에셋 매니페스트 Hot Reload M2~M6 · Slang 셰이더 Hot Reload M7 완료 / IGameModule 상태 훅 M17 · Fast Restart·틱 되감기 M21 · UI Hot Reload M16 예정]`: 데이터(`Tuning`·씬·재질 JSON)와 셰이더·UI 변경은 재시작 없이 `Hot Reload`로 반영합니다.
  C++ 변경은 DLL 언로드 대신 Ninja 증분 빌드 뒤 실행 중 월드를 리플렉션 이름 기준 JSON으로 저장·복원해 이어 갑니다(Fast Restart).
  재빌드 없이 처음 상태로 되돌리는 씬 재시작은 틱 스냅샷의 0틱 복원으로 별개입니다.
  셰이더 `Hot Reload`는 전체를 다시 컴파일해 모두 성공했을 때만 교체합니다.
- **런타임 조율 계층 (`plana::runtime`)** `[부분: Headless/Window 모드·8단계 루프 완료 / 리슨 서버·Client 모드 M23 예정 / Server 모드 후보]`:
  - 모든 서브시스템의 초기화·프레임 루프·종료 순서를 소유하는 단일 Composition Root입니다.
  - 시뮬레이션·런타임 서브시스템은 **전역 싱글턴 없이 인스턴스가 소유**합니다(대상과 예외 목록은 AGENTS.md 규칙 `no-singletons`).
    네트워크/에이전트 포트와 로그 인스턴스 태그는 `RuntimeConfig`로 주입하여 단일 PC 내 단일·다중 프로세스 멀티플레이 디버깅을 지원합니다.
  - `CLI`, `DevTools`, `Agent`, 게임 클라이언트, 멀티플레이 전용 서버(Dedicated Server)가 모두 동일한 `Runtime`을 설정(`RuntimeConfig`: Headless / Window / Server / Client)만 바꿔 구동합니다.
  - Headless 시각 검증 시에는 오프스크린 Vulkan(또는 Lavapipe)을 활성화하고, 순수 전용 서버 구동 시에는 `RuntimeConfig`에서 렌더링·오디오·UI 서브시스템 초기화를 생략(시뮬레이션 전용 모드)하여 GPU 드라이버 없는 경량 서버 환경에서도 실행되게 합니다.
  - 모듈 둘 이상을 잇는 엔진 시스템(플레이어 캐릭터 입력, 루트 모션 인계, 휴머노이드 후처리, 래그돌 전환, 카메라 초점, 타임라인, 렌더 추출)은 `runtime.*` 이름으로 `plana::runtime`이 등록합니다.
  - **모듈 등록 함수 (확정)** `[예정]`: 한 모듈 안에서 끝나는 엔진 시스템과 그 컴포넌트·튜닝은 그 모듈의 등록 함수 하나(Bevy 플러그인처럼)가 등록하고, `plana::runtime`은 그 함수들을 순서대로 부르기만 합니다.
    모듈은 모두 정적 라이브러리로 두고 DLL 플러그인은 쓰지 않습니다.
    `RuntimeConfig`로 건너뛸 수 있는 모듈은 실제로 빠지는 경우가 있는 `plana::ui`·`plana::render`·`plana::audio`뿐이고, `plana::physics`·`plana::anim`은 등록 함수만 두고 항상 부릅니다.
    모듈은 시스템의 단계만 정하고 순서는 `plana::runtime`의 단계 표가 정하므로, 순서를 보려면 표 하나만 읽으면 됩니다.
- **카메라 리그 (`plana::gameplay` `CameraRigEngine`)** `[완료]`: 장르 중립 리그 둘(`ThirdPersonCamera`, `FirstPersonCamera`)의 팔 길이·시점 한계·감도·화각은 리그 컴포넌트 필드라, 카메라마다 다르게 두고 `entity_patch`나 프리팹으로 고칩니다.
- **멀티플레이 & 네트워킹 (`plana::net`)** `[예정 M23, 아래 3대 원칙은 지금부터 지킴]`:
  - **서버 권위(Server-Authoritative) + 클라이언트 예측/보간** 구조를 기본으로 하며, Headless `plana::runtime`이 곧 전용 서버 역할을 수행합니다.
    M23에서 실제 UDP 소켓과 단일 PC 디버깅·자동 테스트용 인메모리 가상 소켓(지연·패킷 손실 주입)을 동일한 `INetTransport` 인터페이스로 분리합니다.
  - **동기화 방식**: 목표는 많은 NPC와 플레이어가 함께 돌아다니는 오픈월드(GTA류)이므로, 모든 클라이언트가 같은 입력으로 같은 결과를 내야 하는 락스텝 대신 서버가 상태를 정하고 클라이언트에 복제하는 상태 동기화를 씁니다.
    그래서 플랫폼 간 결정적 물리는 요구하지 않습니다(같은 빌드·같은 플랫폼 결정성은 리플레이·테스트용으로 계속 유지).
    예측·보간 등 넷코드 자체는 M23, 관심 영역(AOI) 선별 복제는 M26 스트리밍과 함께 정합니다.
  - **지금부터 지키는 3대 원칙** (넷코드가 없어도 저장·프리팹·리와인드·리플레이에 똑같이 필요):
    1. **게임 상태는 고정 틱에서만 바뀌고, 렌더링은 읽기만 합니다**: 시뮬레이션 상태(게임플레이·물리·네트워크가 읽는 모든 것)는 `SystemScheduler`의 고정 틱 시스템에서만 바꾸고(AGENTS.md 규칙 `scheduled-systems`), `Extract`는 읽기 전용 추출입니다.
       엔진·게임 시스템이 읽는 시간은 `FixedTime`(고정 틱)과 `FrameTime`(렌더 프레임) World 리소스뿐입니다(`plana/world/Time.h`, Bevy `Time<Fixed>`·`Time`).
       프레임마다 도는 예외는 화면 쪽 상태(자유 카메라, 카메라 초점)와 아무것도 되읽지 않는 표시 전용 캐시(파티클)뿐입니다.
       시스템 밖에서 월드를 바꾸는 길은 에이전트 명령과 DevTools 조정뿐이며, 둘 다 틱 사이 프레임 경계에서 적용되는 저작 변경이라 게임 코드가 따라 할 패턴이 아닙니다.
       게임 코드는 시계·스레드·파일·시드 없는 난수·변경 가능한 전역 상태를 쓸 수 없고 `Reads`에 적은 `world::FixedTime` 리소스, 뷰의 `MakeTickRandom`, `gameplay::GamePhysics` 서비스를 씁니다(`cmake/CheckArchitecture.cmake`, clang-tidy `custom-game-*`).
       틱 주기는 게임의 `fixed_tick_hz`이고(게임 없는 `plana.exe`·엔진 테스트는 `core::DefaultFixedTickHz` 60Hz, 개발 빌드는 `--tick-rate`로 바꿈, 리플레이는 주기가 다르면 거부), 틱 길이는 `FixedTime::StepSec`에서만 읽으며 한계값은 틱당이 아니라 초당으로 적습니다(AGENTS.md 규칙 `tick-rate-from-time`).
       틱 사이에 그리는 프레임(60Hz 틱 위의 144Hz 화면)은 `Extract`가 엔티티와 카메라를 이전 틱과 마지막 틱 사이에서 `FrameTime::InterpolationAlpha`로 섞어 그립니다(렌더 보간, Godot 물리 보간·Bevy 고정 틱 보간).
       섞는 법은 `plana/world/DrawPose.h` 한 곳이고, 활성 카메라를 어디에 그릴지(리그가 아직 틱이 안 가져간 시선만큼 미리 돈 모습 포함)는 `gameplay.drawn_camera`가 `Extract` 맨 앞에서 `world::DrawnCamera`에 씁니다.
       틱이 돌지 않은 프레임과 캡처는 스케줄러의 `Animation` 단계를 시간 0으로 한 번 돌려(Bevy의 프레임 스케줄과 같은 생각), 틱 사이의 편집과 막 불러온 에셋을 같은 시스템으로 반영합니다.
       섞은 자세는 화면에만 쓰여 시뮬레이션·물리·피킹은 틱 상태(`GlobalTransform`)를 쓰므로, 화면 주사율이 게임 결과를 바꾸지 않습니다.
       카메라 리그 시점만은 마지막 틱 시점에 아직 틱이 가져가지 않은 시점 입력을 더해 그려 마우스가 틱을 기다리지 않고, 그 입력을 가져가는 틱이 같은 시점을 계산합니다.
    2. **엔티티는 안정 ID(`Uuid`)로 가리킵니다**: `EntityId`는 한 프로세스 안의 슬롯 번호라 파일·스냅샷·다른 프로세스로 보내지 않습니다.
       한 `Uuid`는 한 엔티티이고, 만든 곳마다 `Uuid` 규칙이 하나입니다(편집 = OS 난수, 실행 중 생성 = 시드 수열, 씬 생성 스크립트 = 씬·엔티티 이름의 UUID v5, 프리팹 인스턴스 안 = `Hash(인스턴스 루트 Uuid, 프리팹 안 로컬 Uuid)`(M12)).
    3. **플레이어 입력은 명령으로 받습니다**: 게임플레이는 틱마다 고정된 `InputFrame`을 `InputActionMap`으로 푼 이름 있는 액션·축만 읽습니다.
       게임 모듈은 원본 키를 볼 수 없고, 싱글플레이·리플레이·AI 에이전트·네트워크 입력이 같은 경로를 탑니다.
       플레이하는 사람은 언리얼 PlayerController처럼 `Player` 엔티티(입력 슬롯 + 지금 조종하는 엔티티 `controlled`)이고, 게임은 입력을 플레이어마다 `PlayerInputs` 리소스의 `ForPlayer(Player)`로 읽습니다.
       슬롯 0은 이 기기의 입력(리플레이가 기록하는 유일한 슬롯), 나머지 슬롯은 `Runtime::SubmitPlayerInput`으로 받습니다.

### 3.6 `plana::agent` & `plana::cli` (AI-First 제어 계층)
- **명령/쿼리 프로토콜** `[완료 M2]`: JSON-RPC 2.0 명령(`world_query`, `subsystem_inspect`, `entity_*`, `prefab_*`, `sim_*`, `scene_*`, `tuning_*`, `material_*`, `render_capture`, `capture_*`, `replay_*`, `timeline_*`, `log_*`, `engine_*`)을 둡니다.
  모든 호출은 도구의 `InputSchema`로 먼저 검사하고 트랜잭션으로 실행하며, 도구마다 종류가 있습니다: query(읽기), edit(`entity_spawn`·`entity_patch`·`entity_despawn`·`prefab_spawn`·`prefab_create`, 변경 세트에 기록), control(실행 중인 엔진을 움직이고 저장되지 않음).
  요청은 `Runtime` 메인 스레드의 프레임 경계에서 실행합니다.
  IPC 포트는 `RuntimeConfig`로 주입합니다.
- **도구 이름**: 도구마다 snake_case 이름 하나만 씁니다(MCP 도구 이름 = JSON-RPC 메서드, `.`은 받지 않음).
  살아 있는 상태를 읽는 도구는 `_inspect`(`entity_inspect`, `subsystem_inspect`(튜닝·타임라인 포함), `material_inspect`, `replay_inspect`, `perf_inspect`), 저장된 기록을 읽는 도구는 `_read`(`log_read`, `capture_read`), 엔티티 목록 검색은 `world_query`입니다.
  엔티티를 가리키는 도구는 `uuid`만 받습니다(이름은 `world_query`로 uuid를 찾음).
  기준 엔티티 공간의 위치·회전을 월드 값으로 바꾸는 것은 읽기 전용 `entity_local_to_world`입니다.
  엔티티 생명주기는 ECS 이름을 따라 `entity_spawn`/`entity_despawn`입니다.
- **AI 직접 플레이 경로** `[완료 M9]`: `sim_step` 한 번이 입력(원시 키 또는 액션·축 이름) → 진행 → 관찰을 닫습니다.
  게임 규칙 상태는 `IGameModule::Inspect`로 봅니다.
- **실행 옵션과 진입점 (`plana::launch`)** `[완료]`: 모든 실행 파일(`plana`, 게임)의 명령줄 옵션은 `plana::launch`의 옵션 표 하나가 정의하고, 파싱과 `--help`가 그 표를 읽습니다.
  개발 빌드는 `plana::cli_lib`로 시작해 에이전트·MCP·DevTools·캡처를 붙이고, `PLANA_SHIPPING` 게임은 `plana::launch`만으로 시작하며 표에서 개발 전용인 옵션을 거부합니다.
  `PLANA_SHIPPING` 구성은 `plana::agent`·`plana::devtools`·`plana::cli_lib`를 만들지 않습니다.
- **MCP 서버 어댑터** `[완료 M2]`: RPC와 1:1로 대응하는 MCP 도구(`world_query`, `entity_spawn` 등)로 엔진을 직접 구동(`plana --mcp --render`)하거나, 실행 중인 엔진의 에이전트 서버가 MCP를 직접 답합니다.
  개발 빌드의 창 실행은 늘 에이전트 서버를 열어 토큰 파일로 알립니다.
  에이전트 세션(`.mcp.json`, Codex·Gemini는 각자의 설정)과 DevTools AI 채팅(`--port`)은 파이썬 중계 `scripts/plana_mcp.py`로 그 서버에 붙습니다(포트를 안 주면 가장 최근에 실행된 엔진, 재시작 후 다시 찾음).
  중계는 엔진 실행 파일을 잡지 않으므로 세션이 열려 있어도 빌드가 막히지 않습니다.
- **DevTools AI 채팅 (주 작업 방식)** `[완료: 채팅 창·에이전트 중립 연결(ACP)·MCP 자동 연결·승인 버튼·재빌드 후 재시작 / 멈춘 자리에서 이어 하기는 M21 Fast Restart]`: DevTools 창이 사용자의 로컬 AI 코딩 에이전트를 Agent Client Protocol로 연결하고, 같은 엔진 인스턴스의 MCP 브리지를 넘깁니다.
  엔진은 LLM을 직접 부르지 않고 API 키도 다루지 않습니다.
  플레이 중 고치기 도구로 재빌드 후 재시작(`engine_rebuild_restart`), AI 답변 하나 되돌리기, 엔진 로그 읽기(`log_read`), 크래시 기록(`scratch/crashes/`)이 있습니다.
- **IPC 연결 인증 & 경로 제한** `[완료 M7]`: 실행마다 만든 랜덤 토큰을 담은 `agent.auth`가 첫 메시지여야 하고, RPC의 파일 경로는 VFS 마운트 안의 논리 경로만 받습니다.
  위협 모델은 웹 페이지와 다른 OS 계정입니다.
- **DevTools 통합 경계 & Scope Cap (`plana::devtools`)** `[부분: 도킹 뷰포트·리플렉션 Inspector 패널·Tuning 슬라이더·Content Browser 완료 / 에디터 명령 층 M21 · 플레이·편집 모드·피킹·3D 기즈모·사람 편집 UI M22 예정]`: DevTools는 실행 중인 게임 위에서 보고 고치는 도구이고, 사람(아티스트·레벨 디자이너 포함)과 AI가 같은 월드를 함께 편집하는 곳입니다.
  대규모 저작은 에이전트(씬 JSON을 직접 고치거나 편집 명령으로)와 Blender(에셋만, 씬은 만들지 않음)가 맡고, 씬을 만드는 스크립트는 두지 않습니다.
  `PLANA_HEADLESS_ONLY`·`PLANA_SHIPPING` 빌드에서 빠지고, `core::UiDrawList`로 렌더 그래프에 그립니다.
  - **에디터 명령 하나, 입구 두 개 (AGENTS.md 규칙 `shared-editor-commands`)**: 모든 엔진 명령은 등록된 명령 하나이고, DevTools UI와 에이전트 MCP 도구는 같은 명령을 부릅니다.
    대상은 월드 편집(엔티티 생성·삭제·패치, 컴포넌트 추가·제거, 프리팹 스폰·생성, `Tuning` 패치), 데이터 파일 값(프리팹·파티클·머티리얼·애니메이션 그래프 파라미터·`.ui.json` 화면), 실행 제어(일시정지·틱 진행·속도·되감기·씬 재시작), 확인 도구(캡처·입력 기록과 재생·로그)입니다.
    AI가 할 수 있는 것은 사람도 할 수 있고, 반대도 같습니다.
    명령 호출과 되돌리기 한 칸마다 누가 했는지(`EditSource`: Human·Agent)를 명령이 들어오는 입구(DevTools·에디터 UI, 에이전트 IPC 서버·MCP 브리지)가 자동으로 채우며, MCP 도구 인자에는 없어 AI가 넘기지 않고, 되돌리기 목록·로그·기록 패널에 보입니다.
    사람은 손으로 만든 패널보다 범용 Inspector와 명령 검색창으로 먼저 닿고, 새 DevTools 동작은 에이전트 도구를 부릅니다(Content Browser 끌어다 놓기는 `prefab_spawn`).
    공유 명령 층(ROADMAP M21)이 들어오기 전까지 예외는 둘입니다: Inspector의 필드 직접 쓰기와, DevTools 실행 제어(재생·일시정지·정지·틱 진행·속도)가 `DevToolsCommand`로 `Runtime`을 직접 부르는 것입니다.
    명령 등록부 하나에서 MCP 도구 목록과 DevTools 명령 검색창이 함께 나오고, Inspector는 리플렉션에서 자동으로 그려 컴포넌트마다 패널을 손으로 만들지 않습니다(Blender 오퍼레이터, Godot Inspector 방식).
    C++·새 시스템 작성과 노드 그래프를 처음부터 짜는 일은 대칭 대상이 아니고 AI(텍스트) 몫입니다.
    그래프 안의 값 조정은 사람도 합니다.
  - **사람과 AI가 함께 고칠 때**: 되돌리기 기록이 하나라 누가 고쳤든 시간 역순으로 되돌리고, 사람이 잡고 있는 엔티티를 AI가 바꾸면 그 명령이 실패해 서로의 작업을 덮지 않습니다(ROADMAP M21).
  - **손으로 만드는 UI의 상한선**: 리플렉션 Inspector(컴포넌트 추가·제거 포함), `Tuning` 슬라이더, 진단, 뷰포트 피킹·다중 선택·트랜스폼 기즈모, 복제·삭제, Content Browser(프리팹 끌어다 놓기), 되돌리기·다시 하기까지입니다.
    에셋 하나를 미리보기 장면에 띄우는 공용 에셋 에디터(M22 후보, 프리팹 먼저)는 이 상한선 안이고, 그 위에 붙는 곡선·그라디언트·애니메이션 이벤트 타임라인도 공용 위젯으로만 둡니다.
    종류마다 따로 만든 프리뷰 패널, 지형·스플라인·노드 그래프 편집·시퀀서 같은 저작 UI는 두지 않고, 하위 엔진 모듈은 도구 이름을 참조하지 않습니다.
  - **이름**: 사람이 씬을 직접 편집하는 기본 기능(기즈모·뷰포트 선택·프리팹 끌어다 놓기)이 들어가는 M22에서 DevTools를 Editor(`plana::editor`)로 바꿉니다.
    그 전까지는 DevTools입니다.
- **뷰포트 입력 포커스 (`plana::devtools`)** `[완료]`: 언리얼 Play In Editor·유니티 Game 뷰처럼 사람의 키보드·마우스는 3D Viewport에 포커스가 있을 때만 게임(과 자유 카메라)에 갑니다.
  에이전트·테스트가 `Platform::InjectInput`으로 넣은 입력(`InputFrame::Injected`)은 포커스와 상관없이 게임에 갑니다.
- **통일 편집 모델 (Pending Changes)** `[부분: 변경 세트(world::SceneEditSet, 에이전트·Inspector) 완료 / 항목별 폐기·표시 M22 예정]`: 사람과 에이전트의 변경은 실행 중인 월드에 바로 적용되고 같은 변경 세트(`Runtime::GetSceneEdits()`)에 쌓이며, 저장(`scene_save`, DevTools `Ctrl+S`)은 그 필드만 씬 파일에 되씁니다.
  시뮬레이션이 움직인 값은 저장하지 않습니다.
  에이전트는 요청받았을 때나 헤드리스 일괄 작업이 끝날 때만 저장합니다.
- **오프라인 쿠커 분리 (`tools/cooker`)** `[부분: glTF/VRM 메시·텍스처·스킨·모프·SpringBone 쿠킹 M3~M6 완료 / .paudio·.vmd M8 완료 · 오프라인 .spv M20 · BC 압축 M20 예정]`: 임포터·텍스처 압축·메시 최적화·오디오 인코딩은 `tools/cooker`에 두고 바이너리 형식만 `plana::asset`과 공유합니다.
  런타임은 쿠킹된 바이너리만 읽습니다.
- **배포 패키징 & 가상 파일시스템(VFS) 경계** `[부분: VFS·샌드박스·원자적 저장 M2~M3 · PLANA_SHIPPING 구성 완료 / .pak M20 예정]`: 씬·튜닝·에셋은 실행 파일 기준 논리 경로로만 읽고 씁니다.
  콘텐츠 경로와 쿠킹된 에셋 키는 출처 접두어를 붙입니다: `engine://`는 루트 `content/`, `game://`는 실행 중인 게임의 `games/<이름>/content/`이며, 접두어 없는 경로는 실패합니다(AGENTS.md 규칙 `game-projects`).
  내장 도형도 `engine://primitives/*` 키입니다.
  배포 빌드는 `.pak`을 쓰고 agent·devtools·런타임 셰이더 컴파일러를 뺍니다.
- **테스트 전용 씬**: 테스트·골든·벤치마크만 쓰는 엔진 씬은 [tests/scenes/](../tests/scenes)에 두고, `content/scenes/`에는 사람이 열어 보는 씬만 둡니다.
- **시각 검증 파이프라인** `[완료 M1]`: 테스트 씬을 Headless로 렌더링해 골든 이미지와 비교하고 CI가 판정합니다.
- **캡처 메타데이터 (Capture Metadata)** `[완료]`: 엔진이 저장하는 모든 PNG에 화면을 다시 띄우는 데 필요한 정보(빌드, 씬, 틱, 카메라, 타임라인, 모든 World 튜닝 리소스)를 JSON으로 넣고, 에이전트는 `capture_read`/`capture_restore`로 읽고 되살립니다.
- **입력 리플레이 (Input Replay)** `[완료]`: 시작 상태와 틱마다 풀린 입력 액션만 기록해(3.5 원칙 3) `replay_save`/`replay_play`로 같은 장면을 다시 돌리고, 끝 상태 해시로 같은지 확인합니다.
  튜닝 변경은 그 틱 앞에 기록해(`tuning_changes`) 리플레이가 다시 하고, 다시 하지 못하는 월드 편집·핫 리로드만 `unrepeated_changes`로 알립니다.
- **오프라인 영상 출력 (Offline Movie Output)** `[완료]`: `plana --write-movie <DIR>`이 결정적 클럭으로 모든 프레임과 정확히 맞는 소리를 저장하므로 GPU 없는 CI에서도 영상을 만듭니다.
  `--frame-rate <HZ>`는 틱 주기와 다른 가상 화면 주사율로 렌더 보간이 들어간 영상을 만듭니다(소리는 최대 1틱 늦을 수 있음).

---

## 4. 기술 스택 및 빌드 전략 (Tech Stack & Build)

| 영역 | 선택 | 선정 이유 |
| --- | --- | --- |
| **언어** | C++23 베이스라인 | AAA 업계 표준, 크로스플랫폼 컴파일러 호환성 및 메모리/SIMD/GPU 제어력 확보 |
| **컴파일러 (1차)** | MSVC (Visual Studio 2022+) / Clang-CL | Windows 네이티브 디버깅 및 빠른 진단 메시지 |
| **빌드 시스템** | CMake + Ninja + CMakePresets | CLI/CI/에이전트 친화적, 초고속 증분 빌드 |
| **Debug 빌드** | `core`·`world`·`physics`·`anim`·`runtime`·`render`·`render_extract`와 Jolt는 Debug에서도 최적화(`plana_optimize_in_debug`, 어설션·Debug 검사는 유지) | 실행기는 Debug 빌드로 씬을 열므로 캐릭터·물리가 Debug에서도 60 FPS로 돌아야 함 |
| **의존성 관리** | vcpkg (Manifest Mode, 특수 커스텀 시 `third_party/` 예외 허용) | 대형 오픈소스 바이너리 캐싱 + 재현 가능한 빌드 환경 |
| **플랫폼 & 입력** | SDL3 (`sdl3[vulkan]`, 얇은 `plana::platform` 래퍼, `vcpkg` `window` feature 분리) | Windows/Linux/게임패드/Vulkan Surface 지원 + `PLANA_HEADLESS_ONLY` 빌드 시 SDL3/GUI 의존성 완전 제거 |
| **플랫폼 지원 범위** | Windows: 창 모드 + Headless (CI 검증) / Linux: Headless (CI 검증), 창 모드는 **실험적** | Linux 창 모드(`linux-debug`/`linux-release` 프리셋, SDL3 + Dear ImGui)는 프리셋만 제공하며 CI로 빌드·실행을 검증하지 않음. Linux Headless는 데디케이티드 서버 후보와 GCC/clang-tidy 이중 컴파일러 검증 기반으로 유지. 콘솔·모바일은 지금 계획에 없고, 필요해지면 그때 검토 |
| **그래픽스 API** | Vulkan 1.3 (단일 백엔드) + Volk + VMA + Validation Layers + Slang (SPIR-V) + LodePNG | 전역 `VULKAN_SDK` 무의존 재현성 + 멀티 백엔드 복잡도 제거 + Slang 모듈·리플렉션 + Headless CI(Lavapipe) 시각 검증 |
| **수학 / 물리 / JSON** | GLM + Jolt Physics + nlohmann/json | 검증된 고성능 오픈소스 활용으로 핵심 차별화 영역에 집중 |
| **에셋 쿠킹 (`tools/cooker`)** | fastgltf + stb (`stb_image`) + meshoptimizer (`vcpkg` `cooker` feature 분리) | glTF 2.0 임포트, JPEG/PNG 텍스처 디코딩 및 메시 버텍스 캐시·LOD 최적화(런타임 `plana::asset` 무의존 분리, Content-Addressed `.passet` 생성) |
| **오디오 (`plana::audio`)** | miniaudio (MIT-0) + libopus (BSD) *(선택적 Steam Audio DSP 확장)* | `PLANA_HEADLESS_ONLY`/CI용 내장 Null Offline 결정적 믹싱, 제로 외부 의존성 정적 링크, 48kHz 고압축 스트리밍 및 커스텀 DSP 확장성 |
| **게임플레이 로직** | C++23 네이티브 단일 언어(`STATIC` `IGameModule`) + 선언적 JSON `Tuning` / `Hot Reload` + 재빌드 후 이어 플레이(Fast Restart) | 스크립트 VM/바인딩 및 DLL ABI 복잡도 제거, ECS 인라인 성능·AI 단일 언어 디버깅 극대화 |
| **게임·도구 UI (`plana::ui`)** | 자체 ECS UI + Yoga 배치 + FreeType·HarfBuzz·SDF 글자 (후보, M16) | 씬과 같은 엔티티·컴포넌트·`.ui.json` 형식이라 AI가 UI도 같은 도구로 다룸, 게임 UI와 DevTools 공용 기반, 게임 월드와 분리 |
| **런타임 DevTools UI (`plana::devtools`)** | Dear ImGui (`imgui[docking-experimental,sdl3-binding]`, `vcpkg` `window` feature 분리) | 도킹 창 하나, 씬은 일시정지로 열리고 재생·일시정지·정지·틱 진행(`F1` 도움말) · 리플렉션 인스펙터 · `Tuning` 슬라이더 · 3D 트랜스폼 기즈모 Patch-Back 상한선 고정(중량급 저작 UI 미구축), `core::UiDrawList` Bindless 격리 및 `PLANA_HEADLESS_ONLY` 완전 제거 |
| **테스트** | Catch2 | 간결한 문법, 유닛/통합/렌더 회귀 테스트 자동화 |
| **프로파일링** | Tracy Profiler (`tracy[on-demand]`, `PLANA_ENABLE_TRACY` 옵션 토글) | CPU/GPU 프레임 타임 실시간 및 Headless 캡처 (`plana::core::Profiler` 헤더 격리) |
| **포매팅/린트** | `clang-format`, `clang-tidy`, Python은 `ruff` | AI 생성 코드의 일관성 및 품질 자동 강제 |

### 4.1 명령어 모음

매일 쓰는 빌드·테스트·포맷 명령은 [AGENTS.md](../AGENTS.md) 1절에 있고, 나머지 실행 명령은 여기 모읍니다.

```powershell
# Release build + 1080p >= 60 FPS gates (-Benchmark Pbr | Toon | Stage, default All)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-release
powershell -ExecutionPolicy Bypass -File scripts/benchmark.ps1

# Launcher (AI agents: pass -NonInteractive) and opening a registered game/sample project in DevTools (AI chat included)
.\run_plana.bat -NonInteractive
powershell -ExecutionPolicy Bypass -File scripts/launcher.ps1 -Action game:third_person_sample

# Offline movie (deterministic clock, every frame + exact audio, no GPU needed on CI) -> scratch/video/<name>/ frames + audio.wav, then MP4 (needs ffmpeg)
.\build\windows-debug\bin\plana.exe --scene tests/scenes/stage_timeline.scene.json --write-movie scratch/video/stage_clip --frames 900 --warmup-frames 30
python scripts/encode_movie.py scratch/video/stage_clip

# Real-time window recording with system audio -> scratch/video/<scene>_realtime.mp4 + .json (recorder drops vs engine hitches; needs ffmpeg, e.g. ShareX's)
powershell -ExecutionPolicy Bypass -File scripts/record_realtime.ps1 -Scene tests/scenes/stage_timeline.scene.json

# Look-dev before/after: capture every lighting preset x shot, then build a compare page (docs/LOOKDEV.md)
python scripts/lookdev_capture.py --label before   # ... change + rebuild ...   --label after
python scripts/lookdev_compare.py --before scratch/lookdev/before --after scratch/lookdev/after

# Reproduction info inside any engine PNG (PrtScr in a window, render_capture, --capture); the agent tool capture_restore puts that view back (ARCHITECTURE 3.6, Capture Metadata)
python scripts/capture_info.py scratch/captures/screenshot_<time>.png

# Motion quality numbers of the Third Person Sample player (foot slide, sink/float, jerk, response times, joint directions) for each committed locomotion variant in tests/games/third_person_sample/motion_variants/ (<id>.variant.json: player component fields such as profiles, tuning patches); every scenario starts its animation over and the flat ones are the mean of three start times; printed and added to the CI job summary, never compared (motion is judged by video)
.\build\windows-debug\bin\plana_tests.exe "[motion_quality]"

# Locomotion variant batch (up to 10 <id>.variant.json in a scratch folder; format: tests/support/MotionVariant.h): measure, record a review movie each, encode, and write <folder>/page/index.html with each variant labelled <batch><n> (A1, A2, ...), its movie with buttons that play its worst foot slide, jerk and body snap at half speed and a graph of foot heights, speed and clip switches that follows the video, the numbers worse or better than the batch's first variant (or --baseline <metrics.json>) and their worst moments; `page` rebuilds only the page
python scripts/motion_variants.py run scratch/variants/<date> --batch A
python scripts/motion_variants.py page scratch/variants/<date> --batch A

# Headless-load every gitignored content/local scene (CI never sees them; -All adds committed scenes, -Render uses the GPU).
# scripts/build.ps1 runs it after every build: a scene that fails is backed up and converted with scripts/migrate_scenes.py,
# and one that still fails is flagged in the launcher menu.
powershell -ExecutionPolicy Bypass -File scripts/smoke_scenes.ps1
```

쿠커, CLI, MCP, DevTools 직접 실행:
```powershell
# Cook glTF 2.0 / VRM (.gltf/.glb/.vrm) into .passet + .avatar.json + asset_manifest.json (other content/models/* the same way).
# A `<model>.cook.json` sidecar assigns Toon part roles + FaceSdf/Ramp/MatCap textures (toon_test_kit; sources from scripts/generate_toon_test_kit.py).
.\build\windows-debug\bin\plana_cooker.exe --input content/models/pbr_test_kit/pbr_test_kit.gltf --output content/cooked --prefix engine://models/pbr_test_kit --json

# Headless inspect, golden diff (CTest already runs every golden via Catch2 "[golden]"), MCP stdio, DevTools
.\build\windows-debug\bin\plana.exe --frames 10 --inspect
.\build\windows-debug\bin\plana.exe --render --content-root content --scene engine://scenes/lookdev_day.scene.json --frames 8 --width 320 --height 240 --rpc '{"jsonrpc":"2.0","id":1,"method":"tuning_patch","params":{"domain":"render","patch":{"anti_aliasing":"None"}}}' --golden tests/golden/lookdev_day_medium_320x240.png --golden-diff scratch/diff.png
.\build\windows-debug\bin\plana.exe --render --mcp
.\build\windows-debug\bin\plana.exe --devtools --maximized --scene engine://scenes/default_sandbox.scene.json --agent-port 19777
```
An executable started with no arguments at all (double-click) opens a maximized window (`--window --maximized`): a game on its default scene, `plana.exe` on an empty world.
With any argument it runs headless unless `--window` or `--devtools` is given, so scripts pass their flags explicitly.
Game executables take the same options; a `PLANA_SHIPPING` build refuses the development ones (`--help` lists what it accepts).
Goldens are Lavapipe frames drawn with anti-aliasing off (`tests/support/TestGpu.h` `TurnOffAntiAliasingForGolden`, `CheckGoldenImage`), except the two FXAA / TAA goldens that guard anti-aliasing itself; Lavapipe is held to tight thresholds, a hardware GPU to relaxed ones.
Regenerate a golden only when the visual change is intended, and say why in the commit: delete the PNG, and the test fails and saves the frame as `missing_golden_<name>.png`, which Linux CI uploads in `test-images` and prints as `GOLDEN64` log lines; commit that frame (or run the test with `PLANA_CAPTURE_GOLDENS=1` on a Lavapipe device).
All flags: `plana.exe --help`.

선택 사항: `git config core.hooksPath scripts/githooks`를 켜면 커밋 전에 스테이징된 C++ 파일의 포맷을 검사합니다.

---

## 5. 저장소 디렉터리 구조 (Target Repository Layout)

```text
PlanaEngine/
├── cmake/                 # CMake 스타일 검증 및 빌드 헬퍼 모듈
├── content/               # 선언적 텍스트 원본 콘텐츠 (.scene.json, Tuning .json 등 VFS 루트)
├── docs/                  # 따라야 할 문서: 아키텍처 설계서(ARCHITECTURE.md), 로드맵(ROADMAP.md), 룩데브 절차(LOOKDEV.md)
│   ├── branding/          # 엔진 아이콘 원본
│   └── research/          # 참고용 조사·엔진 비교 문서 (결정의 원본은 ARCHITECTURE/ROADMAP)
├── engine/                # 엔진 코어 라이브러리 (엄격한 단방향 의존성)
│   ├── core/              # plana::core
│   ├── platform/          # plana::platform
│   ├── rhi/               # plana::rhi (thin Vulkan 1.3 backend)
│   ├── render/            # plana::render
│   ├── asset/             # plana::asset (runtime async loader)
│   ├── world/             # plana::world (ECS, streaming)
│   ├── physics/           # plana::physics
│   ├── anim/              # plana::anim
│   ├── audio/             # plana::audio (M8)
│   ├── ui/                # plana::ui (ECS UI for game HUD/menus and later DevTools, M16 예정)
│   ├── ai/                # plana::ai (M15 예정)
│   ├── gameplay/          # plana::gameplay
│   ├── net/               # plana::net (replication, prediction, M23 예정, AOI M26)
│   ├── runtime/           # plana::runtime (composition root, frame loop)
│   └── agent/             # plana::agent (IPC / MCP control plane)
├── tools/                 # 실행 도구
│   ├── cli/               # plana::cli (headless runner, dedicated server, test harness)
│   ├── cooker/            # offline asset & shader cooker
│   └── devtools/          # plana::devtools (runtime DevTools: docked window, opens paused with Play / Pause / Stop / Step, reflection & 3D gizmo)
├── games/                 # 게임 프로젝트 타깃: 마일스톤 검증용 데모와 실제 타이틀 (<이름>/plana_project.json 디스크립터 + 정적 IGameModule, 자동 발견, 예: third_person_sample)
├── scripts/               # 빌드·테스트·통합 실행기(launcher.ps1)
├── tests/                 # 유닛·통합·시각 회귀 테스트 + golden images
├── third_party/           # 커스텀 패치가 필요한 예외적 외부 라이브러리 (필요해질 때 생성, 현재 없음)
├── CMakeLists.txt
├── CMakePresets.json
├── vcpkg.json             # vcpkg 매니페스트 (외부 의존성, feature 분리, 레지스트리 baseline 고정)
├── run_plana.bat          # Windows 원클릭 대화형 통합 실행기 진입점
├── README.md              # 프로젝트 개요 및 빠른 시작 안내
└── AGENTS.md              # AI 에이전트용 핵심 명령과 규칙 (모든 세션이 읽음)
```
