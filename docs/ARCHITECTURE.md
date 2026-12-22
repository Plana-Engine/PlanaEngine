# PlanaEngine Architecture Design Document

> **Vision**: 실사 PBR과 **명조(Wuthering Waves)급 이상의 하이엔드 서브컬처(NPR/PBR 하이브리드) 표현력**을 아우르는 **AI-First AAA 오픈월드 자체 개발 게임 엔진**  
> **Core Stack**: C++23 · Windows-First · Vulkan 1.3 단일 백엔드 (얇은 RHI 경계 + Slang 셰이더)

이 문서는 모듈 경계, 데이터 흐름, 여러 모듈에 걸친 원칙과 그 이유만 적습니다.
기능이 어떻게 동작하는지(형식, 수치, 순서, 사용법)는 코드(이름과 타입)와 테스트가 원본이고, 규칙 자체는 [AGENTS.md](../AGENTS.md)가 원본입니다.
적힌 것은 지금 있는 것이고, 아직 없는 것만 `(예정 Mn)`으로 표시합니다.

---

## 1. 설계 철학 (Design Philosophy)

기존 상용 엔진은 사람이 GUI 에디터에서 마우스로 작업하는 것을 전제로 합니다.
**프라나 엔진**(PlanaEngine)은 처음부터 **AI 에이전트와 사람이 같은 일급 인터페이스로 엔진을 제작·제어·검증**하도록 설계합니다.
최종 목표가 하이엔드 서브컬처·실사 겸용 AAA 오픈월드이므로, 작은 고밀도 공간에서 캐릭터 셰이딩·2차 물리·조명 품질을 먼저 세우되 월드 스트리밍, 데이터 지향 메모리, 잡 시스템, GPU-Driven 렌더링을 받을 뼈대를 처음부터 갖춥니다.

### 4대 AI-First 원칙 (The 4 Pillars)

1. **선언적이고 Diff 친화적인 데이터**: 씬, 프리팹, 머티리얼, 밸런스·튜닝 값의 원본은 C++ 상수가 아니라 사람과 LLM이 읽고 고치기 쉬운 JSON입니다.
   재컴파일 없이 실행 중에 반영되므로, Headless 배치 실행으로 AI가 값 조합을 자동 실험할 수 있습니다.
   용어: 시작할 때 한 번 주입하는 옵션은 **`RuntimeConfig`**, 실행 중 바꾸는 게임 전체 값은 **`Tuning`**(World 튜닝 리소스, `tuning_patch`), 파일·셰이더·UI 변경을 재시작 없이 반영하는 일은 **`Hot Reload`**입니다.
   엔티티와 에셋은 안정 ID(UUID, Content Hash)를 갖고, 런타임 바이너리는 Asset Cooker가 결정적으로 만드는 캐시입니다.
2. **Headless-First & 결정적 시뮬레이션**: 모든 코어 기능은 창 없이 돌고, 이것이 그대로 전용 서버의 기반입니다.
   고정 틱, 명시적 시드, 프레임 단위 스텝, EntityId 순 커밋으로 같은 빌드·같은 플랫폼에서 결정적이라, AI가 버그를 그대로 재현하고 자동 검증합니다.
3. **네이티브 에이전트 제어 평면**: CLI, 로컬 IPC, MCP 브리지가 일급 모듈(`plana::agent`)이고, AI는 실행 중인 엔진의 월드를 조회·수정하고, 캡처하고, 프로파일하고, 입력을 넣어 검증합니다.
   주 작업 방식은 플레이하며 개발하기입니다: 사람은 실행 중인 게임의 Editor AI 채팅에서 AI와 대화하고, AI는 이 제어 평면으로 게임을 보고 고치며 필요하면 C++를 고쳐 재빌드한 뒤 같은 대화로 이어 갑니다(3.7).
4. **폐쇄 루프 자동 검증**: AI가 빌드 → 유닛 테스트 → Headless 골든 이미지 비교 → 성능 점검을 스스로 끝낼 수 있게 테스트 하네스를 엔진과 함께 키웁니다.

---

## 2. 고수준 시스템 아키텍처 (High-Level Architecture)

```mermaid
flowchart TD
    subgraph Tools["Tools & Executables"]
        Games["games/*"]
        CLI["cli"]
        Editor["editor"]
        Agent["agent"]
        Launch["launch"]
        Cooker["cooker"]
    end

    subgraph Composition["Composition"]
        Runtime["runtime"]
    end

    subgraph GameApi["Game API & Extract"]
        Gameplay["gameplay"]
        RenderExtract["render_extract"]
    end

    subgraph Simulation["World Simulation (Fixed Tick)"]
        AI["ai"]
        Navigation["navigation"]
        Physics["physics"]
        Anim["anim"]
    end

    subgraph Presentation["Presentation & Media"]
        Render["render"]
        Particles["particles"]
        UI["ui"]
        Audio["audio"]
        Video["video"]
    end

    subgraph Base["Data & Base"]
        World["world"]
        Asset["asset"]
        RHI["rhi"]
        Platform["platform"]
    end

    Games --> Gameplay
    Games -.->|dev build exe| CLI
    CLI --> Launch
    CLI --> Editor
    Editor --> Agent
    Agent --> Runtime
    Launch --> Runtime
    Cooker --> Asset

    Runtime --> Gameplay
    Runtime --> RenderExtract
    Runtime --> UI
    Runtime --> Audio
    Runtime --> Video

    Gameplay --> AI
    Gameplay --> Anim
    Gameplay --> Physics
    RenderExtract --> Render
    RenderExtract --> Physics
    RenderExtract --> Anim
    RenderExtract --> Particles

    AI --> Navigation
    Navigation --> Physics

    Physics --> World
    Physics --> Asset
    Anim --> World
    Anim --> Asset
    Particles --> Platform
    UI --> World
    Audio --> Asset
    Video --> Asset
    Render --> Asset
    Render --> RHI

    World --> Platform
    Asset --> Platform
    RHI --> Platform
```

화살표 A → B는 "A에서 B에 닿을 수 있다"이고, 다른 경로로 이미 닿는 간선은 빼고 그렸습니다(`core`는 생략, 모두 `platform` → `core`).
예외로 `gameplay` → `physics`는 `ai` → `navigation`을 거쳐도 닿지만 그립니다: 게임 API가 물리를 직접 쓰는 주 경로(캐릭터 컨트롤러, 충돌 메시지, 읽기 전용 쿼리 `GamePhysics`)라서, 빼면 `physics`가 `navigation`의 부품처럼 보입니다.
정확한 직접 링크는 CMake가 검사하는 2.1 표가 기준이며, 예를 들어 `agent`와 `editor`는 `runtime` 아래의 `render`, `world` 등도 직접 씁니다.
모듈 묶음은 서드파티 라이브러리 사용 여부가 아니라 데이터 경계로 나눕니다(외부 라이브러리는 모두 `.cpp` 뒤에 숨김): `World Simulation`은 게임 `World`의 엔티티 컴포넌트를 읽고 고정 틱에서 도는 모듈(`gameplay`와 `render_extract`가 접근)이고, `Presentation & Media`는 게임 `World` 밖에서 스냅샷·별도 `UiWorld`·스트림만 다루는 출력 모듈(`gameplay`에서 링크 금지)입니다.

### 2.1 모듈 의존성 표

의존성은 [cmake/VerifyModuleDag.cmake](../cmake/VerifyModuleDag.cmake)의 목록 하나가 정하고, 세 겹으로 지킵니다.
컴파일러: 공개 헤더가 include하는 모듈만 `PUBLIC`이라, 링크하지 않은 모듈의 헤더는 include 경로에 없습니다.
구성 단계: 타깃은 목록에 있는 모듈을 정확히 링크해야 하고, 아래 표의 의존성 칸도 같은 목록과 대조합니다.
`(planned)`는 아직 없는 모듈입니다.

| Target | Path | Allowed Engine Dependencies | Holds |
| --- | --- | --- | --- |
| `plana::core` | `engine/core` | *(none)* | Jobs, `WorldPosition64`, `Uuid`, reflection, `Result`, `AssetPath` |
| `plana::platform` | `engine/platform` | `core` | Input, VFS, file watching, optional SDL3 |
| `plana::asset` | `engine/asset` | `core`, `platform` | CPU-only async asset loading (no `rhi`) |
| `plana::rhi` | `engine/rhi` | `core`, `platform` | Thin Vulkan 1.3 + VMA + Slang (Slang: development builds only) |
| `plana::render` | `engine/render` | `core`, `platform`, `asset`, `rhi` | RenderGraph, bindless PBR/Toon; draws a `RenderScene` and reads no world component |
| `plana::particles` | `engine/particles` | `core`, `platform` | `.particle.json` effects and emitter state; reads no world component (GPU-simulated) |
| `plana::world` | `engine/world` | `core`, `platform` | ECS, `SystemScheduler`, scenes, tuning, components that `render`/`particles`/`audio` see through snapshots |
| `plana::physics` | `engine/physics` | `core`, `platform`, `asset`, `world` | Jolt, double precision, character controller, ragdoll |
| `plana::anim` | `engine/anim` | `core`, `platform`, `asset`, `world` | CPU-only humanoid animation, IK, `SpringBone` (no `rhi`/`render`/`physics`) |
| `plana::audio` | `engine/audio` | `core`, `platform`, `asset` | miniaudio (PIMPL), offline mixing, sample clock, sound cues |
| `plana::video` | `engine/video` | `core`, `asset` | Cooked AV1 video reading, dav1d decoding to Y/U/V planes |
| `plana::ui` | `engine/ui` | `core`, `world` | Game UI world (`UiWorld`), Yoga layout, text |
| `plana::navigation` | `engine/navigation` | `core`, `world`, `physics` | NavMesh (Recast/Detour), path queries and following |
| `plana::ai` | `engine/ai` | `core`, `platform`, `world`, `physics`, `navigation` | Sight and hearing, behavior state machines |
| `plana::gameplay` | `engine/gameplay` | `core`, `platform`, `asset`, `world`, `physics`, `anim`, `navigation`, `ai` | `IGameModule` boundary for `games/*`, humanoid animation-physics bridge, camera rigs, game state; its `PUBLIC` links are what game code can include |
| `plana::render_extract` | `engine/render_extract` | `core`, `platform`, `asset`, `render`, `particles`, `world`, `physics`, `anim` | `Extract`: world -> the frame's `RenderScene` |
| `plana::runtime` | `engine/runtime` | `core`, `platform`, `asset`, `rhi`, `render`, `particles`, `world`, `physics`, `anim`, `audio`, `video`, `gameplay`, `render_extract`, `ui`, `navigation`, `ai`, `net` (planned) | Composition root, cross-module engine systems (no `agent`/`editor`) |
| `plana::launch` | `engine/launch` | `core`, `runtime` | Command-line option table, shipping game entry point |
| `plana::agent` | `engine/agent` | `core`, `platform`, `render`, `world`, `render_extract`, `runtime` | JSON-RPC, TCP IPC, MCP bridge, AI chat |
| `plana::cooker_lib` | `tools/cooker` | `core`, `platform`, `asset` | Offline glTF/VRM/MMD -> `.passet`, audio -> `.paudio`, video -> AV1 + Opus (ffmpeg at cook time) |
| `plana::editor` | `tools/editor` | `core`, `platform`, `asset`, `rhi`, `render`, `world`, `physics`, `ui`, `gameplay`, `render_extract`, `runtime`, `agent` | Editor: every panel and dialog in `plana::ui`, shortcuts from `platform::InputFrame` (`PLANA_BUILD_EDITOR`) |
| `plana::cli_lib` | `tools/cli` | `core`, `platform`, `rhi`, `render`, `audio`, `runtime`, `launch`, `agent`, `editor` (`PLANA_BUILD_EDITOR`) | Development entry point of `plana` and game executables |
| `plana::games::third_person_sample` | `games/third_person_sample` | `gameplay` (executable: the module + `cli_lib`, `launch` in `PLANA_SHIPPING`) | Third-person sample |
| `plana::games::first_person_sample` | `games/first_person_sample` | `gameplay` (executable: the module + `cli_lib`, `launch` in `PLANA_SHIPPING`) | First-person sample |
| `plana::games::horror_sample` | `games/horror_sample` | `gameplay` (executable: the module + `cli_lib`, `launch` in `PLANA_SHIPPING`) | Horror sample |
| `plana::games::template_3d` | `games/template_3d` | `gameplay` (executable: the module + `cli_lib`, `launch` in `PLANA_SHIPPING`) | Empty 3D game that `scripts/dev/new_game.py` copies |

