# PlanaEngine Architecture Design Document

> **Vision**: 실사 PBR과 **명조(Wuthering Waves)급 이상의 하이엔드 서브컬처(NPR/PBR 하이브리드) 표현력**을 아우르는 **AI-First AAA 오픈월드 자체 개발 게임 엔진**  
> **Core Stack**: C++20 · Windows-First · Vulkan 1.3 단일 백엔드 (얇은 RHI 경계 + Slang 셰이더)

---

## 1. 설계 철학 (Design Philosophy)

기존 상용 엔진은 사람이 GUI 에디터에서 마우스로 작업하는 것을 전제로 설계되었습니다. **프라나 엔진**(PlanaEngine)은 처음부터 **AI 에이전트와 인간 개발자가 동일한 일급 인터페이스(First-Class Interface)로 엔진을 제작·제어·검증**할 수 있도록 설계합니다.

동시에 최종 목표가 **하이엔드 서브컬처 및 실사 겸용 AAA 오픈월드**이므로, 소규모 고밀도 공간에서 최상급 캐릭터 셰이딩·2차 물리·조명·시청각 품질을 먼저 확립하되 초기부터 **대규모 월드 스트리밍, 데이터 지향 메모리 레이아웃, 멀티스레드 잡 시스템, GPU-Driven 렌더링**을 수용할 수 있는 뼈대를 갖춥니다.

### 4대 AI-First 원칙 (The 4 Pillars)

1. **선언적이고 Diff 친화적인 데이터 (Declarative & Diff-Friendly)**
   - 씬(Scene), 프리팹(Prefab), 머티리얼, 렌더 그래프 설정뿐 아니라 **차량 핸들링·캐릭터 이동·AI·미션 등 밸런스·튜닝 파라미터의 원본(Source of Truth)**까지 C++ 상수 하드코딩을 지양하고 인간과 LLM이 읽고 수정하기 쉬운 텍스트 기반 포맷(**JSON 기반의 결정적 스키마**)으로 관리합니다.
   - 데이터 변경 시 재컴파일이나 엔진 재시작 없이 실행 중인 런타임에 즉시 반영(**Hot Reload**)하며, Headless 모드에서는 초고속 배치 시뮬레이션으로 AI가 수십 개의 밸런스 조합을 자동 실험할 수 있게 합니다. 용어 경계로 엔진 시작 시 1회 주입하는 시동 옵션은 **`RuntimeConfig`**, 실행 중 무중단으로 수정하는 밸런스·설정 JSON은 **`Tuning`**(`*TuningStore`, `tuning.patch`), 파일·셰이더·UI·설정 변경을 재시작 없이 즉시 반영하는 메커니즘은 **`Hot Reload`**로 통일합니다.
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
   - **주 작업 방식은 플레이하며 개발하기(DevTools AI 채팅)** `[부분]`: 사람은 실행 중인 게임의 DevTools에 늘 떠 있는 AI 채팅 창에서 AI와 대화하고, AI는 이 제어 평면(MCP)으로 게임을 보고 고치며 필요하면 C++를 고쳐 재빌드한 뒤 같은 대화로 이어 갑니다. 아래 3.6 "DevTools AI 채팅" 항목과 [ROADMAP.md](ROADMAP.md) M9 "Play-time Development"를 따릅니다.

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
        Physics["plana::physics<br/>(RigidBody / Vehicles / Character / Ragdoll)"]
        Anim["plana::anim<br/>(Humanoid / Blend / IK / SpringBone)"]
        Audio["plana::audio<br/>(Spatial Audio / Mixing)"]
        UI["plana::ui (planned)<br/>(Runtime HUD & Menus / RmlUi / UiDrawList)"]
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
    Runtime --> Physics
    Runtime --> Anim
    Runtime --> Audio

    Game --> Physics
    Game --> Anim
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
    UI -.-> Asset

    World --> Platform
    Asset --> Platform
    RHI --> Platform
    Platform --> Core