*게임 프로젝트(`games/*`)는 `plana_project.json`에서 발견되어 자동으로 DAG 검사를 받습니다([cmake/PlanaGameProject.cmake](../cmake/PlanaGameProject.cmake)).
계획된 `plana::net`의 의존성도 목록에 미리 있습니다.*

---

## 3. 모듈별 핵심 설계 (Subsystem Breakdown)

### 3.1 `plana::core` (기반 계층)
- **잡 시스템**: 프레임 작업(렌더 기록, 물리, 애니메이션)은 Work-Stealing 잡 풀 하나(`Jobs`)를 함께 쓰고, 에셋 로드는 코어의 1/4(1~4개)짜리 배경 풀(`BackgroundJobs`)에서 돕니다(Bevy `AsyncComputeTaskPool`).
  기다리는 스레드는 같은 풀의 일을 대신 실행하므로, 긴 디코드가 프레임 풀에 섞이면 그 프레임이 늦어집니다.
  큐는 Mutex 보호이고, 프로파일링에서 병목이 될 때만 Lock-Free로 바꿉니다.
- **리플렉션**: 직렬화, Inspector, 에이전트 JSON 스키마가 타입 정의 하나에서 나옵니다.
  패치는 복사본에서 검사를 끝낸 뒤 적용해, 틀린 JSON이 객체를 반쯤 바꾸지 못합니다.
- **로그**: 엔진·도구는 `PLANA_LOG_*`, 게임은 `PLANA_GAME_LOG_*`입니다.
  분류는 호출에 쓰지 않고, 파일이 빌드되는 모듈 폴더의 `CMakeLists.txt` 첫 줄(`PLANA_LOG_CATEGORY`)이 정합니다.
  분류가 모듈과 같아야 로그 한 줄에서 어느 코드를 볼지 바로 압니다.
- **예외 경계**: 엔진·도구·게임 코드는 C++ 예외 없이 빌드하고(테스트 프로그램만 Catch2 때문에 켬) 실패를 `core::Result<T>`(`std::expected`를 담은 얇은 래퍼)로 돌려줍니다(AGENTS.md 규칙 `exception-boundary`).
  예외는 보이지 않는 제어 흐름이라 AI가 코드만 읽고 실패 경로를 따라갈 수 없기 때문입니다.
  실패는 `core::Fail`로만 만들고, 호출마다 `WithContext`로 맥락을 앞에 붙여 맨 위 로그 한 줄이 실패 경로 전체를 말합니다.
- **수학**: SIMD 친화적 `float32` 타입과 오픈월드 좌표용 `double`(`WorldPosition64`)을 나눕니다.

### 3.2 `plana::rhi`, `plana::render` & `plana::particles` (그래픽스)
- **얇은 Vulkan 1.3 백엔드**: 멀티 백엔드 추상화 없이 Vulkan 1.3 하나(Dynamic Rendering, Synchronization2, Bindless, Buffer Device Address)만 써서 추상화 비용과 분기를 없앱니다.
  Vulkan 타입은 `engine/rhi/src` 밖으로 나가지 않아(AGENTS.md 규칙 `vulkan-in-rhi`) 나중에 다른 API를 더해도 바뀌는 곳이 한 폴더입니다.
  스왑체인 없는 Headless 모드로 Linux CI(Lavapipe)에서도 렌더 회귀 테스트를 돌립니다.
- **셰이더 규약**: 셰이더는 Slang 하나이고, C++과 Slang이 함께 쓰는 상수와 GPU 구조체는 `plana/render/ShaderInterop.h`에 한 번 정의해 테스트가 양쪽을 대조합니다.
  재질 바이너리는 끝에 필드를 덧붙여서만 늘려, 이미 쿠킹한 에셋을 다시 쿠킹하지 않습니다.
- **Render Extraction 격리**: `plana::render`는 월드를 모르고, `plana::render_extract`가 `Extract` 단계에서 만든 읽기 전용 스냅샷 `RenderScene`만 그립니다(Bevy의 렌더 추출과 같은 나눔).
  이 경계가 시뮬레이션과 렌더링을 다른 스레드에서 겹쳐 돌릴 수 있게 하는 전제입니다.
- **하이브리드 포워드 파이프라인**: G-버퍼 없는 Clustered Forward+와 Depth/Stencil Prepass입니다.
  `LitPbr`과 Toon 서브프로필, 반투명이 라이팅 경로 하나를 공유하므로, 광원·그림자·IBL·SSR을 한 번 고치면 실사와 Toon이 함께 바뀝니다.
  하늘(`Environment`)은 색 세 개의 그라디언트이거나 쿠킹한 HDR 파노라마이고, 둘 다 같은 큐브맵으로 구워져 보이는 하늘·IBL·프로브 GI가 같은 값을 씁니다.
  간접광은 굽지 않고 실시간 프로브 GI(DDGI 방식, 하드웨어 레이 쿼리) 하나로 하고, 레이 트레이싱이 없는 GPU는 IBL만 씁니다.
  굽는 단계가 없어야 손전등·움직이는 광원·시간대가 같은 길로 따라오고, 씬을 고치면 바로 보입니다.
- **Visualization mode**: World 튜닝 `"render"`의 `visualization_mode` 하나가 무엇을 그릴지 고르고, 사람(Editor `View` 메뉴)과 AI(`render_capture`, `tuning_patch`)가 같은 값을 씁니다.
- **렌더 설정의 자리**: 값마다 주인이 하나입니다.
  모든 씬이 함께 쓰는 렌더 설정(톤 매퍼, 안티에일리어싱, 자동 노출, 예산, 효과별 세부 품질 값, 디버그 보기)은 World 튜닝 `"render"`에 있습니다(기본값은 코드, 바꾼 값만 `engine://config/render.json`).
  씬마다 다른 룩은 엔티티에 있습니다: Toon 룩과 안개는 환경 엔티티의 `Toon`·`Fog`, 후처리와 노출 보정은 카메라 엔티티의 `PostProcess`, 렌즈는 카메라의 `Projection`·`Exposure`·`DepthOfField`입니다.
  재질 값은 쿠킹된 재질 바이너리에 있고, 렌더러는 이 모두를 `RenderScene`으로만 받습니다.
- **파티클 (`plana::particles`)**: 이펙트는 `.particle.json`이고, 저작 컴포넌트(`ParticleEffect`)와 버스트 요청(`ParticleBurstRequest`)은 `plana::world`에 두어 `plana::particles`는 월드를 모르고 `gameplay`도 링크하지 않습니다.
  엔티티 수명(`Once` 디스폰)과 이미터 스폰 진행은 `plana::render_extract`가 맡고, 파티클 하나하나는 GPU에만 있는 표시 전용 캐시라 저장·네트워크·결정성 대상이 아닙니다.
  이펙트는 언제나 엔티티이고, 한 번 터지는 효과도 스폰한 엔티티라 생명주기가 하나입니다.
  이펙트를 만들고 미리보기로 고치는 순서: [PARTICLE_EFFECTS.md](PARTICLE_EFFECTS.md).

### 3.3 `plana::world` (실용적 하이브리드 ECS & 오픈월드 스트리밍)
- **실용적 하이브리드 ECS**: 씬에 저장되거나, 월드 좌표가 있거나, 많이 생기고 사라지는 게임 객체는 ECS입니다.
  Render Graph, 물리 씬 내부, 오디오 믹서, 에셋 캐시처럼 본래 그래프·서비스인 것은 각 서브시스템의 자료구조입니다.
- **`plana::world`가 담는 것**: ECS, `SystemScheduler`, 씬 직렬화와 변경 세트, 튜닝 리소스, 그리고 월드를 모르는 모듈(`render`, `particles`, `audio`)이 스냅샷으로 받을 데이터의 컴포넌트입니다.
  월드를 직접 읽는 모듈(`physics`, `anim`, `navigation`, `ai`)의 컴포넌트는 그 모듈에 있습니다.
- **고정 단계와 시스템 스케줄러 (`SystemScheduler`)**: 단계는 고정(`world::SystemStage`)이고, 새 기능은 단계를 더하지 않고 기존 단계 안의 시스템으로 들어갑니다.
  `StateTransition`까지는 고정 틱마다, 나머지는 렌더 프레임마다 돕니다.
  느린 프레임 뒤에는 밀린 틱을 `RuntimeConfig::MaxTicksPerFrame`까지만 따라잡고 나머지는 버려, 따라잡느라 더 느려지는 악순환을 막습니다.
  시스템은 뷰 하나(`world::SystemWorld<Reads, Writes, Sends, Takes>`, 게임은 `gameplay::GameWorld`)를 받는 자유 함수라, 무엇을 읽고 쓰는지가 시그니처에 보이고 스케줄러의 접근 목록도 거기서 나옵니다(AGENTS.md 규칙 `scheduled-systems`).
  엔진 시스템의 순서는 `plana::runtime`의 단계 표 하나(`SystemScheduler::SetEngineOrder`)가 정해, 순서를 알려면 표 하나만 읽으면 됩니다.
  스케줄러는 월드 종류마다 자기 단계 enum을 받아(`world::BasicSystemScheduler<StageType>`), 다른 월드의 단계에 시스템을 올리면 컴파일 오류입니다.
- **컴포넌트 쓰기**는 시스템이 선언한 `Writes`와 소유 모듈의 `WriteKey`로 제한합니다.
  전역 좌표와 가시성 계산의 입력은 `WriteByValue`로 표시해 쓰기 권한이 있어도 읽기 전용 참조로만 노출하며, `Set`으로 값이 바뀌거나 구성원이 바뀌면 저장소의 변경 번호가 증가합니다.
  동기화 시스템은 모든 입력의 변경 번호가 그대로면 순회를 건너뜁니다.
  그 밖의 컴포넌트는 쓰기 권한이 있는 시스템이 제자리에서 갱신합니다.
- **상태 배치(숨은 상태 금지)**: 다음 틱이 다시 읽는 상태는 엔티티에 둡니다(AGENTS.md 규칙 `ecs-state-placement`).
  엔진 서비스(`world::EngineService`)는 반사·저장·되감기에 들어가지 않으므로, 버려도 결과가 같은 캐시와 백엔드 객체만 둡니다.
  그래야 저장·되감기·복제가 엔티티만 보고도 완전합니다.
- **컴포넌트 분리 기준**: 컴포넌트 하나는 같이 읽고 같이 쓰는 데이터입니다.
  쓰는 시스템이 다르면 다른 컴포넌트, 동시에 켤 수 있는 기능은 기능마다 컴포넌트, 여럿 중 하나는 enum 필드입니다.
  골라 켜는 기능은 컴포넌트가 있으면 켜지고, 기본으로 켜진 성질만 `Enabled` 필드를 둡니다.
  끄는 표시 컴포넌트는 두지 않습니다(`NotShadowCaster` 대신 `Mesh`의 `CastShadows`).
  다른 컴포넌트 없이 일하지 않는 컴포넌트는 `TypeBuilder::Requires<...>()`, 함께 둘 수 없는 컴포넌트는 `TypeBuilder::ConflictsWith<...>()`로 적습니다.
  엔진은 빠진 것을 대신 붙이지 않고(Bevy required components와 다름) 그 편집 전체를 오류로 거절해, 숨은 컴포넌트가 생기지 않습니다.
  사람과 에이전트가 찾는 데만 쓰는 `Tag`는 저작 전용(`world::AuthoringOnlyComponent`)이라 게임 시스템이 읽을 수 없고, 게임 규칙은 라벨에 기대지 않습니다.
- **엔티티 생명주기 (Bevy 방식)**: 시스템은 구조 변경을 `world::Commands`에 쌓고, 동기화 지점(모두 `SystemScheduler`가 가짐)에서 EntityId 순서로 반영합니다.
  틱 밖의 저작 변경(에이전트, 되돌리기, 씬 로드)만 `World::Spawn`/`Despawn`을 바로 부릅니다.
  게임은 엔티티를 프리팹으로만 만들고, 프리팹 스폰은 검사를 먼저 끝내는 전부 아니면 전무입니다.
  디스폰은 `ChildOf` 자손을 함께 지웁니다.
  엔진 상태 컴포넌트(`RuntimeOf`)는 따르는 컴포넌트를 붙이고 떼는 모든 길에서 함께 붙고 떨어지며, 주인 모듈은 값만 씁니다.
  훅과 옵저버는 없고, 새로 생기거나 사라진 것은 쿼리와 값 비교로 알아챕니다: 호출 순서가 숨지 않고 되감기·리플레이가 그대로 동작하기 때문입니다.
- **디버그 드로우**: 시뮬레이션 모듈이 `render`를 역참조하지 않도록 `plana::world`에 GPU 비의존 `DebugDrawBuffer`를 두고, 각 모듈이 `Extract` 단계의 자기 시스템으로 채웁니다.
- **이름**: `System`은 스케줄러에 이름으로 등록된 ECS 시스템에만 쓰고, 상태를 가진 서브시스템 객체(`world::EngineService`)는 `*Service`이며 등록 이름도 클래스 이름과 같습니다.
  아직 `*Engine`인 객체는 그 파일을 고칠 때 `*Service`로 바꿉니다.
  시스템 함수는 동사로 시작하고(`UseDoors`), 등록 이름은 `<모듈>.<함수 이름의 snake_case>`(`horror_sample.use_doors`), 월드 인자 이름은 엔진과 게임 모두 `World`입니다.
  JSON 동사는 `ToJson`·`FromJson`·`PatchFromJson`이고 텍스트를 다루면 `Text`를 붙입니다.
- **World 튜닝 리소스 (`world::TuningResource`)**: 게임 전체가 한 벌만 쓰는 값은 `TuningName`을 가진 `*TuningParams` 구조체 자체가 World 리소스이고, 기본값은 코드에만 있습니다.
  설정 파일 `engine://config/<이름>.json`(게임 튜닝은 `game://config/`)은 있을 때만 읽고, 기본값과 다른 필드만 담습니다.
  시스템은 `Reads<T>`로만 읽고, 값은 `Runtime::PatchTuning`·`Runtime::ReplaceTuning`(에이전트 `tuning_patch`, Editor, 핫 리로드, 리플레이가 모두 이 둘을 부름)으로만 프레임 경계에서 바뀌며 입력 기록에 남습니다.
  바꾸는 길이 하나라 리플레이가 같은 변경을 같은 틱에 다시 합니다.
  엔티티마다 다를 수 있는 값은 컴포넌트 필드이고 종류별 값은 프리팹이 나눠 줍니다(캐릭터 속도는 `CharacterControllerComponent`); 구조가 있는 데이터는 경로로 가리키는 에셋입니다(`*.animgraph.json`).
  튜닝 프로필은 없습니다: 같은 값을 두 곳에서 고를 수 있으면 어느 쪽이 이겼는지 따져야 하기 때문입니다.
- **콘텐츠 경로**: 경로는 종류마다 타입이 다르고(`core::AssetPath`), 데이터에서 읽을 때 형식을 검사해 텍스처 경로가 메시 자리에 들어가거나 틀린 경로가 저장되지 않습니다.
- **씬·프리팹·UI 파일 형태 (`SceneSerializer::ToFileForm`)**: 파일은 읽는 쪽(사람과 AI)에 필요한 것만 담습니다.
  새 컴포넌트와 같은 값의 필드는 쓰지 않고, 객체의 종류를 말하는 키(`schema_version`, `name`, `type`, `do`, `tool`)가 맨 앞에 옵니다.
  엔티티 uuid는 이름에서 나오므로(`core::Uuid::FromName`, UI 화면은 열린 화면끼리 겹치지 않게 `<화면 경로>#<이름>`) 파일에 `uuid`가 없고, 같은 파일의 엔티티를 가리키는 값(`ChildOf.parent`, `Splitter.target` 등)은 그 이름입니다.
  이름을 바꾼 엔티티는 옛 uuid를 그대로 적어 두어, uuid로 엔티티를 찾는 세이브와 Fast Restart가 계속 맞습니다.
  이름이 겹치는 엔티티와 다른 파일의 엔티티는 uuid로 가리킵니다.
- **대규모 좌표계**: 월드와 물리는 `double`(`WorldPosition64`, `JPH_DOUBLE_PRECISION`)이고, 렌더링·오디오 직전에만 카메라·리스너 기준 `float`로 바꿉니다(AGENTS.md 규칙 `world-position-float64`).
  셰이더의 월드 좌표 무늬(월드 그리드, 머티리얼의 `WrappedWorldPosition`)는 `WorldPatternPeriodM`(1024 m)마다 되풀이되는 값을 받아, 원점에서 멀어도 `float`가 정확합니다.
  내비게이션 메시는 Recast/Detour가 `float`를 쓰므로 정적 레벨 근처의 1024 m 격자 원점(`physics::NavigationGeometry`)에서 잰 오프셋으로 만들고 찾으며, 경로 모서리는 `WorldPosition64`로 돌려줍니다.
  수십 km 정밀도 검증은 M26입니다.
- **축 규칙 (Axis Convention)**: 규칙은 AGENTS.md 규칙 `axis-convention`(`-Z` 정면, `+X` 오른쪽, Bevy·Godot와 같음)이고, 요가 양수면 위에서 볼 때 반시계로 돕니다.
  외부 모델은 쿠커가 가져올 때 한 번만 돌리고(`tools/cooker/include/plana/cooker/SourceConventions.h`), 이미 `-Z`를 보는 VRM 0.x는 돌리지 않습니다.
- **트랜스폼 계층**: 부모는 `ChildOf` 컴포넌트이고, `Transform`은 부모 기준, 월드 포즈는 저장하지 않는 `GlobalTransform`이며 `World::SyncTransforms`만 씁니다.
  보이기도 같은 계층을 따릅니다(`Visibility` → `GlobalVisibility`).
  본을 따라가는 엔티티(손에 든 무기)도 `ChildOf` + `BoneSocket` 하나로 붙어, 따라가기 규칙이 하나입니다.
  물리 바디·캐릭터·`Animator`·카메라 리그 같은 루트 전용 컴포넌트는 부모를 가질 수 없습니다.