```

도식은 층 사이의 주요 간선만 그립니다(`core`는 모든 모듈이 쓰므로 생략, 점선은 계획된 모듈이나 실행 파일 진입점). 타깃마다의 정확한 의존성은 2.1 표가 기준입니다.

### 2.1 모듈 의존성 표

엔진 모듈 의존성은 [cmake/VerifyModuleDag.cmake](../cmake/VerifyModuleDag.cmake)의 목록 하나가 정하고, 세 겹으로 지킵니다.

- **컴파일러**: 모듈은 기본으로 `PRIVATE` 링크하고, 공개 헤더가 include하는 모듈만 `PUBLIC`으로 링크합니다. 링크하지 않은 모듈의 헤더는 include 경로에 없어 쓰면 빌드가 실패합니다.
- **CMake 구성 단계**: 엔진·도구 타깃은 목록에 있는 (이미 존재하는) 모듈을 정확히 링크해야 합니다. 목록에 없는 링크도, 쓰지 않는 허용도 실패입니다.
- **이 표**: 아래 표의 의존성 칸은 같은 목록과 구성 단계에서 대조합니다. `(planned)`는 아직 없는 모듈입니다.

| Target | Path | Allowed Engine Dependencies | Holds |
| --- | --- | --- | --- |
| `plana::core` | `engine/core` | *(none)* | Jobs, `WorldPosition64`, `Uuid`, reflection |
| `plana::platform` | `engine/platform` | `core` | Input, VFS, file watching, optional SDL3 |
| `plana::asset` | `engine/asset` | `core`, `platform` | CPU-only async asset loading (no `rhi`) |
| `plana::rhi` | `engine/rhi` | `core`, `platform` | Thin Vulkan 1.3 + VMA + Slang |
| `plana::render` | `engine/render` | `core`, `platform`, `asset`, `rhi` | RenderGraph, bindless PBR/Toon (no `world`/`physics`/`anim`) |
| `plana::world` | `engine/world` | `core`, `platform` | ECS `World` + resources, `SystemScheduler`, scenes, `Tuning` |
| `plana::physics` | `engine/physics` | `core`, `platform`, `asset`, `world` | Jolt, double precision |
| `plana::anim` | `engine/anim` | `core`, `platform`, `asset`, `world` | CPU-only humanoid anim/IK, `SpringBone` (no `rhi`/`render`/`physics`) |
| `plana::audio` | `engine/audio` | `core`, `asset` | miniaudio (PIMPL) music streams, offline mixing, sample clock (no sound card in Headless) |
| `plana::gameplay` | `engine/gameplay` | `core`, `platform`, `world`, `physics`, `ai` (planned) | `IGameModule` boundary for `games/*`, camera rigs, `Inspect` helpers; its `PUBLIC` links are what game code can include |
| `plana::runtime` | `engine/runtime` | `core`, `platform`, `asset`, `rhi`, `render`, `world`, `physics`, `anim`, `audio`, `gameplay`, `ui`, `ai`, `net` (planned) | Composition root, engine systems (no `agent`/`devtools`) |
| `plana::agent` | `engine/agent` | `core`, `platform`, `rhi`, `render`, `world`, `physics`, `anim`, `gameplay`, `runtime` | JSON-RPC, TCP IPC, MCP bridge |
| `plana::cooker_lib` | `tools/cooker` | `core`, `platform`, `asset` | Offline glTF/VRM -> `.passet` + `.avatar.json`, WAV/FLAC/MP3/OGG -> `.paudio` (Raw Opus) |
| `plana::devtools` | `tools/devtools` | `core`, `platform`, `asset`, `rhi`, `render`, `world`, `physics`, `anim`, `gameplay`, `runtime`, `agent` | Dear ImGui DevTools (`!PLANA_HEADLESS_ONLY`) |
| `plana::cli_lib` | `tools/cli` | `core`, `platform`, `rhi`, `render`, `audio`, `gameplay`, `runtime`, `agent`, `devtools` (window builds) | `plana` CLI, headless runner, MCP host, offline movie output |
| `plana::games::third_person_sample` | `games/third_person_sample` | `gameplay` (executable: the module + `cli_lib`) | Third-person course sample (`ThirdPersonSampleModule`); executable from `plana_project.json` |
| `plana::games::first_person_sample` | `games/first_person_sample` | `gameplay` (executable: the module + `cli_lib`) | First-person ball-launcher sample (`FirstPersonSampleModule`); executable from `plana_project.json` |

*Content-layer projects (`games/*`) are discovered from their `plana_project.json` and DAG-checked automatically ([cmake/PlanaGameProject.cmake](../cmake/PlanaGameProject.cmake)). Scheduled M12–M19 targets (`plana::ui`, `plana::ai`, `plana::net`) already have their allowed dependency edges pre-declared in [cmake/VerifyModuleDag.cmake](../cmake/VerifyModuleDag.cmake).*

---

## 3. 모듈별 핵심 설계 (Subsystem Breakdown)

> **구현 상태 표기**: 이 절은 현재 구현과 목표 설계를 함께 기술하므로 항목마다 상태를 표기합니다. `[완료 Mn]` = 해당 마일스톤에서 구현·검증 완료, `[예정 Mn]` = 목표 설계(아직 코드 없음), `[부분]` = 일부만 구현(괄호 안에 범위 명시). 하위 항목은 별도 표기가 없으면 상위 항목의 상태를 따릅니다. 마일스톤 범위가 바뀌면 [ROADMAP.md](ROADMAP.md)와 함께 갱신합니다.

### 3.1 `plana::core` (기반 계층) `[완료 M0~M3]`
- **잡 시스템 (Job System)**: 코어 수에 맞춰 확장되는 Work-Stealing 태스크 그래프(`Dispatch`, `ParallelFor`, `Wait` 인터페이스). M0에서는 안전하게 검증된 Mutex 보호 Work-Stealing + `JobCounter`로 시작하고, 프로파일링 병목 시 내부 큐만 Lock-Free로 무중단 교체합니다. 모든 서브시스템(렌더 커맨드 기록, 물리, AI, 스트리밍)이 동일한 잡 시스템을 공유합니다.
- **리플렉션 & 직렬화**: C++20 기반의 경량 타입 리플렉션 매크로/템플릿을 제공하여 직렬화, 인스펙터, `plana::agent` JSON 스키마 노출을 단일 정의로 통합합니다. 정수 범위 및 부동소수점 유한성(`isfinite`)을 엄격히 검증하며, `PatchFromJson`은 복사본 스테이징 기반 **원자적 롤백(Transactional Patch)**을 보장해 잘못된 JSON 입력 시 대상 객체의 부분 변이를 원천 차단합니다.
- **프로파일링 (`Profiler`)**: `PLANA_ENABLE_TRACY` 옵션으로 토글되는 헤더 격리 래퍼(`PLANA_PROFILE_FRAME`, `PLANA_PROFILE_SCOPE`, `PLANA_PROFILE_THREAD`, `PLANA_PROFILE_PLOT`)를 제공하여 Tracy 미활성 빌드에서는 제로 오버헤드 매크로로 소거합니다.
- **수학 계층**: `GLM` 기반의 SIMD 친화적 `float32` 벡터/행렬 타입 별칭 + 오픈월드 좌표용 `double` (`WorldPosition64`) 타입 분리.

### 3.2 `plana::rhi` & `plana::render` (그래픽스)
- **얇은 Vulkan 1.3 백엔드 (`plana::rhi`)** `[완료 M1~M6]`:
  - 과도한 멀티 백엔드 추상화를 피하고 **Vulkan 1.3 단일 백엔드**(Dynamic Rendering, Synchronization2, Bindless Descriptor Indexing, Buffer Device Address, Graphics/Compute Pipeline, Indirect Draw)에 집중합니다.
  - 단, `plana::render` 등 상위 모듈로 `Vk*` 타입이 직접 새어나가지 않도록 얇은 핸들/인터페이스 경계만 유지하며(HDR 포맷, `D32FloatS8Uint` 깊이/스텐실 포맷(샘플링용 깊이 전용 뷰 포함) 및 파이프라인 정적 `StencilState`, Cubemap/2D Array/Mipmap, PCF 비교 샘플러, `ResourceState::IndirectArgument` 배리어 포함), 멀티스레드 드로우 기록 확장 시 워커 스레드별 `CommandPool` 분리를 통해 무잠금(Lock-Free) 병렬 커맨드 기록을 지원합니다. 비동기 에셋 스트리밍·언로드(M3+)를 위해 GPU 리소스 및 Bindless 슬롯 해제는 Timeline Semaphore 완료 시점에 맞춘 **지연 삭제 큐(Deferred Deletion) + Free-List 회수**로 관리합니다.
  - **Headless Swapchain-less 모드**를 지원하여 Windows 로컬 GPU는 물론 Linux CI / Lavapipe 소프트웨어 래스터라이저에서도 자동 시각 회귀 테스트를 실행할 수 있게 합니다.
  - **셰이더 ABI 상수 단일 정의**: C++ 렌더러와 Slang 셰이더가 함께 쓰는 비트·슬롯 상수(인스턴스/머티리얼/패스/컬링 필터 플래그, 간접 드로우 뷰 슬롯)는 `plana/render/ShaderInterop.h`에 이름으로 정의하고 Slang 쪽은 같은 이름의 상수를 선언합니다. `[render][guardrails]` 테스트가 `.slang` 소스를 파싱해 이름·값 불일치와 리터럴 마스크·셰이딩 모델·Visualization mode 숫자 비교를 실패로 처리하고, 셰이딩 모델 번호가 인스턴스 덮어쓰기 비트(`InstanceOverrideModelMask`)를 넘으면 실패시킵니다. C++이 그대로 올리는 GPU 구조체(`GpuSceneGlobals`·`GpuInstanceData`·`GpuMaterialData`·`GpuLocalLight`·`GpuLocalShadow`)는 같은 태그의 테스트가 Slang 리플렉션의 필드 이름·오프셋·크기를 C++ `offsetof`와 하나씩 비교합니다(필드를 추가하면 그 테스트의 목록에도 추가).
  - **재질 바이너리 확장 규약**: `MaterialBinaryDescription`(재질 헤더 청크)는 끝에 필드를 덧붙이는 방식으로만 늘립니다(기존 필드의 순서·크기 변경·삭제 금지). 로더(`DecodeMaterialBinaryDescription`)는 `MaterialBinaryDescriptionMinBytes`부터 현재 크기까지의 청크를 읽고 없는 뒤쪽 필드는 기본값으로 두므로, 필드를 추가해도 이미 쿠킹한 에셋은 다시 쿠킹하지 않고 로드됩니다. 현재 빌드보다 큰 청크는 거부합니다.
  - **Visualization mode (뷰포트 분석 모드)** `[완료: 21개 모드 / 오버드로·셰이더 복잡도·밉·텍셀 밀도·트리거 볼륨 표시는 후보]`: 언리얼 뷰포트 뷰 모드처럼 화면에 무엇을 그릴지 `engine` Tuning의 `visualization_mode`(`world::TuningVisualizationMode` = `render::interop::VisualizationMode*`)가 고릅니다. 사람은 DevTools `View` 메뉴(`Visualization Mode`, 그리고 물리 충돌체·스켈레톤 같은 디버그 선 `Show` 켜기)와 언리얼과 같은 `Alt`+숫자 단축키(`Alt+2` Wireframe, `Alt+3` Unlit, `Alt+4` Lit, `Alt+5` DetailLighting, `Alt+6` LightingOnly, `Alt+7` LightComplexity)로, AI는 `render_capture`의 `visualization_mode`(그 한 장만 바꿔 찍고 원래 모드로 되돌림)나 `tuning_patch`로 바꾸며, 캡처 메타데이터 `tuning.engine.visualization_mode`에 남습니다. 모드별 색은 그 Tuning 필드 설명이 원본입니다. G-버퍼가 없는 포워드+ 구조라 모두 `PbrLit.slang` 한 곳에서 같은 픽셀 계산의 중간 값을 내보내며, 와이어프레임만 `PbrWireframePipeline`(선 래스터, `fillModeNonSolid` 없는 장치에서는 그 모드만 빠짐)으로 불투명 표면 위에 모서리를 한 번 더 그립니다. `Lit`·`CsmCascades`·`LightingOnly`·`DetailLighting`(회색 무광 재질로 바꾼 조명, Detail은 노멀맵 포함)은 노출·후처리를 그대로 쓰고, 나머지는 데이터 모드라서 노출·블룸·DoF·모션 블러·볼류메트릭 안개·색보정 없이 거의 항등인 톤 커브로 셰이더 값을 그대로 보여 줍니다(`VisualizationModeHidesSky`에 든 모드는 하늘을 검게 그림). Toon 전용 모드는 `ToonRamp`(얼굴 SDF·그림자까지 반영한 램프 좌표), `ToonShadow`(검정 = 드리운 그림자, 빨강 = 앞머리 그림자), `ToonFaceSdf`(회색 = SDF 빛, 파랑 = SDF 텍스처 없는 구면 법선 폴백), `PartRole`(파츠 역할 색)이며 Toon이 아닌 표면은 검게 나옵니다. `MeshLod`는 렌더러가 고른 LOD를 인스턴스 플래그(`InstanceLodLevelShift`)로, `LightComplexity`는 픽셀이 속한 클러스터의 로컬 라이트 수를 씁니다.
  - 셰이더는 **Slang (→ SPIR-V)**을 단일 표준으로 채택합니다. 모듈 시스템(`import`)과 내장 리플렉션 API로 선언적 머티리얼·Render Graph 자동화를 지원하며, 향후 콘솔이나 타 API(DXIL/Metal/WGSL) 지원이 필요해지더라도 셰이더 자산을 그대로 재활용할 수 있게 합니다.
- **렌더러 (`plana::render`)**:
  - **렌더러 구현 파일**: 공개 API와 프레임 순서(`Initialize`, `RenderFrame`, `Inspect`)는 `engine/render/src/Renderer.cpp`, 내부 상태 `Renderer::ImplState`와 공용 도우미는 `engine/render/src/RendererState.h`에 있습니다. 패스와 그 준비 함수는 묶음별 파일에 둡니다: `RendererCulling.cpp`(컬링·오클루전·프리패스), `RendererShadowsAndProbes.cpp`(그림자·IBL·반사 프로브), `RendererSurfaces.cpp`(불투명·외곽선·반투명), `RendererVolumetrics.cpp`(안개), `RendererParticles.cpp`, `RendererPostProcess.cpp`(TAA·DOF·모션 블러·블룸·톤맵), `RendererDebugOverlay.cpp`(디버그 선·선택 외곽선·오버레이), `RendererScene.cpp`(인스턴스·프레임 데이터·로컬 광원), `RendererResources.cpp`(버퍼·타깃·LUT 생성). 새 패스는 맞는 묶음 파일에, 맞는 묶음이 없으면 새 `Renderer<묶음>.cpp`에 추가하고 `Renderer.cpp`에는 `RenderFrame`의 호출 한 줄만 더합니다. `ImplState`의 GPU 자원과 프레임 사이 상태는 기능별 하위 구조체(`Targets`, `LookTextures`, `Ibl`, `Shadows`, `FrameBuffers`, `LightClusters`, `VolumetricFog`, `AutoExposure`, `Overlay`, `CameraHistory`, `Probes`, `Occlusion`, `Particles`)에 있고, 새 기능의 상태도 맞는 하위 구조체나 새 하위 구조체에 넣습니다.
  - **Render Extraction 격리** `[완료 M2]`: `plana::render`는 `plana::world`를 직접 참조하지 않습니다. `plana::runtime`의 `Render Sync` 단계가 이번 프레임에 그릴 읽기 전용 스냅샷(`RenderScene` / `RenderObject`)만 추출해 전달함으로써, 향후 시뮬레이션과 렌더링의 멀티스레드 파이프라이닝(Frame N+1 시뮬레이션 ↔ Frame N 렌더링 병렬 실행) 시 데이터 레이스를 원천 차단합니다.
  - **Render Graph (Frame Graph) & GPU 아레나** `[완료 M1~M3]`: `(Texture, Mip, Layer)` 서브리소스 단위로 패스 간 의존성을 추적하고 Sync2 배리어 합성·중복 병합 및 미사용 패스 제거를 자동 수행합니다. `GpuAssetCache`는 통합 기하 아레나의 해제 블록을 오프셋 순으로 정렬·인접 병합(Coalescing)하고 머티리얼 슬롯을 Free-List로 회수하여 오픈월드 스트리밍 시 VRAM 단편화를 방지합니다.
  - **Clustered Forward+ (+ Thin Prepass) 기반 하이브리드 파이프라인 & 서브컬처 캐릭터 셰이딩** `[부분: Forward PBR M3 · Depth/Stencil Prepass·Toon 서브프로필 M6 · Clustered 광원 M7 완료 / Thin Prepass M16 예정]`:
    - **Forward+ 채택 근거**: 순수 Deferred Shading은 GBuffer 슬롯 제약과 반투명 이중 패스 비용이 크므로 채택하지 않고, **Depth/Stencil Prepass(M16에서 Thin Normal/Roughness 타깃 1장 확장) + Clustered Forward+** 구조를 표준으로 채택합니다. Bindless Uber-Shader와 `GpuMaterialData` 동적 분기를 통해 셰이더 배리언트 폭발 없이 `LitPBR`과 서브컬처 `Toon` 서브프로필(`ToonDefault`·`ToonFace`·`ToonHair`·`ToonEye`) 및 반투명 패스가 단일 라이팅 경로를 공유합니다.
    - **M7 Clustered 로컬 광원 규약**: `PointLightComponent`·`SpotLightComponent`(방향 = 엔티티 `+Z`)를 `RenderSync`가 `RenderScene::LocalLights`로 추출하고, 렌더러가 프레임마다 CPU에서 화면 타일 × 지수 깊이 슬라이스 클러스터에 광원 경계 구를 분류(`plana/render/LightClusters.h`, 결정적이며 클러스터 통계를 `Inspect()`의 `local_lights`로 노출)해 광원·클러스터 버퍼를 Bindless로 올립니다. 깊이 프리패스 없이 프래그먼트가 화면 위치와 뷰 깊이로 클러스터를 찾으며, 광원이 없으면 셰이더의 로컬 광원 경로를 전혀 실행하지 않습니다. `PbrLit`은 역제곱 + 범위 윈도잉 감쇠의 GGX, Toon은 키 광원(방향광 또는 `ToonKeyLight` 스포트 하나)만 Ramp·얼굴 SDF에 쓰고 나머지 로컬 광원은 Ramp 밴드 색 추가광 + 역광 림으로 더합니다. LED 패널 같은 면광원은 발광 메시 + Bloom + 점광원 조합으로 표현합니다.
    - **로컬 광원 그림자 아틀라스 규약**: `CastShadows`가 켜진 스포트·점광원 중 절두체 안에 있는 것을 (범위 / 거리) 우선순위로 골라 `local_shadow_max_lights`개까지 하나의 깊이 아틀라스(`local_shadow_atlas_resolution`)에 타일로 배치합니다(`plana/render/LocalShadowAtlas.h`, 우선순위로 타일 크기를 정하고 Z-order로 결정적으로 채움). 타일마다 GPU 컬링 슬롯 하나와 뷰포트 하나를 쓰며, 셰이더는 법선 오프셋 3x3 PCF로 샘플합니다. 점광원은 큐브 6면을 타일 6개(같은 우선순위 스포트의 절반 변 길이)로 받고, 각 면은 가장자리 PCF가 자기 타일 안에 머물도록 90도보다 3텍셀씩 넓게 찍습니다. 셰이더는 광원→표면 벡터의 가장 큰 축으로 면을 고릅니다(+X, -X, +Y, -Y, +Z, -Z 순서, `LocalShadowPointFaceCount`). 아틀라스는 프레임당 타일 `interop::LocalShadowViewCount`(32)개까지이며 한 광원의 타일이 다 들어가지 않으면 그 광원은 건너뜁니다. 타일이 없는 광원은 그림자 없이 비춥니다.
    - **반사·라이트 프로브 규약**: `world::ReflectionProbeComponent`(엔티티 위치 = 캡처 지점, 월드 축 정렬 박스 `HalfExtentsM`, 경계 페이드 `BlendDistanceM`, 밝기 `IntensityScale`)가 박스 안의 하늘 IBL(확산 조도·GGX 반사)을 대신합니다. 렌더러는 박스 부피가 작은 순으로 최대 `MaxReflectionProbes`(8)개를 쓰고 픽셀마다 앞의 두 개까지 섞으며, 남은 비중은 하늘 IBL이 받습니다(`ReflectionProbes.slang`, 반사는 박스 투영). 캡처는 프레임당 최대 1개로, 프레임 그래프 안에서 정적 지오메트리(스키닝 인스턴스 제외)와 하늘을 6면(128²)으로 그려 하늘 IBL과 같은 필터(조도 32², 프리필터 64² 5밉)로 프로브 전용 큐브에 굽습니다. 캡처 면은 프로브를 쓰지 않으므로(1회 반사) 프로브끼리 서로 비추지 않습니다. 다시 굽는 조건은 캡처 키(`plana/render/ReflectionProbePlan.h`: 위치, `RecaptureCounter`, 장면 내용 리비전) 변화이며, 내용 리비전은 에셋 업로드·하늘·태양·IBL 세기·오브젝트/로컬 광원 개수가 바뀔 때 오르고 3프레임 조용해진 뒤(계속 바뀌면 30프레임마다) 캡처합니다. 정적 오브젝트나 광원을 옮긴 뒤에는 `RecaptureCounter`를 올려 다시 굽습니다. 페이드는 박스 안쪽으로 일어나므로, 방 프로브 박스는 벽·바닥 면보다 `BlendDistanceM`만큼 크게 잡아야 벽과 바닥이 프로브를 온전히 받습니다.
    - **오클루전 컬링 규약**: 메인 뷰는 GPU 절두체 컬링 뒤에 2단계 Hi-Z 오클루전 컬링(`OcclusionCulling.slang`)을 거칩니다. 이른 단계는 지난 프레임에 보였던 인스턴스(인스턴스별 가시성 워드)만 깊이 프리패스에 그리고, 그 깊이를 최대값 밉 체인(Hi-Z, 프리패스 절반 해상도부터 1x1까지, 저장 버퍼 하나)으로 줄인 뒤, 늦은 단계가 절두체 안의 모든 인스턴스를 Hi-Z와 비교해 새로 보이게 된 것만 늦은 슬롯(`IndirectViewMainLate*`)으로 프리패스와 포워드 패스에 더 그리고 다음 프레임 가시성을 씁니다. 그래서 가려졌다 드러난 물체도 그 프레임에 바로 나오며, 판정은 경계 구의 화면 상자를 1픽셀 넓히고(TAA 지터) 카메라 뒤로 걸친 구는 늘 보이게 두는 보수적인 방식이라 켜고 끈 화면이 같습니다(`TestOcclusionCulling.cpp`). `occlusion_culling_enabled`(엔진 튜닝, 기본 켜짐)와 GPU 컬링이 모두 켜져 있어야 돌고, 돌 때는 Toon·AO가 없어도 깊이 프리패스를 그립니다(셰이딩에 프리패스 깊이를 넘기는 조건은 그대로). 그림자·프로브 캡처·외곽선·머리카락 스텐실 슬롯은 절두체 컬링만 합니다.
    - **M7 볼류메트릭 안개 규약**: 안개는 `"environment"` `Tuning` 도메인(`engine://config/atmosphere.environment.json`)의 프로필이 원본이고, 씬은 `EnvironmentComponent::FogProfile`로 고릅니다(이후 대기·시간대 설정도 같은 도메인을 확장). 렌더러는 화면 타일 × 지수 깊이 슬라이스 프록셀에 균일 + 높이 안개 밀도와 태양(캐스케이드 그림자)·클러스터 로컬 광원(스포트 아틀라스 그림자) 산란을 주입하고, 이전 프레임 값을 재투영해 섞은 뒤 앞에서 뒤로 적분해 TAA 전에 HDR 색에 `(산란, 투과율)`로 합성합니다. `SpotBeamsEnabled`를 켠 프로필은 `VolumetricScale`이 있는 스포트 중 우선순위 상위를 픽셀별 빔으로 그리고(방식은 `BeamMethod`, 기본값은 닫힌 식 `Analytic`; 프록셀은 그 광원을 건너뜀), 나머지는 프록셀에 남깁니다. 그림자를 켠 스포트의 빔은 캐릭터에 가려진 만큼 어두운 줄기가 생깁니다. 무대는 `stage_show`, 트인 밤거리는 안개가 옅은 `street_night_beams`를 고릅니다. 안개가 꺼진 프로필은 볼류메트릭 패스를 전혀 실행하지 않습니다.
    - **M8 카메라 컷 규약**: 시점이 이동이 아니라 점프할 때(타임라인 카메라 컷, 텔레포트)는 `CameraComponent::MarkCut()`이 `CutSerial`을 올리고 초점 스무딩을 스냅시킵니다. `RenderSync`는 (활성 카메라 엔티티, `CutSerial`)로 `RenderScene::CameraCutKey`를 만들고, 렌더러는 키가 바뀐 프레임에서 TAA·프록셀 안개 이력·자동 노출 적응을 버리고 이전 카메라 = 현재 카메라로 속도를 계산하며 지터·노이즈 수열을 처음부터 다시 셉니다(활성 카메라가 바뀌어도 같은 처리). 그래서 컷 다음 프레임은 그 전에 어떤 시점을 보고 있었는지와 무관합니다.
    - **M6 Depth/Stencil Prepass 구현 규약**: `DepthStencilPrepass`는 포워드 패스의 깊이 버퍼와 분리된 전용 `D32FloatS8Uint` 타깃에 동일한 지터 ViewProj로 기록합니다(포워드 패스는 자체 깊이를 유지하므로 프리패스/포워드 간 깊이 불변성(invariance)에 의존하지 않고, Toon 인스턴스가 없는 프레임은 프리패스를 건너뜁니다). 깊이는 Toon 셰이더가 Bindless로 샘플링(림라이트·앞머리 그림자)하고, 스텐실은 머리카락 인스턴스를 동일 깊이로 재드로우해 표시한 뒤 `ToonSeeThroughPass`가 `Equal` 테스트로 소비합니다. 프리패스 타깃이 어태치먼트로 바인딩된 패스는 `PassFlagNoSceneDepth`로 샘플링을 끕니다. 화면 공간 AO(`post_process`의 `AoEnabled`) 또는 태양 접촉 그림자(`DirectionalLight.contact_shadow_length_m` > 0)가 켜지면 Toon 인스턴스가 없어도 프리패스를 돌리고, `ScreenOcclusion.slang`이 그 깊이만으로(노멀은 깊이에서 복원) AO(r)·접촉 그림자(g)를 RG16F 타깃에 쓴 뒤 포워드 패스가 픽셀 위치로 읽습니다. 반투명·투과 드로우는 뒤쪽 불투명 표면의 값이므로 `PassFlagNoScreenOcclusion`으로 읽지 않습니다. M16에서 Thin Normal/Roughness 타깃을 추가하면서 포워드 Early-Z 공유로 확장합니다.
    - **M6 채택 기법 & 폴백 규약**:
      - *코어 채택*: 다층 Ramp LUT + 피부 SSS 웜 틴트 + NPR/PBR 하이브리드(금속·실크·가죽), Depth Prepass 기반 **Depth-Offset Screen-Space 림라이트**, `tools/cooker` 오프라인 스무딩 법선 + `COLOR_0` 두께 제어 + FOV/거리 보정·알베도 다크 틴트 기반 **`CharacterOutlinePass`**(Inverted Hull 단독 운용, 후처리 Sobel 외곽선 미채택), Kajiya-Kay 이방성 헤어 엔젤링 및 패럴랙스 홍채(전용 텍스처 미제공 시 절차적 폴백), IBL 간접광 평탄화(Flattening) + `AgX`/`GT`/3D LUT 색보정 + Mip-chain Dual-Kawase Bloom + 물리 기반 Bokeh DoF.
      - *룩 데이터 경계*: 전역 Toon 룩(Ramp 행·SSS·림·헤어·눈·외곽선)과 포스트(DoF·모션 블러·Bloom·색보정·LUT)는 `plana::runtime`의 `ToonLookStore`/`PostProcessLookStore` 프로필(`"toon"`/`"postprocess"` `Tuning` 도메인)이 원본이며, `RenderSync`에서 `RenderScene::Toon`/`PostProcess` 값 스냅샷으로만 `plana::render`에 전달됩니다(렌더러는 Ramp 아틀라스·LUT 스트립을 리비전 변경 시에만 재업로드). 씬은 `EnvironmentComponent::ToonProfile`로 Toon 프로필을 고르며, 햇빛이 강한 낮 씬은 피부가 하얗게 날아가지 않게 빛 상한을 낮춘 `daylight`를 씁니다. 자동 노출은 모든 씬의 평균 밝기를 중간 회색에 맞추므로, 밝아야 하는 낮 야외 씬은 포스트 프로필의 `exposure_compensation_ev`로 밝기를 올립니다(`outdoor_day`). 모션 블러(`MotionBlur.slang`)는 TAA·DoF 뒤에 속도 버퍼를 따라 모으는 재구성 필터(McGuire 2012)로, 주변 최대 속도 방향으로 퍼뜨리고 깊이 순서로 가중하며 `motion_blur_enabled`가 켜진 프로필에서만 돕니다(기본 꺼짐, 셔터 비율 0.5 = 180도). 카메라 컷 프레임은 속도가 0이라 번지지 않습니다. 블룸 확산(`bloom_diffusion_strength`, 기본 0 = 꺼짐)은 임계값 없는 두 번째 Dual-Kawase 체인을 만들어, 톤 매핑 전에 화면을 그 넓은 글로 쪽으로 '밝게만' 섞습니다(`Hdr += 강도 × max(글로 − Hdr, 0)`). 밝은 곳 둘레에 부드러운 빛 번짐이 생기고 화면은 절대 어두워지지 않으며, 블룸이 켜진 프로필에서만 돌고 체인 텍스처는 처음 켜질 때 만듭니다. 카메라 렌즈 상태(초점 모드·초점 거리/추적 대상 `Uuid`·조리개·센서 높이)는 룩 프로필이 아닌 `world::CameraComponent`가 소유하며, 추적 초점의 보간은 프레임당 1회 `RenderSync` 직전 단계에서 갱신하여 `RenderSync` 자체는 읽기 전용 추출로 유지합니다. 머티리얼 단위 데이터(파츠 역할·`FaceSdf`/Ramp/MatCap 텍스처·MToon Shade Color·외곽선 틴트/폭)는 `MaterialBinaryDescription`에 쿠킹됩니다.
      - *조건부 채택(에셋 자동 폴백)*: `FaceSdf` 텍스처 및 헤드 본 `FaceForward`/`FaceRight`가 연결된 캐릭터는 SDF 얼굴 그림자를 평가하고, 일반 VRM/glTF 에셋은 구면 법선 보정 + 완화 Ramp로 자동 폴백합니다. 파츠 역할 태그(`Face`/`Hair`/`Eye`, VRM 자동 추론 + JSON 오버라이드)가 지정된 경우 앞머리→얼굴 깊이 오프셋 그림자 및 스텐실 기반 눈/눈썹 앞머리 투과를 활성화합니다.
      - *보류*: 캐릭터 전용 Per-Object Shadow Map은 4-CSM + 얼굴 SDF + 깊이 오프셋 앞머리 그림자 조합으로 대체하며, 다중 광원 클로즈업에서 이 조합의 품질이 부족할 때만 도입합니다.
  - **파티클** `[완료 M11: 이펙트 파일·GPU 시뮬레이션·텍스처·조명·반투명 정렬·안개 / 충돌·서브 이미터·리본 등은 후보]`: 이펙트는 콘텐츠 루트 `particles/` 폴더의 `.particle.json` 파일(`world::ParticleEffectDescription`, `plana/world/ParticleEffect.h`)입니다. 파일은 `schema_version`, 숫자나 RGBA 색인 이름 붙은 `parameters`, 이름이 겹치지 않는 `emitters`로 이루어지고, 이미터마다 `max_particles`와 네 단계를 둡니다: `spawn`(`rate_per_sec`, `burst_count`, `burst_interval_sec`(방출하는 동안 그 간격마다 버스트, `Play`·`Burst`가 간격을 다시 시작), `duration_sec`), `init` 모듈 목록(`Lifetime`·`SpawnSphere`·`ConeVelocity`·`Size`·`Color`·`Rotation`), `update` 모듈 목록(`Acceleration`·`Drag`·`SizeOverLife`·`ColorOverLife`), `render`(`Sprite`: `blend_mode` `Additive`/`AlphaBlend`, `lighting` `Unlit`/`Lit`, `emissive_nits`, `texture`, `flipbook`, `velocity_stretch_sec`, `sort_priority`). `texture`는 쿠킹된 텍스처 키이고(rgb는 색에, 알파는 불투명도에 곱함, 없으면 부드러운 원), `flipbook`(`columns`·`rows`, `frames_per_sec` 0이면 수명 동안 한 번, `random_start_frame`)은 그 텍스처를 프레임 격자로 보고 이웃 두 프레임을 섞어 그립니다. `velocity_stretch_sec`가 0보다 크면 스프라이트가 속도 × 그 시간만큼 움직임 방향으로 늘어나고(불꽃·빗방울), 아니면 카메라를 보며 `Rotation`의 각도로 돕니다. 엔진 파티클 텍스처는 `content/particles/textures/`의 PNG(`scripts/build_particle_textures.py`로 생성)이고, 빌드가 `plana_cooker --input <png>`로 키 `particles/textures/<이름>`에 쿠킹합니다. 텍스처는 처음 쓰는 프레임에 동기로 읽고, 읽지 못하면 그 이미터는 원으로 그립니다. 모듈은 `"type"`으로 구분하고 단계마다 한 번만 쓰며, 모르는 키·타입은 첫 문제의 위치를 적은 로드 오류(`emitters[0].init[1].type: ...`)입니다. 값은 상수, `{"random": [min, max]}`(생성 때 한 번), `{"over_life": [[수명 비율, 값], ...]}`·`{"gradient": [[수명 비율, 색], ...]}`(키 최대 8개, 생성 값에 곱함), `{"parameter": 이름}`입니다. 로더는 모듈을 이미터마다 평평한 `ParticleEmitterDescription` 하나로 접으므로, GPU 시뮬레이션은 모든 이미터에 같은 고정 함수를 돌립니다(새 기능은 모듈 타입 추가). 엔티티는 `ParticleEffectComponent`(`"ParticleEffect"`, `effect_path`, 방향 = 엔티티 `+Z`)로 이펙트를 켜 두고, 게임 코드는 `GameModuleContext::Particles`의 `Burst`(엔티티의 이펙트를 한 번 터뜨림)와 `Play`(파일 경로·위치·방향·파라미터로 한 번 재생, 엔티티 불필요)를 씁니다. 파일은 처음 쓸 때 읽어 `ParticleEffectLibrary`에 두고 핫 리로드합니다(이미터 이름이 같으면 살아 있는 파티클 유지). 파티클 하나하나는 엔티티도 CPU 데이터도 아니고 GPU에 있으며, 화면 표시 전용이라 시뮬레이션 상태 밖의 캐시입니다(저장·네트워크 대상 아님, 결정성 없음, 씬 로드에서 비움). CPU의 `world::ParticleSimulation`은 이펙트 인스턴스와 이미터별 방출만 맡습니다: `Animation` 단계의 고정 틱 시스템 `world.particles`가 재생·버스트 요청을 받고 엔티티를 따라가며 컴포넌트의 `LiveParticles`(GPU가 센 값, 2~3프레임 늦음, 그래픽 없으면 0)를 쓰고, `RenderSync`의 `world.particle_frame`이 렌더 프레임마다 그 프레임의 게임 시간(프레임 시간 × 재생 속도, 일시정지 중 0)으로 이미터마다 시작할 파티클 수를 정하고 수명이 다 지난 인스턴스를 지웁니다(AGENTS.md 규칙 `multiplayer-ready`의 표시 전용 캐시 예외). 추출은 `RenderScene::ParticleEmitters`(이미터마다 키·`max_particles`·이번 프레임 방출 수와 시드·모양 값)와 `ParticleDeltaSec`를 넘기고, 렌더러는 이미터 키마다 `max_particles`칸을 영구 상태 버퍼에 잡아 둡니다(가득 차면 가장 오래된 파티클을 덮음, 같은 `ParticleFrameSerial`은 한 번만 진행). `ParticleSimulate.slang`이 방출·진행(가속·감쇠·회전·수명 곡선)·조명·스프라이트 목록 추가·이미터별 생존 수 세기를 하고, 비토닉 정렬로 그리기 묶음별·뒤에서 앞으로 정렬하면 `Particles.slang`이 TAA 전 HDR 색에 사각형으로 그립니다(깊이 첨부 없이 장면 깊이를 직접 읽는 소프트 파티클, 알파·가산을 한 파이프라인으로). 반투명 메시와 파티클은 안개 적용 패스 뒤에 함께 그립니다: `OrderTransparentRuns`(`plana/render/TransparentOrder.h`)가 반투명 메시 그리기와 이미터를 `sort_priority`(높을수록 나중, 메시는 0) 다음 거리(이미터는 원점 기준) 순으로 세우고, 같은 종류가 이어진 묶음마다 패스 하나를 만듭니다. 이미터 묶음 번호는 GPU 정렬 키의 위 12비트라서 한 묶음의 파티클은 서로 깊이로 정렬되고 묶음 사이 순서는 CPU가 정한 대로입니다(묶음 4095개 초과 시 메시 전부 다음 이미터 전부). 한 이미터의 파티클은 이미터 위치 하나로 메시와 비교하므로 유리를 가로지르는 이미터는 한쪽으로 그려지고, OIT는 쓰지 않습니다. 반투명 메시와 파티클은 볼류메트릭 안개를 자기 깊이에서 직접 적용합니다(`FogVolume.slang`; 알파 블렌드는 `T × 색 + 산란`, 가산은 `T × 색`). 레이마칭 스포트 빔은 그 앞에 그려지지 않습니다. `Lit` 파티클은 프레임마다 중심 한 점에서 해(캐스케이드 그림자 한 번), 하늘, 클러스터 로컬 광원(아틀라스 그림자 한 번, `PointShadows.slang`)을 받습니다. 파티클은 속도 버퍼를 쓰지 않으므로, 같은 패스가 덮은 정도를 반응 마스크(R8)에 더하고 TAA가 그 픽셀에서 현재 프레임을 더 믿어 빠른 불꽃이 꼬리를 남기지 않습니다.
  - **단계적 확장 경로 (고밀도 도심 → 대규모 오픈월드)**: GPU-Driven Frustum Culling(`CullInstances.slang` + `DrawIndexedIndirectCount`) + Bindless PBR/CSM/IBL(M3, 완료) → Depth/Stencil Prepass + Bindless PBR/Toon 하이브리드 캐릭터 패스(M6, 완료) → Clustered Forward+ 무대 다중 광원·로컬 볼류메트릭 산란(M7, 완료) → Thin Normal/Roughness Prepass·TOD 캐릭터 라이팅 커브·대기 산란·원거리 안개·SSR(M16) → `BC1`~`BC7` 텍스처 VRAM 스트리밍 예산·HLOD(M17) → 날씨 연동 파티클·데칼 VFX(M18).

### 3.3 `plana::world` (실용적 하이브리드 ECS & 오픈월드 스트리밍)
- **실용적 하이브리드 ECS (Pragmatic Hybrid ECS)** `[완료 M2]`:
  - **ECS 필수 영역**: 씬에 저장되거나, 월드 좌표를 가지거나, 동적으로 다수 생성·파괴되는 모든 게임 객체(NPC, 차량, 프롭, 조명 등)는 캐시 친화적 데이터 지향 ECS(Archetype 또는 Sparse-Set 기반)로 관리합니다.
  - **서브시스템 내부 허용 영역**: Render Graph, 물리 씬 내부, 오디오 믹서, 에셋 캐시, 미션 상태 머신 등 본질적으로 트리·그래프·전역 서비스인 영역은 각 도메인에 가장 자연스러운 자료구조를 사용합니다.
  - **명시적 업데이트 파이프라인**: 암묵적 자동 스케줄링 대신 `Input → PrePhysics → Physics → Transform Sync → PostPhysics → Animation → Render Sync → Render` 순서의 명시적 단계를 두고(단계 수는 고정이며, M8 오디오·M14 UI도 새 단계를 만들지 않고 기존 단계(주로 `Render Sync`) 안의 시스템으로 추가), 병목 단계 내부에서 잡 시스템으로 병렬화합니다.
  - **시스템 스케줄러 & 리소스 (`SystemScheduler`, `World::SetResource`)** `[완료]`: 엔진 서브시스템과 게임 모듈이 같은 방식으로 실행되도록, 각 시스템은 `SystemDescription`로 이름(`<module>.<system>`)·단계(`SystemStage`, 위 8단계)·같은 단계 안의 `After`/`Before` 순서·읽기/쓰기 컴포넌트를 선언해 등록합니다. 순서는 자동 추론하지 않고 선언된 제약만으로 정해지며(동률은 등록 순서, 순환·미지 이름·자기 참조·단계 역행은 `SystemScheduler::Build()` 실패이며 이때는 어떤 시스템도 실행하지 않음), `Inspect()`로 단계별 실행 순서와 시스템별 시간을 노출합니다. 읽기/쓰기 선언은 컴포넌트 리플렉션 이름(씬 JSON 키와 같은 `Transform`, `RigidBody`)으로 적고, 접근 검사(`SystemScheduler::SetAccessCheckEnabled`, 어서트가 켜진 빌드에서 기본 켜짐)가 시스템 실행 중 `World`를 통해 실제로 건드린 컴포넌트를 기록해 선언에 없는 것을 `Inspect()`의 `undeclared_access`로 보고합니다. 컴포넌트 추가·제거(`AddOrReplace`/`Remove`)는 쓰기로 따로 기록해 `Writes`에 없으면 `"<이름> (write)"`로 보고하고, 매 프레임 단계(RenderSync/Render)에서는 컴포넌트 추가·제거와 엔티티 생성·삭제를 모두 보고합니다. `TryGet`으로 얻은 포인터로 필드를 바꾸는 쓰기는 조회와 구분하지 못하므로 선언으로만 지킵니다. 모든 기본 씬을 검사를 켠 채 실행하는 테스트가 있어 선언 누락은 CI에서 실패합니다. 이 검사가 같은 단계 안 시스템 병렬 실행의 전제 조건입니다. 순서 선언 누락은 순서 섞기 검사가 잡습니다: `SystemScheduler::SetTieOrderSeed`를 주면 `After`/`Before`로 묶이지 않은 시스템끼리의 순서가 씨앗에 따라 섞이고, 테스트(`tests/TestSystemOrderShuffle.cpp`)가 샘플 게임과 휴머노이드 씬을 등록 순서와 섞은 순서로 같은 입력으로 돌려 최종 시뮬레이션 상태가 같은지 비교합니다. 실제 실행은 항상 등록 순서입니다. 스케줄러는 시스템을 실행하는 동안 그 이름과 시뮬레이션 틱을 스레드의 로그 맥락(`core::LogContextScope`)으로 두어, 그 안에서 찍힌 로그 줄이 어느 시스템·틱에서 나왔는지 함께 남깁니다. `Runtime`은 플레이어 캐릭터 입력, 루트 모션 인계, 래그돌 전환(충격 판정은 게임 모듈 몫), 키네마틱 이동, 물리 동기화·스텝, 트랜스폼 계층 동기화, 휴머노이드 후처리, 카메라 리그, 애니메이션, 카메라 초점, 렌더 추출을 `<module>.<system>` 이름의 엔진 시스템으로 등록하고(`Runtime::GetSystems()`, `Runtime::Inspect()`의 `systems`), 게임 모듈도 `IGameModule::OnRegisterSystems`에서 `<project_name>.<system>` 이름의 시스템을 엔진 시스템 이름 기준 `After`/`Before`로 끼워 넣으며(별도 게임 단계 훅 없음), 본문은 매 틱 World 리소스(`GameModuleContext`, `GameStepInfo`)를 받습니다. 게임 모듈은 스케줄러 전체 대신 `gameplay::GameSystemRegistrar`만 받으므로 시스템 추가만 할 수 있고(엔진 시스템 제거·끄기 불가), 단계는 고정 틱 단계만 있는 `GameSystemStage`라 RenderSync/Render에 게임 시스템을 넣는 코드는 컴파일되지 않으며, 이름이 `<project_name>.`으로 시작하지 않으면 거부됩니다. 일시정지 틱(시뮬레이션 속도 0 포함)에는 게임 시스템을 건너뛰므로 `GameStepInfo::DeltaSec`는 항상 0보다 크고, 게임 코드는 일시정지 여부를 확인하지 않습니다. 기존 `RegisterStageCallback` 콜백은 각 단계의 시스템 뒤에 실행됩니다. 엔티티 단위가 아닌 월드 단위 데이터(스텝 정보, 입력 스냅샷, 서비스 뷰)는 타입당 하나인 World 리소스로 전달합니다. Jolt 바디·포즈 캐시 같은 백엔드 핸들은 계속 서브시스템 내부 테이블에 둡니다.
  - **단일 원본 & 자동 수명 동기화**: 세대형 `EntityId`는 씬 초기화(`World::Clear()`) 이후에도 슬롯 세대(Generation)를 보존하여 외부 핸들의 ABA 에일리어싱을 원천 차단하며, 양방향 파괴 순서에 안전한 RAII `WorldLifecycleSubscription`을 통해 외부 서브시스템이 댕글링 콜백 없이 엔티티 파괴를 구독합니다. 모든 컴포넌트는 C++20 `ReflectableComponent` 값 타입 계약을 따르며, 컨텍스트별 `FieldFlags` 분리(`Serializable` / `Inspectable` / `LiveTunable`) 및 **2단계 트랜잭션 검증(선검증 → 원자적 적용, 삭제된 필드 기본값 복원 포함)**으로 오류 발생 시 기존 월드 상태를 100% 보존합니다.
  - **상태 배치 규칙(숨은 상태 금지)**: 다음 틱이 다시 읽는 상태(코요테·점프 버퍼 타이머, 조향 스무딩, 이전 포즈·크로스페이드 포즈, 루트 모션 누적, SpringBone 꼬리 위치)는 서브시스템 내부 표가 아니라 엔티티에 둡니다. 작은 값은 해당 컴포넌트의 `Inspectable` 전용 텔레메트리 필드(저장 안 함), 큰 배열은 `TypeBuilder::MarkRuntimeOnly()`로 표시한 런타임 컴포넌트(예: `anim::AnimationRuntimeComponent`, 씬 파일에 저장되지 않고 Hot Reload에서도 유지)에 둡니다. 서브시스템 표(Jolt 바디, 에셋 리스, 리그, 스키닝 행렬)는 버려도 결과가 같은 캐시만 담으며, 물리 `ResetSimulationState()`·애니메이션 `ResetCaches()` 뒤 재구성해도 같은 결과가 나오는지 테스트로 확인합니다. 엔티티 간 참조는 `world::EntityRef`(Uuid 저장 + `World::Resolve`가 `EntityId` 캐시 갱신)로 통일합니다. 컨트롤러→조종 대상 관계 통합(`PlayerControlled`·승하차 양방향 링크·카메라 대상 필드를 하나의 `EntityRef` 관계로)은 M13 적 NPC AI와 함께 합니다([ROADMAP.md](ROADMAP.md) M13).
  - **컴포넌트 분리 기준**: 컴포넌트 하나는 "같이 읽고 같이 쓰는 데이터"입니다. (1) 쓰는 시스템이 다른 데이터는 다른 컴포넌트에 둡니다. 예: 발 IK 결과는 `runtime.humanoid_post_physics`가 쓰므로 재생 설정을 담은 `Animator`가 아니라 `FootPlacement`의 텔레메트리 필드에 둡니다. 그래야 `SystemDescription`의 `Reads`/`Writes` 선언이 실제 접근과 맞고, 접근 검사가 엉뚱한 필드 쓰기를 잡습니다. (2) 동시에 켤 수 있는 기능은 기능마다 컴포넌트를 두고, 붙어 있으면 켜진 것으로 봅니다(`FootPlacement`·`LookAtIk`·`HandIk`). 설정을 지우지 않고 잠시 끄는 용도로만 `Enabled` 하나를 둡니다. 한 컴포넌트에 `Enable<기능>` 스위치를 여러 개 두지 않으며, `[guardrails]` 메타 감사 테스트가 이를 검사합니다(동작 옵션 하나인 `EnableRootMotion` 같은 경우는 허용). (3) 여러 개 중 하나만 고르는 상태는 컴포넌트 유무가 아니라 enum 필드로 나타냅니다(`Animator.Mode`). 실행 중 자주 바뀌는 모드를 컴포넌트 추가/제거로 표현하면 구조 변경이 잦아지고 상태가 흩어집니다. (4) 같은 일을 하는 길은 하나만 둡니다. 모듈형 캐릭터는 파츠마다 `SkeletalMesh` 엔티티를 만들고 `MasterPose`로 본체를 가리킵니다. (5) 항상 함께 쓰이는 데이터는 나누지 않습니다. 한 조명에 속한 값은 그 조명 컴포넌트에, 씬 전체에 하나인 값(하늘·환경광·안개·룩 프로필)은 `Environment`에 둡니다. 예: 태양 CSM 설정(`shadow_cascade_count`·`shadow_map_resolution`·`shadow_max_distance`·`shadow_normal_bias`)은 `DirectionalLight` 필드이고, 지역 조명 그림자 설정도 각 조명 컴포넌트의 필드로 둡니다. 메시의 그림자 드리우기는 `StaticMesh`/`SkeletalMesh`의 `cast_shadows` 필드로 두고 별도 컴포넌트로 빼지 않습니다. 렌더링 필드를 별도 렌더 컴포넌트로 빼거나 `SkeletalMesh`를 메시와 스켈레톤으로 나누지 않습니다(Sparse-Set 저장에서는 컴포넌트가 늘수록 `EachDeterministic` 조인 비용이 늘어남). 필수 컴포넌트 관계(예: `LookAtIk`에는 `SkeletalMesh`가 필요)는 강제하지 않고, 빠뜨려 실제 문제가 생길 때 경고부터 추가합니다.
  - **디버그 드로우 데이터 스트림 격리**: `Physics`·`AI` 등 시뮬레이션 모듈이 `Render`를 역참조하지 않도록 `plana::world`에 GPU 비의존적인 `DebugDrawBuffer`(선분·구·박스 프리미티브 큐)를 두고 `Render Sync` 단계에서 `RenderScene`과 함께 추출합니다.
  - **전역 가시성 (`Inspect()`)**: 모든 주요 서브시스템은 경량 `Inspect() -> JSON` 인터페이스를 제공하여 `plana::agent`가 ECS와 서브시스템 내부 상태를 함께 조회할 수 있게 합니다.
  - **프로필 `Tuning` 스토어 단일 구현 (`ProfileTuningStore<Traits>`)**: 이름 있는 프로필 맵 + 기본 프로필 + 트랜잭션 JSON 로드/패치 + VFS 저장 + `Inspect()`로 이루어진 프로필형 `Tuning` 도메인(차량·캐릭터·래그돌·카메라·Toon/PostProcess/Environment 룩·게임 모듈 도메인)은 모두 `plana::world`의 `ProfileTuningStore` 템플릿 하나를 인스턴스화합니다. 도메인은 `Traits`로 파라미터 구조체·기본 프로필·검증 규칙·스키마 정책(`ProfileTuningPolicy`)만 선언하며, 새 프로필형 도메인은 스토어 로직을 복제하지 않고 `Traits`만 추가합니다.
- **대규모 좌표계 (Large World Coordinates)** `[부분: WorldPosition64·JPH_DOUBLE_PRECISION·Camera-Relative 렌더링 완료 / Listener-Relative 오디오 M14 · 수십 km 정밀도 검증 M17 예정]`: GTA급 맵에서 부동소수점 정밀도 저하(Jitter)를 막기 위해 월드 공간과 물리(`JPH_DOUBLE_PRECISION`)는 `double` 좌표(`WorldPosition64`)로 유지하고, 렌더링·오디오 직전에만 카메라/리스너 기준 상대 좌표(Camera/Listener-Relative) `float`로 변환합니다.
- **축 규칙 (Axis Convention)**: 오른손 좌표계·`+Y` 위·미터 단위이며, 카메라를 포함한 모든 엔티티의 정면은 로컬 `+Z`, 오른쪽은 로컬 `-X`입니다(`TransformComponent::GetForward()`/`GetRight()`/`SetLookAt`). `-Z` 시야 공간으로의 변환은 렌더러 뷰 행렬(`CameraData::ComputeCameraRelativeView`) 안에서만 일어납니다. 카메라 회전도 이 규칙으로 저장합니다. MCP `initialize` 응답의 `instructions`도 같은 규칙을 에이전트에게 알립니다.
- **광원 물리 단위 (Physical Light Units)** `[완료 2026-12-03]`: Unreal·Bevy와 같은 규칙입니다. 방향광은 조도 lux(`illuminance_lux`), 점·스포트는 광속 루멘(`intensity_lm`, 광도 cd = lm / 4π라 스포트 콘 각도를 바꿔도 밝기가 그대로), 하늘·IBL은 휘도 cd/m²(`sky_luminance_nits`), 노출은 카메라의 EV100(`exposure_ev100`, 클수록 어두움)입니다. `RenderSync`가 활성 카메라의 노출 1 / (1.2 · 2^EV100)을 광원 값에 미리 곱해(pre-exposure) 렌더러에 넘기므로 렌더러·셰이더는 단위를 모르고, HDR 타깃 값은 늘 화면 기준 범위라 fp16 넘침이 없습니다. 그래서 Toon 램프·하한, 블룸 임계값, 안개 산란 배율, 재질 발광은 화면 기준 값으로 그대로 씁니다. 자동 노출은 카메라 EV100 위에서 `auto_exposure_min/max_compensation_ev` 범위 안의 추가 보정만 합니다. 대표값은 `plana/world/LightUnits.h`의 `light_units` 상수(아래 기준값 표)이고, 장비 사양 루멘(콘 안 광속)은 `SpotLumensFromFixtureLumens`로 바꿉니다. 씬은 이 단위로 저장합니다. 씬은 현재 `schema_version`(3)만 읽고, 예전 파일은 `scripts/migrate_scenes.py`가 디스크에서 바꿉니다(카메라가 있는 v1 씬과 광원이 있는 v1·v2 씬은 바꿀 수 없어 다시 만들어야 합니다). 조사·결정 경위: `docs/research/PHYSICAL_LIGHT_UNITS_REVIEW.md`. 단위 실수는 로더(옛 단위 씬 거부)와 단위가 붙은 필드 이름이 막으므로 AGENTS 규칙으로 두지 않습니다.
  - **밝기를 고치는 순서**: 광원 값(실제 장비·환경 기준값) → 카메라 `exposure_ev100` → `exposure_compensation_ev` → Toon·후처리 프로필. 장면이 어둡거나 밝다고 Toon 램프·블룸·발광 같은 화면 기준 값부터 바꾸지 않습니다.
  - **전후 비교**: 셰이더·조명·노출·후처리 변경은 룩뎁 씬(`lookdev_day/night/indoor`, 회색·크롬 구, 컬러 차트, 캐릭터, 고정 구도 4개)에서 `scripts/lookdev_capture.py`로 전후를 찍고 `scripts/lookdev_compare.py` 페이지로 비교합니다. 사용법: [LOOKDEV.md](LOOKDEV.md).
  - **기준값** (`light_units` 상수, 실제 세계의 대표값):

    | 대상 | 필드 | 기준값 |
    |---|---|---|
    | 방향광 | `illuminance_lux` | 직사광 100,000 · 흐린 낮 1,000 · 사무실 400 · 황혼 10 · 보름달 0.3 |
    | 점·스포트 | `intensity_lm` | 촛불 12 · 가정용 전구 800 · 무대 워시 1,000 · 무대 무빙 헤드 30,000 |
    | 카메라 노출 | `exposure_ev100` | 맑은 낮 14.5 · 흐린 낮 12 · 실내 8 · 밤 무대 5 |
- **월드 파티션 & 스트리밍** `[예정 M17]`: 공간을 2D/3D 그리드 셀(Cell) 단위로 분할하여 플레이어/카메라 이동에 따라 비동기 로드·언로드 및 HLOD(Hierarchical LOD) 전환을 수행합니다.
- **비동기 런타임 에셋 로더 (`plana::asset`) — CPU 전용 경계** `[완료 M3]`:
  - `plana::asset`은 `plana::rhi`에 의존하지 않고(`Asset → Platform, Core`) **CPU 측 비동기 I/O(`VirtualFileSystem::ReadRange` 기반 `ReadChunkAsync`), Content-Addressed 쿠킹 바이너리 파싱, 에셋 핸들·레퍼런스 카운팅 및 RAII `AssetLease` 수명 캐시**만 담당합니다.
  - GPU 업로드(Staging Buffer → VRAM, Mipmap 업로드, Bindless 슬롯 등록)와 GPU 리소스 지연 삭제는 `plana::render`의 GPU 리소스 캐시가 `plana::asset` 로드 완료를 소비해 수행합니다. 이를 통해 GPU가 없는 Dedicated Server 및 순수 Headless 환경에서도 충돌 메시·에셋 메타데이터·오디오 스트림을 동일 파이프라인으로 로드할 수 있습니다.

### 3.4 `plana::physics`, `plana::anim`, `plana::audio`, `plana::ui`, `plana::ai`
- **물리 (`plana::physics`)** `[완료 M4~M5]`: **Jolt Physics 5.7+**를 `.cpp` 내부로 완전 PIMPL 격리하여 통합하되 스레드 과잉 생성(Oversubscription)을 막기 위해 `JPH::JobSystemWithBarrier`를 `plana::core::JobSystem` 어댑터로 단일화합니다. `WorldPosition64` 및 멀티플레이 전용 서버(전역 동시 시뮬레이션)와의 일관성을 위해 **`JPH_DOUBLE_PRECISION`**을 기본 채택하고, 노면 `SurfaceType` 재질 테이블(`physics_surfaces.json`), 순수 4륜 서스펜션/구동계/타이어 마찰 물리 제약(`JPH::VehicleConstraint` + `vehicle_tuning.json`), 순수 3인칭 보행 캐릭터 컨트롤러(`JPH::CharacterVirtual` + `ExternalControl` 외부 제어 훅 + `character_tuning.json`), 그리고 11-림브 휴머노이드 물리 래그돌(`JPH::Ragdoll` + `JPH::GroupFilterTable` + `PhysicsLayer::{Ragdoll, Hitbox}` + `humanoid_ragdoll.ragdoll.json` 요청 기반 전환·안착·기상 복귀)을 선언적 `Tuning` JSON + `Hot Reload` 계층으로 제공합니다. 차량 승하차 상태 머신, 고속 충돌 시 래그돌 전환 판정(게임 시스템이 `RagdollComponent::TriggerRequested`를 세우면 엔진 `runtime.ragdoll_activation`이 전환만 수행), 좌석/하차 오프셋, 아케이드 주행 어시스트, 보행↔운전 입력/카메라 전환, 스티어링 휠 Hand IK 연결 같은 장르 특화 게임플레이 규칙은 엔진 코어에 두지 않고 `IGameModule`을 구현하는 게임(`games/*`)에 둡니다. 엔진은 차량 입력(`VehicleComponent`의 throttle/brake/steer)과 `HandIkComponent` 목표만 받습니다.
- **애니메이션 & 2차 물리 (`plana::anim`)** `[완료 M4~M6 · MMD IK·부여 본·강체→SpringBone·VMD 타임라인 재생 M8]`: GPU/RHI 및 Physics 비의존 CPU 전용 계층으로서 VRM 1.0 호환 55본 표준 휴머노이드 아바타(`.avatar.json`) 기반 이종 스켈레톤 리타게팅(`HumanoidRetargeter`), 2D BlendSpace 로코모션 및 선언적 `.animgraph.json` 그래프(`AnimationGraphStore`, 임의 상태명 재생용 `CustomState` + `OverrideClipPath`), 상·하체 Bone Mask 및 Additive 레이어 블렌딩, Root Motion 추출, 결정적 애니메이션 이벤트 훅(`AnimationNotifyEvent`), 본 소켓 부착(`SocketAttachmentComponent`), 해석적 Foot Placement / Look-At / 범용 양손 IK 솔버(기능별 컴포넌트 `FootPlacementComponent`·`LookAtIkComponent`·`HandIkComponent`), 상태 전환 관성화(`Animator.TransitionHalfLifeSec`, 0이면 즉시 전환: 새 상태를 바로 재생하고 직전 자세와의 관절별 차이를 임계 감쇠 스프링으로 없앰, `Inertialization.h`)와 로코모션 보정(기능별 컴포넌트 `FootLockComponent` 접지한 발의 발볼을 월드에 고정하고, 멈춘 뒤 벌어진 발은 한 발씩 모음·`LocomotionLeanComponent` 가속도와 오르막 쪽으로 상체 기울이기·`StrideWarpingComponent` 실제 속도에 맞춘 보폭·`LandingAbsorptionComponent` 떨어진 속도만큼 무릎으로 받는 착지·`CrouchPoseComponent` 어떤 걸음 위에서도 되는 앉기, 이어지는 틱이 읽는 상태는 `AnimationRuntime.Locomotion`, `LocomotionAdjustment.h`), 뒤로 돌기(프로필의 `turn_around`: 움직이다 반대 방향을 입력하면 짧게 줄인 모션 캡처 회전을 블렌드 공간 위에 재생, 캡슐 회전·속도는 그대로 두고 몸만 클립의 회전을 따라가며 클립에서 디딘 발을 고정, `TurnAround.h`), 모션 매칭(`.animgraph.json` 프로필의 `motion_matching`: 지면 상태에서 블렌드 공간 대신, 발·골반 속도와 1초 앞 궤적 특징으로 클립 프레임을 전수 탐색해 관성화로 이어 재생, 클립은 실제 이동을 담고 캡슐이 이동을 맡음, `variants`로 같은 클립을 빠르게·보폭 넓게 재생한 변형도 탐색, 클립 루트 경로는 걸음마다의 골반 흔들림을 걸러 사용, 선택 기능으로 `root_follow_half_life_sec` 루트 따라가기(보이는 몸이 클립 자체 이동으로 움직이고 캡슐 쪽으로 제한된 만큼만 당겨져 디딘 발이 끌리지 않음)·`predict_from_intent` 입력 방향 기준 궤적 예측(캐릭터 컨트롤러의 지면 이동 규칙 `Animator.LocalMoveLimits`를 1초 앞까지 그대로 돌림)·`gait_mismatch_cost` 걷기/달리기 구분(두 발이 동시에 뜨는 프레임을 달리기로 자동 표시), `MotionMatching.h`), 표정·모프 가중치 평가(`ExpressionComponent` + `MorphWeights`), 그리고 머리카락·의상·장신구 흔들림을 위한 결정적 **SpringBone 2차 물리 솔버**(M6: VRM `VRMC_springBone` 체인, 관성 클램프, 바람 외력, 구/캡슐 콜라이더 관통 해소, `.springbone.json` `Tuning` + `Hot Reload`, M8: MMD 조인트 한계에서 온 관절별 최대 흔들림 각도 원뿔, 애니메이션 자세로 일정 비율씩 끌어당기는 관절별 `PosePull`(KawaiiPhysics Stiffness 방식), 옆 가닥과 흔들림을 나눠 다리가 치마를 한 장으로 밀어내게 하는 `SideJointNames`(변환기 `--link-strands`), 기준 본(체인의 가장 가까운 비시뮬레이션 조상) 움직임 중 일부만 관성으로 넘기는 `anchor_inertia_scale`, 바인드 자세 겹침을 허용하는 콜라이더, 콜라이더에만 밀리는 고정 막대 체인, 먼저 풀린 체인의 자세를 따르는 콜라이더(외투-치마), 관통·각도 제한·각속도 품질 통계)를 워커별 제로 할당 스크래치 버퍼와 `JobSystem::ParallelFor`로 병렬 수행합니다. `RenderSync` 단계에서는 본 행렬 팔레트(파츠별 `SkeletalMesh` 엔티티가 `MasterPose`로 본체 팔레트를 Zero-Copy 공유하는 모듈형 캐릭터 포함)와 스파스 활성 모프 채널만 `RenderScene`으로 추출해 PBR/Toon·단일 타깃 반투명 패스(`HdrTransparentPbrPass`)·4-CSM 그림자·TAA 속도(`PreviousWeight`)·외곽선 패스에서 일관된 4-Weight GPU 스키닝 + Morph Target 평가 및 거리별 메시/애니메이션 LOD 스케일링을 수행합니다.
- **표준 휴머노이드** `[완료]`: 엔진의 사람 규격은 모델 하나가 아니라 뼈 규격입니다. 검사는 `[standard-humanoid]` 테스트(`tests/TestHumanoidAndVrmCooker.cpp`)가 합니다.
  - 뼈: VRM 1.0 휴머노이드 55본과 이름·부모·필수 15본이 같습니다(`HumanoidBoneId`). 쿠커가 VRM 0.x/1.0, PMX 변환 모델, Mixamo·UE·MPFB2·Rigify glTF의 뼈 이름을 이 규격으로 매핑해 `.avatar.json`에 씁니다. 치마·머리카락 같은 규격 밖 뼈는 각 모델의 SpringBone 설정이 맡습니다.
  - 좌표: 오른손 좌표계, `+Y` 위, `+Z` 정면, 발바닥 `Y = 0`, T-포즈 기준. 뼈의 로컬 축은 모델마다 달라도 됩니다. 리타깃이 T-포즈 기준 회전 차이와 골반 높이 비율로 옮깁니다. 발과 발가락의 T-포즈 기준은 바인드 포즈 그대로입니다(다리를 펴는 보정이 발을 기울이지 않음).
  - 표준 마네킹: 샘플 게임·영상·테스트에 보이는 사람은 하나, `ual_mannequin`(Quaternius Universal Animation Library 1의 마네킹, CC0)의 `mesh_0` + `skeleton` + `avatar`입니다. 키 1.75 m, 주황 몸통에 관절마다 보라색 띠가 있어 관절 각도와 꺾임이 영상·캡처에서 보입니다. UE 이름의 65본입니다. `scripts/build_ual_mannequin.py`가 원본(`downloads/ual/UAL1_Standard.glb`, gitignore된 저장소 루트 폴더)에서 애니메이션을 빼고 키를 맞춰 씁니다.
  - 표준 애니메이션 뼈대: 모든 휴머노이드 클립은 `mpfb2_human`(MPFB2 53본 뼈대, CC0)의 `skeleton` + `avatar`에 들어 있고, 마네킹은 이 클립을 휴머노이드 리타깃으로 재생합니다. `mpfb2_human`에는 메시가 없습니다(마네킹이 아님). `scripts/build_mpfb2_human.py`가 뼈대와 클립을 굽습니다. 메시가 필요 없는 애니메이션 테스트는 이 뼈대를 직접 씁니다.
  - 기본 클립: `anim_Idle`, `anim_WalkFwd`, `anim_RunFwd`, `anim_Jump`(그 밖에 빠른 걷기·전력 달리기·좌우 이동·뒤로 걷기·달리며 점프·운전 자세·손 흔들기·피격·구르기·기상, 뒤로 돌기 `TurnAround*`, 모션 매칭용 `MM_*`). 앞으로 걷기·빠른 걷기·달리기·전력 달리기는 `scripts/author_gait_clips.py`가 보행 수치(속도·보폭·관절 각도)로 만들고, 대기·뒤로 걷기·좌우 이동은 100STYLE Neutral, 뒤로 돌기는 Rushed·Angry 모션 캡처(CC BY 4.0), 점프(제자리 `Jump`, 달리며 뛰는 `JumpRun`)는 `scripts/author_jump_clips.py`의 핵심 자세, 운전 자세는 Quaternius Universal Animation Library(CC0), 모션 매칭용 `MM_O3DE_*`는 O3DE MotionMatching Gem 샘플 테이크(Apache-2.0 OR MIT, FBX를 `scripts/convert_o3de_fbx_to_bvh.py`가 Blender로 BVH로 바꿈)이고 나머지는 절차적 자세입니다. `scripts/retarget_humanoid_clips.py`가 원본(BVH·glTF, `downloads/`, gitignore된 저장소 루트 폴더)을 표준 애니메이션 뼈대의 휴머노이드 회전으로 옮겨 `content/models/mpfb2_human/clips/`에 쓰고(출처 목록 `scripts/humanoid_clip_sources.json`), 빌더가 같은 이름의 절차적 클립 대신 굽습니다. 걷기 루프는 왼발이 진행 방향으로 가장 나간 순간에서 시작해 블렌드 공간의 공통 위상이 맞습니다. 블렌드 가중치는 실제 속도를 프로필의 `blend_weight_half_life_sec`만큼 늦게 따라가 급가속에서도 자세가 튀지 않습니다. 출처 표기는 `content/models/mpfb2_human/LICENSE.txt`.
  - 이동 속도: 기본 걷기 1.6 m/s, 질주 4.0 m/s입니다(`character_tuning.json`). 앞으로 가는 클립은 0.9·1.6·2.7·4.0 m/s로 만들어 기본 속도에서는 배속 없이 그대로 재생되고, 사이 속도는 블렌드와 보폭 워핑(최대 1.5배)이 메웁니다.
  - 충돌 캡슐: `content/config/character_tuning.json`의 기본 프로필(반지름 0.35 m, 서 있을 때 반높이 0.55 m, 전체 1.8 m). 마네킹 키 이상, 머리 위 여유 0.15 m 이하로 유지합니다.
  - 턱 모서리: 캡슐의 둥근 바닥은 턱 모서리에 걸쳐도 Jolt가 지면으로 판정합니다. 캡슐 축이 모서리에서 `perch_radius_m`(0.1 m, Unreal의 perch radius와 같은 개념)보다 더 나가 있고 축 아래에 땅이 없으면 서 있지 않은 것으로 보고 미끄러져 내려옵니다. 턱 쪽으로 이동 입력을 넣고 있으면 그대로 올라탑니다.
- **캐릭터 자세 계산 순서** `[완료]`: 캐릭터 하나의 자세는 매 틱 아래 순서로 만들어집니다. 파일별 담당은 `engine/anim/src/AnimationEvaluation.h` 머리말에 있습니다(샘플링 `PoseSampling.cpp`, 기본 자세 `LocomotionPose.cpp`, 보정·IK `PoseAdjustment.cpp`, 순서 `PoseEvaluation.cpp`).
  1. 시계와 상태 전환 감지(`EvaluateAnimatorPose`): `LocomotionState`가 바뀌면 보이던 자세를 저장하고, 착지면 걸음 위상을 맞추고, 시작 클립을 고릅니다. 뒤로 돌기 시작·종료도 여기서 판단합니다(`UpdateTurnAround`).
  2. 기본 자세(`EvaluateAnimatedPose`): `SingleClip`이면 클립 하나, `AnimationGraph`면 프로필대로 모션 매칭(`SampleMotionMatchingPose`) 또는 블렌드 공간과 상태 클립(`SampleAnimationGraphPose`), 그 위에 뒤로 돌기 클립(`ApplyTurnAroundPose`).
  3. 루트 모션 추출(`ExtractRootMotion`), 반복하지 않는 상태 클립이 끝나면 `on_finish` 상태로 전환.
  4. 상태 전환 관성화(`BlendStateTransition`, `Animator.TransitionHalfLifeSec`).
  5. 상체 레이어(`ApplyUpperBodyLayer`), MMD 부여 본·IK(`SolveMmdRig`, PMX 모델만).
  6. 이동 보정(`ApplyLocomotionAdjustments`): 상체 기울이기 → 지면 추적 → 골반 높이 → 앉기 → 착지 흡수 → 보폭 맞추기 → 발 IK → 발 고정. 각 단계는 `LocomotionAdjustment.h`의 기능별 컴포넌트가 켜져 있을 때만 돕니다.
  7. 시선 IK와 손 IK(`ApplyLookAtAndHandIk`).
  8. SpringBone 흔들림(`StepItemSpringBones`), 모프·표정(`EvaluateMorphsAndExpressions`).
- **애니메이션에서 X를 바꾸려면** `[완료]`:
  - 이동 속도·캡슐: `content/config/character_tuning.json` (`ground_turn_friction_per_sec`: 방향을 바꿀 때 속도를 유지한 채 속도 벡터만 입력 쪽으로 돌림(몸이 도는 속도보다 빠르지 않게, 약 100°까지, 반대 방향은 감속 후 재가속), 0이면 꺼짐. `face_before_accelerating`: 몸이 입력 쪽을 향한 만큼만 가속해 뒤쪽으로 출발할 때 먼저 몸을 돌림. 같은 방향으로 느려질 때와 멈출 때는 감속값을 씀. 지면 이동 규칙은 `core::StepGroundVelocity` 하나로, 캐릭터 컨트롤러와 모션 매칭 궤적 예측이 같이 씀). 블렌드 공간 클립·상태·모션 매칭 설정: `content/config/humanoid_locomotion.animgraph.json`.
  - 새 상태 추가: 그래프 프로필 `states`에 이름을 넣고 `Animator.LocomotionState = CustomState`, `CustomStateName`으로 재생합니다. 코드 수정은 필요 없습니다.
  - 기울이기·앉기·착지·보폭·발 고정 수치: 각 컴포넌트 필드(`LocomotionAdjustment.h`), 계산은 `engine/anim/src/LocomotionAdjustment.cpp`.
  - 전환 부드러움: `Animator.TransitionHalfLifeSec`(0이면 즉시), 계산은 `engine/anim/src/Inertialization.cpp`.
  - 모션 매칭 피처 가중치: 위 그래프 프로필. 마지막 탐색에서 재생 중이던 클립과 가장 나은 다른 프레임의 비용을 피처 묶음별(발 위치, 발 속도, 엉덩이 속도, 궤적 위치, 궤적 방향, 걸음새 불일치)로 나눈 값이 `inspect`(`target: "anim"`)의 `motion_matching.last_search`와 DevTools Inspector의 "Motion matching search"에 나옵니다. 어느 피처가 점프를 정했는지 보고 가중치를 고칩니다.
  - 발소리 등 이벤트: 프로필 `locomotion_notifies`. 블렌드 공간은 걸음 위상(`phase`)에서, 모션 매칭은 `foot`(`left`/`right`)으로 표시한 발이 디딜 때 보냅니다. 게임은 `AnimationSystem::DrainNotifyEvents`로 받습니다.
- **오디오 (`plana::audio`)** `[완료 M8: 백엔드·오프라인 믹싱·오디오 클럭·.paudio·장치 출력 / 예정: 공간 음향·사운드 큐·립싱크 M14]`:
  - **오디오 클럭 (M8)**: `AudioEngine`(`engine/audio`)은 `noDevice` `ma_engine`으로 만들고 리소스 매니저(`MA_NO_RESOURCE_MANAGER`)와 디코딩 스레드 없이 호출자 스레드에서만 믹싱합니다. `plana::runtime`의 `audio.update` 시스템(Input 단계 첫 번째)이 매 틱 `EffectiveSimDeltaSec × 48000` 프레임(60Hz면 정확히 800)을 믹싱하고 `world::AudioClock` 리소스(`engine/world/include/plana/world/AudioClock.h`)를 같은 프레임 수만큼 진행시키므로, 클럭과 만들어진 소리가 구조적으로 어긋나지 않습니다. 일시정지 틱은 0프레임, F10 스텝은 한 틱만큼입니다. `PLANA_HEADLESS_ONLY` 빌드는 장치 백엔드를 컴파일하지 않습니다(`MA_NO_DEVICE_IO`).
  - **실시간 출력과 페이싱 (M8)**: 사운드 카드는 믹서를 직접 당기지 않고 듣기만 합니다. Window 모드는 `AudioEngine::StartDevice`로 기본 장치를 열고 출력 링(SPSC, 기본 9600프레임)을 켜며 목표 지연(2400프레임 = 50ms)만큼 무음을 미리 채웁니다. 이후 `ReadFrames`가 믹싱한 모든 프레임이 링에도 들어가고, 장치 콜백(`PullOutputFrames`)이 장치 속도로 꺼냅니다(모자라면 무음 + 언더런 집계, 넘치면 최신 프레임 버림 + 오버플로 집계). 런타임은 측정한 프레임 시간에 `audio::ComputeAudioPaceScale(링 수위)`(`AudioPacer.h`, 비례 제어 ±2%)를 곱해 고정 스텝퍼에 넘기므로, 틱 클럭이 OS 시계가 아니라 장치 시계를 따라갑니다. 틱 클럭 − 장치 재생 위치 = 링 수위이고, CI는 가짜 장치 시계로 4분 재생에서 초당 평균 수위가 목표 ±1틱(800프레임) 안에 머무는지 검사합니다. 수직동기화를 켠 창에서는 그 결과를 `core::FramePacer`에 한 번 더 통과시킵니다. 프레임 루프가 수직동기화 때문에 6ms/27ms처럼 몰아서 막혀도 화면은 프레임마다 한 번씩 갱신되므로, 측정 시간을 그대로 쓰면 틱이 0개·2개로 번갈아 돌아 같은 포즈가 두 번 보입니다. 페이서는 주사율에 맞춰 프레임마다 같은 수의 틱을 넘기고 실제 시간과의 차이는 틱 단위로 드물게 보정합니다(이때 링 수위는 목표 ±1틱 안에서 그대로 둡니다). Headless와 결정적 시계는 이 경로를 쓰지 않습니다.
  - **`.paudio` (M8)**: `tools/cooker`가 WAV·FLAC·MP3(miniaudio 디코더)와 OGG(`stb_vorbis`)를 48kHz로 바꿔 `libopus`로 20ms Raw Opus 패킷을 만들고 SeekTable(1초 간격)과 함께 `AssetKind::Audio` 컨테이너로 씁니다(형식은 `AssetFormat.h`의 `AudioSeekEntryBinaryDescription` 주석). 런타임은 자체 `ma_data_source`(`engine/audio/src/PaudioSource.cpp`)로 믹싱 스레드에서 동기 디코딩하고, 탐색은 Opus 디코더 리셋 + 목표 80ms 앞부터 디코딩 후 버림이라 같은 시각으로의 탐색은 이전 위치와 무관하게 같은 샘플을 냅니다. M8은 파일 전체를 메모리에 올리며, Preload Head 기반 부분 스트리밍은 큰 맵 음원이 생길 때 붙입니다.
  - **백엔드 & DSP 확장**: `miniaudio`(MIT-0)를 `.cpp` 내부로 PIMPL 격리해 플랫폼 I/O·리샘플링·`ma_node_graph` 믹싱 버스를 처리하며, 커스텀 DSP 노드 경계를 통해 추후 `Steam Audio`(Apache 2.0) 같은 고급 HRTF/어쿠스틱 플러그인을 선택 결합할 수 있게 합니다.
  - **Audio Extraction 격리 (`AudioSync`)**: `plana::render`와 동일하게 `plana::audio`는 `plana::world`·`plana::physics`를 직접 참조하지 않고, `plana::runtime`이 매 틱 `WorldPosition64` → Listener-Relative `float32` 좌표·속도, 활성 이미터, 물리 충돌/슬립 파라미터, 시분할 차폐 레이캐스트 결과를 읽기 전용 스냅샷(`AudioFrame`)으로 추출해 전달합니다.
  - **오픈월드 사운드, 보이스 립싱크 & Headless 검증**: 논리/물리 보이스 분리 가상화(가상 재생 커서 유지), 선언적 `.soundcue.json` `Tuning` + `Hot Reload`(차량 다중 RPM 레이어·타이어 슬립 RTPC·충돌 쿨다운·발소리), 보이스 스트림 엔벨로프/대역 분석 기반 휴머노이드 구형 모프(`A/I/U/E/O` `MorphWeights`) 실시간 립싱크 드라이버, Resident(`PCM16`/`ADPCM`) + Streaming(Raw `Opus` 패킷·`SeekTable`·Preload Head) 이중 로드, `PLANA_HEADLESS_ONLY`/CI용 Null Offline 결정적 믹싱 및 `Inspect()` JSON/PCM 이상 검출을 지원합니다.
- **런타임 게임 UI (`plana::ui`)** `[예정 M14]`:
  - **선언적 HTML/CSS 백엔드 (`RmlUi`)**: `RmlUi`(MIT, `vcpkg`)를 `.cpp` 내부로 PIMPL 격리해 `.rml`/`.rcss` 선언적 게임 HUD·메뉴, `FreeType` 기반 다국어 폰트, 내장 C++ Data Binding(MVVM), 게임패드 공간 포커스(`nav-*`) 및 무중단 `Hot Reload`를 제공합니다(`Dear ImGui`는 개발자용 `plana::devtools` 전용으로 분리 유지).
  - **UI Extraction 격리 (`UiSync`)**: `plana::ui`는 `plana::world`·`plana::render`를 직접 참조하지 않고 `InputFrame`과 바인딩 데이터만 소비해 2D `UiDrawList`(버텍스·인덱스·시저·텍스처 핸들) 읽기 전용 스냅샷을 생성하며, `RenderGraph`의 최종 `UiOverlayPass`에서 Vulkan 1.3 + Bindless로 합성합니다(미니맵 등 오프스크린 RenderTarget 바인딩 지원).
  - **AI-First & Headless 검증**: DOM 트리와 활성 위젯 상태를 `Inspect()` JSON으로 노출해 AI 에이전트가 HUD 수치/가시성을 자동 어설션하고, `PLANA_HEADLESS_ONLY`/CI에서 HUD 포함 오프스크린 Golden Diff를 검증합니다.
- **AI & 군중 (`plana::ai`)** `[예정: 정적 NavMesh·시야 감지·선언적 행동(적 NPC) M13 / 타일 스트리밍 NavMesh M17 / 교통·군중 M18]`: 정적 NavMesh와 장르 중립 선언적 행동(`.behavior.json`)으로 시작해 타일 기반 스트리밍 NavMesh, 차량 교통 그래프(Road Spline Graph), LOD 기반 군중 시뮬레이션(근거리 상세 AI + 원거리 통계적/간소화 시뮬레이션).

### 3.5 `plana::gameplay`, `plana::runtime` & `plana::net` (게임 모듈 분리 · 프레임 조율 · 멀티플레이)
- **게임플레이 프레임워크 분리 & 2단 반복(Iteration) 전략 (`plana::gameplay` ↔ `games/`)**:
  - **정적 링크(`STATIC`) 기반 엔진/게임 분리** `[부분: IGameModule 경계 M4 완료 · Stage 2 샘플 게임 2종 진행 중 / 이벤트·트리거 버스·상태 머신 M13 · Stage 3·4 게임 · --server M20 예정]`: `engine/*` 모듈들은 `DLLEXPORT` 매크로 오염이나 싱글턴/타입 ID 복제(ABI 충돌) 문제를 원천 차단하고 C++ ECS 인라인 성능을 극대화하기 위해 정적 라이브러리로 유지합니다. `engine/gameplay`(`plana::gameplay`)는 장르 불문 공통 프레임워크(이벤트·트리거 버스, 상태 머신, **`IGameModule` 인터페이스**)만 담고, 개별 게임(`games/<타이틀>/` 또는 `games/mini_city/`)이 엔진을 단방향 참조(`games/* → engine/*`)하여 `IGameModule`을 `Runtime`에 주입합니다(`cli_lib`·`devtools_lib`와 결합해 게임 바이너리에서 `--window / --devtools / --headless / --server` 단일 구동).
  - **게임 프로젝트 디스크립터 (`plana_project.json`, 단일 진실 공급원)** `[완료]`: `games/<이름>/` 디렉터리마다(검증용 데모와 실제 타이틀 모두 여기에 두며 둘을 구분하지 않음) `plana_project.json`(이름·표시 이름·실행 파일·`game_module`(= `IGameModule::GetName()`)·모듈 타깃/헤더/클래스·기본 씬)을 두며, 게임 실행 파일은 이 파일 하나에서 파생됩니다. 최상위 CMake의 `plana_add_game_projects()`가 디스크립터가 있는 디렉터리를 자동 발견하고, 각 프로젝트의 `plana_add_game_project()`([cmake/PlanaGameProject.cmake](../cmake/PlanaGameProject.cmake))가 ① 공용 템플릿에서 `main()`을 생성해 `plana::cli::RunGameCli`(인자 없이 실행하면 창 모드 + 기본 씬)로 실행 파일을 만들고 ② 콘텐츠 계층 모듈 DAG 검사에 자동 등록하며 ③ 빌드 레지스트리 `<bin>/projects.json`을 생성합니다. `scripts/launcher.ps1`(`[1] 씬 열기`가 `required_game_module` 씬을 해당 실행 파일로 라우팅, `-Action game:<이름>`)과 AI 에이전트는 이 디스크립터/레지스트리만 읽어 게임을 나열·실행하므로 새 게임 추가 시 엔진·런처 파일을 수정하지 않습니다. 범용 러너 `plana.exe`는 의도적으로 게임 모듈을 링크하지 않으며(엔진 전용 뷰어·헤드리스·MCP 호스트), 모든 게임을 한 바이너리에 링크하거나 게임 DLL을 동적 로드하는 방식은 단방향 의존·정적 링크 원칙에 어긋나 채택하지 않습니다(O3DE의 프로젝트별 GameLauncher 모델과 동일한 구조).
  - **씬의 게임 모듈 요구 표시 (`required_game_module`)** `[완료]`: 상호작용이 특정 게임 규칙에 의존하는 씬은 헤더에 `"required_game_module": "<IGameModule::GetName()>"`을 선언합니다. `world`는 문자열만 보관하고(엔진은 게임을 모름), `Runtime`이 씬 로드·Hot Reload 시 부착된 모듈과 비교해 불일치하면 경고 로그·`Inspect()`의 `game_module.scene_mismatch`·DevTools 메뉴 바 경고로 알리며, 런처의 씬 선택 메뉴는 해당 모듈을 제공하는 프로젝트 실행 파일로 자동 라우팅합니다. 어느 씬이 이 헤더를 선언하고 어디에 두는지는 6절 `game-projects` "소유 방향"을 따릅니다.
  - **DevTools 씬 핸드오프 (프로젝트 경계 전환)** `[완료]`: 정적 링크 구조상 실행 중에 다른 프로젝트의 게임 모듈을 불러올 수 없으므로, DevTools의 Load Scene에서 현재 실행 파일에 없는 `required_game_module`을 요구하는 씬을 고르면 확인 창을 띄운 뒤 `<bin>/projects.json`에서 그 모듈을 제공하는 실행 파일을 찾아 같은 세션 설정(`--content-root`·`--agent-port`·`--instance` 등)으로 다시 엽니다(DCC 도구의 프로젝트 전환과 같은 방식). DevTools는 실행 요청만 기록하고 종료를 요청하며, 실행 파일 진입점(`plana::cli::RunCli` / `RunStandaloneDevTools`)이 IPC 포트·창·GPU를 모두 해제한 뒤 `platform::LaunchDetachedProcess`로 후속 프로세스를 띄웁니다(표준 입출력 상속으로 런처 로그 유지, 런처는 부모 PID로 후속 프로세스를 추적). 같은 프로젝트의 씬(한 게임의 여러 레벨)은 항상 제자리에서 로드되어 재실행이 없고, 핸드오프는 DevTools 전용입니다(게임 플레이 중 레벨 전환·에이전트 `scene.load` RPC는 프로세스를 바꾸지 않고 불일치 시 경고만 함).
  - **무중단 `Hot Reload` + 스냅샷 고속 재시작(Fast Restart)** `[부분: 씬·Tuning JSON·에셋 매니페스트 Hot Reload M2~M6 · Slang 셰이더 Hot Reload M7 완료 / Fast Restart·IGameModule 상태 훅 M13 · UI Hot Reload M14 예정]`: 일상 작업의 대부분을 차지하는 밸런스 수치(`Tuning`)·씬 배치·머티리얼(선언적 JSON)과 셰이더(Slang)·UI(`.rml`/`.rcss`) 변경은 프로세스 재시작 없이 실시간 `Hot Reload`로 즉시 반영하고, C++ 게임 로직 자체를 수정한 경우에는 불안정한 자체 DLL 언로더 대신 **Ninja 증분 빌드 + 실행 중 월드 자동 저장·복원(Fast Restart)**으로 플레이 현장을 이어갑니다(추후 필요 시 정적 링크 호환 오브젝트 패처 연동 가능). Fast Restart는 기획자가 플레이 중 없는 기능을 AI에게 구현시키고 재빌드 후 멈춘 자리에서 이어 플레이하는 용도이며, 재빌드로 컴포넌트 구조가 바뀔 수 있으므로 바이너리 틱 스냅샷이 아니라 리플렉션 이름 기준 JSON으로 실행 중 월드 전체(실행 중 스폰된 엔티티, 위치·속도, 게임 모듈 `SaveState()`, 카메라, M12 미저장 변경 세트)를 저장하고, 추가된 필드는 기본값·사라지거나 이름·타입이 바뀐 필드는 복원하지 않고 목록으로 보고합니다. 런타임 전용 컴포넌트와 서브시스템 캐시는 다시 만들며 결정성 대상이 아닙니다. 재빌드 없이 씬을 처음 상태로 되돌리는 **씬 재시작**은 M13 틱 스냅샷의 0틱 복원으로 별개입니다([ROADMAP.md](ROADMAP.md) M13). 셰이더 `Hot Reload`는 렌더러의 셰이더·파이프라인을 이름 붙은 레시피 표(`PipelineRegistry`)로 만들어 두고, 감시 중인 `.slang` 하나라도 바뀌면 전체를 다시 컴파일해 모두 성공했을 때만 일괄 교체합니다(이전 핸들은 지연 삭제 큐로, 실패 시 기존 유지 + 렌더러 `Inspect()`의 `shader_hot_reload`에 진단 기록). 창 모드는 기본 켜짐, Headless는 매 폴링마다 감시 파일을 해시하므로 기본 꺼짐(`RuntimeConfig::EnableShaderHotReload`)입니다. Fast Restart와 타이틀 세이브/로드는 게임 모듈 상태에 `IGameModule::SaveState()` / `LoadState()` JSON 훅(타이틀 상태 + 현재 씬 ID)을 공유하며, 물리·애니메이션 등 런타임 상태까지 포함한 범용 델타 세이브/로드·스키마 버전 관리는 M18에서 확장합니다.
- **런타임 조율 계층 (`plana::runtime`)** `[부분: Headless/Window 모드·8단계 루프 완료 / 리슨 서버·Client 모드 M19 / Server 모드 M20 예정]`:
  - 모든 서브시스템의 초기화·프레임 루프·종료 순서를 소유하는 단일 Composition Root입니다.
  - 시뮬레이션·런타임 서브시스템은 **전역 싱글턴 없이 인스턴스가 소유**합니다(대상과 예외 목록은 AGENTS.md 규칙 `no-singletons`). 네트워크/에이전트 포트와 로그 인스턴스 태그는 `RuntimeConfig`로 주입하여 단일 PC 내 단일·다중 프로세스 멀티플레이 디버깅을 지원합니다.
  - `CLI`, `DevTools`, `Agent`, 게임 클라이언트, 멀티플레이 전용 서버(Dedicated Server)가 모두 동일한 `Runtime`을 설정(`RuntimeConfig`: Headless / Window / Server / Client)만 바꿔 구동합니다.
  - Headless 시각 검증 시에는 오프스크린 Vulkan(또는 Lavapipe)을 활성화하고, 순수 전용 서버 구동 시에는 `RuntimeConfig`에서 렌더링·오디오·UI 서브시스템 초기화를 생략(시뮬레이션 전용 모드)하여 GPU 드라이버 없는 경량 서버 환경에서도 실행되게 합니다.
- **카메라 리그 (`plana::gameplay` `CameraRigSystem`)** `[완료]`: 장르 중립 리그 두 개가 같은 `camera_tuning` 프로필을 씁니다. `ThirdPersonCamera`는 `Target`(선택 `Focus`)을 따라가는 스프링암으로 구 스윕으로 벽에 막히면 당겨지고 프로필 사이를 보간합니다. `FirstPersonCamera`는 `Target` 캐릭터의 눈 높이(`EyeOffsetM`)에 붙어 룩 입력으로 회전하고(피치 제한·감도·FOV는 프로필), 캐릭터의 `ReferenceYawRad`를 카메라 방향에 맞춰 이동이 시선 기준이 되게 합니다. 리그의 `LockMouse`가 켜져 있으면 창 모드에서 화면 클릭으로 마우스를 잠그고(그 클릭은 게임에 가지 않음, `Platform::SetMouseLocked`), 다른 창으로 전환하거나 최소화하면 풀립니다. `Esc`로는 풀지 않습니다(사용자 결정). 잠기지 않은 리그는 오른쪽 버튼 드래그로 봅니다.
- **멀티플레이 & 네트워킹 (`plana::net`)** `[예정 M19, 아래 3대 원칙은 지금부터 지킴]`:
  - **서버 권위(Server-Authoritative) + 클라이언트 예측/보간** 구조를 기본으로 하며, Headless `plana::runtime`이 곧 전용 서버 역할을 수행합니다. M19에서 실제 UDP 소켓과 단일 PC 디버깅·자동 테스트용 인메모리 가상 소켓(지연·패킷 손실 주입)을 동일한 `INetTransport` 인터페이스로 분리합니다.
  - **동기화 방식**: 목표는 많은 NPC와 플레이어가 함께 돌아다니는 오픈월드(GTA류)이므로, 모든 클라이언트가 같은 입력으로 같은 결과를 내야 하는 락스텝 대신 서버가 상태를 정하고 클라이언트에 복제하는 상태 동기화를 씁니다. 그래서 플랫폼 간 결정적 물리는 요구하지 않습니다(같은 빌드·같은 플랫폼 결정성은 리플레이·테스트용으로 계속 유지). 관심 영역(AOI) 선별 복제, 예측·보간 등 넷코드 자체는 M19에서 정합니다.
  - **지금부터 지키는 3대 원칙** (나중에 고치면 비싼 것만 고름. 넷코드가 없어도 저장·프리팹·리와인드·리플레이에 똑같이 필요):
    1. **게임 상태는 고정 틱에서만 바뀌고, 렌더링은 읽기만 합니다**: 시뮬레이션 상태(게임플레이·물리·네트워크가 읽는 모든 것) 변경은 `SystemScheduler`의 고정 틱 시스템에서만 하고(AGENTS.md 규칙 `scheduled-systems`), `RenderSync`는 월드를 읽어 `RenderScene`을 만드는 읽기 전용 추출입니다. 프레임마다 도는 예외는 화면 쪽 상태뿐입니다(자유 카메라, 카메라 초점, 틱이 없는 프레임의 포즈 갱신). 아무것도 되읽지 않는 화면 표시 전용 캐시(파티클)도 렌더 프레임마다 게임 시간으로 진행할 수 있습니다. 이런 캐시는 월드 컴포넌트를 바꾸지 않고(텔레메트리 필드는 고정 틱에서 씀), 잃어도 게임 결과가 바뀌지 않으며, 복제하지 않습니다. 시스템 밖에서 월드를 바꾸는 경로는 에이전트 명령(3.6)과 DevTools 조정뿐이며, 둘 다 틱 사이 프레임 경계에서 메인 스레드로 적용되는 저작 변경입니다(게임 규칙이 아니므로 게임 코드가 따라 할 패턴이 아니고, 네트워크로 복제하지 않습니다). 게임 코드(`games/*`)는 시계·스레드·파일·프로세스·환경 변수·시드 없는 난수(`<chrono>`, `<random>`, `rand()`, `time()`, `getenv()`, `<fstream>`, `core::Timer` 등)와 변경 가능한 전역·`static` 변수를 쓸 수 없습니다. 헤더는 `cmake/CheckArchitecture.cmake`가, 호출·생성한 함수와 타입, 전역 상태는 clang-tidy 사용자 정의 검사(`custom-game-nondeterministic-call`, `custom-game-global-state`)가 구문 트리 기준으로 막으므로 `using namespace std`나 별칭으로 피할 수 없습니다. 시간은 `GameStepInfo`, 난수는 상태를 들고 다니지 않는 `gameplay::MakeTickRandom`(월드 시드·틱·엔티티 Uuid·용도 salt로 결정), 상태는 컴포넌트와 `Tuning`에 둡니다. `GameModuleContext`도 파일 시스템을 주지 않고, 입력 맵은 컨텍스트 등록·전환만 되는 `GameInputContexts`로, 물리는 질의·힘·속도·캐릭터 순간이동·접촉 읽기(트리거 콜라이더(`IsTrigger`)는 밀어내지 않고 `IsTriggerOverlap` 접촉만 알림)와 읽기 전용 튜닝만 되는 `GamePhysics`로 줍니다(스텝·동기화·리셋·종료는 엔진 몫이라 게임 코드에서 컴파일되지 않음). 현재 한계: `Runtime`이 틱 사이 보간 비율(`InterpolationAlpha`)을 계산하지만 렌더링은 아직 쓰지 않고 마지막 틱 상태를 그립니다.
    2. **엔티티는 안정 ID(`Uuid`)로 가리킵니다**: `EntityId`는 한 프로세스 안에서만 유효한 슬롯 번호이므로 파일·스냅샷·에이전트 응답 밖으로 오래 보관하거나 다른 프로세스에 보내지 않습니다. 저장·씬·프리팹·부모 참조(`ParentUuid`)는 엔티티 `Uuid`를 쓰고(`World::FindEntityByUuid`), 네트워크 복제용 `core::NetId`는 타입만 있고 M19에서 `Uuid`와 매핑합니다.
       - **한 `Uuid`는 한 엔티티**: `World::CreateEntityWithUuid`는 0이거나 이미 살아 있는 `Uuid`면 무효 `EntityId`를 돌려주고 아무것도 바꾸지 않습니다(기존 엔티티를 돌려주지 않음).
       - **만든 곳마다 규칙 하나**: 편집으로 만든 엔티티(에이전트 `entity.spawn`에 `uuid`가 없을 때, DevTools)는 OS 난수 `Uuid::NewRandom()`이라 다른 세션·파일과 섞여도 겹치지 않습니다. 게임이 실행 중 만든 엔티티(`World::CreateEntity`)는 `Uuid::FromSeed(시드 ^ 네임스페이스, 카운터)` 수열이라 같은 시드면 같은 `Uuid`가 나옵니다. 프리팹 인스턴스 안 엔티티는 `Hash(인스턴스 루트 Uuid, 로컬 Uuid)`(M12, ROADMAP 확정)입니다.
       - **수열 상태**: 카운터(`World::GetUuidCounter`)는 시뮬레이션 상태라 틱 스냅샷·세이브가 엔티티와 함께 되돌려야 되감은 뒤 같은 `Uuid`가 나옵니다. 네임스페이스(`World::SetUuidNamespace`)는 0 = 권위 월드(싱글플레이·서버), 클라이언트가 예측으로 직접 만드는 엔티티는 피어 번호를 씁니다. 복제된 엔티티는 서버가 준 `Uuid`를 그대로 씁니다.
    3. **플레이어 입력은 명령으로 받습니다**: 게임플레이는 OS 이벤트나 키를 직접 읽지 않고, 틱마다 고정된 입력 스냅샷 `InputFrame`을 `InputActionMap`으로 풀어 낸 이름 있는 액션·축(`"throttle"`, `"handbrake"` 등)만 읽어 그 틱의 시스템에서 상태를 바꿉니다. 싱글플레이·리플레이·AI 에이전트·네트워크 클라이언트 입력이 모두 이 경로를 탑니다. 게임 모듈이 매 틱 받는 `GameStepInfo`에는 풀린 액션(`ResolvedInput`)만 있고 원본 `InputFrame`은 없으므로, 게임 코드는 물리 키를 읽을 통로가 없습니다. 물리 키 직접 읽기는 엔진의 디버그·도구 입력(자유 카메라 등)에만 둡니다. 마우스 커서 위치·휠처럼 아직 액션에 없는 입력이 필요해지면 `ResolvedInputActions`에 추가합니다. 바인딩은 한 층입니다: `content/config/input_bindings.json`의 컨텍스트마다 `actions`(액션 이름 → `KeyCode` 이름 배열, 키보드·마우스·게임패드 버튼 모두 `KeyCode`), `axes`(`positive_keys`/`negative_keys`와 아날로그 채널), `move`(`forward`/`backward`/`left`/`right` 키 배열, 왼쪽 스틱·`MoveAxis`는 항상 포함), `camera_look`(false면 시점 입력 없음)을 적습니다. UI 오버레이가 켜지면 `Ui` 컨텍스트만 평가합니다.

### 3.6 `plana::agent` & `plana::cli` (AI-First 제어 계층)
- **명령/쿼리 프로토콜** `[완료 M2]`: `plana::runtime`에 단방향 연결(`Agent -> Runtime`)되는 JSON-RPC 2.0 기반 구조화 명령 세트 — 핵심 7종(`world.query`, `subsystem.inspect`[전역 집계 및 선택적 `uuid` 또는 고유한 `name` 지정 시 엔티티별 물리·애니메이션 Tier-3 런타임 상세 조회 포함], `entity.spawn`, `entity.patch`, `sim.step`, `render.capture`, `perf.snapshot`) 및 씬·튜닝·디버그·수명 보조 명령(`scene.load`, `scene.save`, `scene.reload`, `scene.clear`, `tuning.get`, `tuning.patch`, `debug.draw`, `engine.quit`, `engine.rebuild_restart`, 로그 읽기 `log.read`, 재생 속도 `sim.set_speed`), 재질 룩 명령(`material.get`, `material.patch`, `material.reset`), 캡처 재현 명령(`capture.read`, `capture.restore`, 아래 캡처 메타데이터), 입력 리플레이 명령(`replay.save`, `replay.play`, `replay.status`, `replay.stop`, 아래 입력 리플레이)과 M8 타임라인 명령(`timeline.play`, `timeline.pause`, `timeline.seek`, `timeline.inspect`)을 지원합니다. 모든 변경 RPC(`entity.spawn`, `entity.patch`, `sim.step` 등)는 전체 파라미터 타입·범위를 선검증한 뒤 트랜잭션으로 실행해 부분 상태 변이를 차단하며, 도구마다 종류가 있어 설명 끝에 붙습니다(`AgentToolKind`): **query**(읽기만, `log.read`·`replay.status` 포함), **edit**(`entity.spawn`·`entity.patch`, 월드를 바꾸고 바꾼 필드만 `scene.save` 변경 세트에 기록), **control**(`sim.step`·`sim.set_speed`·`timeline.*`·`tuning.patch`·`material.patch`·`material.reset`·`debug.draw`·`scene.*`·`render.capture`·`capture.restore`·`replay.save`·`replay.play`·`replay.stop`·`engine.quit`, 실행 중인 엔진을 움직이며 씬 변경으로 저장되지 않음). AI가 게임을 다시 시작하거나 끝낼 때는 두 명령만 씁니다: `scene.reload`는 불러온 씬 파일을 디스크에서 다시 읽어 처음 상태로 되돌리고(저장 안 한 `entity.spawn`·`entity.patch` 변경은 버리며 버린 엔티티 수를 돌려줌, 실행 중 `tuning.patch` 값은 유지, `scene.clear` 뒤처럼 불러온 파일이 없으면 실패), `engine.quit`은 엔진 프로세스를 끝냅니다(창이 닫히고 이후 호출은 모두 실패). C++ 재빌드 후 같은 상태에서 이어 하는 Fast Restart와 M13 틱 0 "씬 재시작"은 별개 기능입니다. `entity.spawn`은 새로 만들기만 하고 이미 있는 uuid는 거부하므로 기존 엔티티 변경은 항상 `entity.patch`입니다. `tuning.patch`는 `{"domain", "patch", "profile"}`만 받습니다: `patch`에는 그 도메인의 필드만 적고(파일 형식의 `schema_version`·`profiles`는 받지 않음), 기본이 아닌 프로필은 `profile`로 고릅니다. 실행 중에만 반영되며 영구 반영은 Tuning JSON 파일 편집(Hot Reload)으로 합니다. `material.patch`도 같습니다: 쿠킹된 재질 값을 실행 중에만 덮어쓰고(다음 프레임 반영, `material.reset` 또는 종료 때까지), 키 이름은 `<model>.cook.json` 재질 규칙과 같으며(`plana/asset/MaterialRule.h`), 영구 반영은 응답의 `cook_json_rule`(`name` = glTF 재질 이름)을 그 `.cook.json`에 넣고 다시 쿠킹해서 합니다. 텍스처 키는 쿠킹이 필요해 실행 중에 바꿀 수 없습니다. 루프백 TCP IPC 포트는 고정값 하드코딩 없이 `RuntimeConfig`로 주입(`0` 지정 시 OS 유휴 포트 자동 할당)하고 백그라운드 수신 요청은 `Runtime` 메인 스레드의 프레임 시작 경계에서 결정적으로 일괄 실행합니다.
- **AI 직접 플레이 경로** `[완료 M12 선행]`: 에이전트가 `sim.step` 한 번으로 입력 → 진행 → 관찰을 닫습니다. `inputs[]`는 원시 입력(`move_axis`, `look_delta`, `keys`: `"KeyW"`·`"Space"`·`"GamepadSouth"` 같은 `KeyCode` 이름)과 함께 입력 액션 이름(`actions`, `axes`)을 받으며, `InputActionMap::ApplyActionToFrame`/`ApplyAxisToFrame`이 현재 컨텍스트 → `Default` → 나머지 컨텍스트 순으로 바인딩을 찾아 합성 `InputFrame`에 씁니다(`Evaluate()`는 그대로). `observe`(`entities`, `subsystems`, `game`, `input`, `capture`)는 진행 전에 형식을 검증하고 진행 뒤 결과를 같은 응답에 담습니다. 시뮬레이션이 일시정지된 동안(DevTools `F9`)에는 `sim.step`의 프레임마다 정상 속도로 고정 틱 하나씩 진행하며(DevTools `F10`과 같음), 응답의 `simulation_paused`로 상태를 알립니다. 재생 속도는 `sim.set_speed`(0.05~4배, DevTools `F7` 느리게·`F8` 빠르게, `Runtime::SetPlaySpeed`)로 바꿉니다: 1보다 작으면 틱마다 시뮬레이션 시간을 줄이고(슬로모, 틱 수는 그대로), 1보다 크면 한 프레임에 고정 틱을 더 돌립니다(빨리 감기, 틱 하나의 길이는 그대로). 정상 속도가 아닌 틱은 오디오 출력을 멈춥니다. `sim.step`의 프레임 수 의미를 지키려고 결정적 클럭(Headless·`sim.step`)에서는 빨리 감기를 적용하지 않고 슬로모만 적용합니다. 게임 규칙 상태는 `IGameModule::Inspect(const GameModuleContext&)`가 돌려주며 `subsystem.inspect` `game`과 `Runtime::InspectGameModule()`로 노출됩니다. 모두 요청 시에만 실행되어 매 프레임 비용이 없습니다.
- **MCP 서버 어댑터** `[완료 M2]`: 외부 AI 코딩 에이전트가 별도 해킹 없이 표준 MCP 도구(`world_query`, `entity_spawn`, `tuning_get` 등 `[a-z0-9_]` 도구명 ↔ 점 표기 RPC 1:1 매핑; 종료 `engine_quit`도 다른 도구처럼 `tools/list`에 있고 원격 `--connect-port` 세션에서도 호출 가능하며, 설명에 "사용자가 요청할 때만"을 적어 둠)로 PlanaEngine을 직접 구동(`plana --mcp --render`)하거나 이미 실행 중인 윈도우/서버 인스턴스에 원격 브리지(`plana --mcp --connect-port <PORT>`)로 연결해 조작·검사할 수 있게 합니다.
- **파라미터 검사**: 모든 RPC 호출(MCP 포함)은 핸들러 전에 그 도구의 `InputSchema`로 검사합니다(`engine/agent/src/JsonSchemaCheck.cpp`). 스키마에 없는 키, 틀린 타입, 범위 밖 값은 경로와 허용 키를 적은 오류가 되고 조용히 무시되지 않습니다. `properties`가 있는 객체는 모두 닫힌 객체(`additionalProperties: false`)로 `tools/list`에 나갑니다. 핸들러가 새 파라미터를 읽으면 스키마에도 추가해야 호출이 통과합니다.
- **DevTools AI 채팅 (주 작업 방식)** `[완료: 채팅 창·에이전트 중립 연결(ACP)·MCP 자동 연결·승인 버튼·재빌드 후 재시작 / 멈춘 자리에서 이어 하기는 M13 Fast Restart]`: DevTools 창 모드를 열면 Diagnostics 옆에 도킹된 채팅 창이 바로 사용자의 로컬 AI 코딩 에이전트를 자식 프로세스로 띄워 연결하고(에이전트가 없거나 로그인이 안 되었거나 끝나면 창에 설치·로그인 안내와 Connect 버튼을 보이고 게임은 계속 돕니다. 헤드리스 실행과 테스트는 `DevToolsConfig::ConnectAiChatAtStart`를 끈 채로 둡니다) Agent Client Protocol(ACP: 줄 단위 JSON-RPC 2.0, `initialize` → `session/new`·`session/load` → `session/prompt`, 에이전트 쪽 `session/update`·`session/request_permission`)로 대화합니다. 특정 회사 CLI에 묶이지 않도록 기본 목록(`agent::GetBuiltinAiChatAgents`: Claude Code는 `claude-agent-acp`, Codex는 `codex-acp`, 각각 없으면 `npx -y`로 어댑터 실행, Gemini CLI는 `gemini --acp`)에 `<실행 파일 폴더>/ai_chat/agents.json`(`agent::LoadAiChatAgents`)으로 다른 ACP 에이전트를 더하거나 바꿉니다. 엔진은 LLM을 직접 호출하지 않고 API 키도 다루지 않습니다(각 에이전트의 사용자 로그인 사용, 에이전트가 `auth_required`를 돌려주면 에이전트 방식 로그인을 한 번 시도). 같은 엔진 인스턴스의 MCP 원격 브리지(`plana --mcp --connect-port`)를 ACP `mcpServers`의 stdio 서버 `plana`로 넘기므로, AI가 바꾸는 월드는 다른 에이전트와 같은 RPC·변경 세트 규칙을 따릅니다. 클라이언트는 파일·터미널 기능을 광고하지 않아 파일 수정과 명령 실행은 에이전트 자신의 도구로 합니다. 구현: `agent::AiChatSession`(ACP 클라이언트, 에이전트 메시지 줄을 대화 항목으로 바꿈, 엔진 상태 없이 테스트 가능, 프롬프트는 한 번에 하나씩 보내고 나머지는 대기열), `platform::ChildProcess`(파이프 자식 프로세스), DevTools `AiChatPanel`(창·에이전트와 세션 모드 선택, 채팅 전용 `AgentIpcServer`를 포트 0으로 엶, 고른 에이전트와 대화 ID는 같은 폴더 `session.json`). 에이전트 작업 폴더는 실행 파일 위쪽에서 `AGENTS.md`와 `CMakePresets.json`이 있는 저장소 루트입니다. 새 대화의 첫 메시지 앞에 `[Plana DevTools instructions]` 한 줄(엔진 MCP 사용, 짧은 답, 직접 빌드 금지, 재빌드 요청 방법)을, 모든 메시지 앞에 `[Plana DevTools]` 상태 한 줄을 붙이고, 이어 연 대화를 다시 보여 줄 때는 이 줄들을 숨깁니다(`agent::StripAiChatContextLines`). 묻지 않고 할 범위는 에이전트 세션 모드이며 파일 수정을 묻지 않는 모드(`AiChatAgentConfig::PreferredModeIds`)를 먼저 고릅니다. 그 밖에 에이전트가 묻는 동작은 채팅에 에이전트의 선택지 버튼으로 뜹니다. 재빌드 후 재시작은 `engine.rebuild_restart`(MCP `engine_rebuild_restart`, control)로 요청하며, 이 명령은 `Runtime::SetRebuildRestartAvailable`로 수행할 호스트(채팅 창)가 있을 때만 성공하고 요청만 남깁니다(`Runtime::TakeRebuildRestartRequest`). 채팅 창은 AI 응답이 끝나기를 기다려 `agent::WriteAiChatRestartPlan`으로 계획을 쓰고 `scripts/rebuild_and_restart.ps1`(Windows)·`scripts/rebuild_and_restart.sh`를 띄운 뒤 종료합니다. 다시 뜬 채팅은 같은 에이전트로 대화를 이어 열고(`session/load`, 없으면 `session/resume`, 둘 다 없으면 새 대화) 빌드 결과를 보냅니다. 세부 흐름과 완료 조건은 [ROADMAP.md](ROADMAP.md) M9 "Play-time Development"입니다.
- **플레이 중 고치기 도구** `[완료]`: AI 채팅이 게임을 고치는 동안 쓰는 보조 장치입니다.
  - **엔진 로그 읽기**: `core::LogHistory`가 로거 싱크로 최근 로그 2000줄을 순번과 함께 메모리에 둡니다(`Runtime::GetLogHistory`, 한 줄 최대 4000바이트, 경고 이상은 `파일:줄` 출처, 스케줄된 시스템 안에서 찍힌 줄은 시스템 이름 `system`과 시뮬레이션 틱 `tick`). AI는 `log.read`(MCP `log_read`, query: `after_sequence` 뒤의 `min_level` 이상 줄, 기본 경고, 최대 500줄, `contains`는 메시지·분류·시스템 이름으로 거르기)로 읽습니다. 채팅은 메시지마다 `[Plana DevTools]` 줄에 지난 메시지 뒤 새 오류·경고 수와 읽을 순번을 붙이고, 채팅 창 아래에 같은 수를 색으로 보여 줍니다.
  - **AI 답변 하나 되돌리기**: 채팅 창의 `Undo` 버튼이 마지막 AI 답변 하나가 한 일을 되돌립니다. 월드 쪽은 `agent::AgentUndoJournal`(`AgentDispatcher::SetUndoJournal`)이 답변 단위로 편집 직전 값을 기록합니다: `entity.spawn`(되돌리면 삭제)·`entity.patch`(명령이 지정한 필드·이름·태그·제거한 컴포넌트, `destroy`는 전체 직렬화 후 다시 만듦)·`tuning.patch`(도메인 스냅샷, `TuningDomainEntry::SnapshotFunction`)·재질 덮어쓰기(`Runtime::CaptureMaterialOverrides`/`RestoreMaterialOverrides`), 그리고 저장 안 한 씬 변경 세트를 답변 시작 때 상태로 돌립니다. 시뮬레이션 진행(`sim.step`, 타임라인, 물리로 움직인 것)은 편집이 아니라서 남깁니다. 답변 중 씬을 다시 불러왔으면(`scene.load`·`scene.reload`·`scene.clear`·씬을 여는 `capture.restore`) 엔티티 변경은 되돌릴 수 없다고 알립니다. 최근 20개 답변까지 기억합니다. 코드 쪽은 `agent::AiChatCodeCheckpoint`가 답변 시작 때 `git status`에 나온 파일을 복사해 두고 끝날 때 바뀐 파일을 찾아, 되돌리면 커밋 상태(`git restore`)·저장해 둔 복사본·삭제 중 맞는 것으로 돌려놓습니다. git이 무시하는 파일은 다루지 않고, 답변 뒤에 다시 바뀐 파일은 건드리지 않으며, 커밋을 만든 답변은 되돌리지 않습니다. 체크포인트는 `<실행 파일 폴더>/ai_chat/undo/checkpoints.json`에 남아 재빌드 후 재시작 뒤에도 되돌릴 수 있고, C++·CMake 파일을 되돌리면 재빌드 후 재시작하며 결과를 다음 메시지에 알립니다.
- **IPC 연결 인증 & 경로 제한** `[완료 M7]`: `AgentIpcServer`는 시작할 때마다 256비트 랜덤 토큰을 만들고 사용자 전용 폴더의 `<port>.token` 파일(`agent::GetDefaultAgentTokenDirectory`, `PLANA_AGENT_TOKEN_DIR`로 변경)에 씁니다. 연결의 첫 메시지는 토큰을 담은 `agent.auth`여야 하며, 그 밖의 메시지나 HTTP 요청 줄(웹 페이지가 `127.0.0.1`로 보내는 `fetch` POST)은 RPC를 하나도 실행하지 않고 연결을 끊습니다. `AgentIpcClient`(`--connect-port`, MCP 원격 브리지, 런처)는 명시 토큰(`--agent-token`) → `PLANA_AGENT_TOKEN` → 토큰 파일 순으로 토큰을 찾으므로 추가 설정이 필요 없습니다. 위협 모델은 웹 페이지와 다른 OS 계정이며, 같은 계정의 로컬 프로세스는 범위 밖입니다. 에이전트 RPC의 파일 경로(`scene.load`·`scene.save`·`render.capture`의 `output_path`·`diff_output_path`·`golden_path`)는 `VirtualFileSystem::ResolveMounted*Path`로 VFS 마운트 안의 논리 경로만 허용하고 절대·드라이브·UNC·`..` 경로는 거부합니다. 캡처는 쓰기 가능한 `captures` 마운트(기본 `<repo>/scratch/captures`, `--capture-dir`), 골든 비교는 읽기 전용 `golden` 마운트(`<repo>/tests/golden`)를 씁니다.
- **DevTools 통합 경계 & Scope Cap (`plana::devtools` · Runtime DevTools)** `[부분: 도킹 뷰포트·리플렉션 Inspector 패널·Tuning 슬라이더 M3~M5 완료 / 플레이·편집 모드·피킹·3D 기즈모·통일 편집 모델(변경 세트) M12 예정]`:
  - **정의**: **DevTools**는 사람이 플레이하면서 실행 중 상태를 보고 값을 조정해 `.scene.json`에 되써 Hot Reload로 반영하는 런타임 디버그 UI(Dear ImGui)이며, 저작(Authoring) 에디터가 아닙니다. 월드 편집의 주체는 `plana::agent`/MCP로 연결된 AI 에이전트입니다.
  - **용어**: **DevTools** = 도구 전체(`plana::devtools`, `plana --devtools`, `plana_devtools`). 모드는 **플레이 모드(Play)**(`F1` 인게임 오버레이, 게임 실행·게임 카메라 유지)와 **편집 모드(Edit)**(도킹 레이아웃, 시뮬레이션 일시정지·한 프레임 진행, 자유 카메라, 피킹·기즈모) 두 가지(M12, 현재는 도킹 뷰포트와 `Simulation` 메뉴의 일시정지 `F9`·1틱 진행 `F10`(`Runtime::SetSimulationPaused`/`RequestSimulationStep`)만 제공). 패널은 **Viewport** · **Hierarchy** · **Inspector**(선택 엔티티의 `FieldFlags::Inspectable` 필드) · **Tuning** · **Diagnostics**. **`Inspect()`** / `subsystem.inspect` / `--inspect`는 UI가 아닌 엔진 전역 JSON 상태 노출 규약. 하위 엔진 모듈(`render`, `world` 등)은 도구 이름을 참조하지 않고 중립 명칭(`SetViewportCompositionMode`, `DefaultExpanded`)을 사용합니다.
  - **정체성 & 기능 상한선(Scope Cap)**: PlanaEngine은 무거운 범용 레벨/그래프 저작 에디터(Authoring Suite)를 자체 구축하지 않고, AI와 외부 DCC가 구축한 월드를 실제 런타임 조명·물리 위에서 인간이 마지막 5% 미세 마감하는 **런타임 DevTools**로 역할을 엄격히 제한합니다. 플레이 중에는 `F1` 인게임 오버레이(플레이 모드), 배치 조정은 편집 모드로 하며(M12), 허용 기능은 **100% 리플렉션 자동 생성 Inspector 패널 · 동적 프로필 순회 `Tuning` 슬라이더 · 진단 오버레이 · 뷰포트 클릭 피킹 & 3D 트랜스폼 기즈모(`.scene.json` / `.prefab.json` Patch-Back)**까지로 상한선을 둡니다.
  - **통일 편집 모델 (Pending Changes)** `[부분: 변경 세트(world::SceneEditSet, 에이전트·Inspector) 완료 / 항목별 폐기·표시 M12 예정]`: 에이전트의 `entity.spawn`/`entity.patch`와 DevTools Inspector 변경은 적용 직후 값을 같은 `Runtime::GetSceneEdits()`에 기록하고, 저장(`scene.save`, DevTools `Ctrl+S`)은 모두 `Runtime::SaveScene` 하나로 디스크의 로드된 씬 파일에 그 변경만 적용합니다(라이브 월드를 통째로 덤프하는 경로는 없음). 사람(Inspector·`Tuning`·기즈모)과 에이전트(MCP 명령)의 모든 변경은 실행 중인 월드에 즉시 적용되고 엔티티 UUID + 필드 경로 단위 변경 세트에 출처와 함께 쌓이며, 저장(`Ctrl+S`, `scene.save`)은 그 필드만 디스크 파일에 Patch-Back합니다(시뮬레이션이 움직인 값은 저장하지 않음). 에이전트는 명령의 저장 의도를 추측하지 않고, 변경 세트는 항목별 저장·폐기·미저장 경고를 지원하며, Inspector 강조·미저장 개수 배지·출처 표시로 사람에게 드러냅니다. 엔진 자신의 저장은 전체 씬 `Hot Reload`를 일으키지 않고, 프리팹은 인스턴스 오버라이드 없이 시작하므로 인스턴스 안 수정은 저장 시 프리팹 원본에 Patch-Back합니다(인스턴스 안 UUID는 `Hash(루트, 로컬)`로 결정적).
  - **씬 진입 & 전환**: `plana --devtools`/`plana_devtools`는 `--scene`을 생략하면 **빈 씬**으로 시작합니다. 씬 전환은 상단 `Scene` 메뉴의 `Load Scene` 서브메뉴(VFS `engine://scenes/`와 실행 중인 게임의 `game://scenes/` 하위 전체의 `*.scene.json`을 재귀 나열하며, gitignore된 `engine://local/scenes/`·`game://local/scenes/` 로컬 전용 씬(AGENTS.md 규칙 `local-only-content`)은 `Local only (not committed)` 구역으로, 다른 게임 프로젝트의 씬(빌드 레지스트리 `projects.json`의 `content_dir`)은 `Game: <이름>` 구역으로 따로 묶어 표시하고 고르면 그 게임 실행 파일로 핸드오프. 또는 임의 경로 입력 후 `Load From Path`)로 하며, 불러온 파일이 `Save Path`(Ctrl+S 저장 대상)가 됩니다. 로드 실패 시 현재 씬과 저장 경로는 유지됩니다. `New Empty Scene`은 `engine://scenes/untitled.scene.json`을 저장 경로로 둔 빈 씬을 만듭니다.
  - **커스텀 패널 & 중량급 저작 외부 위임 원칙**: DevTools 내 새 엔티티/컴포넌트 조립 버튼(`Spawn`/`Add Component`)이나 특정 도메인 전용 수제 프리뷰 패널 추가를 금지하고 오직 `TypeDescriptor` 리플렉션 자동 위젯만 렌더링합니다. 또한 지형 스컬프팅 브러시, 도로/보도 스플라인 GUI 편집기, 노드 그래프 에디터, 에셋 브라우저, 시퀀서 등 중량급 저작 C++ UI 추가를 금지하며, 대규모 도시/프리팹 생성·조립은 **AI 절차적 생성기 + MCP(`plana::agent`)**, 모델·모듈형 키트·지형·도로 커브 같은 형상은 **Blender에서 에셋으로만**(`fastgltf` glTF 커스텀 프로퍼티 `extras` → `tools/cooker` 에셋 쿠킹, Blender 경로는 씬 파일을 쓰지 않으며 씬 배치는 에이전트·DevTools가 담당), 특수 2D 현황판/관리 도구는 `AgentIpcServer`에 연결되는 외부 경량 스크립트/웹 뷰어로 처리합니다.
  - **렌더링·빌드 격리**: `tools/devtools`는 `PLANA_HEADLESS_ONLY=ON` 및 `PLANA_SHIPPING` 빌드에서 컴파일 타임에 제외합니다. 또한 `plana::rhi`·`plana::platform`의 raw Vulkan/SDL3 헤더 비노출 원칙을 유지하기 위해 raw `Vk*` 핸들을 직접 다루지 않고 `ImDrawData`를 `plana::render`의 `RenderGraph` 오버레이 패스(`OverlayDrawList` Bindless 2D 패스 — M14 `plana::ui`와 동일 경계)로 제출하며, 도킹 모드 시 오프스크린 뷰포트 텍스처도 Bindless 핸들(`GetViewportBindlessTextureIndex()`) 경유로 표시합니다.
- **오프라인 쿠커 분리 (`tools/cooker`)** `[부분: glTF/VRM 메시·텍스처·스킨·모프·SpringBone 쿠킹 M3~M6 완료 / .paudio·.vmd(60Hz 베이크 + 컷 목록 `ANCT`) M8 완료 · 오프라인 .spv M15 · BC 압축 M17 예정]`: 무거운 에셋 임포터(`fastgltf`), 텍스처 디코더/압축기(`stb` 등), 메시 최적화기(`meshoptimizer`), 오디오 인코더(`libopus` → `.paudio`), 셰이더 컴파일러는 M3~M17에 걸쳐 오프라인 `tools/cooker`로 분리하되 바이너리 포맷 헤더·스키마만 `plana::asset`과 단일 정의로 공유하고, 런타임 `plana::asset`은 쿠킹된 바이너리의 비동기 스트리밍 로딩에만 집중합니다(M1~M2 단계 및 개발 빌드 핫리로드에서는 `plana::rhi::ShaderCompiler`가 런타임 Slang → SPIR-V 컴파일·리플렉션을 담당).
- **배포 패키징 & 가상 파일시스템(VFS) 경계** `[부분: VFS·샌드박스·원자적 저장 M2~M3 완료 / .pak·PLANA_SHIPPING M15 예정(샘플 게임 배포 패키지)]`: M2~M3부터 씬·튜닝 JSON·에셋 파일은 CWD나 소스 절대 경로에 의존하지 않고 실행 파일 기준 + 콘텐츠 논리 경로(`plana::platform`/`plana::asset` VFS)로만 접근하여 개발 시 디스크 폴더와 배포 시 `.pak` 아카이브를 투명하게 전환합니다. VFS는 UTF-8(`char8_t`) 경로 정규화, 마운트 루트 탈출 차단 샌드박스(`..` 및 절대 경로 이스케이프 거부. CLI 인자·테스트처럼 신뢰하는 호출자의 물리 경로는 `RuntimeConfig::AllowPhysicalPaths`로 허용하고, 에이전트 RPC는 항상 마운트 안의 논리 경로만 허용), 읽기·쓰기 마운트 우선순위 일관성, 고유 임시 파일을 통한 원자적 저장을 보장합니다. 콘텐츠 파일 경로는 출처 루트 접두어를 붙입니다: `engine://`는 루트 `content/`(엔진 공용), 게임 전용 콘텐츠는 `games/<이름>/content/`(`game://`, 실행 중인 게임 모듈의 `IGameModule::GetProjectName()` 폴더를 마운트하고, 게임 실행 파일 옆 `games/<이름>/content/`로도 스테이징)이며 같은 이름으로 덮어쓰는 마운트 대신 접두어로 출처를 구분합니다. 접두어 없는 경로는 어느 콘텐츠 루트로도 해석되지 않으며(읽기 실패 + VFS 로그), `plana_content_paths_check`가 데이터 안의 접두어 누락을 검사합니다. 쿠킹된 에셋 키(`pbr_test_kit/mesh_0`)는 파일 경로가 아니라 접두어를 붙이지 않습니다. 엔진 내장 에셋도 파일이 아닌 키입니다: 내장 도형(박스·구·평면·캡슐·원기둥·원뿔·경사로)은 별도 컴포넌트 없이 `StaticMesh`가 `engine://primitives/box`·`sphere`·`plane`·`capsule`·`cylinder`·`cone`·`ramp`로 가리키고(형상은 `plana::asset` `BuiltinPrimitives.h` 한 곳에서 만들고 렌더러는 절차적 지오메트리 아틀라스로 그림), `engine://materials/checker`는 기본 체커 머티리얼입니다(머티리얼을 비우면 도형은 기본 단색). 최종 배포 빌드(`PLANA_SHIPPING`, M15+)에서는 `plana::agent`, `plana::devtools`, `shader-slang` 런타임 컴파일러, `vulkan-validationlayers`를 컴파일 타임에 제외하고 쿠킹된 바이너리(`.spv`/에셋)만 포함합니다.
- **시각 검증 파이프라인** `[완료 M1]`: 지정된 테스트 씬을 Headless로 렌더링해 PNG(`lodepng`)로 저장하고(필요 시 추후 HDR 버퍼 검증용 EXR 확장), 기준 이미지(Golden Image)와의 RMSE/SSIM 차이를 계산해 CI에서 자동 판정합니다.
- **캡처 메타데이터 (Capture Metadata)** `[완료]`: 엔진이 저장하는 모든 PNG(창에서 `PrtScr` 키, 에이전트 `render.capture`, `plana --capture`)에는 화면을 다시 띄우는 데 필요한 정보가 PNG `iTXt` 청크 `plana_capture`(`render::CaptureMetadataPngKey`)에 UTF-8 JSON으로 들어갑니다. 이미지 위에 글자를 찍지 않으므로 화면은 그대로이고, 형식은 `Runtime::BuildCaptureMetadata`가 정합니다(`version`, 뜻이 바뀌면 `runtime::CaptureMetadataVersion`을 올림): `build`(빌드한 git 커밋, 커밋 안 된 변경 여부 `dirty`, 빌드 구성 `Debug`/`Release`; `core::GetBuildInfo`, 빌드마다 `cmake/WriteBuildCommit.cmake`가 갱신), `game_module`, `scene`(불러온 씬 경로), `frame`·`sim_tick`·`sim_paused`, `camera`(렌더에 쓰인 카메라의 `uuid`·`name`과 직렬화된 `Transform`·`Camera` 컴포넌트), `timelines`(각 타임라인 `uuid`·`time_sec`·`playing`), `tuning.engine`(톤매퍼 `tone_mapper`, Visualization mode `visualization_mode`, 노출, AA 등 엔진 Tuning 전체), 그리고 파일에 없는 실행 중 변경의 개수(`unsaved_scene_edit_entities`, `material_overrides`). 에이전트는 `capture.read`(`capture_read`)로 내용을 읽고, `capture.restore`(`capture_restore`)로 같은 화면을 다시 만듭니다: 씬을 다시 불러오고(`load_scene=false`면 지금 씬 유지) → 엔진 Tuning 적용 → 타임라인을 찍힌 시간으로 seek 후 일시정지(클립이 로드될 때까지 최대 120프레임 진행) → 마지막으로 카메라를 옮깁니다. 복원은 실행 중 상태일 뿐이라 `scene.save` 변경 세트에 기록되지 않습니다. 응답의 `same_commit`·`same_config`로 같은 코드·빌드인지 확인하고, 물리·SpringBone 상태, `material.patch` 값, 저장 안 한 엔티티 편집은 되살리지 않고 `warnings`로만 알립니다. 엔진 없이 읽을 때는 `python scripts/capture_info.py <png>`를 씁니다. 창 모드(일반·DevTools)에서 `PrtScr`을 누르면 다음 프레임 경계에서 지금 화면을 오프스크린으로 다시 그려(UI 제외) `captures/screenshot_<로컬 시각>.png`(기본 `scratch/captures/`)로 저장하고 클립보드에도 복사합니다(Windows는 비트맵 `CF_DIB`, 다른 OS는 `image/png`도 제공; `tools/cli` `ScreenshotKey`). Windows 11에서 `PrtScr`이 캡처 도구를 열도록 설정돼 있으면 OS가 키를 가로채므로 설정 > 접근성 > 키보드의 "Print Screen 키를 사용하여 화면 캡처 열기"를 꺼야 엔진에 키가 옵니다.
- **입력 리플레이 (Input Replay)** `[완료]`: "방금 이상했어"를 말로 설명하지 않고 같은 장면을 다시 돌려 보는 장치입니다(Source 2 데모·Doom 데모 방식). 시뮬레이션이 고정 틱이고 게임플레이가 입력을 틱마다 풀린 액션으로만 읽으므로(3.5 원칙 3), 틱마다 그 틱의 시스템이 읽은 것만 기록하면 됩니다.
  - **기록**: `Runtime`은 씬이 시작될 때마다(`LoadScene`·`scene.reload`·`ClearWorldScene`·리플레이 시작) 기록을 새로 시작하고, 그 뒤 첫 틱에 시작 상태를 잡습니다: 불러온 씬 파일 텍스트에 저장 안 한 변경 세트(`SceneEdits`)를 적용한 씬 JSON, 스냅샷이 있는 모든 튜닝 도메인 값, 월드 시드, 틱 번호. 그래서 씬을 불러온 뒤 첫 틱 전에 AI가 한 편집은 시작 상태에 들어갑니다. 이후 틱마다 `ResolvedInputActions`(컨텍스트, UI 오버레이, 이동 벡터, 시점 델타, 눌린·누른 액션, 축 값)와 그 틱의 게임 시간(일시정지 0, 슬로모)을 `runtime::InputTickLog`(`plana/runtime/InputTickLog.h`)에 쌓고, 같은 틱이 이어지면 개수만 늘립니다. 최대 한 시간까지 기록하고 넘으면 처음 한 시간만 남습니다(`truncated`). 기록 중 틱 사이에 일어난 변경(에이전트·Inspector 편집 = `SceneEditSet::GetRecordCount`, Hot Reload, 튜닝 도메인 revision)은 `unrepeated_changes`에 틱과 함께 적습니다(최대 64개). 리플레이는 이 변경을 다시 하지 않습니다.
  - **파일**: `replay.save`(MCP `replay_save`, 기본 `captures/replays/replay_<시각>.replay.json`, 경로는 `.replay.json`으로 끝남)가 `schema_version`, `scene_path`, `start_scene`, `tuning`, `world_seed`, `fixed_timestep_sec`, `start_tick`, `tick_count`, `game_module`, `end_state_hash`, `unrepeated_changes`, `ticks`를 표준 JSON(`core::ToCanonicalJsonText`)으로 씁니다. `ticks`는 같은 틱 묶음마다 `{"count", "sim_delta_sec"(고정 틱과 다를 때만), "context"("Default"가 아닐 때만), "ui_overlay", "move", "look", "down", "pressed", "axes"}`이고 빈 값은 생략합니다. 사람이나 AI가 손으로 써서 입력 대본(회귀 테스트, 모션 비교 영상)으로 써도 됩니다.
  - **재생**: `replay.play`(`path`, `watch_last_sec`, `run_to_end`)는 튜닝 값을 되돌리고, `start_scene`을 `scene_path` 이름으로 불러오고(저장 안 한 현재 변경은 `scene.reload`처럼 버림), 월드 시드와 틱 번호를 기록 시작 값으로 맞춘 뒤, 다음 프레임부터 틱마다 `InputActionMap::Evaluate` 결과 대신 기록된 틱을 씁니다(`KnownNames`는 현재 바인딩). 마지막 `watch_last_sec` 초 앞의 틱은 프레임당 600틱씩 소리 없이 돌리고, 나머지는 재생 속도대로 돌립니다(슬로모는 틱 수를 줄임). 일시정지 중에는 틱을 돌리지 않고 `F10` 한 틱 진행은 됩니다. `run_to_end`는 호출 안에서 끝까지 돌리고 결과를 돌려줍니다. 끝나면 시뮬레이션을 일시정지하고 `replay.status`가 `matches`(현재 상태 해시 = 기록의 `end_state_hash`)를 알려 줍니다. 리플레이 중에도 기록은 계속되므로 다시 저장할 수 있습니다. `replay.stop`은 남은 틱을 버리고 실시간 입력으로 돌아갑니다.
  - **상태 해시**: `Runtime::ComputeSimulationStateHash`는 살아 있는 모든 엔티티의 `Inspectable` 필드와 평가된 포즈의 FNV-1a 64비트 해시입니다. 렌더 프레임마다 바뀌는 값은 뺍니다: `RenderSync` 단계 시스템이 쓰는 컴포넌트(`SystemScheduler::GetStageWrites`: `Camera` 초점 거리, `ParticleEffect`)와 자유 카메라(태그 `FreeCamera`). 같은 빌드·같은 플랫폼에서만 비교합니다(3.5 동기화 방식). 고정 틱 길이가 다른 엔진에서는 재생을 거부하고, 게임 모듈 이름이 다르면 경고합니다.
  - **한계**: 애니메이션 LOD 스로틀(`AnimationLodThrottleConfig`, 기본 꺼짐)을 켜면 카메라 위치가 포즈에 영향을 주므로 자유 카메라를 움직인 리플레이는 달라질 수 있습니다. 기록 중 편집·튜닝 변경은 다시 하지 않으므로 `unrepeated_changes`가 있으면 결과가 다를 수 있습니다.
- **오프라인 영상 출력 (Offline Movie Output)** `[완료]`: `plana --write-movie <DIR>`(게임 실행 파일도 같음)은 Headless + 렌더링 + 결정적 클럭으로 실행해 한 프레임에 고정 틱 하나씩 진행하며, 렌더한 프레임을 모두 읽어 `<DIR>/frame_000000.png`…로 저장하고, 같은 틱이 믹싱한 소리를 `audio.wav`(16비트 PCM, 엔진 샘플레이트·채널)로, 프레임 수·프레임레이트·크기를 `movie.json`으로 씁니다(`tools/cli` `MovieWriter`). 실시간이 아니라 기계 속도와 무관하게 프레임이 빠지지 않고, 프레임마다 정확히 한 프레임 길이의 소리를 꺼내므로(일시정지·슬로모로 덜 믹싱된 틱은 무음으로 채움) 소리와 화면이 어긋나지 않으며, GPU 없는 CI(Lavapipe)에서도 돕니다. `--frames` 기본값은 900(60 Hz로 15초), `--warmup-frames`는 진행·렌더하되 저장하지 않으며(노출·히스토리 안정) 그 소리도 버립니다. 이미 파일이 있는 폴더는 거부합니다. 첫 프레임 PNG에만 캡처 메타데이터가 들어가고 `movie.json`에도 같은 내용이 있습니다. `--rpc`/`--script` 명령(타임라인 재생, 카메라 등)은 첫 프레임 전에 실행됩니다. MP4는 `python scripts/encode_movie.py <DIR>`(ffmpeg H.264 + AAC, 기본 출력 `<DIR>.mp4`)로 만듭니다. 폴더를 여러 개 주면 나란히 붙이고(소리는 첫 폴더) `--speed 0.5`는 느린 재생(소리 없음)입니다. 테스트는 `MovieRecorder`(같은 파일)로 세션을 직접 진행하며 녹화합니다(`Runtime::RegisterFrameBoundaryHook`에서 새 프레임마다 저장, 장면 준비 중에는 `SetPaused`). `[review_movie]` 테스트는 `PLANA_REVIEW_MOVIE_DIR`이 있을 때만 돌며, CI는 애니메이션·영상 출력 관련 PR과 수동 실행에서 Linux headless-release 잡에 이 값을 줘 3인칭 마네킹의 같은 입력 시나리오(`tests/ThirdPersonMotionScenarios.h`)를 블렌드 스페이스(왼쪽)와 모션 매칭(오른쪽)으로 나란히 녹화하고 정상·절반 속도 MP4와 스테이지 클립을 `review-movies` 아티팩트로 올립니다. 아티팩트를 받을 수 없는 환경을 위해 잡 로그에도 `REVIEW_MOVIE64 <이름> <base64 조각>` 줄로 싣습니다. 런타임 쪽은 `RuntimeConfig::EnableFrameReadback`(프레임마다 GPU를 기다려 읽기 버퍼에 복사)만 씁니다. 실시간 끊김을 보는 녹화는 `scripts/record_realtime.ps1`입니다.

---

## 4. 기술 스택 및 빌드 전략 (Tech Stack & Build)

| 영역 | 선택 | 선정 이유 |
| --- | --- | --- |
| **언어** | C++20 베이스라인 | AAA 업계 표준, 크로스플랫폼 컴파일러 호환성 및 메모리/SIMD/GPU 제어력 확보 |
| **컴파일러 (1차)** | MSVC (Visual Studio 2022+) / Clang-CL | Windows 네이티브 디버깅 및 빠른 진단 메시지 |
| **빌드 시스템** | CMake + Ninja + CMakePresets | CLI/CI/에이전트 친화적, 초고속 증분 빌드 |
| **Debug 빌드** | `core`·`world`·`physics`·`anim`·`runtime`·`render`와 Jolt는 Debug에서도 최적화(`plana_optimize_in_debug`, 어설션·Debug 검사는 유지) | 실행기는 Debug 빌드로 씬을 열므로 캐릭터·물리가 Debug에서도 60 FPS로 돌아야 함 |
| **의존성 관리** | vcpkg (Manifest Mode, 특수 커스텀 시 `third_party/` 예외 허용) | 대형 오픈소스 바이너리 캐싱 + 재현 가능한 빌드 환경 |
| **플랫폼 & 입력** | SDL3 (`sdl3[vulkan]`, 얇은 `plana::platform` 래퍼, `vcpkg` `window` feature 분리) | Windows/Linux/게임패드/Vulkan Surface 지원 + `PLANA_HEADLESS_ONLY` 빌드 시 SDL3/GUI 의존성 완전 제거 |
| **플랫폼 지원 범위** | Windows: 창 모드 + Headless (CI 검증) / Linux: Headless (CI 검증), 창 모드는 **실험적** | Linux 창 모드(`linux-debug`/`linux-release` 프리셋, SDL3 + Dear ImGui)는 프리셋만 제공하며 CI로 빌드·실행을 검증하지 않음. Linux Headless는 M20 Dedicated Server와 GCC/clang-tidy 이중 컴파일러 검증 기반으로 유지 |
| **그래픽스 API** | Vulkan 1.3 (단일 백엔드) + Volk + VMA + Validation Layers + Slang (SPIR-V) + LodePNG | 전역 `VULKAN_SDK` 무의존 재현성 + 멀티 백엔드 복잡도 제거 + Slang 모듈·리플렉션 + Headless CI(Lavapipe) 시각 검증 |
| **수학 / 물리 / JSON** | GLM + Jolt Physics + nlohmann/json | 검증된 고성능 오픈소스 활용으로 핵심 차별화 영역에 집중 |
| **에셋 쿠킹 (`tools/cooker`)** | fastgltf + stb (`stb_image`) + meshoptimizer (`vcpkg` `cooker` feature 분리) | glTF 2.0 임포트, JPEG/PNG 텍스처 디코딩 및 메시 버텍스 캐시·LOD 최적화(런타임 `plana::asset` 무의존 분리, Content-Addressed `.passet` 생성) |
| **오디오 (`plana::audio`)** | miniaudio (MIT-0) + libopus (BSD) *(선택적 Steam Audio DSP 확장)* | `PLANA_HEADLESS_ONLY`/CI용 내장 Null Offline 결정적 믹싱, 제로 외부 의존성 정적 링크, 48kHz 고압축 스트리밍 및 커스텀 DSP 확장성 |
| **게임플레이 로직** | C++20 네이티브 단일 언어(`STATIC` `IGameModule`) + 선언적 JSON `Tuning` / `Hot Reload` + 재빌드 후 이어 플레이(Fast Restart) | 스크립트 VM/바인딩 및 DLL ABI 복잡도 제거, ECS 인라인 성능·AI 단일 언어 디버깅 극대화 |
| **게임 UI (`plana::ui`)** | RmlUi (MIT, `vcpkg` `rmlui` + `freetype`/`svg` feature) | 선언적 HTML/CSS(`.rml`/`.rcss`) `Hot Reload`, LLM 생성 정확도·DOM `Inspect()` 최적화, C++ MVVM 데이터 바인딩, 얇은 `RenderInterface` 기반 `OverlayDrawList` 격리 |
| **런타임 DevTools UI (`plana::devtools`)** | Dear ImGui (`imgui[docking-experimental,sdl3-binding]`, `vcpkg` `window` feature 분리) | 플레이(`F1` 오버레이)·편집(도킹·일시정지·자유 카메라) 두 모드 · 리플렉션 인스펙터 · `Tuning` 슬라이더 · 3D 트랜스폼 기즈모 Patch-Back 상한선 고정(중량급 저작 UI 미구축), `OverlayDrawList` Bindless 격리 및 `PLANA_HEADLESS_ONLY` 완전 제거 |
| **테스트** | Catch2 | 간결한 문법, 유닛/통합/렌더 회귀 테스트 자동화 |
| **프로파일링** | Tracy Profiler (`tracy[on-demand]`, `PLANA_ENABLE_TRACY` 옵션 토글) | CPU/GPU 프레임 타임 실시간 및 Headless 캡처 (`plana::core::Profiler` 헤더 격리) |
| **포매팅/린트** | `clang-format`, `clang-tidy`, Python은 `ruff` | AI 생성 코드의 일관성 및 품질 자동 강제 |

### 4.1 명령어 모음

매일 쓰는 빌드·테스트·포맷 명령은 [AGENTS.md](../AGENTS.md) 1절에 있고, 나머지 실행 명령은 여기 모읍니다.

```powershell
# Release build + 1080p >= 60 FPS gates (-Benchmark Pbr | Toon | Stage, default All)
powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset windows-release
powershell -ExecutionPolicy Bypass -File scripts/benchmark.ps1

# Launcher (AI agents: pass -NonInteractive) and opening a registered game/sample project in a window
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

# Reproduction info inside any engine PNG (PrtScr in a window, render.capture, --capture); the agent tool capture_restore puts that view back (ARCHITECTURE 3.6, Capture Metadata)
python scripts/capture_info.py scratch/captures/screenshot_<time>.png

# Motion quality numbers of the Third Person Sample player (foot slide, sink/float, jerk, response times, joint directions) vs tests/motion_quality_baseline.json; CI adds the table to the job summary. Re-record only for an intended motion change, and say why in the commit
.\build\windows-debug\bin\plana_tests.exe "[motion_quality]"
$env:PLANA_UPDATE_MOTION_BASELINE = 1; .\build\windows-debug\bin\plana_tests.exe "[motion_quality]"; Remove-Item Env:PLANA_UPDATE_MOTION_BASELINE

# Headless-load every gitignored content/local scene (CI never sees them; -All adds committed scenes, -Render uses the GPU)
powershell -ExecutionPolicy Bypass -File scripts/smoke_scenes.ps1
```

쿠커, CLI, MCP, DevTools 직접 실행:
```powershell
# Cook glTF 2.0 / VRM (.gltf/.glb/.vrm) into .passet + .avatar.json + asset_manifest.json (other content/models/* the same way).
# A `<model>.cook.json` sidecar assigns Toon part roles + FaceSdf/Ramp/MatCap textures (toon_test_kit; sources from scripts/build_toon_test_kit.py).
.\build\windows-debug\bin\plana_cooker.exe --input content/models/pbr_test_kit/pbr_test_kit.gltf --output content/cooked --prefix engine://models/pbr_test_kit --json

# Headless inspect, golden diff (CTest already runs every golden via Catch2 "[golden]"), MCP stdio, DevTools
.\build\windows-debug\bin\plana.exe --headless --frames 10 --inspect
.\build\windows-debug\bin\plana.exe --headless --render --content-root content --scene engine://scenes/lookdev_day.scene.json --frames 8 --width 320 --height 240 --golden tests/golden/lookdev_day_full_320x240.png --diff-out build/diff.png
.\build\windows-debug\bin\plana.exe --headless --render --scene empty --mcp
.\build\windows-debug\bin\plana.exe --devtools --scene engine://scenes/default_sandbox.scene.json --agent-port 19777
.\build\windows-debug\bin\plana_devtools.exe --content-root content --scene engine://scenes/default_sandbox.scene.json
```
`plana.exe` with no arguments at all (double-click) opens an empty scene in a maximized window (`--window --maximized --scene empty`); with any argument it keeps the headless single-frame default, so scripts must pass their flags explicitly.
Regenerate a golden with `--capture tests/golden/<name>.png` (same flags, no `--golden`) only when the visual change is intended, and say why in the commit. Goldens taken inside a test at a timeline time (`TestStageTimeline.cpp`) are saved by the test itself when the PNG is missing and `PLANA_CAPTURE_GOLDENS=1` is set; without it they skip. All flags: `plana.exe --help`.

선택 사항: `git config core.hooksPath .githooks`를 켜면 커밋 전에 스테이징된 C++ 파일의 포맷을 검사합니다.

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
│   ├── ui/                # plana::ui (runtime HUD & menus via RmlUi, M14 예정)
│   ├── ai/                # plana::ai (M13 예정)
│   ├── gameplay/          # plana::gameplay
│   ├── net/               # plana::net (replication, prediction, AOI, M19 예정)
│   ├── runtime/           # plana::runtime (composition root, frame loop)
│   └── agent/             # plana::agent (IPC / MCP control plane)
├── tools/                 # 실행 도구
│   ├── cli/               # plana::cli (headless runner, dedicated server, test harness)
│   ├── cooker/            # offline asset & shader cooker
│   └── devtools/          # plana::devtools (runtime DevTools: Play overlay / Edit docked mode, reflection & 3D gizmo)
├── games/                 # 게임 프로젝트 타깃: 마일스톤 검증용 데모와 실제 타이틀 (<이름>/plana_project.json 디스크립터 + 정적 IGameModule, 자동 발견, 예: third_person_sample)
├── scripts/               # 빌드·테스트·통합 실행기(launcher.ps1)
├── tests/                 # 유닛·통합·시각 회귀 테스트 + golden images
├── third_party/           # 커스텀 패치가 필요한 예외적 외부 라이브러리 (필요해질 때 생성, 현재 없음)
├── CMakeLists.txt
├── CMakePresets.json
├── vcpkg.json             # vcpkg 매니페스트 (외부 의존성 선언 및 feature 분리)
├── vcpkg-configuration.json # vcpkg 레지스트리 baseline 고정
├── run_plana.bat          # Windows 원클릭 대화형 통합 실행기 진입점
├── README.md              # 프로젝트 개요 및 빠른 시작 안내
└── AGENTS.md              # AI 에이전트용 핵심 명령과 규칙 (모든 세션이 읽음)
```

---

## 6. AI 에이전트 협업 규칙

코드 작업 규칙은 [AGENTS.md](../AGENTS.md) 3절이 원본이고, 규칙을 쓰고 가리키고 없애는 방법은 AGENTS.md 규칙 `single-source-of-truth`에 있습니다. 이 절에는 규칙별 이유·예외·세부 절차만 규칙 슬러그를 제목으로 한 소절에 둡니다. 소절이 없는 규칙은 AGENTS 본문으로 충분한 규칙입니다.

### `tests-with-every-change`: 테스트와 CI 검사
- 빌드는 경고를 오류로 다루고 clang-tidy를 돌립니다. 로컬에 clang-tidy 22가 없으면 경고만 남기고 건너뛰며, `custom-explicit-numeric-type` 같은 사용자 정의 검사(`cmake/ClangTidyCustomChecks.yaml`)는 그 기능을 지원하는 clang-tidy에서만 돕니다.
- GCC·Clang 빌드는 `-Wall -Wextra -Wpedantic`에 더해 `-Wshadow`(멤버·바깥 이름을 가리는 지역 이름)와 `-Wconversion -Wsign-conversion`(값이나 부호가 바뀔 수 있는 암시적 변환)을 켭니다. 생성자 인자는 멤버와 같은 이름 대신 `In` 접두사(`Skeleton(InSkeleton)`)를 쓰고, 변환은 `static_cast`로 적습니다. MSVC는 `/W4`가 같은 종류를 잡습니다.
- Linux CI는 모든 테스트를 sanitizer 빌드로 두 번 더 돌립니다(`PLANA_SANITIZER`). `headless-sanitize-address`는 AddressSanitizer + UndefinedBehaviorSanitizer로 메모리 오류·정의되지 않은 동작·누수를, `headless-sanitize-thread`는 ThreadSanitizer로 데이터 경쟁과 잠금 순서 역전을 테스트 실패로 만듭니다. 예외 목록([cmake/LeakSanitizerSuppressions.txt](../cmake/LeakSanitizerSuppressions.txt), [cmake/ThreadSanitizerSuppressions.txt](../cmake/ThreadSanitizerSuppressions.txt))에는 Vulkan 로더·Lavapipe 같은 외부 드라이버만 넣고 엔진 코드는 넣지 않습니다.
- PR의 Linux `headless-debug` 작업은 gcov 계측 빌드(`PLANA_ENABLE_COVERAGE`)로 테스트를 돌린 뒤, PR이 바꾼 `engine/`·`tools/`·`games/` 줄 중 테스트가 실행한 비율이 80% 미만이면 실패합니다([scripts/ci/changed_line_coverage.sh](../scripts/ci/changed_line_coverage.sh)). 실행되지 않은 줄 번호는 작업 요약에 나옵니다. Linux 빌드가 컴파일하지 않는 파일(Windows 전용, SDL3 창, DevTools)은 세지 않습니다.
- Linux CI는 항상 clang-tidy 22를 돌립니다. PR 실행은 입력이 바뀌지 않은 파일의 캐시 결과를 재사용하고 main 푸시는 모든 파일을 검사하므로, 초록 CI가 기준 결과입니다.
- CI의 "Duplicate code report" 작업은 jscpd로 복사된 코드 블록을 작업 요약에 보고만 하고 실패하지 않습니다(`scripts/ci/duplicate_report.py`, 로컬에서도 같은 명령). 목록은 힌트입니다. 두 사본이 항상 같아야 하는 규칙일 때만 한 소유 함수로 합치고, 지금 모양만 비슷한 코드를 억지로 추상화하지 않습니다.
- GPU나 필요한 `Runtime`을 띄우지 못한 테스트는 `PLANA_TEST_GPU_UNAVAILABLE(Reason)`([tests/TestGpu.h](../tests/TestGpu.h))을 부릅니다. 로컬에서는 건너뜀으로 보고되고, `PLANA_REQUIRE_GPU=1`을 켠 CI 러너(Linux Lavapipe)에서는 실패합니다. `SUCCEED`/`WARN` 뒤 `return`은 GPU가 없을 때 통과로 보여 회귀를 숨기므로 쓰지 않습니다.

### `ecs-state-placement`: ECS 상태 배치
- **원본**: 숨은 상태 금지, 서브시스템 표에 둘 수 있는 것(버려도 결과가 같은 캐시), `EntityRef`는 3.3 "상태 배치 규칙"에 있습니다. SDK 핸들 표는 `EntityId`로 키잉하고 `WorldLifecycleSubscription`으로 파괴를 구독합니다(3.3 "단일 원본 & 자동 수명 동기화"). 엔티티를 이름으로 잇지 않는 이유는 이름이 겹치거나 바뀔 수 있어서입니다.
- **`FieldFlags`**: 저장되는 영속 필드는 `FieldFlags::Default`, 명령 입력은 `Inspectable | LiveTunable`(`LiveTunable` = DevTools·에이전트가 실행 중 수정 가능), 계산된 텔레메트리는 `Inspectable`로 표시합니다.
- **필드 범위**: 넘으면 말이 안 되는 값(음수 질량·반지름, 90도를 넘는 원뿔 각, 0 이하 시야각)이 있는 숫자·벡터 필드는 등록 줄에 `.Range(최소, 최대)` 또는 `.AtLeast(최소)`를, DevTools 드래그 단위가 기본값(0.02)과 맞지 않으면 `.Step(단위)`를 붙입니다. 범위는 `FieldDescriptor::WriteJson` 안에서 검사되므로 에이전트 패치·DevTools Inspector·씬과 튜닝 파일 읽기가 모두 같은 규칙으로 거절하고, 오류에 허용 범위가 들어갑니다. 스키마(`world.query`의 `include_schemas`)에는 `minimum`·`maximum`(벡터는 `items` 안)·`x_step`으로 나옵니다. 취향에 따른 권장 범위는 넣지 않습니다.
- **순회 중 구조 변경 금지**: `EachDeterministic` 안에서는 컴포넌트 추가·제거 같은 구조 변경을 하지 않고, 엔티티 삭제는 `QueueDestroyEntity`로 미룹니다(어서트 빌드에서 구조 변경은 어서트 실패).

### `local-only-content`: 로컬 전용 콘텐츠
- `content/local/` 아래는 종류별(`models/`, `scenes/`, ...) `<종류>/<에셋>/` 폴더로 묶고, 각 에셋 옆에 원본 readme·라이선스를 둡니다. 게임 프로젝트는 자기 `content/local/`을 씁니다.
- 파생물(변환한 모델, 쿠킹된 `.passet`, 씬, 스크린샷, 골든)도 무시 경로(`content/local/`, `content/cooked/`, `build/`, `scratch/`)에만 쓰고, 커밋된 씬·골든 테스트·패키지에서 참조하지 않습니다.
- 이 파일을 쓰는 테스트·스크립트는 파일이 없으면 건너뜁니다(Catch2 `SKIP`). CI에는 이 파일이 없으므로 `scripts/build.ps1`이 빌드할 때마다 `scripts/smoke_scenes.ps1`로 로컬 씬을 열어 봅니다. 안 열리는 씬은 `scripts/migrate_scenes.py`(유일한 씬 변환 도구)로 백업 후 변환해 다시 열고, 그래도 안 열리면 실행기 메뉴에 표시합니다.
- CTest `plana_local_content_check`([cmake/CheckLocalContentRefs.cmake](../cmake/CheckLocalContentRefs.cmake))는 커밋된 데이터 파일이 `local/`을 참조하는 경우만 잡습니다.

### `game-projects`: 게임 프로젝트 & 콘텐츠 루트
- **디스크립터**: 데모와 실제 타이틀 모두 `games/<이름>/`에 두고 `plana_project.json`의 `name`을 디렉터리 이름으로, `game_module`을 `IGameModule::GetName()`으로 씁니다. CMakeLists.txt는 `IGameModule` STATIC 라이브러리를 만들고 `plana_add_game_project()`를 부르며, 실행 파일·DAG 검사·런처 항목은 생성됩니다(3.5 "게임 프로젝트 디스크립터", [cmake/PlanaGameProject.cmake](../cmake/PlanaGameProject.cmake)).
- **폴더 구성**: 프로젝트 폴더에는 `plana_project.json`, `CMakeLists.txt`, `README.md`, `include/plana/games/<이름>/`, `src/`, `tests/`, `content/`만 둡니다. `content/`는 자기 콘텐츠 루트이며 루트 `content/`와 같은 이름의 `config/ models/ motions/ music/ particles/ prefabs/ scenes/ ui/`와 gitignore된 `local/ cooked/`만 둡니다. 그 밖의 것은 구성(configure) 단계에서 실패하므로 새 종류는 먼저 이 목록에 추가합니다.
- **게임 규칙 상태 노출**: 에이전트가 플레이하는 데 필요한 게임 규칙 상태(운전 여부, 점수, 미션 단계)는 `IGameModule::Inspect()`로 냅니다(에이전트 `subsystem.inspect` `game`, `sim.step` `observe.game`). 요청 시에만 실행되며 상태를 바꾸면 안 됩니다(3.6 "AI 직접 플레이 경로").
- **경로 접두어**: 코드·데이터의 콘텐츠 파일 경로(씬, 설정, LUT, `default_scene`)는 `engine://`(루트 `content/`) 또는 `game://`(실행 중인 게임의 `games/<이름>/content/`, `IGameModule::GetProjectName()`으로 마운트)를 붙입니다. 접두어 없는 경로는 어느 콘텐츠 루트에도 닿지 않고(읽기 실패 + VFS 로그, `ListFiles`는 `alias://` 디렉터리가 필요), `engine/x`는 `engine://x`의 다른 표기가 아닙니다. 쿠킹된 에셋 키도 같은 접두어로 씁니다: 모델은 `engine://models/<모델>/mesh_0`·`/mat_0`·`/skeleton`·`/avatar`·`/anim_<클립>`, 모션은 `engine://motions/<이름>`, 음악은 `engine://music/<이름>`이고 쿠커 `--prefix`도 접두어를 붙여야 합니다. `AssetManager`는 접두어 없는 키, 콘텐츠 해시, 역슬래시 표기를 읽지 않으며, 예전 씬은 `scripts/migrate_scenes.py`가 바꿉니다(3.6 VFS).
- **소유 방향**: 게임 규칙이 필요한 씬은 `"required_game_module"`을 선언하고 그 게임의 `content/scenes/`에 둡니다. 엔진 씬(루트 `content/`)은 이를 선언하지 않고 `game://`를 참조하지 않습니다(`Vehicle` 같은 엔진 컴포넌트를 소품으로 두는 것은 괜찮고, 게임 규칙이 필요한 테스트는 모듈을 직접 붙임). 게임 `content/`에는 루트 `content/`와 같은 상대 경로의 파일을 두지 않습니다. 한 게임만 쓰는 콘텐츠(씬, 튜닝)는 그 게임 `content/`에 두고, 엔진 테스트·쇼케이스는 `engine://`만 씁니다. CTest `plana_content_paths_check`([cmake/CheckContentPaths.cmake](../cmake/CheckContentPaths.cmake))가 이 방향과 데이터 안의 접두어를 검사합니다.
- **테스트 전용 씬**: 테스트·골든·벤치마크만 쓰는 엔진 씬은 `content/scenes/`가 아니라 [tests/scenes/](../tests/scenes)에 둡니다. 런처와 DevTools 씬 목록에 나오지 않고, 테스트는 `PLANA_TEST_SCENE_DIR`로 물리 경로를 넘겨 엽니다. 엔진 씬과 같은 규칙(접두어, `game://` 금지, 정규 JSON, 시스템 접근 감사)을 적용받습니다. `content/scenes/`에는 사람이 열어 보는 씬(`default_sandbox`, look-dev)만 둡니다.
- **내장 도형·머티리얼**: 내장 도형은 별도 컴포넌트 없이 `StaticMesh`가 `engine://primitives/<도형>`(파일 없음)을 가리키고, `engine://materials/checker`가 기본 체커 머티리얼입니다(3.6 VFS). 모두 원점 중심·`+Y` 위·미터 단위이며 기본 충돌체 크기와 맞습니다: `box` 1m 정육면체(`Box`, `HalfExtents` 0.5), `sphere` 지름 1m(`Sphere`, `Radius` 0.5), `plane` 1m×1m 위(+Y)만 보이는 면, `capsule` 반지름 0.5m·전체 높이 2m(`Capsule`, `Radius`·`HalfHeight` 0.5), `cylinder` 반지름 0.5m·높이 1m(`Cylinder`, 같은 값), `cone` 밑면 반지름 0.5m·높이 1m, `ramp` 1m 정육면체 안의 쐐기로 정면(+Z)으로 갈수록 높아짐(크기 1에서 45도, `Transform` 배율로 경사 조절). 원뿔·경사로는 분석적 충돌 형상이 없어 `Collider`를 `ConvexHull`로 두고 `mesh_asset_path`에 같은 키를 넣습니다(`StaticTriangleMesh`도 같은 키 허용).

### `interface-only-inheritance`: 인터페이스 전용 상속
- 동작 공유는 상속이 아니라 조합과 자유 함수로 합니다.
- `cmake/CheckArchitecture.cmake`는 기본 클래스 절을 선언 줄에서만 읽으므로 줄을 나누지 않습니다. 서드파티 base 예외는 `THIRD_PARTY_BASE_REGEX`(지금은 `JPH::`, `Catch::`)에 맞는 base를 `src/`·`tests/`의 어댑터에서만 허용합니다.

### `scheduled-systems`: 스케줄된 시스템
- 게임 모듈은 `IGameModule::OnRegisterSystems`에서 받은 `gameplay::GameSystemRegistrar`로만 시스템을 추가합니다. 엔진 시스템 앵커(단계별 `After`/`Before` 기준 이름)는 [GameModule.h](../engine/gameplay/include/plana/gameplay/GameModule.h)에 있습니다.
- 스케줄러 동작(선언 검사, 일시정지 틱 건너뛰기, RenderSync/Render의 구조 변경 금지, 월드 단위 데이터는 `World::SetResource`, 엔티티 단위는 컴포넌트)은 3.3 "시스템 스케줄러 & 리소스"가 원본입니다.

### `workflow`: 작업 흐름
- **빌드할 수 없는 곳(클라우드 세션)**: vcpkg 소스 다운로드가 막혀 전체 빌드는 CI에서만 돕니다. 푸시 전에 `scripts/quick_check.sh`로 바뀐 파일만 포맷·clang-tidy(사용자 정의 검사 포함) 검사를 합니다. clang-tidy가 파일을 파싱하므로 일반 C++ 컴파일 오류도 여기서 잡힙니다. Vulkan·SDL3·fastgltf처럼 여기 없는 헤더가 필요한 파일은 건너뜀으로 표시되고 CI가 검사합니다. 도구(clang-format 22.1.3, clang-tidy 22.1.8)와 헤더는 첫 실행 때 `build/quick_check/`에 받습니다.
- **측정과 추정 구분**: 원인·효과를 보고할 때 직접 잰 값(명령·프레임 수·수치)과 코드만 읽고 세운 추정을 나눠 씁니다. 다른 에이전트가 넘긴 단서도 확인 전에는 추정으로 다룹니다.
- **나중에 발견된 회귀 표시**: 앞선 PR이 만든 버그를 고치는 PR은 본문에 `Fixes-regression-from: #N` 줄을 씁니다(여러 개면 `#12, #34`). 원인 PR을 모르면 쓰지 않습니다. 이 줄만이 CI가 못 잡은 실수를 세는 근거입니다.
- **품질 추세 보고**: `scripts/ci/quality_trend.py`가 기간(KST 주 또는 일)별로 첫 CI 통과율, 실패 실행이 있는 PR 비율, PR당 추가 커밋, 변경 줄 수, 나중에 발견된 회귀 수, 통과한 PR CI 실행 시간(중앙값·느린 10%), 같은 코드에서 실패와 통과가 둘 다 나온 커밋(불안정 테스트) 수, main 실패 실행 수와 기간 끝 main의 테스트 밀도·중복 비율·가장 큰 파일·2000줄 넘는 파일 수·함수 크기 예외 수를 표로 내고, 최근 28일 main 커밋 수 × 현재 줄 수로 매긴 핫스폿 파일 10개를 덧붙입니다. `.github/workflows/quality-trend.yml`이 매주 월요일 09시(KST)와 수동 실행 때 작업 요약에 보고만 하고 실패하지 않습니다. 매번 git과 GitHub API에서 다시 계산하므로 저장하는 상태가 없습니다. 검사가 늘면 CI 실패 기회도 늘고 푸시 전 로컬 검사는 실패를 CI에서 감추므로, 첫 CI 통과율은 회귀 열과 함께 읽습니다.
- **입력 고정 비교**: 결정성·전후 비교는 같은 빌드, 같은 씬 파일, 같은 콘텐츠로 돌립니다. 두 실행 사이에 무엇이 바뀌었는지(커밋, 씬 값, 셰이더 빌드)를 먼저 확인합니다. 입력이 바뀐 두 실행의 차이는 결정성 문제의 근거가 아닙니다.
- **PC 세션 git 정리**: `.claude/settings.json`이 안전한 git 명령(`git fetch --prune`, `git pull --ff-only`, `git worktree list/prune/remove`, `git branch -d`, `claude/*` 브랜치 삭제·push)을 미리 허용합니다. 사용자에게 명령을 대신 실행해 달라고 하지 않도록 `git -C <경로>` 대신 저장소 루트에서 이 형태 그대로 실행합니다.
- **build/와 scratch/**: `build/`에는 빌드만 둡니다(프리셋 빌드 폴더, 워크트리, `quick_check/`). 캡처·lookdev·영상·로그·임시 파일 같은 출력은 저장소 루트의 `scratch/`(gitignore)에 쓰고, 이 폴더는 언제든 통째로 지워도 됩니다.
- **잔여물 정리**: `python scripts/clean_build.py`가 지울 후보를 크기와 함께 보여 주기만 하고 아무것도 지우지 않습니다. 목록을 확인한 뒤 필요 없는 것만 직접 지웁니다(워크트리는 `git worktree remove <경로>`). 후보는 main에 병합됐거나 원격 브랜치가 사라졌거나 detached인 `build/` 아래 워크트리(커밋 안 된 변경이 있으면 남김), 14일(`--build-days`) 넘게 안 쓴 빌드 폴더(`CMakeCache.txt`가 있는 폴더), 7일(`--output-days`)이 지난 `scratch/` 출력(최상위 파일과 각 폴더 바로 아래 항목)입니다. `quick_check/`는 지우지 않고, 그 밖의 항목은 "not managed"로 목록에만 남깁니다. 런처 머리말과 `scripts/quick_check.sh` 끝에서 `--warn`이 끝난 워크트리나 5 GB 넘는 잔여물을 한 줄로 알리고, 런처 메뉴 [5] build 정리 목록이 같은 목록을 보여 줍니다.
- **빈 폴더 지우기**: `python scripts/clean_build.py --remove-empty-dirs`가 저장소 안의 빈 폴더를 깊은 곳부터 바로 지우고 지운 경로를 출력합니다. 빈 폴더는 담긴 것이 없고 git이 추적하지 않아서 목록 확인 없이 지웁니다. `.git`, git이 무시하는 폴더(`build/`, `scratch/`, `downloads/`, `content/local/` 등), 안에 `.git`이 있는 다른 저장소는 들어가지 않습니다. 그 안의 빈 폴더는 도구가 일부러 만든 자리라 지워도 다시 생기기 때문입니다. 런처 메뉴 [5]가 목록을 보여 준 뒤 이것을 실행합니다.

### `vulkan-in-rhi`: Vulkan은 `engine/rhi/src` 안에만
- **목적**: 지금은 PC Vulkan 단일 백엔드지만(3.2), 나중에 DX12·Metal·콘솔 백엔드를 붙일 때 `engine/rhi/src/` 옆에 새 구현을 추가하는 일로 끝나게 합니다. Vulkan 호출이 렌더러·런타임·툴로 퍼지면 그 파일을 모두 고쳐야 합니다.
- **현재 상태(2026-12-03 확인)**: Vulkan API 호출은 `engine/rhi/src/`의 `Device.cpp`·`CommandList.cpp`·`DeviceInternal.h`·`VmaUsage.cpp`에만 있고, `plana_rhi`가 `Vulkan::Headers`·`volk`·VMA를 `PRIVATE`로 링크합니다. 나머지 모듈은 `rhi::` 핸들과 열거형만 씁니다.
- **검사 범위**: `engine/`·`tools/`·`games/`·`tests/`의 C++ 파일에서 Vulkan/volk/VMA `#include`, `vk*`·`Vk*`·`VK_*`·`vma*`·`Vma*`·`volk*`·`SDL_Vulkan_*` 이름, 그리고 `engine/rhi/CMakeLists.txt` 밖의 `Vulkan::`·`volk::`·`VulkanMemoryAllocator` 링크를 막습니다. 문자열과 `//` 주석은 보지 않으므로 "VkDrawIndexedIndirectCommand와 같은 배치" 같은 설명은 괜찮습니다.
- **검사하지 않는 Vulkan 흔적(백엔드 추가 시 손볼 곳)**: 공개 `rhi` API의 SPIR-V 전제(`CreateShader(SpirvWords)`, `ShaderCompiler`의 `SpirvWords`/`SpirvEntryPoint`), 창 생성 플래그 `WindowConfig::VulkanSurface`(SDL_WINDOW_VULKAN), DevTools의 `ImGui_ImplSDL3_InitForVulkan`(입력 연결만, 그리기는 `rhi`), Slang 셰이더의 `[[vk::binding]]`·`[[vk::push_constant]]` 속성과 한 바인딩에 여러 타입 배열을 겹치는 Bindless 배치, 로그·CLI 문구의 "Vulkan 1.3". 새로 만들지는 말고, 백엔드를 추가할 때 함께 중립 이름으로 바꿉니다.
- **Vulkan 전용 기능이 필요할 때**: 렌더러에서 `Vk*`를 직접 쓰지 말고 `rhi`에 중립 타입·함수(`rhi::Format`, `ResourceState`, `CommandList` 메서드처럼)를 추가합니다. 다른 API에 대응물이 없는 기능은 `DeviceProperties`의 `Supports*` 플래그로 노출합니다(`SupportsBindless` 선례).

### `tuning-single-source`: 튜닝 값은 한 곳에만
- **목적**: 같은 튜닝 값이 C++ 기본값과 JSON 두 곳에 있으면, 한쪽만 고친 AI는 "바꿨는데 안 바뀐다"를 겪거나 테스트·실행이 서로 다른 값으로 돕니다.
- **규칙**: 프로필 튜닝 저장소(`world::ProfileTuningStore`)의 코드 쪽 값은 `Params{}` 하나뿐이고, 이름은 `ProfileTuningPolicy::DefaultProfile`(기본 `"default"`, 차량은 `"sports_coupe"`)입니다. 다른 프로필은 JSON에만 둡니다. 런타임은 시작할 때 등록된 모든 도메인 파일을 읽으므로 실행 중 값은 항상 파일 값입니다.
- **검사**: CTest의 정적 설정 감사(`TestWorldEcsAndScene.cpp`의 "Static audit of all declarative scene and config JSON files")가 `content/config/`와 게임 `content/config/`의 모든 파일을 해당 저장소로 읽고, 파일의 기본 프로필(엔진 튜닝은 `engine` 절, SpringBone·표면·입력 바인딩은 전체)이 코드 기본값과 같은지 필드마다 비교합니다. 감사 목록에 없는 설정 파일은 실패하므로 새 설정 파일은 이 감사에 추가합니다.
- **값을 바꿀 때**: DevTools나 `tuning.patch`로 조정한 값을 파일에 저장했다면 같은 커밋에서 구조체 기본값도 바꿉니다. 이름 있는 프로필 값만 바꿨다면 파일만 고칩니다.

### `json-keys-from-names`: JSON 키는 C++ 이름에서
- **목적**: 키를 따로 적으면 파일마다 철자가 갈라지고 패치가 두 철자를 받게 됩니다. C++ 이름만 보면 키를 정확히 알 수 있게 합니다.
- **규칙**: `TypeBuilder::Field("Member", &Type::Member, ...)`(중첩은 `Field("Outer.Inner", &Type::Outer, &InnerType::Inner, ...)`)만 씁니다. 키는 `core::JsonKeyFromCppName`이 만듭니다: 대문자 앞에 `_`, `.`은 `_`, 전부 소문자(`ChassisMassKg` → `chassis_mass_kg`, `Shading.AmbientScale` → `shading_ambient_scale`). `TypeDescriptor::FindField`와 패치는 이 키만 받습니다.
- **enum 값**: JSON 철자는 열거자 이름 그대로입니다(`ShadingModelOverride::LitPbr` → `"LitPbr"`). `TypeBuilder::EnumField`와 `core::EnumName`/`core::EnumFromName`([engine/core/include/plana/core/EnumNames.h](../engine/core/include/plana/core/EnumNames.h))이 열거자에서 이름을 만들므로 이름표를 따로 두지 않으며, 정수는 받지 않습니다. 끝의 `Count` 표지는 값이 아닙니다. 로그·`Inspect()`에 enum 이름을 쓸 때도 `XToString` switch를 만들지 않고 `core::EnumName`을 씁니다. 엔진 enum의 `switch`는 `default:` 없이 모든 열거자를 나열하므로(clang-tidy `custom-enum-switch-default`), 열거자를 추가하면 처리해야 할 모든 `switch`가 컴파일 경고(`-Wswitch`)로 드러납니다. 범위 밖 값의 대비 동작은 `switch` 뒤에 둡니다.
- **멤버 이름을 바꾸면 파일 형식도 바뀝니다**: 같은 커밋에서 `content/` 파일의 키를 함께 바꿉니다. CTest 설정 감사와 씬 감사가 모르는 키를 실패로 잡습니다.

### `names`: 이름
- **목적**: 에이전트와 JSON 파일은 이름만 봅니다. 한 단어가 두 뜻이거나(`CharMat`은 물리 재질, `LocalMat`은 행렬), 단위나 수명이 이름에 없으면 AI가 추측하다 틀립니다. 그래서 이름 규칙은 문서보다 검사에 두고, 검사가 실패할 때 바꿀 이름을 알려 줍니다.
- **약어**: 단어는 끝까지 씁니다(`Idx` 대신 `Index`, `Prev` 대신 `Previous`). 약어는 AI가 뜻을 짐작해야 하고(`Mat`은 행렬도 재질도 됨), 같은 뜻을 두 철자로 쓰게 만듭니다. 남기는 것은 누구나 같은 뜻으로 읽는 짧은 형태(`Min`, `Max`, `Id`, `Uuid`, `Uv`, `Rgb`, `Gpu`, `Cpu`, `Fps`, `Ptr`, `Ref`, `Info`, `Params`, `Impl`, `Ui`, `Lod`, `Ik`, `Hdr`, `Lut`, 파일 형식 이름)와 단위 접미사뿐입니다. 금지 목록과 대신 쓸 단어는 `cmake/CheckStyle.cmake`의 `BANNED_ABBREVIATIONS`가 원본이고, 외부 라이브러리 API 이름만 `EXTERNAL_NAMES`에 둡니다(외부 이름은 철자를 바꾸지 않고 이 목록에 추가합니다). 약어 뒤에 숫자가 와도 약어로 봅니다(`Idx0` 대신 `Index0`). 수학 타입 `Vec2`~`Vec4`, `Mat3`, `Mat4`와 색 표준 `Rec709`, `Rec2020`은 한 단어로 칩니다. 검사는 코드의 이름만 보고, 주석과 문자열(원시 문자열 포함)은 보지 않습니다.
- **단위 접미사**(새 필드는 이 철자만): `M`, `Mm`, `Kg`, `Sec`, `Ms`, `Deg`, `Rad`, `Mps`, `Mps2`, `Kmh`, `Hz`, `Nm`, `N`, `Ns`, `Rpm`, `Ev`, `Ev100`, `Lux`, `Lm`, `Nits`, `Pixels`, `Frames`, `Ticks`, `PerSec`, `PerM`, `PerMps`. 단위가 없는 양은 `Scale`, `Ratio`, `Strength`, `Factor`, `Multiplier`, `Coefficient`, `Weight`, `Fraction`, `Blend`, `Alpha`, `Exponent`, `Saturation`, `Tint`, `Color`, `Opacity`, `Albedo`, `Phase`, `Input`, `Direction`, `Axis`, `Normal`, `Contrast`, `Friction`, `Restitution`, `Deadzone`, `Pivot`, `Split`로 끝냅니다. 목록은 `tests/TestUnitSuffixes.cpp`가 원본입니다.
- **단위 없는 기존 이름**: 규칙 전에 생긴 이름(`NearPlane`, `Radius` 등)은 테스트의 `LegacyFieldsWithoutUnit`에 있고, 그 목록은 줄어들기만 합니다. 이름을 고칠 때는 JSON 키도 바뀌므로(`json-keys-from-names`) 같은 커밋에서 `content/` 파일을 함께 옮기고 목록에서 지웁니다.
- **각도 타입**: 반사되는 각도 필드는 `core::Degrees`/`core::Radians`(`plana/core/Angle.h`)입니다. f32와 서로 암시적으로 바뀌지 않으므로 삼각함수·쿼터니언·Jolt에 넘길 때 `core::ToRadians(X).Value`처럼 변환이 코드에 드러납니다. 각속도(`...DegPerSec`, `AngularVelocityRad` 같은 rad/s)는 각도가 아니라 f32로 둡니다. 변환 상수는 `glm::radians`와 같아서 바꿔도 결과가 비트 단위로 같습니다.
- **타입 접미사의 뜻**: (예전에는 같은 종류의 값이 `Config`/`Settings`/`Params`로 섞여 있어서 핫 리로드되는 값인지 알 수 없었습니다.)
  - `Config`: 시스템을 만들 때 넘기는 값(`RuntimeConfig`, `RendererConfig`). 시스템이 살아 있는 동안 바뀌지 않습니다.
  - `Params`: `content/config` 튜닝 프로필의 값과 그 일부(`VehicleTuningParams`, `ToonShadingParams`, `GamepadCurveParams`). 핫 리로드와 `tuning.patch`로 바뀝니다. `Gpu*Params`는 셰이더 상수 블록입니다.
  - `Settings`: 렌더러나 디버그 그리기가 매 프레임 읽는 값(`render/RenderSettings.h`의 `Render*Settings`, `PhysicsDebugDrawSettings`). 보통 런타임이 `Params`에서 만듭니다.
  - `Description`: 리소스를 만들 때의 설명이나 바이너리 파일의 레코드 하나(`TextureDescription`, `MeshHeaderBinaryDescription`).
  - `Options`: 한 번의 호출이나 명령줄 실행의 입력(`GltfCookOptions`, `CliOptions`).
  - `State`: 시스템이 가진 바뀌는 런타임 상태.
  - `Info`: 조회 결과로 돌려주는 읽기 전용 사실.
- **반사 대상**: 씬 파일에 저장되는 `*Component`와 튜닝 파일에 저장되는 `*Params`만 `TypeBuilder`로 반사합니다. 그래서 `Config`·`Settings`가 파일이나 패치로 바뀌는 일은 생기지 않습니다.
- **렌더 헤더**: 매 프레임 스냅숏은 `render/RenderScene.h`(`RenderScene`, `RenderObject`, `RenderLocalLight`), 카메라는 `render/CameraData.h`, 룩 설정은 `render/RenderSettings.h`에 있습니다. 파일 이름이 안에 든 주 타입 이름입니다.
- **검사**: `cmake/CheckArchitecture.cmake`가 동의어 접미사(`Parameters`, `Param`, `Configuration`, `Cfg`, `Setting`, `Prefs`, `Opts`, `Option`, `Props`)와 `TypeBuilder<X>`의 `X`가 `Component`나 `Params`로 끝나는지 봅니다. 접미사가 뜻에 맞는지는 리뷰에서 봅니다.

### `source-conventions`: 외부 형식 변환은 한 파일에
- **목적**: MMD(왼손 좌표계, 모델이 -Z를 봄, 1단위 = 8 cm), Unity(VRM 0.x, 왼손 좌표계), -Z를 보는 glTF(VRM 0.x, 일부 Mixamo)는 부호와 축이 다 다릅니다. 이 변환이 여러 파일에 흩어져 있으면 AI가 한 곳만 고치거나 부호를 한 번 더 뒤집습니다(VMD 카메라 각도 버그).
- **원본**: [SourceConventions.h](../tools/cooker/include/plana/cooker/SourceConventions.h)의 표와 `conventions::` 함수(`MmdPositionToEngine`, `MmdRotationToEngine`, `MmdCameraToEngine`, `MmdLightTravelToSunDirection`, `UnityVectorToGltf`, `TurnToPositiveZ`, `TurnToPositiveZMatrix`). VMD·SpringBone·glTF 쿠커는 이 함수만 부릅니다. PMX는 `scripts/convert_pmx_to_gltf.py`가 같은 MMD 미러로 glTF를 만들고, 두 쪽의 정답 테스트가 같은 숫자를 씁니다.
- **검사**: `cmake/CheckArchitecture.cmake`가 `tools/cooker`에서 이 파일 밖의 벡터 성분 단항 마이너스(`-V.z`, `-A[2]`), `CanonicalZero(-`, `conventions::` 없는 `MmdUnitToMeters`를 막습니다. 정답 테스트는 `tests/TestSourceConventions.cpp`(모델 정면 -Z → +Z, 45도 회전 부호, VMD 카메라 거리 -45 → 정면 3.6 m, 음수 X 각도면 카메라가 위에서 내려다봄, VMD 조명 방향 반전, Unity Z 미러, -Z 모델의 왼손이 +X로)와 `tests/scripts/test_pmx_converter.py`의 `SourceConventionTest`입니다.
- **런타임 쪽 절반**: 카메라 궤도 값(`CameraOrbit` 채널)을 위치로 바꾸는 `Ry * Rx * Rz` 조합은 `RuntimeTimeline.cpp`의 `CameraOrbitRotation`에 있고, 정답 테스트가 같은 조합으로 결과를 확인합니다.

### `no-milestone-labels`: 코드에 마일스톤 이름을 쓰지 않음
- **목적**: `M7 path`, `M8 R2`, `Legacy M1/M2` 같은 주석은 코드가 지금 무엇을 하는지 대신 언제 들어왔는지를 말합니다. AI는 그 뜻을 알려고 ROADMAP과 기록을 뒤지게 되고, 시간이 지나면 이미 끝난 일을 앞으로 할 일처럼 말하는 주석이 남습니다(`Runtime::GetAudio` 주석은 소리 카드 출력이 들어온 뒤에도 "출력이 생길 때까지 항상 오프라인"이라고 했습니다).
- **규칙**: `engine/`, `tools/`, `games/`, `tests/`, `scripts/`의 주석·문자열·이름·파일 이름은 동작이나 기능을 이름으로 말합니다("예전 경로(clamp 없는 히스토리)", `TestStageTimeline`, `stage_timeline.scene.json`). 아직 없는 기능은 "planned"로 적고, 어느 단계에서 만들지는 ROADMAP에만 둡니다. 마일스톤 번호는 바뀔 수 있으므로 테스트·씬·콘텐츠 이름에 넣으면 다른 일을 가리키게 됩니다.
- **검사 범위**: `cmake/CheckArchitecture.cmake`가 (1) 주석(`//`, `#`)·문자열·Markdown 제목 뒤의 `M` + 숫자, (2) 어디에 있든 이름 속 라벨(`m8_stage`, `plana-m5-ik`, `MakeM5SceneConfig`, Catch2 태그 `[m8]`), (3) 위 폴더의 파일 이름(`TestStageM8`, `build_m6_toon_kit`)을 찾습니다. 셰이더 지역 변수(`float3 M1`)와 단위 접미사(`VolumeM3`) 같은 코드는 걸리지 않습니다. 옛 이름을 고쳐 쓰는 `scripts/migrate_scenes.py`와 그 테스트는 검사하지 않습니다. 씬이 가리키는 콘텐츠 파일 이름을 바꾸면 `scripts/migrate_scenes.py`의 `RENAMED_ASSET_KEYS`에 옛 키를 더합니다.

### `doc-paths-exist`: 문서가 가리키는 경로는 존재
- **목적**: 문서의 경로는 AI가 가장 먼저 따라가는 길입니다. 지워진 골든 이미지나 옮겨진 씬을 가리키면 없는 파일을 찾느라 시간을 쓰거나 같은 이름으로 새로 만들게 됩니다.
- **규칙**: Markdown 문서(루트 `*.md`, `docs/`, `games/`)에 적은 저장소 경로는 실제로 있어야 합니다. 파일을 옮기거나 지우는 변경에서 그 파일을 가리키는 문서도 함께 고칩니다. `<이름>`, `*`, `{a,b}` 같은 자리표시자가 있으면 그 앞 폴더까지만 확인합니다.
- **예외**: `cmake/CheckDocPaths.cmake`의 짧은 목록에만 둡니다. 빌드나 사용자가 만드는 폴더(`content/local`, `content/cooked`), 계획 중인 경로, 경로가 아닌 이름(MCP `tools/list`)입니다. 목록에는 이유를 함께 적습니다.

### `function-size`: 함수는 200줄 이하
- **목적**: 긴 함수는 AI가 맥락을 잃고 엉뚱한 곳을 고치는 대표 원인입니다. 단계마다 이름 있는 함수로 나누면 읽을 범위가 줄고, 단계 이름이 곧 목차가 됩니다.
- **나누는 방법**: 동작을 바꾸지 않는 기계적 이동을 먼저 합니다. 여러 단계가 함께 쓰는 지역 상태는 작업 구조체(`GltfCookJob`, `RenderExtractContext`, `Renderer::ImplState::FrameState`)에 모으고, 각 단계 함수 첫머리에서 예전 이름으로 다시 묶어 옮긴 코드를 그대로 읽히게 합니다.
- **기존 예외**: 한도를 넣을 때 200줄을 넘던 함수에는 `// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.`가 붙어 있습니다. 그 함수를 크게 고칠 때 함께 나누고 표시를 지웁니다.
- **래칫**: 표시 개수는 `cmake/CheckArchitecture.cmake`의 `FUNCTION_SIZE_MARKER_MAX`를 넘을 수 없습니다. 표시를 지울 때 이 숫자를 고칠 필요는 없고, 가끔 현재 개수로 낮춥니다. 숫자를 올리는 변경은 하지 않습니다.
- **검사 범위**: CI의 clang-tidy 전체 설정이 줄 수를 봅니다(`scripts/quick_check.sh`는 `custom-*` 검사만 돌립니다).