- **카메라**: `Camera`는 시점 여부만 갖고 렌즈는 같은 엔티티의 다른 컴포넌트에 있습니다(Bevy와 같음).
  화면 카메라를 고르는 곳은 `world::SelectActiveCamera` 하나이고 결과는 `ActiveCamera` 리소스라, 렌더 추출·애니메이션 LOD·캡처가 같은 카메라를 봅니다.
  카메라 전환은 활성 카메라를 바꾸는 것 하나이고, 새 카메라의 `Camera.BlendInSec`이 0보다 크면 그린 시점만 이전 시점에서 부드럽게 넘어옵니다(Cinemachine 블렌드와 같음, 틱 상태는 그대로).
  편집기 뷰어 카메라는 엔티티가 아니라 `Runtime`이 가진 자세라 씬 파일·시뮬레이션·리플레이에 나타나지 않습니다.
  `Projection.Kind`는 원근(`FovYDeg`)과 직교(`OrthographicHeightM`, 탑뷰·사이드뷰) 중 하나이고, 렌더러는 깊이마다 보이는 폭을 `render::ViewShape` 하나로 계산해 두 투영을 같은 코드로 그립니다(직교에는 렌즈가 없어 피사계 심도와, 눈에서 출발하는 볼류메트릭 안개는 그리지 않음).
- **광원 물리 단위**: 방향광은 lux, 점·스포트는 루멘, 하늘은 cd/m², 노출은 카메라 EV100입니다.
  `Extract`가 노출을 광원 값에 미리 곱해 넘기므로 렌더러는 단위를 모릅니다.
  장면이 어둡거나 밝으면 광원 값이 아니라 카메라 노출을 고칩니다(광원은 실제 값 그대로).
  셰이더·조명 변경의 전후 비교: [LOOKDEV.md](LOOKDEV.md).
- **월드 파티션 & 스트리밍** (예정 M26): 그리드 셀 단위 비동기 로드·언로드와 HLOD 전환입니다.
- **비동기 에셋 로더 (`plana::asset`)**: CPU 쪽 I/O, 쿠킹 바이너리 파싱, 참조 카운팅만 하고 `rhi`를 모릅니다.
  GPU 업로드는 `plana::render`의 GPU 리소스 캐시가 로드 결과를 받아 합니다.
  그래서 GPU 없는 서버와 Headless에서도 같은 경로로 충돌 메시·메타데이터·오디오를 읽습니다.

### 3.4 `plana::physics`, `plana::anim`, `plana::navigation` & `plana::ai` (월드 시뮬레이션)
- **물리 (`plana::physics`)**: Jolt를 PIMPL로 감추고 `JPH_DOUBLE_PRECISION`과 엔진 잡 시스템 위에서 돌립니다.
  장르 규칙(충돌 시 래그돌 전환 판정)은 게임에 두고, 엔진은 컴포넌트 입력과 요청만 받아 결과를 `*RuntimeComponent`에 씁니다.
  충돌 레이어는 `ColliderComponent::Layer`(`StringId`, 기본 `"default"`) 한 곳에만 두고 `PhysicsLayersTuningParams`(`physics_layers.json`, 최대 32개 대칭 행렬)로 충돌 쌍을 정하며, `SensorComponent`는 반발력만 끌 뿐 레이어를 덮어쓰지 않고, Jolt `NonMoving`/`Moving` Broadphase는 레이어 이름과 독립으로 `MotionKind`가 정합니다.
  캐릭터는 Unreal `AddMovementInput`처럼 입력 시스템이나 AI가 `CharacterMoveInputComponent`(방향·속도·웅크리기)를 쓰고 물리는 읽기만 하므로, 플레이어·AI·네트워크가 같은 입구로 캐릭터를 움직입니다.
- **애니메이션 & 2차 물리 (`plana::anim`)**: GPU·물리와 무관한 CPU 전용 계층이라 서버에서도 같은 결과를 냅니다.
  `Extract`는 본 팔레트와 모프 가중치만 넘기고 스키닝은 GPU가 합니다.
  `Animator`는 두 재생 방식이 함께 쓰는 값만 갖고, 무엇을 재생할지는 `AnimationClipPlayer`나 `AnimationGraphPlayer` 중 하나가 정합니다.
  게임은 `AnimationGraphPlayer`에 원하는 상태를 쓰고, 일회성 동작은 요청으로 보냅니다.
- **틱이 돌지 않은 프레임의 애니메이션**: 틱이 돌지 않은 프레임(일시정지, 틱 사이 편집, 캡처)은 `Animation` 단계를 시간 0으로 한 번 돌려, 편집과 막 불러온 에셋이 같은 시스템으로 화면에 반영됩니다.
- **표준 휴머노이드**: 엔진의 사람 규격은 VRM 1.0 휴머노이드 55본(`HumanoidBoneId`, T-포즈 기준)이고, 쿠커가 VRM·MMD·Mixamo·UE·MPFB2·Rigify 뼈 이름을 이 규격으로 매핑합니다.
  샘플·영상·테스트의 사람은 표준 마네킹 `ual_mannequin` 하나이고, 휴머노이드 클립은 모두 표준 뼈대 `mpfb2_human`에 들어 있어 리타깃으로 재생합니다.
  사람이 하나라 비교 영상과 수치가 늘 같은 몸으로 나옵니다(검사: `[standard-humanoid]` 테스트).
- **내비게이션 (`plana::navigation`)**: `physics`가 정적 콜라이더에서 수집한 삼각형으로 NavMesh를 만들고 경로를 추종합니다.
  런타임은 장면별 정적 타일 파일을 VFS로 읽고 내비게이션 모듈이 검사 후 재사용합니다.
  동적 통행 제한은 전역 변환과 `NavigationObstacleComponent`에서 읽어 정적 타일과 분리하고 저장 파일에서 제외합니다.
  Recast/Detour는 PIMPL 뒤에 두고, 메시는 엔진 서비스에, 경로와 이동 상태는 `navigation`만 쓰는 `NavigationAgentRuntimeComponent`에 둡니다.
- **AI (`plana::ai`)**: 시야·소리 감지 결과를 자체 런타임 컴포넌트에 쓰고 행동 전이를 판단할 때 내비게이션의 이동 상태를 읽습니다.
  엔진은 보고 들은 것과 `.behavior.json` 상태 머신의 상태까지만 정하고, 상태마다 무엇을 할지는 게임이 정합니다.

### 3.5 `plana::ui`, `plana::audio` & `plana::video` (UI · 오디오 · 비디오)
- **런타임 게임 UI (`plana::ui`)**: UI 노드는 엔티티이고 화면은 씬과 같은 형식의 `.ui.json`이라, AI가 UI도 씬과 같은 도구로 조회·패치·캡처합니다.
  에이전트도 버튼은 사람과 같은 입력 경로(`sim_step`)로 누릅니다.
  배치(Yoga)와 글자(FreeType SDF, HarfBuzz)만 라이브러리를 쓰고 UI 라이브러리는 쓰지 않습니다.
  UI 엔티티는 게임 `World`와 다른 타입의 `ui::UiWorld`에 있어 되감기·세이브·복제에 들어가지 않고, 매 프레임 실시간 UI 시계로 돌아 게임이 멈춰도 메뉴가 움직입니다.
  게임과 잇는 길은 둘입니다: 게임 시스템이 쓰는 화면 모델(`GameResource`)을 `UiBind`가 복사하고, 누른 버튼은 `UiActionRequest`로 다음 틱에 게임 시스템에 갑니다.
  입력은 UI가 틱보다 먼저 보고, UI가 쓴 입력은 게임으로 가지 않습니다.
  화면 문자열은 모두 문자열 표 키라 번역 대상이고, 색·글꼴은 이름 붙은 스타일로만 고르고, 키프레임 `UiClip`이 색을 움직이는 것만 예외입니다.
  UI는 Editor와 같은 `plana::ui` 구조(`ui::UiWorld`, `.ui.json`, `core::UiDrawList`)를 공유해 2D 그리기 경로가 하나이고, 목적(`UiPurpose::Runtime` vs `UiPurpose::Editor`, `engine://ui/editor/`)으로만 구분해 런타임 UI는 게임을 플레이하는 동안에만 그리며 뷰어 카메라(편집·일시정지)에서는 숨기고 게임 밖에서 씬을 다시 열거나 정지하면 닫습니다.
- **오디오 (`plana::audio`)**: miniaudio를 PIMPL로 감추고 장치 없이 호출 스레드에서 믹싱하며, 월드를 모르고 스냅샷만 받습니다.
  믹싱한 프레임 수만큼 `world::AudioClock`이 진행해 클럭과 소리가 구조적으로 어긋나지 않고, 실시간 장치는 출력을 듣기만 합니다.
  게임은 소리를 요청(`world::SoundPlayRequest`)으로 내고 위치·차폐·잔향 계산은 `audio.play_sounds` 하나가 합니다.
  소리는 출력일 뿐 시뮬레이션이 읽지 않으므로, 재생 중인 소리는 엔진 서비스(`SoundPlayer`)에 둡니다.
- **게임 안 영상 (`plana::video`, `VideoNode`)**: 영상은 UI 노드(`VideoNode`)가 그려지는 동안 재생되고, 노드가 사라지면(화면 닫힘, 숨김) 멈춥니다.
  쿠커가 ffmpeg으로 AV1(8비트 4:2:0, BT.709)과 Opus 소리로 바꾸므로 게임에는 dav1d 디코더만 들어갑니다.
  그림은 소리 스트림의 커서를 따라가고 소리는 고정 틱 믹스로 진행하므로, 영상과 소리가 어긋나지 않고 게임이 멈추면 함께 멈춥니다(소리 없는 영상은 쿠커가 무음을 넣어 길이 하나로 갑니다).
  끝난 뒤 할 일(팝업 닫기, 다음 장면)은 `FinishedAction`이 `UiActionRequest`로 게임에 묻고, 건너뛰기는 평범한 UI 버튼입니다.

### 3.6 `plana::gameplay`, `plana::runtime` & `plana::net` (게임 모듈 · 프레임 조율 · 멀티플레이)
- **정적 링크 엔진/게임 분리**: `engine/*`는 정적 라이브러리이고, 게임은 `games/<이름>/`에서 `IGameModule`을 구현해 엔진을 한 방향으로만 참조합니다.
  게임 실행 파일은 `plana_project.json`(게임 프로젝트 디스크립터) 하나에서 `plana_add_game_project()`가 만들고, 범용 러너 `plana.exe`는 게임을 링크하지 않습니다.
  출시 빌드와 테스트는 엔진과 게임을 한 바이너리로 정적 링크하고, 개발 빌드(CMake 옵션 `PLANA_GAME_MODULE_DLL`, debug 프리셋에서 켜짐)만 게임 모듈을 DLL로 따로 만들어 엔진 프로세스를 끄지 않고 게임 코드를 바꿔 끼웁니다.
  엔진은 이때도 실행 파일 하나이고, 게임이 쓰는 엔진 함수를 실행 파일이 내보내 DLL이 가져다 씁니다: 엔진 모듈을 DLL로 나누지 않아 테스트와 같은 정적 라이브러리를 그대로 씁니다.
  엔진과 게임 DLL은 늘 같은 빌드·컴파일러·C 런타임으로 함께 만들어지므로, 다른 버전을 맞추는 ABI 문제는 생기지 않습니다.
  게임 전체 설정은 기본값 없는 필수 항목이고 `runtime::GameProjectConfig` 하나로 넘어가, 게임마다 무엇을 골랐는지가 그 파일에 다 보입니다.
  게임 규칙이 필요한 씬은 그 게임의 `content/scenes/`에 두고 헤더의 `required_game_module`에 게임 이름을 적습니다.
  새 게임은 빈 3D 게임 `games/template_3d`를 `scripts/dev/new_game.py`로 복사해 시작하고, CMake와 CI의 빌드·패키징 단계는 `games/*/plana_project.json`을 찾아 게임을 모으므로 게임 이름을 손으로 적지 않습니다.
- **게임이 쓰는 엔진 표면**: 게임 코드는 `plana::gameplay`와 그 `PUBLIC` 링크의 헤더만 include할 수 있고, 그 밖은 구성 단계에서 실패합니다.
- **게임 흐름 상태와 일시정지**: 게임은 상태 enum 하나를 등록하고 엔진이 현재 상태를 `gameplay::GameStateResource`에 둡니다(Bevy `States`).
  상태는 `StateTransition` 단계에서만 바뀌어 한 틱의 시스템은 모두 한 상태에서 돕니다.
  멈추는 방법은 시간이 0인 틱 하나이고, 멈추게 하는 쪽은 도구(Editor·에이전트)와 게임(등록한 일시정지 상태) 둘이며 서로 따로 걸립니다.
  멈춘 틱에는 게임 로직(참가, 스폰, 물리, 상태 바꾸기)이 돌지 않아, 멈춘 사이에 결과가 바뀌지 않고 리플레이가 같은 틱에서 다시 멈춥니다.
  게임이 멈춘 틱에는 그 상태에 딸린 시스템만 돌아 메뉴가 스스로 일시정지를 풀 수 있습니다.
- **플레이어 참가와 스폰**: 씬은 플레이어를 담지 않고 설 자리(`PlayerStart`)만 담습니다.
  같은 씬을 한 명이든 여럿이든, 다시 하기든 그대로 쓰고 나중에 접속한 플레이어도 같은 길로 들어오게 하려는 구조입니다.
  엔진이 플레이어 슬롯을 참가시키면 게임이 `AddOnPlayerJoined` 시스템에서 프리팹으로 캐릭터를 줍니다.
  카메라 리그는 `Target`이 비어 있으면 자기 `FollowPlayerSlot` 플레이어가 지금 조종하는 캐릭터를 따라가므로, 스폰·리스폰 때 게임이 카메라를 다시 잇지 않습니다(`Target`은 컷신·관전용).
  `PlayerStart`가 없는 씬(무대, 룩데브)은 정상이고 캐릭터를 대신 놓지 않습니다.
  실행 중 만든 엔티티(`RuntimeSpawned`)는 씬 저장에서 빠집니다.
- **상호작용 (`plana/gameplay/Interaction.h`)**: 후보 탐색(`gameplay.interaction_candidates`)과 어포던스 선택·진행·예약 중재(`gameplay.interaction`)를 두 시스템으로 나눠, 그 사이에 게임 시스템이 주체별 조건·안내(`InteractorAffordances`)를 덮어씁니다.
  플레이어는 자기 카메라 리그·근접 센서에서 후보를 얻고 NPC와 스크립트는 `InteractRequest`를 보내며, 엔진이 거리·가림·단발 소진·슬롯 점유(`Free → Claimed → Occupied`)와 지속 시간(Hold/Toggle)을 한 곳에서 검증해 같은 `InteractionMessage`로 게임 규칙에 넘깁니다.
- **상태·명령·조회와 쓰기 주인**: 계속 유지되는 상태는 컴포넌트 필드, 한 번 내리는 명령은 요청(받는 시스템 하나), 이번 틱에 일어난 일은 메시지(읽는 시스템 여럿), 값을 묻는 일은 함수입니다.
  엔진 시스템이 계산한 값은 주인 모듈의 `*RuntimeComponent`에만 있고 그 모듈의 쓰기 열쇠로만 씁니다(AGENTS.md 규칙 `write-owner`).
  값 하나에 쓰는 쪽이 하나여야 되감기·리플레이·복제가 "누가 이 값을 바꿨나"를 따지지 않습니다.
  어느 모듈이 계산할지는 한 질문으로 정합니다(주인 테스트): **이 값을 그리기 말고 다른 쪽(게임 규칙, 조회, 네트워크, 리플레이)도 알아야 하나?**
  그렇다면 주인 모듈의 시스템이 계산해 컴포넌트·리소스에 두고, `render_extract`에는 그리기만을 위한 변환(보간, 거르기, GPU 형식)만 둡니다(`cmake/CheckArchitecture.cmake`).
- **게임 전체 상태**: 엔티티에 속하지 않는 게임 상태는 게임 리소스(`world::GameResource`)이고 `IGameModule` 멤버 변수에는 상태를 두지 않습니다.
  반사 타입이라 `world_query`·세이브·되감기가 이름으로 봅니다.
  게임 밸런스 값은 `RegisterTuning`으로 등록한 튜닝 리소스(`game://config/<이름>.json`)입니다.
- **키 바인딩**: 입력 컨텍스트(`platform::InputBindingsParams`)는 게임 튜닝이라 게임이 `game://config/input_bindings.json`에 자기 액션과 키를 적습니다.
  엔진은 자유 카메라(`FreeCamera`)와 UI(`Ui`) 키만 정하고, 점프·상호작용 같은 게임 키는 하나도 정하지 않습니다.
  엔진 동작 이름은 `fly_`·`ui_`로 시작해 게임 동작 이름과 겹치지 않고, 자유 카메라 키는 활성 카메라가 자유 카메라일 때만, UI 키는 메뉴 화면이 열려 있을 때만 먹습니다.
  `Esc`와 `F1`~`F12`도 게임 키입니다: Editor에서 플레이 중 게임 화면이 입력을 잡고 있으면 `Shortcuts.h`의 `WhileGameHasInput` 키만 Editor가 받습니다.
  창이 쓰는 키는 `Alt+Enter`(전체 화면)와 `PrintScreen`(스크린샷)뿐입니다.
  이름으로 된 맵 필드는 파일이 적은 항목만 더하거나 바꾸므로(Bevy `Map` apply), 게임이 `Default` 컨텍스트만 적으면 됩니다.
- **입력 아이콘**: 화면의 키 안내는 문구에 키 이름을 적지 않고 UI `InputPrompt` 노드(액션 이름)로 그립니다.
  런타임이 플레이어가 마지막에 쓴 장치(키보드·마우스 또는 패드)와 패드 종류(`platform::Platform::GetGamepadFamily`)를 보고, 액션마다 그 장치의 첫 키 이미지를 `world::InputPrompts`에 둡니다.
  키마다 어느 이미지를 쓸지는 게임 튜닝 `platform::InputPromptParams`(`game://config/input_prompts.json`)이고, 항목마다 이미지 경로를 통째로 적으므로 게임은 엔진이 그린 `engine://ui/input_prompts/` 이미지와 자기 `game://` 이미지를 골라 섞어 씁니다(같은 경로를 덮어쓰는 층은 없습니다).
- **플레이어 설정**: 플레이어가 설정 화면에서 고르는 값(지금은 그래픽 품질 `world::GraphicsSettingsResource`)은 세이브·튜닝과 따로 `save://settings.json`에 있고, 게임은 요청(`world::GraphicsSettingsRequest`)으로만 바꾸며 런타임이 시작할 때 읽고 바뀌면 씁니다.
  개발자의 `render` 튜닝을 고치는 둘째 길이 아니라 그 위의 층이라, `render_extract`가 그릴 때 높음은 개발자 값 그대로, 중간·낮음은 비싼 값에 상한만 씌웁니다(`render_extract::WithGraphicsQuality`).
- **게임 → 엔진 명령**: 계속 유지되는 상태는 컴포넌트 필드에, 한 번 일어나는 일은 요청(`World::SendRequest`)으로 보냅니다.
  요청은 반사되는 일반 데이터라 에이전트도 이름으로 보내고(`world_send_request`), 고정 틱 안에서 보낸 순서대로 처리되므로 즉시 호출과 달리 결정적이고 리플레이·네트워크로 옮길 수 있습니다.
  바로 답이 필요한 조회(레이캐스트)만 읽기 전용 함수이고, `GamePhysics`에는 즉시 명령 퍼사드를 더하지 않습니다.
- **엔진 → 게임 메시지**: 이번 틱에 일어난 일은 `World::WriteMessage`로 남고, 스케줄러가 읽는 시스템을 쓰는 시스템 뒤에 두어 각 메시지를 정확히 한 번 봅니다(Bevy `Message`).
  콜백이 아니라 숨은 호출 순서가 생기지 않습니다.
  게임은 자기 메시지(`world::GameMessage`)만 등록하고 쓰며, 엔진 메시지는 그 모듈만 씁니다.
  게임은 자기 요청 타입은 두지 않습니다: 게임끼리는 컴포넌트 필드와 메시지로 충분합니다.
- **`Hot Reload`와 Fast Restart**: 데이터·셰이더·UI 변경은 `Hot Reload`로 반영하고, 셰이더는 전체가 컴파일에 성공할 때만 바꿉니다.
  C++ 변경은 게임을 켠 채로 증분 빌드하고 성공했을 때만 바꿉니다: 게임 코드만 바뀌면 게임 DLL을 바꿔 끼우고, 엔진 실행 파일이 새로 만들어졌으면 프로세스를 다시 띄웁니다(Editor AI 채팅의 `engine_rebuild_restart` 하나가 고릅니다).
  다시 띄울 때는 실행 중 월드를 리플렉션 이름 기준 JSON으로 저장·복원해 이어 갑니다(Fast Restart).
  같은 프로세스 안에서는 `Runtime::RebuildWorld`가 월드와 시스템을 통째로 다시 만들고 같은 저장·복원을 하며, 창·GPU·에셋은 그대로 둡니다.
  개발 빌드의 게임 DLL 바꿔 끼우기(`runtime::GameLibrary`)는 이 길 하나만 쓰므로, 내린 DLL의 코드를 가리키는 풀·큐·시스템이 남지 않습니다.
  컴포넌트 타입 키는 디스크립터 이름의 `StringId` 값이라 엔진과 게임 DLL이 같은 타입을 같은 키로 봅니다.
  Fast Restart는 M17 세이브와 같은 길(`plana/gameplay/SaveGame.h`)을 더 넓은 범위로 쓰고, 이 빌드에 없는 컴포넌트·필드는 버리고 보고합니다.
- **런타임 조율 계층 (`plana::runtime`)**: 초기화·프레임 루프·종료 순서를 소유하는 Composition Root입니다.
  시뮬레이션 객체는 전역 싱글턴 없이 인스턴스가 소유해(AGENTS.md 규칙 `no-singletons`), 한 프로세스에서 Runtime 여럿을 돌려 멀티플레이를 디버깅할 수 있습니다.
  CLI, Editor, 에이전트, 게임, 서버가 모두 같은 `Runtime`을 `RuntimeConfig`만 바꿔 돌리고, 서버는 렌더링·오디오·UI 초기화를 건너뜁니다.
  `plana::runtime`이 직접 등록하는 시스템은 모든 엔티티에 걸치는 것(시퀀스 재생, 씬 불러오기, 틱 시작 자세 기록)뿐이고, 애니메이션과 물리를 잇는 휴머노이드 연결(루트 모션 넘기기, 래그돌 전환, 물리 뒤 발 접지와 자세 맞추기)은 둘을 함께 보는 `plana::gameplay`가 맡아 `anim`과 `physics`는 서로 모르는 채로 남습니다.
  **모듈 등록 함수 (확정, 예정)**: 한 모듈 안에서 끝나는 시스템과 그 컴포넌트·튜닝은 그 모듈의 등록 함수 하나(Bevy 플러그인처럼)가 등록하고, `plana::runtime`은 그 함수들을 순서대로 부르기만 합니다.
  `RuntimeConfig`로 건너뛸 수 있는 모듈은 실제로 빠지는 경우가 있는 `ui`·`render`·`audio`뿐이고, 따로 만든 DLL을 끼워 넣는 플러그인은 쓰지 않습니다.
- **카메라 리그**: 장르 중립 리그(`ThirdPersonCamera`, `FirstPersonCamera`, 탑뷰·사이드뷰·쿼터뷰용 `FixedAngleCamera`)의 값은 리그 컴포넌트 필드라 카메라마다 다르게 두고 프리팹으로 고칩니다.
- **멀티플레이 & 네트워킹 (`plana::net`)** (예정 M23): 서버 권위와 클라이언트 예측·보간이고 Headless `Runtime`이 곧 서버입니다.
  목표가 NPC와 플레이어가 많은 오픈월드라 락스텝 대신 상태 동기화를 쓰고, 그래서 플랫폼 간 결정적 물리는 요구하지 않습니다(같은 빌드 결정성은 리플레이·테스트용).
- **지금부터 지키는 3대 원칙** (넷코드가 없어도 저장·프리팹·되감기·리플레이에 똑같이 필요, AGENTS.md 규칙 `multiplayer-ready`):
  1. **시뮬레이션 상태는 고정 틱 시스템에서만 바뀌고, 렌더링은 읽기만 합니다.**
     시스템이 읽는 시간은 `FixedTime`과 `FrameTime` 리소스뿐이고(`plana/world/Time.h`), 게임 코드는 시계·스레드·파일·시드 없는 난수를 쓸 수 없습니다.
     틱 주기는 게임 설정이라 틱 길이를 `FixedTime`에서 읽고 한계는 초당으로 적습니다(AGENTS.md 규칙 `tick-rate-from-time`).
     틱 사이 프레임은 `Extract`가 이전 틱과 마지막 틱 사이를 보간해 그리고(`plana/world/DrawPose.h`), 시뮬레이션은 틱 상태만 써서 화면 주사율이 결과를 바꾸지 않습니다.
     시스템 밖에서 월드를 바꾸는 길은 에이전트와 Editor의 저작 변경뿐이고, 프레임 경계에서 적용됩니다.
  2. **엔티티는 안정 ID(`Uuid`)로 가리킵니다.**
     `EntityId`는 프로세스 안의 슬롯 번호라 파일·스냅샷·다른 프로세스로 보내지 않습니다.
     `Uuid`는 만든 곳마다 규칙이 하나입니다(편집 = OS 난수, 실행 중 생성 = 시드 수열, 프리팹 인스턴스 안 = 인스턴스 루트와 로컬 Uuid의 해시).
  3. **플레이어 입력은 명령으로 받습니다.**
     게임플레이는 틱마다 고정된 `InputFrame`을 푼 이름 있는 액션만 읽어, 싱글플레이·리플레이·AI·네트워크 입력이 같은 경로를 탑니다.
     플레이어는 Unreal PlayerController처럼 `Player` 엔티티(입력 슬롯 + 조종 대상)이고, 슬롯 0만 이 기기의 입력입니다.
     NPC도 같은 관계로 AIController처럼 `AiController` 엔티티(결정 + 조종 대상)가 몸을 조종합니다.

### 3.7 `plana::agent` & `plana::cli` (AI-First 제어 계층)
- **명령 프로토콜**: JSON-RPC 2.0 명령을 도구의 입력 스키마로 먼저 검사하고 `Runtime` 메인 스레드의 프레임 경계에서 트랜잭션으로 실행합니다.
  도구 종류는 query(읽기), edit(변경 세트에 기록), control(실행 중인 엔진을 움직이고 저장되지 않음)이고, MCP 도구 이름은 JSON-RPC 메서드와 같은 snake_case 하나입니다.
  World(엔티티·컴포넌트·리소스)를 읽는 길은 `world_query` 하나이고, World 밖 엔진 내부는 `engine_state`, 한 엔티티의 엔진 내부는 `entity_inspect`, 측정값은 `perf_inspect`가 읽어 같은 값이 두 도구에 나오지 않습니다.
  AI 직접 플레이는 `sim_step` 한 번이 입력(액션·축 이름) → 진행 → 관찰을 닫고, 게임 상태는 게임의 컴포넌트와 리소스라 `world_query`(관찰의 `query`)로 봅니다.
  엔티티를 가리키는 도구는 `uuid`만 받습니다(3.6 원칙 2).
- **실행 옵션과 진입점 (`plana::launch`)**: 모든 실행 파일의 옵션은 `plana::launch`의 표 하나가 정의하고, 파싱과 `--help`가 그 표를 읽습니다.
  `PLANA_SHIPPING` 게임은 `plana::launch`만으로 시작하고 `agent`·`editor`·`cli_lib`를 만들지 않아, 게임 코드가 도구에 기대면 링크 오류입니다.
- **MCP 연결**: 개발 빌드의 창 실행은 늘 에이전트 서버를 열고, 에이전트 세션과 Editor AI 채팅은 파이썬 중계 `scripts/dev/plana_mcp.py`로 붙습니다.
  중계는 엔진 실행 파일을 잡지 않으므로 세션이 열려 있어도 재빌드가 막히지 않습니다.
  세션 하나는 엔진 하나를 끝날 때까지 점유하고(`agent.auth`의 `claim`), 빈 엔진이 없으면 자기 체크아웃 빌드로 창 없는 엔진(`--mcp`)을 따로 띄우므로, 병렬 에이전트 세션이 한 엔진을 함께 조작하지 않습니다.
- **Editor AI 채팅 (주 작업 방식)**: Editor가 사용자의 로컬 AI 코딩 에이전트를 Agent Client Protocol로 연결하고 같은 엔진의 MCP를 넘깁니다.
  엔진은 LLM을 직접 부르지 않고 API 키도 다루지 않습니다.
- **IPC 인증 & 경로 제한**: 실행마다 만든 토큰이 첫 메시지여야 하고, RPC의 파일 경로는 VFS 안의 논리 경로만 받습니다.
  위협 모델은 웹 페이지와 다른 OS 계정입니다.
- **Editor 경계 & Scope Cap (`plana::editor`)**: Editor는 실행 중인 게임 위에서 사람(아티스트·레벨 디자이너 포함)과 AI가 같은 월드를 함께 보고 고치는 곳이고, `PLANA_BUILD_EDITOR=OFF` 빌드(`PLANA_HEADLESS_ONLY`·`PLANA_SHIPPING`이면 늘 OFF)에서 빠집니다.
  이 옵션을 끄면 창 모드 엔진·게임·엔진 테스트는 그대로 빌드되므로, Editor 컴파일 오류가 엔진 작업을 막지 않습니다.
  대규모 저작은 에이전트(씬 JSON, 편집 명령)와 Blender(에셋만)가 맡습니다.
  - **에디터 명령 하나, 입구 두 개** (AGENTS.md 규칙 `shared-editor-commands`): 모든 엔진 명령은 등록된 명령 하나이고 Editor UI와 MCP 도구가 같은 명령을 부르므로, AI가 할 수 있는 것은 사람도 할 수 있고 반대도 같습니다.
    명령은 프로세스에 하나인 `agent::EditorCommandRegistry`에 `EditorCommand`로 등록되고, Editor는 직접, 에이전트(IPC·MCP·`--rpc`)는 `AgentDispatcher`를 거쳐 같은 인스턴스를 부릅니다.
    누가 했는지(`EditSource`: Human 또는 세션 ID가 있는 Agent)는 명령이 들어오는 입구가 채워 AI가 넘기지 않고, 기본값이 없어 빠뜨리면 컴파일 오류입니다.
    되돌리기 기록은 등록부가 가진 `agent::UndoStack` 하나이고, 사람과 에이전트의 편집이 한 순서로 쌓여 최신 것부터 한 칸씩(`UndoStep`) 되돌아갑니다(`edit_undo`·`edit_redo`, `Ctrl+Z`·`Ctrl+Y`).
    명령 하나가 한 칸이고, 슬라이더 드래그와 AI 채팅 답변은 묶어서 한 칸입니다; 그 사이에 다른 쪽 편집이 끼면 시간 순서를 지키려고 앞뒤가 나뉩니다.
    에이전트는 자기 편집만 되돌리고, 사람이 드래그하고 있는 엔티티를 바꾸는 에이전트 명령은 실패합니다.
    오래된 한 칸만 되돌리는 것(`edit_revert`, Editor의 Activity 탭 Revert)은 그 칸 이전 값으로 돌리는 새 편집으로 쌓이므로, Undo로 다시 되살릴 수 있습니다; 기록과 칸마다 바뀐 필드는 `edit_history`로 봅니다.
    엔진을 바꾸는 Editor 키와 메뉴도 같은 명령을 부르고, `ShortcutCommand`에만 있는 동작은 화면만 바꾸는 키(창, 초점, 전체 화면, 새 채팅)입니다.
    Inspector는 리플렉션에서 자동으로 그리고 명령 검색창은 명령 등록부에서 나와, 컴포넌트·명령마다 패널을 손으로 만들지 않습니다.
  - **손으로 만드는 UI의 상한선**: 리플렉션 Inspector, `Tuning` 슬라이더, 진단, 뷰포트 피킹·기즈모, 복제·삭제, Content Browser, 되돌리기까지입니다.
    종류마다 따로 만든 프리뷰 패널, 지형·스플라인·노드 그래프 편집·시퀀서 같은 저작 UI는 두지 않습니다: 그 일은 AI가 텍스트로 더 잘하고, 손으로 만든 UI는 명령 대칭을 깨기 쉽기 때문입니다.
- **뷰포트 입력 포커스**: 사람의 키보드·마우스는 3D Viewport에 포커스가 있을 때만 게임에 가고(Unreal PIE와 같음), 에이전트·테스트가 넣은 입력은 포커스와 상관없이 갑니다.
- **통일 편집 모델 (Pending Changes)**: 사람과 에이전트의 변경은 실행 중인 월드에 바로 적용되고 같은 변경 세트에 쌓이며, 저장(`scene_save`, `Ctrl+S`)은 그 필드만 씬 파일에 되씁니다.
  시뮬레이션이 움직인 값은 저장하지 않고, 에이전트는 요청받았을 때만 저장합니다.
- **편집/플레이 분리 (Play/Stop, `sim_stop`)**: 씬을 연 뒤 게임 시간이 처음 흐르는 틱이 플레이를 시작하고, Stop은 플레이를 시작한 씬 파일에 저장 안 된 편집을 모두 얹어 다시 불러온 뒤 멈춥니다(Unity Play Mode·Unreal PIE).
  그래서 이동·스폰·체력·게임 흐름처럼 시뮬레이션이 바꾼 것은 Play 직전으로 돌아가고, 플레이 중에 사람이나 AI가 명령으로 한 편집은 편집 상태에서 한 것과 똑같이 남아 저장 대상입니다.
  편집은 명령으로만 변경 세트에 쌓이므로 따로 스냅샷을 두지 않고, 게임이 스스로 다른 씬을 불러도 Stop은 플레이를 시작한 씬으로 돌아갑니다.
- **오프라인 쿠커 (`tools/cooker`)**: 임포터·압축·인코딩은 쿠커에 두고 바이너리 형식만 `plana::asset`과 공유하며, 런타임은 쿠킹된 바이너리만 읽습니다.
  외부 형식(MMD, VRM 0.x, glTF)의 축·단위 변환은 `SourceConventions.h` 한 파일에 있습니다(AGENTS.md 규칙 `source-conventions`).
  Editor와 에이전트의 가져오기(`asset_import`)는 엔진에 쿠커를 링크하지 않고 옆의 `plana_cooker`를 자식 프로세스로 돌려, 게임 빌드가 같은 파일에 주는 것과 같은 키로 굽습니다.
  게임의 머티리얼 인스턴스(`games/<game>/content/materials/*.material.json`)는 쿠커가 `.passet`으로 굽고, 커스텀 표면 셰이더(`games/<game>/content/shaders/*.slang`, `ISurfaceMaterial` 구현)는 개발 빌드에서 Slang으로 컴파일하고 배포 빌드에서 `--cook-shaders`가 사전 쿠킹한 SPIR-V를 읽습니다.
- **VFS와 배포 패키징**: 콘텐츠는 논리 경로로만 읽고 씁니다.
  경로는 출처 접두어를 붙입니다: `engine://`는 루트 `content/`, `game://`는 실행 중인 게임의 `games/<이름>/content/`이고, 접두어 없는 경로는 실패합니다(AGENTS.md 규칙 `game-projects`).
  마운트는 폴더 또는 `.pak`이고 둘 다 같은 논리 경로로 읽으며, 실행 파일 옆 `Data/` 폴더(`platform::PackageDataFolderName`)의 `*.pak`은 자동으로 마운트됩니다.
  배포 빌드(`PLANA_SHIPPING`)는 agent·editor와 셰이더 컴파일러(Slang)를 빼고 미리 쿠킹한 SPIR-V만 읽습니다.
  텍스처는 배포 빌드만 블록 압축하고 개발 빌드는 RGBA8로 쿠킹합니다(인코딩이 Debug에서 수 분 걸림); 노멀 압축이 Z를 버리므로 셰이더는 언제나 X·Y에서 Z를 다시 계산합니다.
  게임 패키지는 로컬 전용 경로(`engine://local/`, `game://local/`)를 가리키는 콘텐츠가 있으면 거부합니다.
- **테스트 전용 씬**: 테스트·골든·벤치마크만 쓰는 씬은 [tests/scenes/](../tests/scenes)에, 사람이 여는 씬만 `content/scenes/`에 둡니다.
- **시각 검증**: 테스트 씬을 Headless로 그려 골든 이미지와 비교하고 CI가 판정합니다.
- **캡처 메타데이터 (Capture Metadata)**: 엔진이 저장하는 모든 PNG에 그 화면을 다시 띄우는 정보(빌드, 씬, 틱, 카메라, World 튜닝)를 넣어, 사람이 보낸 스크린숏 한 장으로 AI가 `capture_restore`해 같은 화면을 봅니다.
- **입력 리플레이 (Input Replay)**: 시작 상태와 틱마다 풀린 입력 액션, 밖에서 들어온 튜닝 변경·요청(`Runtime::SendRequestJson`)만 기록해(3.6 원칙 3) 같은 장면을 다시 돌리고 끝 상태 해시로 같은지 확인합니다.
  다시 하지 못하는 월드 편집·핫 리로드·0번 밖 슬롯 입력은 `unrepeated_changes`로 알립니다.
- **되감기 (Rewind, `sim_rewind`)**: 이번 플레이의 입력 기록을 씬 시작부터 원하는 게임 시각까지 빠르게 다시 돌려 시뮬레이션을 그 순간으로 되돌리고 멈춥니다(Editor 아래쪽 Timeline 탭, 한 틱 뒤로).
  같은 빌드의 리플레이가 결정적이라 별도 스냅샷 없이 같은 상태가 나오고, 저장 안 된 씬 편집은 그대로 남습니다.
  그 뒤 순간은 게임 시간이 다시 흐르는 틱(재생·`sim_step`)이 돌 때까지 다시 갈 수 있고, 그 틱부터는 새 플레이로 기록됩니다.
  되감는 데 드는 시간은 되돌아갈 시각까지의 플레이 길이에 비례하므로, 긴 플레이를 빠르게 오가는 틱 스냅샷(키프레임)은 M21의 다음 단계입니다.
  Timeline 탭(Unreal Rewind Debugger 참고)은 무엇의 시간인지 모르고 길이·재생 헤드·트랙(`TimelineView`)을 그려 이동 요청(`TimelineRequest`)만 돌려주므로, 컷신 시퀀스(`.sequence.json`)도 트랙을 같은 꼴로 내면 같은 탭을 씁니다.
  눈금자를 끄는 동안에는 앞 되감기가 끝날 때마다 포인터 시각으로 다시 되감아 장면이 바로 따라오고, 되감기 쪽은 한 줄에 30초(`TimelineView::WindowSec`)를 보여 그보다 긴 플레이는 휠·가로 스크롤로 옮깁니다.
- **AI 플레이테스트 (`playtest_run`)**: 시나리오 파일(`game://playtests/*.playtest.json`)의 단계를 `sim_step` 입력과 다른 에이전트 도구로만 플레이하고, 목표 검사가 모두 맞는지와 단계별 결과·시간·프레임 예산(`frame_budget`)·`perf_inspect`를 리포트로 돌려줍니다.
  `runs`에 2 이상을 넘기면 한 프로세스 안에서 씬과 초기 게임 흐름 상태를 되돌리며 연속 실행(Soak Test)해 엔티티 수 누수 여부까지 함께 판정합니다.
  에이전트가 MCP로 하는 것과 같은 길이라 시나리오가 통과하면 AI도 같은 입력으로 끝까지 갈 수 있고, 실행기는 게임 규칙을 모르고 도구 결과의 값만 비교합니다.
- **오프라인 영상 출력 (Offline Movie Output)**: `plana --write-movie`가 결정적 클럭으로 모든 프레임과 정확히 맞는 소리를 저장하므로, GPU 없는 CI에서도 리뷰 영상을 만듭니다.

---

## 4. 기술 스택 및 빌드 전략 (Tech Stack & Build)

| 영역 | 선택 | 선정 이유 |
| --- | --- | --- |
| **언어** | C++23 | 메모리·SIMD·GPU 제어력, 업계 표준 |
| **컴파일러** | MSVC / Clang-CL (Windows), GCC·clang-tidy (Linux CI) | Windows 네이티브 디버깅, 이중 컴파일러 검증 |
| **빌드** | CMake + Ninja + CMakePresets, vcpkg Manifest Mode | CLI·CI·에이전트 친화적, 재현 가능한 의존성 |
| **Debug 빌드** | 핵심 모듈과 Jolt는 Debug에서도 최적화(`plana_optimize_in_debug`, 어설션 유지) | 실행기가 Debug 빌드로 씬을 열므로 캐릭터·물리가 Debug에서도 60 FPS여야 함 |
| **플랫폼** | SDL3 (`window` feature), Windows 창 + Headless, Linux Headless (Linux 창은 실험적) | `PLANA_HEADLESS_ONLY`가 SDL3·GUI 의존성을 빼고, Linux Headless가 서버 후보 |
| **그래픽스** | Vulkan 1.3 + Volk + VMA + Slang | `VULKAN_SDK` 없이 재현, 백엔드 하나, Headless CI(Lavapipe) 시각 검증 |
| **수학 / 물리 / JSON** | GLM + Jolt Physics + nlohmann/json (`core::Json` 뒤) | 검증된 라이브러리로 차별화 영역에 집중 |
| **쿠킹** | fastgltf + stb + meshoptimizer + DirectXTex(BC 인코딩) (`cooker` feature) | 런타임과 분리된 결정적 쿠킹 |
| **오디오** | miniaudio + libopus | 장치 없는 결정적 믹싱, 정적 링크 |
| **게임 안 영상** | AV1 + dav1d, 쿠킹 때만 ffmpeg | 로열티 없는 공개 표준 코덱(BSD 디코더), 게임에는 디코더만 들어가고 나중에 같은 파일로 하드웨어 디코딩(Vulkan Video)으로 옮길 수 있음 |
| **게임플레이 로직** | C++ 단일 언어(`IGameModule`, 출시는 정적 링크, 개발 빌드는 바꿔 끼우는 DLL) + `Tuning` JSON + Fast Restart | 스크립트 VM·바인딩이 없고 AI가 한 언어로 디버깅, 개발 중 C++ 수정이 몇 초 안에 실행 중 게임에 들어감 |
| **게임 UI** | 자체 ECS UI + Yoga + FreeType·HarfBuzz | 씬과 같은 형식이라 AI가 같은 도구로 다룸, 게임 월드와 분리 |
| **Editor UI** | 게임 UI와 같은 `plana::ui` | 위젯·화면 파일·도구가 게임 UI와 하나라 따로 익힐 UI 라이브러리가 없음 |
| **테스트 / 프로파일링** | Catch2, Tracy (`PLANA_ENABLE_TRACY`) | 유닛·통합·렌더 회귀, 끄면 비용 0 |
| **포매팅/린트** | clang-format, clang-tidy, ruff | AI 생성 코드의 일관성을 도구가 강제 |

### 4.1 명령어 모음

매일 쓰는 빌드·테스트·포맷 명령은 [AGENTS.md](../AGENTS.md) 1절에 있고, 나머지 실행 명령은 여기 모읍니다.
옵션의 뜻은 각 스크립트의 머리 주석과 `plana.exe --help`가 원본입니다.

```powershell
# Release build + 1080p >= 60 FPS gates
powershell -ExecutionPolicy Bypass -File scripts/dev/build.ps1 -Preset windows-release
powershell -ExecutionPolicy Bypass -File scripts/capture/benchmark.ps1

# Where frame time goes, line by line: an optimized build with Tracy zones (every system gets its own zone),
# then connect the Tracy profiler (tracy-profiler.exe, same version as the vcpkg port) to the running plana.exe
powershell -ExecutionPolicy Bypass -File scripts/dev/build.ps1 -Preset windows-profile -SkipTests

# run_plana.bat alone builds if needed and opens the Editor; `run_plana.bat menu` opens the launcher menu.
# Launcher (AI agents: pass -NonInteractive) and opening a game project in Editor
.\run_plana.bat -NonInteractive
powershell -ExecutionPolicy Bypass -File scripts/dev/launcher.ps1 -Action game:third_person_sample

# New game: copies games/template_3d (ground, sun and sky, first-person camera, PlayerStart spawn) to a new games/ folder
python scripts/dev/new_game.py my_game --display-name "내 게임"

# Offline movie -> scratch/video/<name>/, then MP4 (needs ffmpeg)
.\build\windows-debug\bin\plana.exe --scene tests/scenes/stage_timeline.scene.json --write-movie scratch/video/stage_clip --frames 900 --warmup-frames 30
python scripts/capture/encode_movie.py scratch/video/stage_clip

# AI playtest: plays a scenario headless and prints its report; exit code 5 when it did not pass
# 게임 모듈과 프리팹을 불러와 첫 물리 동기화 후 정적 타일을 cooked 마운트에 씁니다.
.\build\windows-debug\bin\plana_horror_sample.exe --rpc '{"jsonrpc":"2.0","id":1,"method":"sim_step","params":{"frames":1}}' --rpc '{"jsonrpc":"2.0","id":2,"method":"navigation_bake","params":{}}'
.\build\windows-debug\bin\plana_third_person_sample.exe --rpc '{"jsonrpc":"2.0","id":1,"method":"playtest_run","params":{"path":"game://playtests/course_run.playtest.json"}}'
# Every sample's playtests (soaked 3 consecutive runs per process) with frame-budget reports and 15 s end videos (needs ffmpeg)
python scripts/ci/playtests.py --bin build/windows-debug/bin --output scratch/playtests --runs 3 --video-sec 15

# Real-time window recording with system audio (needs ffmpeg)
powershell -ExecutionPolicy Bypass -File scripts/capture/record_realtime.ps1 -Scene tests/scenes/stage_timeline.scene.json

# Look-dev before/after (docs/LOOKDEV.md)
python scripts/capture/lookdev_capture.py --label before
python scripts/capture/lookdev_compare.py --before scratch/lookdev/before --after scratch/lookdev/after

# Particle effect preview: fixed stage, camera and seed -> scratch/particle_preview/<name>/preview.mp4 + sheet.jpg
# (several effects side by side; --reference puts a reference video or image last)
python scripts/capture/particle_preview.py scratch/fx/fire_a.particle.json scratch/fx/fire_b.particle.json --name fire
# One effect in a window: saving the file plays it again from the start, the same way (agent tools reach it)
python scripts/capture/particle_preview.py scratch/fx/fire_a.particle.json --window

# Reproduction info inside any engine PNG; the agent tool capture_restore puts that view back
python scripts/capture/capture_info.py scratch/captures/screenshot_<time>.png

# Motion quality numbers for each locomotion variant in tests/games/third_person_sample/motion_variants/ (report only)
.\build\windows-debug\bin\plana_tests.exe "[motion_quality]"

# Locomotion variant batch: measure, record, and build a review page (format: tests/support/MotionVariant.h)
python scripts/capture/motion_variants.py run scratch/variants/<date> --batch A

# Headless-load every gitignored content/local scene (scripts/dev/build.ps1 runs it after every build)
powershell -ExecutionPolicy Bypass -File scripts/dev/smoke_scenes.ps1

# Game package from a shipping build in one new folder: the executable (every library and, on Windows, the Visual C++
# runtime linked in) and Data/ (<game>.pak with the content and cooked shaders, licenses).
# Package outside the checkout: a game run inside it also reads the repository's content folders.
# The shaders are cooked by a release build's plana, built right before so they match the sources.
cmake --preset headless-shipping && cmake --build --preset headless-shipping
cmake --build --preset headless-release --target plana_cli
build/headless-release/bin/plana --cook-shaders build/headless-shipping/bin/shaders/cooked
build/headless-shipping/bin/plana_cooker --package horror_sample --input build/headless-shipping/bin --output ../package/horror_sample
# Windows: the same with windows-shipping and windows-release.
cmake --preset windows-shipping; cmake --build --preset windows-shipping
cmake --build --preset windows-release --target plana_cli
.\build\windows-release\bin\plana.exe --cook-shaders build\windows-shipping\bin\shaders\cooked
.\build\windows-shipping\bin\plana_cooker.exe --package horror_sample --input build\windows-shipping\bin --output ..\package\horror_sample

# Cooker, headless inspect, golden diff, MCP stdio, Editor
.\build\windows-debug\bin\plana_cooker.exe --input content/models/pbr_test_kit/pbr_test_kit.gltf --output content/cooked --prefix engine://models/pbr_test_kit --json
.\build\windows-debug\bin\plana.exe --frames 10 --inspect
.\build\windows-debug\bin\plana.exe --render --content-root content --scene engine://scenes/lookdev_day.scene.json --frames 8 --width 320 --height 240 --golden tests/golden/lookdev_day_medium_320x240.png --golden-diff scratch/diff.png
.\build\windows-debug\bin\plana.exe --render --mcp
.\build\windows-debug\bin\plana.exe --editor --maximized --scene engine://scenes/default_sandbox.scene.json --agent-port 19777
# UI 화면 미리보기: 파일을 저장하면 Hot Reload로 바로 바뀜(바인딩이 있는 화면은 그 게임 실행 파일로)
.\build\windows-debug\bin\plana.exe --window --ui-screen engine://ui/<screen>.ui.json --language en
```

인자 없이 실행하면(더블클릭) 최대화한 창을 열고, 인자가 하나라도 있으면 `--window`나 `--editor`가 없는 한 Headless로 돕니다: 스크립트가 항상 플래그를 명시하게 하려는 것입니다.
골든은 안티에일리어싱을 끈 Lavapipe 프레임입니다(`tests/support/TestGpu.h`).
골든은 의도한 화면 변경일 때만 다시 만들고 커밋에 이유를 적습니다: PNG를 지우면 테스트가 실패하며 `missing_golden_<name>.png`를 남기고, Linux CI가 `test-images`로 올리고 `GOLDEN64` 로그 줄로 찍습니다.

---

## 5. 저장소 디렉터리 구조 (Repository Layout)

```text
PlanaEngine/
├── cmake/                 # 빌드 헬퍼와 구조·스타일 검사
├── content/               # engine:// 콘텐츠 원본 (씬, 프리팹, 튜닝 JSON, 모델 원본)
├── docs/                  # ARCHITECTURE.md, ROADMAP.md, LOOKDEV.md, PARTICLE_EFFECTS.md
│   ├── branding/          # 엔진 아이콘 원본
│   └── research/          # 참고용 조사 (결정의 원본은 ARCHITECTURE/ROADMAP)
├── engine/<module>/       # plana::<module> 정적 라이브러리 (2.1 표)
├── tools/                 # cli, cooker, editor
├── games/<name>/          # 게임 프로젝트 (plana_project.json + IGameModule)
├── scripts/
│   ├── dev/               # 빌드, 실행기, 재빌드 후 재시작, 새 게임, MCP 중계
│   ├── check/             # PR 전 검사와 포맷
│   ├── content/           # 커밋된 에셋을 만드는 생성기, 모델·모션 변환, 씬 마이그레이션
│   ├── capture/           # 캡처·영상·벤치마크·룩데브 비교
│   ├── ci/                # CI 전용
│   └── cloud/             # 클라우드 세션 전용
├── tests/                 # 모듈별 Catch2 테스트, 테스트 씬, 골든 이미지
├── CMakeLists.txt, CMakePresets.json, vcpkg.json
├── run_plana.bat          # Windows 진입점: 인자 없으면 빌드 후 에디터, menu면 대화형 실행기
└── AGENTS.md              # AI 에이전트용 명령과 규칙 (모든 세션이 읽음)
```
