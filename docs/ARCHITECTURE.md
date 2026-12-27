# PlanaEngine Architecture

이 문서는 모듈 경계, 데이터 흐름, 여러 모듈에 걸친 결정과 그 이유만 적습니다.
코드를 읽어도 알 수 없는 것, 특히 **일부러 두지 않은 것**이 중심입니다.
기능의 동작(형식, 수치, 순서)은 코드와 테스트가, 에이전트 도구의 쓰임은 도구 설명이, 규칙은 [AGENTS.md](../AGENTS.md)가 원본입니다.
엔진을 C++에서 Rust로 옮기는 중입니다.
제목에 "C++ 기준"이 붙은 절은 아직 C++ 버전의 설명이라, 이유와 경계만 따르고 타입 이름, 파일, 명령은 따르지 않습니다.
모듈의 이식이 끝나면 그 절을 Rust에 맞게 다시 씁니다.
적힌 것은 지금 있는 것이고, 아직 없는 것만 `(예정)`으로 표시합니다.

---

## 1. 설계 철학

프라나 엔진(PlanaEngine)은 실사 PBR과 하이엔드 서브컬처(Toon) 표현을 아우르는 오픈월드 게임 엔진이고, **AI 에이전트와 사람이 같은 인터페이스로 제작·제어·검증**하도록 설계합니다.

1. **Diff 친화적 데이터**: 씬, 프리팹, 재질, 튜닝의 원본은 JSON이고, 바이너리는 쿠커가 결정적으로 만드는 캐시입니다.
   시작할 때 정해져 그 뒤로 바뀌지 않는 값은 `Config`, 실행 중 바꾸는 게임 전체 값은 `Tuning`입니다.
2. **Headless-First와 결정성**: 모든 코어 기능은 창 없이 돌고(전용 서버의 기반), 같은 빌드·같은 플랫폼에서 결정적이라 AI가 버그를 그대로 재현합니다.
3. **에이전트 제어 평면**: AI는 실행 중인 엔진을 `plana::agent`로 조회·수정·캡처·플레이합니다.
   주 작업 방식은 게임을 플레이하며 Editor의 AI 채팅으로 고치는 것입니다.
4. **폐쇄 루프 검증**: 빌드, 테스트, 골든 이미지, 성능 점검을 AI가 스스로 끝낼 수 있어야 합니다.

---

## 2. 모듈 구조 (C++ 기준)

```mermaid
flowchart TD
    subgraph Tools
        Games["games/*"]
        CLI["cli"]
        Editor["editor"]
        Agent["agent"]
        Launch["launch"]
        Cooker["cooker"]
        Launcher["launcher"]
    end
    subgraph Composition
        Runtime["runtime"]
        Gameplay["gameplay"]
        RenderExtract["render_extract"]
    end
    subgraph Simulation
        AI["ai"]
        Navigation["navigation"]
        Physics["physics"]
        Anim["anim"]
        Water["water"]
        Landscape["landscape"]
        Weather["weather"]
        Net["net"]
    end
    subgraph Presentation
        Render["render"]
        Particles["particles"]
        UI["ui"]
        Audio["audio"]
        Video["video"]
    end
    subgraph Base
        World["world"]
        Asset["asset"]
        RHI["rhi"]
        Platform["platform"]
    end

    Games --> Gameplay
    Games -.->|dev build| CLI
    CLI --> Launch & Editor
    Editor --> Agent --> Runtime
    Launch --> Runtime
    Cooker --> Asset
    Launcher --> RHI
    Runtime --> Gameplay & RenderExtract & UI & Audio & Video & Net
    Gameplay --> AI & Anim & Water & Weather
    RenderExtract --> Render & Water & Landscape & Weather & Particles
    AI --> Navigation --> Physics
    Water & Landscape --> Physics
    Physics & Anim --> World & Asset
    Anim --> Weather
    Weather --> World
    UI & Net --> World
    Audio & Video --> Asset
    Render --> Asset & RHI
    Particles & World & Asset & RHI --> Platform
```

화살표는 "닿을 수 있다"이고 다른 경로로 닿는 간선은 뺐습니다(`core`는 생략).
Simulation 모듈은 게임 `World`를 읽고 고정 틱에서 돌며, Presentation 모듈은 스냅샷·`UiWorld`·스트림만 다루는 출력이라 `gameplay`에서 링크할 수 없습니다.

### 2.1 모듈 의존성 표 (C++ 기준)

원본은 [cmake/ModuleDependencies.cmake](../cmake/ModuleDependencies.cmake)입니다.
실제 링크가 목록과 다르면 CMake 구성이 실패하고, 이 표나 위 그림이 목록과 다르면 아키텍처 검사(CI의 Lint)가 실패합니다.
소스는 `engine/<모듈>`, 쿠커·Editor·CLI는 `tools/`에 있습니다.
표의 칸은 영어로 적습니다(CMake가 한글이 든 줄을 읽지 못함).

| Target | Holds | Allowed Engine Dependencies |
| --- | --- | --- |
| `plana::core` | Reflection, `Result`, `Json`, `Uuid`, `StringId`, `AssetPath` | *(none)* |
| `plana::platform` | Window, input, files, child processes, downloads, crash reports | `core` |
| `plana::asset` | CPU-only async asset loading | `core`, `platform` |
| `plana::rhi` | Thin Vulkan 1.3 + VMA + Slang | `core`, `platform` |
| `plana::render` | RenderGraph, PBR/Toon; draws only a `RenderScene` | `core`, `platform`, `asset`, `rhi` |
| `plana::particles` | `.particle.json`, GPU simulation | `core`, `platform` |
| `plana::world` | ECS, `SystemScheduler`, scenes, tuning | `core`, `platform` |
| `plana::physics` | Rapier, character controller, ragdoll | `core`, `platform`, `asset`, `world` |
| `plana::anim` | Humanoid animation, IK, `SpringBone` | `core`, `platform`, `asset`, `world`, `weather` |
| `plana::audio` | Mixing without a sound device, HRTF, reverb | `core`, `platform`, `asset` |
| `plana::video` | AV1 reading and decoding | `core`, `asset` |
| `plana::net` | Packets, connections, state replication, who is in a multiplayer game | `core`, `platform`, `world` |
| `plana::ui` | `UiWorld`, layout, text | `core`, `platform`, `world` |
| `plana::navigation` | NavMesh, path following | `core`, `world`, `physics` |
| `plana::ai` | Sight and hearing, behavior state machines | `core`, `platform`, `world`, `physics`, `navigation` |
| `plana::water` | Rivers, still water and the sea: surface, depth and flow at a place, buoyancy, what touches the surface | `core`, `platform`, `asset`, `world`, `physics` |
| `plana::landscape` | Look of terrain, and the grass and flowers on it | `core`, `world`, `physics` |
| `plana::weather` | The scene's weather: its blend from one kind to another, wet and snowy ground, lightning | `core`, `world` |
| `plana::gameplay` | API for games (`IGameModule`), camera rigs, game state | `core`, `platform`, `asset`, `world`, `physics`, `anim`, `navigation`, `ai`, `water`, `weather` |
| `plana::render_extract` | World to `RenderScene` | `core`, `platform`, `asset`, `render`, `particles`, `world`, `physics`, `anim`, `water`, `landscape`, `weather` |
| `plana::runtime` | Composition root, cross-module systems | `core`, `platform`, `asset`, `rhi`, `render`, `particles`, `world`, `physics`, `anim`, `audio`, `video`, `gameplay`, `render_extract`, `ui`, `navigation`, `ai`, `water`, `landscape`, `weather`, `net` |
| `plana::launch` | Options that every program has, entry point of a shipped game | `core`, `platform`, `gameplay`, `runtime` |
| `plana::agent` | Command registry, JSON-RPC, MCP, AI chat | `core`, `platform`, `asset`, `particles`, `render`, `audio`, `world`, `gameplay`, `render_extract`, `runtime` |
| `plana::cooker_lib` | Offline import, compression, packaging | `core`, `platform`, `asset` |
| `plana::launcher_lib` | Installer and launcher: installs, updates and deletes released engines | `rhi` |
| `plana::editor` | The Editor: panels, dialogs, menus and shortcuts | `core`, `platform`, `asset`, `render`, `particles`, `world`, `physics`, `anim`, `ui`, `gameplay`, `render_extract`, `runtime`, `agent` |
| `plana::cli_lib` | `plana`, the program that opens every game while it is made | `core`, `platform`, `rhi`, `render`, `audio`, `gameplay`, `runtime`, `launch`, `agent`, `editor` |

게임(`games/*`)은 공유 라이브러리이고, 게임이 쓸 수 있는 모듈은 `engine/engine_library`가 다시 내보내는 것뿐입니다.
게임이 링크하는 엔진 모듈은 여기에 출시용 실행 파일의 `launch`가 전부입니다.

---

## 3. 모듈별 결정

### 3.1 `plana_core`, `plana_platform`

- **리플렉션**: 직렬화, Editor의 Details, 에이전트 스키마, 멀티플레이 복제가 `#[derive(Reflect)]` 하나에서 나옵니다.
  색 필드는 `linear_color`로 표시하며, 색 고르기와 스키마의 `x_linear_color`가 이 표시만 봅니다.
- **JSON은 자체 타입**: 파일을 다시 저장해도 글자가 그대로여야 하고(키 순서, `f32`의 가장 짧은 십진수), 오류가 줄과 칸을 말해야 해서 `serde_json`을 쓰지 않습니다.
- **수학도 자체 타입**: 결과가 C++ 버전과 비트까지 같아야 비교할 수 있습니다.
- **콘텐츠 경로**: 코드에 쓴 경로는 `new`(리터럴만), 파일에서 읽은 경로는 `from_text`, 실행 중에 만든 이름은 `in_game`입니다.
  게임 패키지는 앞의 것을 하나씩 담고, 마지막 것 때문에 게임 자신의 콘텐츠를 모두 담습니다.
- **로그**: `log` crate의 매크로를 쓰고, 분류는 crate 이름에서 나옵니다.
  시스템이 남긴 줄에는 시스템 이름과 틱이 붙습니다.
- **스레드**: `rayon`의 풀을 씁니다.
  풀에서 기다리는 스레드가 같은 풀의 일을 대신 하므로, 에셋 로드처럼 긴 일은 프레임과 다른 풀에서 돕니다.
- **창은 실행할 때 고릅니다**: 창과 게임패드는 SDL3(`sdl3` crate)이고, 창 없는 실행도 같은 `Platform`을 씁니다.
  창 없는 빌드를 따로 만들지 않습니다.
- **콘텐츠 읽기**: 폴더와 `.pak`은 `FileSystem` 하나가 같은 경로로 읽습니다.
  다른 모듈은 `Files` trait만 받으므로 테스트는 `MemoryFiles`를 넣습니다.
  쓰기는 임시 파일을 완성한 뒤 바꿔 끼우므로, 도중에 꺼져도 반만 쓴 파일이 남지 않습니다.
- **파일 감시**: 폴더의 변경은 OS가 알려 주고(`FolderWatcher`), 에셋처럼 정해진 파일은 시각과 크기를 비교합니다(`FileWatcher`).
- **다른 프로그램**: 시작한 프로그램은 엔진이 꺼지거나 크래시 나도 그 자식까지 함께 끝나고, 엔진보다 오래 살아야 하는 것만 `launch`로 띄웁니다.
- **다운로드**: 인증서는 OS가 믿는 것을 쓰고, 끊긴 다운로드는 받은 곳부터 이어 받아 SHA-256으로 확인합니다.
- **크래시 리포트**: 핸들러를 설치한 프로그램에서는 `panic`도 크래시라서 리포트를 남기고 끝납니다.
  `platform`에서 `unsafe`는 OS와 SDL을 직접 부르는 `crash_calls.rs`, `process_tree.rs`, `sdl_calls.rs`에만 있습니다.

### 3.2 `plana::rhi`, `plana::render` (C++ 기준), `plana_render_extract`
- **백엔드 하나**: 멀티 백엔드 추상화 없이 Vulkan 1.3만 쓰고, 셰이더는 Slang 하나입니다.
  C++과 셰이더가 함께 쓰는 GPU 구조체와 상수는 `engine/render/shaders/GpuTypes.slang`에, 렌더 설정에도 나오는 모드는 `RenderModes.slang`에 한 번만 적습니다: C++은 이 파일들을 include하고 Slang은 import하므로 양쪽이 어긋날 수 없습니다.
  재질 바이너리는 끝에 필드를 덧붙여서만 늘립니다(이미 쿠킹한 에셋이 그대로 맞음).
- **렌더러는 월드를 모름**: `plana_render`는 `plana_render_extract`가 `Extract` 단계에서 만든 읽기 전용 `RenderScene`만 그립니다.
  시뮬레이션과 렌더링을 다른 스레드로 겹치기 위한 전제입니다.
  둘이 함께 쓰는 데이터는 `plana_render`의 `scene.rs`(장면), `settings.rs`(화면 설정), `camera.rs`에만 있습니다.
- **장면은 청한 프레임에만 만듦** (`plana_render_extract`, Rust): 그릴 쪽이 `RenderExtractor::request`로 화면 비율과 기록 여부를 정하면 `Extract` 단계가 장면을 만들고, `take_scene`으로 가져갑니다.
  청하지 않은 프레임은 아무것도 만들지 않습니다.
  지난 프레임의 위치와 포즈는 렌더러가 아니라 `MotionHistory`가 갖고 있어서, 창에 그리는 프레임(`HistoryUse::Record`)만 다음 프레임의 움직임이 됩니다.
  포즈 목록은 틱마다 한 번만 베끼고 그 틱의 모든 프레임이 함께 씁니다.
- **조명 경로 하나**: Clustered Forward+이고 G-버퍼는 없습니다.
  PBR, Toon, 반투명이 라이팅 코드를 공유하므로 광원·그림자·IBL·SSR은 한 곳만 고칩니다.
  반투명 커스텀 표면은 `Input.Behind`로 뒤에 있는 불투명 장면의 색과 위치를 읽어 굴절과 물속 흡수를 그리고, 반사는 엔진이 더하므로 셰이더에서 따로 그리지 않습니다.
  간접광은 굽지 않고 실시간 프로브 GI 하나로 하며, 레이 트레이싱이 없는 GPU는 IBL만 씁니다.
  안개를 둘러싼 빛도 프로브에서 읽고, 안개의 고정된 색은 프로브가 없는 곳에만 씁니다.
  반사는 GI와 같은 레이 장면을 추적하고, 광선이 닿은 곳이 지난 프레임에 보였으면 그 색을 씁니다.
  안 보인 곳만 조명을 계산합니다.
  High 품질에서는 거친 표면도 추적하되 네 픽셀에 하나씩만 쏘고, 나머지는 이웃과 지난 프레임에서 채웁니다.
  레이 트레이싱이 없으면 화면 안의 반사와 IBL만 남습니다.
  해 그림자는 같은 레이 장면으로 픽셀마다 광선 하나를 쏘아 구합니다.
  레이 트레이싱이나 TAA가 없는 화면, Toon과 반투명 표면, 안개와 파티클은 캐스케이드 그림자 맵을 읽습니다.
  Toon 캐릭터는 자기 그림자를 그림자 맵에서 받지 않습니다.
  얼룩이 지기 때문이고, 대신 빛을 등진 면을 램프의 그늘색보다 어둡게 칠합니다.
- **하늘은 텍스처나 대기 계산 중 하나**: 환경 엔티티에 `SkyAtmosphere`가 있으면 공기의 산란을 계산해 하늘을 그리고, 하늘 텍스처와 하늘색은 쓰지 않습니다.
  이때 방향광의 조도는 대기 밖의 값이고, 땅에 닿는 빛의 양과 색은 해의 높이로 정해집니다.
  하늘이 바뀌면 IBL을 일곱 프레임에 나눠 다시 만들고 완성된 뒤에 바꿔 끼웁니다.
  첫 프레임, 카메라 컷, 해가 한 번에 크게 옮겨진 때만 한 번에 만듭니다.
  그림 같은 색은 `SkyColors`가 해의 높이마다 정한 배수로 냅니다.
  구름은 높은 층 하나와 지평선의 구름 기둥 그림 한 장이고, 실행 중에 해와 하늘빛으로 칠합니다.
  최적화를 위해 볼륨 구름은 넣지 않습니다.
- **날씨는 씬에 하나**: 엔티티의 `Weather`에 적힌 값이 곧 날씨이고, 구름, 햇빛, 안개, 비와 눈, 바람, 소리, 젖거나 덮인 땅이 저절로 따라옵니다.
  씬이나 재질에 따로 켤 것은 없습니다.
  비나 폭풍우 같은 시작값은 `content/prefabs/weather/`의 prefab이고, 땅이 젖고 마르는 속도는 튜닝 `"weather"`에 있습니다.
  땅의 물과 눈은 `WeatherRuntime`에 쌓이므로 저장, 되감기, 리플레이가 이어집니다.
  떨어지는 비와 눈은 상태 없이 카메라 둘레에 그리고, 떨어지는 방향으로 본 깊이 맵 하나로 지붕 아래를 가립니다.
  하늘을 읽는 셰이더는 모두 `SkyLight.slang`을 거쳐 구름이 한 번만 적용됩니다.
- **캐릭터 변형은 프레임마다 한 번**: 컴퓨트 패스 하나가 모프와 스키닝을 계산해 정점 버퍼에 씁니다.
  그림자, 깊이, 메인 패스는 캐릭터를 움직이지 않는 메시와 똑같이 읽으므로, 버텍스 셰이더에 스키닝 코드를 넣지 않습니다.
- **렌더 설정의 자리**: 한 게임의 모든 씬이 함께 쓰는 값은 World 튜닝 `"render"`(`game://tuning/render.json`), 씬마다 다른 룩은 환경 엔티티의 `Toon`·`Fog`·`SkyAtmosphere`와 카메라 엔티티의 `PostProcess`·`Exposure`·`Projection`·`DepthOfField`, 재질 값은 쿠킹된 재질에 있습니다.
  한 구역의 룩은 `PostProcessVolume` 엔티티입니다.
  카메라의 `PostProcess`가 바탕이고, 볼륨은 값을 적은 항목만 우선순위 순서로 덮으며, 결과는 컴포넌트에 쓰지 않고 렌더러에만 넘깁니다.
  볼륨에 `Exposure`의 EV100이 없는 것은 의도한 것입니다: 조명에 곱해지는 값이라 구역 경계에서 바뀌면 TAA와 자동 노출이 쌓아 둔 값이 틀어지므로, 구역의 밝기는 노출 보정으로 바꿉니다.
  무엇을 그려 볼지(디버그 보기)도 튜닝 `"render"`의 `VisualizationMode` 하나입니다.
  보는 방식만 바꾸는 값(`VisualizationMode`, `DebugDraw`의 `ViewOption` 필드)은 파일에 저장하지 않고 되돌리기 기록에도 남기지 않습니다.
  Editor도 저장되는 곳으로 나눕니다: `Env. Mixer`는 씬에 저장되는 룩, Project Settings 창은 `tuning/`에 저장되는 튜닝입니다.

### 3.3 `plana_world` (ECS)

- **무엇이 ECS인가**: 씬에 저장되거나, 월드 좌표가 있거나, 많이 생기고 사라지는 게임 객체입니다.
  Render Graph, 오디오 믹서, 에셋 캐시 같은 것은 각 모듈의 자료구조입니다.
  월드를 모르는 모듈(`render`, `particles`, `audio`)이 스냅샷으로 받을 컴포넌트는 `world`에, 월드를 읽는 모듈의 컴포넌트는 그 모듈에 둡니다.
- **시스템 순서**: 단계(`SystemStage`)는 고정이고 새 기능은 기존 단계 안의 시스템으로 들어갑니다.
  `StateTransition`까지는 고정 틱마다, 나머지는 프레임마다 돌고, 밀린 틱은 상한까지만 따라잡고 버립니다.
  게임 시스템은 `Input`(조작), `PrePhysics`(물리 전에 움직이기), `PostPhysics`(물리 결과를 카메라보다 먼저 고치기), `Gameplay`(게임 규칙)에 들어갑니다.
  같은 단계에서는 시스템 함수의 매개변수가 읽고 쓰는 것이 순서를 정합니다.
  쓰는 시스템이 먼저, 읽는 시스템이 나중이고, 엔진과 게임이 같은 규칙을 씁니다.
  둘 다 쓰거나 서로가 쓰는 것을 읽어 접근만으로 정할 수 없으면 `after`·`before`를 적고, 없으면 스케줄이 만들어지지 않으며 오류가 두 시스템과 그 데이터를 말합니다.
  지난 틱의 값을 읽으려면 쓰는 시스템 앞이라고 `before`를 적습니다.
  엔진 시스템이 특정 컴포넌트를 가진 엔티티만 고치면 `writes_only_with`로 그 컴포넌트를 적습니다(카메라 리그는 카메라의 `Transform`만).
  그 컴포넌트를 쓰지도 읽지도 않는 시스템과는 순서가 저절로 정해져, 게임은 `after`·`before` 없이 다른 엔티티의 같은 데이터를 고칩니다.
  실제 순서와 이유는 `engine_state`의 `Systems`(`RunsAfter`)가 보여 주고, 바뀐 순서는 `games/<game>/tests/system_order.txt`(엔진은 `tools/playtest/tests/engine_system_order.txt`)의 파일 차이로 PR에 드러납니다.
  시스템 함수는 동사로 시작하고, 등록 이름은 crate와 함수의 이름에서 나옵니다(`horror_sample.use_doors`).
  `System`은 등록된 시스템에만 쓰고, 상태를 가진 서브시스템 객체는 `*Service`입니다.
- **상태 배치** (AGENTS.md 규칙 `ecs-state-placement`): 엔진 서비스는 저장·복제에 들어가지 않습니다.
  틱마다 바뀌는 상태는 World의 컴포넌트와 리소스에 두고, `World::capture_snapshot`이 전부 자동으로 담습니다.
  다른 라이브러리가 가진 상태(물리)는 서비스의 `capture`·`restore`(`Service` trait)가 함께 담습니다.
  파일·소리 출력·화면처럼 다음 틱의 결과를 바꾸지 않는 서비스만 `Saved = ()`로 아무것도 담지 않습니다.
  전역 변수(`static`)는 두지 않습니다: World마다 따로여야 하고, 게임 코드를 실행 중에 바꾸면 라이브러리마다 하나씩 생깁니다.
  다음 틱이 읽는 상태가 모두 엔티티와 게임 리소스에 있어야 그 셋이 완전합니다.
  `read_only`로 표시한 필드는 저장되지 않으므로, 세이브로 돌아와야 할 값에는 쓰지 않습니다.
  엔진 모듈만 쓰는 런타임 컴포넌트는 세이브에 들어가지 않습니다.
  플레이 진행이라 돌아와야 하면(`KinematicMover`의 원래 자세와 하던 움직임) `saved_in_game`으로 표시합니다.
- **컴포넌트 분리 기준**: 컴포넌트 하나는 같이 읽고 같이 쓰는 데이터입니다.
  쓰는 시스템이 다르거나 동시에 켤 수 있는 기능이면 나누고, 여럿 중 하나는 enum 필드입니다.
  골라 켜는 기능은 컴포넌트가 있으면 켜지고, 기본으로 켜진 성질만 bool 필드를 둡니다(`NotShadowCaster` 대신 `cast_shadows`).
  필요한 짝과 함께 둘 수 없는 짝은 `#[component(requires(..), conflicts_with(..))]`로 적습니다.
  빠진 것을 엔진이 대신 붙이지 않고 편집 전체를 거절합니다(Bevy와 다름).
  `Tag`는 찾기용 라벨이고 게임 규칙은 읽을 수 없습니다.
- **값 변경 감지**: `by_value` 컴포넌트는 `Tracked::set`과 `edit`으로만 바뀌고, 입력이 그대로면 동기화 시스템이 순회를 건너뜁니다.
- **생명주기**: 시스템의 구조 변경은 `Commands`에 쌓여 동기화 지점에서 반영되고, `World::spawn`·`despawn`을 바로 부르는 것은 틱 밖의 저작 변경뿐입니다.
  명령의 대상은 반영할 때 찾으므로 같은 틱에 스폰한 프리팹도 `EntityRef`로 가리킬 수 있고, 디스폰이 반영된 엔티티는 물리 쿼리에도 바로 걸리지 않습니다.
  게임은 엔티티를 프리팹으로만 만들고, 디스폰은 `ChildOf` 자손을 함께 지웁니다.
  엔진 상태 컴포넌트(`*Runtime`)는 따르는 컴포넌트와 함께 저절로 붙고 떨어지며, 주인 모듈은 값만 씁니다.
  훅과 옵저버는 없습니다: 새로 생기거나 사라진 것은 쿼리와 값 비교로 알아채야 호출 순서가 숨지 않고 리플레이가 맞습니다.
- **튜닝** (`#[resource(tuning = "이름")]`): 기본값은 코드에만 있고, 튜닝 파일은 기본값과 다른 필드만 담으며 없어도 됩니다.
  실행 중에 바꾸는 길은 런타임의 `patch_tuning`·`replace_tuning`뿐이라 리플레이가 같은 변경을 다시 합니다.
  엔티티마다 다를 수 있는 값은 컴포넌트 필드, 종류별 값은 프리팹, 구조가 있는 데이터는 에셋입니다.
  튜닝 프로필은 없습니다: 같은 값을 두 곳에서 고르면 어느 쪽이 이겼는지 따져야 합니다.
- **멀티플레이 공유**: 복제할 필드가 있는 컴포넌트나 엔티티를 움직이는 물리 바디가 있으면 저절로 공유됩니다.
  참가한 쪽에서도 같은 규칙이 돌지만 공유 엔티티의 스폰, 디스폰, 공유 컴포넌트의 추가와 제거는 호스트의 것만 반영됩니다.
- **씬과 레벨**: 씬(`.scene.json`)은 엔진이 저장하고 여는 단위이고, 레벨은 그중 플레이어가 한 장소로 플레이하는 씬입니다.
  코드와 데이터의 이름은 모두 `Scene`이고, 레벨은 게임을 설명하는 글과 런처에서만 씁니다.
- **씬·프리팹·UI 파일**: 기본값과 `Uuid`는 적지 않습니다.
  uuid는 이름에서 나오므로 같은 파일의 엔티티는 이름으로, 다른 파일의 엔티티나 이름이 겹치는 엔티티는 uuid로 가리킵니다.
  이름을 바꾼 엔티티에는 옛 `Uuid`(`scripts/content/entity_uuid.py`의 `uuid_from_name`)를 적어 두어야 세이브와 Fast Restart가 계속 맞습니다.
- **프리팹 변형**: 값만 조금 다른 종류(체력이나 색이 다른 적)는 프리팹을 복사하지 않고, 원본(`BasePrefab`)과 다른 것만 적은 프리팹 파일로 만듭니다(`prefab_create_variant`).
  엔티티는 원본에서의 이름으로 가리키고, 적은 필드는 통째로 바뀌며, 빼는 것은 `RemovedEntities`와 `RemovedComponents`에 적습니다.
  원본에 없는 것을 가리키면 오타와 구별할 수 없으므로 오류입니다.
  변형은 읽을 때 온전한 프리팹으로 채워지므로 스폰, 씬, 세이브는 변형을 따로 알지 못합니다.
  프리팹 안에 다른 프리팹을 넣거나 씬의 인스턴스마다 값을 바꾸는 기능은 없습니다: 값이 다르면 변형을 만듭니다.
- **대규모 좌표계** (AGENTS.md 규칙 `world-position-float64`): 월드와 물리는 `f64`이고 렌더링·오디오 직전에만 카메라·리스너 기준 `f32`가 됩니다.
  셰이더의 월드 좌표 무늬는 `WorldPatternPeriodM`마다 되풀이되는 값을 받고, 내비게이션 메시는 가까운 격자 원점에서 잰 `f32`입니다.
- **축** (AGENTS.md 규칙 `axis-convention`): 외부 모델은 쿠커가 한 번만 돌리고, 이미 `-Z`를 보는 VRM 0.x는 돌리지 않습니다.
- **트랜스폼 계층**: `Transform`은 부모(`ChildOf`) 기준이고, 월드 포즈 `GlobalTransform`은 저장하지 않으며 동기화 시스템(`sync_transforms`)만 씁니다.
  본을 따라가는 엔티티도 `ChildOf` + `BoneSocket`입니다.
  물리 바디, 캐릭터, `Animator`, 카메라 리그는 부모를 가질 수 없습니다.
- **따라가는 지연**: 대상을 조금 늦게 따라가는 움직임은 모두 `FollowLag` 하나입니다(자식은 부모를, 3인칭·고정 각도 카메라는 대상을 따라감).
  시스템 하나가 틱마다 뒤처진 거리를 계산하고, 자식은 `sync_transforms`가, 카메라는 리그가 벽 검사 전에 더합니다.
- **카메라**: 화면 카메라는 `choose_active_camera` 한 곳이 골라 `ActiveCamera` 리소스에 둡니다.
  전환은 활성 카메라를 바꾸는 것이고, 블렌드(`Camera`의 `blend_in_sec`)와 흔들림(`CameraShake`, 게임은 `CameraShakeRequest`만 보냄)은 그린 시점에만 적용됩니다.
  그래서 카메라의 `Transform`을 읽는 조준이나 판정은 흔들리지 않습니다.
  렌더러는 보이는 폭을 `ViewShape`로만 계산해 원근과 직교를 같은 코드로 그립니다.
  편집기 뷰어 카메라는 엔티티가 아니라 씬·시뮬레이션·리플레이에 나타나지 않습니다.
- **광원 물리 단위**: 방향광 lux, 점·스포트·사각형 광원 루멘, 하늘과 머티리얼 발광 cd/m²(니트), 노출은 카메라 EV100입니다.
  장면이 어둡거나 밝으면 광원 값이 아니라 카메라 노출을 고칩니다.
  자동 노출(기본 켜짐)은 한도 안에서 `Exposure`의 EV100 변경을 상쇄하므로, 이때는 `PostProcess`의 노출 보정(`exposure_compensation_ev`)을 고칩니다.
  룩을 바꾸면 `scripts/capture/lookdev_capture.py`로 전후를 비교합니다.
- **보이는 광원은 한 번만 셈**: 메시가 빛나는 모습과 그 메시가 비추는 빛은 `SourceMesh`로 묶인 광원 하나입니다.
  밝기는 광원의 루멘, 색은 메시의 발광이 정합니다.
  그 메시는 자기 빛을 가리지 않고, 광원이 이미 비춘 몫은 GI, 화면 반사, 반사 프로브에 다시 더해지지 않습니다.
- **디버그 드로우**: 시뮬레이션 모듈은 `render`를 부르지 않고 `DebugDraw` 서비스를 채웁니다.
- **월드 스트리밍** (예정 Stage 10): 그리드 셀 단위 비동기 로드와 HLOD입니다.
  에셋을 미리 읽는 일은 씬 로딩의 `SceneAssets`를 씁니다.

### 3.4 `plana_anim`, `plana_physics`, `plana_navigation`, `plana_ai`
- **애니메이션**: GPU·물리와 무관한 CPU 계층이라 서버에서도 같은 결과를 냅니다.
  재생은 `AnimationClipPlayer`와 `AnimationGraphPlayer` 중 하나가 정합니다.
  틱이 돌지 않은 프레임은 `Animation` 단계를 시간 0으로 돌려 편집이 바로 보입니다.
- **한 틱의 흐름**: `anim.evaluate`가 캐릭터마다 상태, 클립, 자세 보정을 한 번에 끝까지 계산합니다.
  다른 엔티티를 보는 일(리더 포즈, 본 소켓을 쓰는지)은 먼저 한 스레드에서 읽고, 나머지는 캐릭터를 몇 묶음으로 나눠 모든 스레드에서 돌립니다.
  `anim.finish`는 결과를 모아 메시지를 보내고 본 소켓의 자리를 적고, 래그돌의 자세는 `Physics` 단계의 `anim.ragdoll_pose`가 받습니다.
  이어지는 상태는 `AnimatorRuntime`에, 다시 만들 수 있는 것은 `AnimationCacheRuntime`과 `AnimationEngine`에 두어 캐시를 버려도 자세가 같습니다.
  지금 보이는 자세는 `ShownPoses`로만 읽습니다(리더 포즈를 따라가는 메시까지 처리).
- **땅 위의 움직임**: 그래프가 블렌드 스페이스, 모션 매칭, 둘을 섞은 방식 중 하나를 고릅니다.
  모션 매칭은 클립을 미리 읽은 데이터베이스에서 지금 자세와 앞으로 갈 길에 가장 맞는 프레임을 찾습니다.
  발 고정, 기울기, 보폭 같은 보정은 컴포넌트 없이 늘 켜져 있고, 발밑 지면은 `foot_placement`에 레이캐스트를 넘겨 구합니다.
- **표준 휴머노이드**: 사람 규격은 VRM 1.0 휴머노이드(`BoneId`)입니다.
  샘플·영상·테스트의 사람은 `ual_mannequin` 하나이고, 클립은 모두 표준 뼈대 `mpfb2_human`에 두어 리타깃합니다.
  쿠커가 이름으로 찾지 못한 뼈는 `<모델 파일>.cook.json`(예: `hero.glb.cook.json`)의 `HumanoidBones`에 적고, 나머지(T-pose, 키, 소켓)는 늘 쿠커가 계산합니다.
  리타깃은 관절 각도를 그대로 옮기므로, 쿠커가 옷까지 포함해 몸을 캡슐(`BodyShapes`)로 재 두고 손이 그 안에 들어가면 어깨를 돌려 빼냅니다.
- **물리**: 엔진은 컴포넌트와 요청만 받고, 장르 규칙(언제 래그돌이 되는가)은 게임에 있습니다.
  충돌 여부는 `Collider::layer`와 `physics_layers.json`만 정하고, 센서와 `MotionKind`는 레이어를 바꾸지 않습니다.
  AI의 시야와 소리, 소리 차단, 카메라, 발 IK가 벽과 바닥으로 보는 레이어도 같은 파일의 `IsWall`이 정합니다.
  플레이어, AI, 네트워크 모두 `CharacterMoveInput`을 써서 캐릭터를 움직입니다(Unreal `AddMovementInput`).
  속도를 한 번에 바꾸는 일(점프대, 밟고 튀기, 넉백)은 `CharacterLaunchRequest`로 합니다(Unreal `LaunchCharacter`).
  시뮬레이션은 Rapier(f64)이고 기본값과 내장 기능을 그대로 씁니다.
  기본값으로 망가지는 곳만 이유를 적고 바꿉니다.
  캐릭터는 강체가 한 틱 움직인 뒤에 움직이므로, 올라탄 발판의 이번 틱 움직임을 그대로 따라갑니다.
  래그돌은 팔다리마다 각도를 막는 관절과 마찰을 주는 관절을 하나씩 두고, 게임이 정한 요청으로만 시작합니다.
- **내비게이션**: NavMesh는 정적 콜라이더로 미리 구운 타일이고, 문 같은 동적 제한은 `NavigationObstacle`로 따로 둡니다.
  Recast와 Detour를 Rust로 옮긴 `navmesh-rs`를 씁니다(`rerecast`에는 길 찾기와 장애물이 없음).
  첫 메시는 그 틱에 바로 굽고, `NavigationRebuildRequest`는 바뀐 타일만 뒤에서 구워 다음 틱에 바꿉니다.
  `NavigationAgent`는 위치를 옮기지 않고 `CharacterMoveInput`만 채웁니다.
- **AI**: 엔진은 감지와 `.behavior.json` 상태까지만 정하고, 상태마다 무엇을 할지는 게임이 정합니다.

### 3.5 `plana_ui`
- **구조**: 노드가 엔티티이고 화면은 씬과 같은 형식의 `.ui.json`이라 AI가 같은 도구로 다룹니다.
  게임 `World`와 다른 `UiWorld`에 있어 되감기·세이브·복제에 들어가지 않고, 게임이 멈춰도 움직입니다.
  UI 크레이트 대신 직접 만든 이유는 Editor와 게임이 한 구조를 쓰고, 화면을 데이터로만 고칠 수 있어야 하기 때문입니다.
- **한 프레임**: `handle_input`이 이번 입력을 UI가 썼는지 답하고, `update`가 게임의 값을 복사한 뒤 배치하고 `UiDrawList`를 만듭니다.
  `plana_ui`는 GPU를 모릅니다: 렌더러는 그리기 목록과 글자 아틀라스만 읽습니다.
- **게임과 잇는 길**은 둘입니다: `UiBind`와 `UiList`가 게임 리소스의 필드를 복사하고, 버튼은 `UiActionRequest`로 다음 틱에 갑니다.
- **런타임이 하는 일** (`runtime/ui.rs`, `runtime/ui_screens.rs`): 입력을 게임보다 먼저 UI에 주고, 틱 끝에 화면을 여닫고, 화면·스타일·문자열 표 파일이 바뀌면 다시 읽습니다.
  UI가 쓴 누름은 떼는 것까지 게임에 보이지 않습니다.
- **글과 모양**: 문자열은 문자열 표 키, 색·글꼴은 이름 붙은 스타일로만 고릅니다(예외: `UiAnimation`의 색 키).
  틀린 스타일 하나는 그것을 쓰는 화면만 막습니다.
- **Editor UI**도 같은 구조이고 `UiPurpose`로만 구분하며, 게임이 Editor 모습을 바꾸지 못하게 `engine://` 파일만 읽습니다.
- **크레이트**: 배치는 `taffy`(flexbox), 글자 나누기와 줄바꿈은 `parley`, 글자 외곽선은 `skrifa`와 `zeno`입니다.
  글자는 거리장(SDF)으로 아틀라스에 두어 어떤 크기에서도 다시 굽지 않습니다(아주 큰 글자만 더 세밀한 것을 하나 더 둠).

#### `plana_audio`와 `plana_video`
- **오디오**: 장치 없이 틱마다 믹싱하고 장치는 결과를 받아 재생만 하며, 게임은 `SoundPlayRequest`로만 소리를 냅니다.
  시뮬레이션은 소리의 상태를 읽지 않습니다.
  믹서는 직접 만들었습니다: kira와 firewheel은 자기 그래프와 스레드로 돌아 틱 단위로 재현할 수 없습니다.
  `AudioEngine`은 장치를 모르고, 스피커(`plana_platform`의 `Speaker`, SDL3)는 `AudioDevice`로 잇습니다.
  장치의 시계와 게임의 시계는 조금씩 어긋나므로 `Pacer`가 한 틱에 믹싱할 양을 조절합니다.
  방향은 `panner` 한 곳에서 냅니다: 스피커면 좌우 음량, 플레이어가 헤드폰을 켜면(`SoundSettingsRequest`의 `headphones`) 머리 전달 함수(HRTF)입니다.
  HRTF만 필요해서 Steam Audio 같은 라이브러리 대신 믹서 안에서 직접 필터를 겁니다: 반사나 경로 계산까지 필요해지면 다시 비교합니다.
  동시에 나는 소리는 큐의 `max_voices`와 전체 상한으로 막고, 넘치면 `priority`가 높은 것, 그다음 크게 들리는 것이 남습니다.
  스트림을 여는 코드는 모두 `SoundCategory`를 정해야 하고, 플레이어의 종류별 볼륨은 `AudioEngine` 한 곳에서 곱합니다.
  게임이 일시정지해도 믹싱은 계속되어 UI와 2D 소리, UI 영상은 이어지고, 월드에 놓인 소리와 시퀀스 음악만 멈췄다가 그 자리에서 이어집니다.
- **영상** (`VideoNode`): UI 노드가 보이는 동안 재생되고 그림이 소리의 커서를 따라갑니다.
  런타임(`runtime/ui_videos.rs`)이 `shown_videos`를 받아 틀고, 끝난 영상의 `FinishedAction`은 버튼을 누른 것처럼 게임에 갑니다.
  그림은 `Runtime::ui_video_pictures`가 주고, GPU에 올린 쪽이 `UiWorld::set_video_frames`로 돌려줍니다.
  게임에는 AV1 디코더(`rav1d`)만 들어가고 변환은 쿠커가 ffmpeg으로 합니다.
  `rav1d`는 C 함수뿐이라 `unsafe`는 `av1.rs`에만 두고, 손상된 데이터에 프로그램이 멈추는 일이 있어 파일의 해시를 먼저 확인합니다.

### 3.6 `plana_gameplay`, `plana_runtime`
- **엔진과 게임**: 게임은 `games/<이름>/`의 크레이트에서 `Game` 트레이트를 구현하고, 타입은 `GameTypes`에, 시스템은 `GameSystems`에 등록합니다.
  출시 게임은 파일 하나이고, 개발 빌드만 게임을 공유 라이브러리로 만들어 켠 채로 바꿔 끼웁니다(아래 Hot Reload).
  게임 규칙이 필요한 씬은 헤더의 `RequiredGameModule`에 게임 이름을 적습니다.
- **무엇으로 주고받나**: 유지되는 상태는 컴포넌트 필드, 엔진에 한 번 내리는 명령은 요청(`Sender<T>`, 받는 시스템 하나), 이번 틱에 일어난 일은 메시지(`MessageWriter<T>`, `Messages<T>`로 읽는 시스템 여럿), 바로 답이 필요한 조회는 읽기 전용 함수입니다.
  콜백과 즉시 명령 함수는 없습니다: 요청과 메시지는 순서가 정해진 데이터라 리플레이·네트워크로 옮길 수 있습니다.
  게임은 `Message` 타입만 만들고 `Request` 타입은 두지 않습니다.
- **주인 테스트** (AGENTS.md 규칙 `write-owner`): 그 값을 그리기 말고 다른 쪽(게임 규칙, 조회, 네트워크, 리플레이)도 알아야 하면 주인 모듈의 시스템이 계산해 컴포넌트에 둡니다.
  `plana_render_extract`에는 그리기만을 위한 변환(보간, 거르기, GPU 형식)만 둡니다.
- **게임 흐름과 일시정지**: 게임 상태는 enum 하나이고 `StateTransition` 단계에서만 바뀝니다.
  게임 흐름은 `GameStart`가 있는 씬에서만 저절로 시작하므로, 새 레벨에 그 게임의 타이틀이 뜨지 않습니다.
  일시정지는 게임 상태 옆의 별도 enum(`GameTypes::pauses`)이고 게임 상태 안에서만 있습니다(Bevy의 `SubStates`와 같음): 멈춰도 게임은 그 상태에 그대로 있어 멈춤과 재개에는 일시정지의 `on_enter`·`on_exit` 시스템만 돌고, 게임 상태가 바뀌면 일시정지도 끝납니다.
  한 틱에 둘 다 바뀌면 일시정지에서 먼저 나오고 게임 상태에 먼저 들어가며, 이 순서는 엔진이 정합니다.
  `GameStateChangeRequest`는 같은 상태로 가도 나갔다 다시 들어갑니다(다시 하기).
  세이브를 불러오거나 `next_state`를 적어 씬을 부를 때도 같은 길이라 `on_enter`가 돕니다.
  상태나 일시정지의 화면은 `GameTypes::screen(상태, 화면)` 한 줄로 정하고 엔진이 여닫습니다.
  `OpenScreenRequest`·`CloseScreenRequest`는 상태와 상관없이 일어난 일로 여닫는 화면에만 씁니다.
  새 게임에만 할 일은 새 게임을 시작하는 동작에 두거나, `on_enter`에서 `SaveSlotResultMessage`로 불러온 게임인지 봅니다.
  멈춤은 시간이 0인 틱이고, 도구가 멈추는 것과 게임이 멈추는 것(일시정지)은 따로 걸립니다.
  멈춘 틱에는 게임 로직이 돌지 않고, 게임이 멈춘 틱에는 그 일시정지에 딸린 시스템(메뉴)만 돕니다.
  엔진 시스템도 멈추는 것이 기본이고, 멈춘 동안 돌아야 하는 시스템만 등록할 때 `in_pause`로 밝힙니다.
- **세이브 슬롯** (`save_game`): 게임은 요청으로 저장·불러오기·삭제하고 다음 틱에 `SaveSlotResultMessage`로 결과를, `SaveSlots`로 지금 있는 슬롯을 읽습니다.
  세이브 파일은 시뮬레이션 밖의 것이라, 리플레이와 되감기는 파일을 읽거나 쓰지 않고 기록된 답을 되풀이합니다.
- **씬보다 오래 사는 데이터**: 게임이 씬을 부르면 기본값으로 되돌릴지(`Reset`) 그대로 둘지(`Keep`)를 게임 리소스 타입마다 `#[resource(on_scene_load = ..)]`에 적습니다.
  Stop, 도구로 연 씬, 새로 켠 게임은 `Keep`도 기본값으로 되돌리고, 세이브를 불러오면 저장된 값이 됩니다.
- **씬 로딩** (에셋을 기다리는 부분과 로딩 화면은 C++ 기준): 새 씬의 월드는 틱이 끝날 때 한 번에 바뀌고, 그 씬이 이름으로 가리키는 에셋과 재질 셰이더의 파이프라인은 백그라운드에서 준비합니다.
  첫 틱은 에셋을 다 읽고 재질 셰이더의 파이프라인을 다 만들 때까지, 첫 화면은 그 틱이 만든 것까지 GPU에 올라갈 때까지 기다리고, 그 사이에는 틱이 하나도 돌지 않습니다.
  그래서 리플레이와 네트워크에는 로딩에 걸린 시간이 남지 않습니다.
  로딩 화면은 평범한 UI 화면이고 `loading_screen` 튜닝으로 바꾸거나 끄며, 진행률은 `UiBind`로 `SceneLoading`에서 옵니다.
  씬이 준비된 뒤에 할 일(문 열기, 음악)은 `SceneReadyMessage`를 읽어 시작합니다: 첫 틱은 화면이 나오기 전에 도므로, 메시지는 시간이 흐르는 두 번째 틱에 옵니다.
  멈춘 Editor와 시간을 틱으로 세는 창 없는 실행은 기다리지 않습니다.
- **플레이어**: 씬은 플레이어가 아니라 `PlayerStart`만 담고, 게임이 `on_player_joined` 시스템에서 프리팹으로 캐릭터를 만듭니다.
  혼자, 다시 하기, 나중 접속이 모두 이 길입니다.
  플레이어는 `Player` 엔티티(사람 ID + 조종 대상), NPC는 `AiController` 엔티티가 몸을 조종합니다.
  카메라 리그는 `target`이 비어 있으면 자기 슬롯의 캐릭터를 따라가므로 리스폰 때 다시 잇지 않습니다.
- **상호작용** (`interaction`): 엔진이 후보, 거리·가림, 점유, 지속 시간을 검증하고, 게임은 `InteractorOverrides`로 조건을 얹고 `InteractionMessage`로 결과를 받습니다.
- **키 바인딩**: 엔진은 자유 카메라(`FreeCamera`)와 UI(`Ui`) 키만 정하고, 게임 키는 게임이 `game://tuning/input_bindings.json`에 적습니다.
  엔진 동작 이름은 `fly_`·`ui_`로 시작해 게임 동작 이름과 겹치지 않습니다.
  Editor에서 플레이 중 게임 화면이 입력을 잡고 있으면 `Esc`와 `F1`~`F12`까지 모두 게임 키이고, Editor는 정해 둔 몇 개의 키만 받습니다.
  게임패드는 연결된 것을 모두 열어 두고 읽으며, 트리거와 왼쪽 스틱 방향도 키라서 버튼처럼 액션에 묶습니다.
  혼자 하는 게임과 모든 메뉴는 마지막에 쓴 하나를 따릅니다.
  걷기·운전처럼 키 묶음이 바뀌면 게임이 `Player::input_context`에 컨텍스트 이름을 적고, 그 플레이어의 다음 틱부터 적용됩니다.
- **마우스 조준** (`ResolvedInputActions::pointer`): 게임은 0번 플레이어의 입력에서 화면 픽셀, 월드 광선, UI 위인지를 함께 받고, 카메라로 광선을 다시 만들지 않습니다.
  광선은 플레이어가 마지막으로 본 카메라로 한 번 만들어 입력 기록에 남으므로, 창 없는 리플레이도 같은 곳을 가리킵니다.
  마우스를 잠글지는 컨텍스트의 `mouse_mode`가 정하고, 정하지 않으면 1·3인칭 카메라일 때 잠급니다.
- **한 PC의 여러 플레이어**: 게임이 `LocalPlayersRequest`로 인원을 정하면 늘어난 플레이어가 첫 플레이어와 같은 길(`on_player_joined`)로 들어오고, 저마다 자기 게임패드의 입력을 `PlayerInputs`의 자기 슬롯에서 받습니다.
  키보드와 마우스는 0번 플레이어의 것이라, 게임패드가 모자라면 뒤 번호부터 가집니다.
  입력 기록과 되감기도 모든 플레이어의 입력을 되풀이합니다.
- **게임 종료**: 게임은 `GameQuitRequest`를 보내기만 합니다.
  배포한 게임은 프로그램이 끝나고, Editor에서는 플레이만 멈춥니다.
  화면의 키 안내는 문구에 키 이름을 적지 않고 `InputPrompt` 노드(액션 이름)로 그립니다.
- **플레이어 설정**: 설정 화면에서 고르는 값은 세이브·튜닝과 따로 `save://settings.json`에 있고 요청으로만 바꿉니다.
  그래픽 품질은 `render` 튜닝을 고치지 않고 그 위에 상한만 씌웁니다.
- **Hot Reload와 Fast Restart**: 데이터·셰이더·UI는 Hot Reload로 바로 반영합니다.
  게임과 엔진 콘텐츠의 원본 모델·텍스처·사운드가 바뀌면 그 파일만 `plana_cooker`로 다시 쿠킹하고, 매니페스트를 다시 읽을 때 쓰던 에셋을 새 것으로 바꿉니다.
  바뀐 에셋을 쥐고 있던 리스는 `Unloaded`가 되므로, 에셋에서 만든 것(GPU 사본, 충돌 모양, 포즈 캐시)을 들고 있는 쪽은 그때 다시 만듭니다.
  게임 코드는 켠 채로 빌드해(`GameBuild`) 성공했을 때만 바꾸고(`GameLibrary::reload`), 월드를 JSON으로 저장·복원해 이어 갑니다.
  새 코드는 시험용 `World`에서 등록과 씬 읽기까지 성공해야 넘겨받고, 실패하면 게임은 쓰던 코드로 그대로 이어지며 AI가 이유를 받습니다.
- **게임 코드의 Hot Reload** (Rust): 게임이 쓸 수 있는 모듈을 모두 담은 공유 라이브러리 하나(`plana_engine_library`)를 프로그램과 게임이 함께 씁니다.
  게임 크레이트는 `crate-type = ["rlib", "dylib"]`이고 `plana_engine_library::game_library!(게임)`으로 자기를 내놓습니다.
  - 프로그램과 게임은 cargo 명령 하나로 함께 빌드합니다.
    따로 빌드하면 크레이트의 feature가 달라져 엔진 라이브러리가 서로 맞지 않습니다.
  - Rust는 라이브러리를 읽을 때 타입의 메모리 배치를 확인하지 않습니다.
    그래서 디스크의 엔진 라이브러리가 실행 중인 것과 다르면 게임을 바꾸지 않고 프로그램을 다시 시작하게 합니다.
  - 읽은 게임 라이브러리는 프로그램이 끝날 때까지 내리지 않습니다.
    이름과 타입 설명이 `'static`으로 그 안에 있습니다.
  - `.cargo/config.toml`의 `prefer-dynamic`이 스위치입니다.
    이 옵션 없이 빌드하면 엔진이 프로그램 안에 들어가 파일 하나가 되고, 그 빌드가 출시 게임입니다.
- **런타임**: CLI, Editor, 게임, 서버가 모두 같은 `Runtime`을 `RuntimeConfig`만 바꿔 돌리고, 한 프로세스에 여럿을 둘 수 있습니다.
  애니메이션과 물리를 잇는 일(루트 모션, 래그돌, 발 접지)은 `plana_gameplay`가 맡아 두 모듈은 서로 모릅니다.
  한 모듈 안에서 끝나는 시스템·컴포넌트·튜닝은 그 모듈의 등록 함수가 등록하고, `make_world`는 순서대로 부르기만 합니다.
- **멀티플레이 3원칙** (AGENTS.md 규칙 `multiplayer-ready`): 넷코드가 없어도 저장·되감기·리플레이에 똑같이 필요합니다.
  1. 시뮬레이션 상태는 고정 틱 시스템에서만 바뀌고, 렌더링은 틱 사이를 보간해 읽기만 합니다.
     시스템 밖의 변경은 에이전트와 Editor의 저작뿐이고 프레임 경계에서 적용됩니다.
  2. 엔티티는 `Uuid`로 가리킵니다.
     `EntityId`는 프로세스 안의 슬롯 번호라 파일·스냅샷·다른 프로세스로 보내지 않습니다.
     새 `Uuid`는 편집이면 OS 난수, 실행 중 생성이면 시드 수열, 프리팹 인스턴스 안이면 루트와 로컬 Uuid의 해시입니다.
  3. 게임플레이는 이름 있는 입력 액션만 읽어, 사람·리플레이·AI·네트워크 입력이 같은 길을 탑니다.

### 3.7 `plana_agent`, `plana_editor`, 도구 (배포는 C++ 기준)
- **명령 하나, 입구 두 개** (AGENTS.md 규칙 `shared-editor-commands`): 모든 엔진 명령은 `plana_agent::EditorCommands`의 `EditorCommand` 하나이고, Editor는 직접, 에이전트는 JSON-RPC·MCP로 같은 명령을 부릅니다.
  명령은 `tools/agent/src/commands/`의 함수 하나이고, 이름, 설명, 매개변수 스키마는 그 함수와 매개변수 struct에서 나옵니다.
  Editor에만 있는 동작은 화면만 바꾸는 키(창, 초점, 새 채팅)입니다.
  종류는 query(읽기), edit(변경 세트에 기록), control(실행을 움직이고 저장되지 않음)입니다.
  읽기 명령의 함수는 엔진을 읽기 전용으로 받으므로 바꿀 수 없습니다.
  프레임 경계에서만 실행됩니다: 서버는 자기 스레드에서 요청을 받아 `EngineHandle`로 엔진에 맡기고 답을 기다립니다.
- **에이전트가 들어오는 길** (`plana_agent::launch`, `server`, `mcp`): 실행 옵션 `--rpc`, `--rpc-file`, `--mcp`(표준 입출력), `--agent-port`(한 포트에서 JSON-RPC 줄과 MCP over HTTP)입니다.
  MCP 프로토콜은 크레이트 `rmcp`가 맡아, 세션이 있는 예전 버전과 없는 새 버전의 클라이언트가 모두 붙습니다.
  요청만 받는 실행은 스스로 프레임을 돌리지 않아, 게임은 `sim_step`이 시킨 만큼만 움직입니다.
- **엔티티 참조의 표기**: 엔진은 이름이 바뀌거나 겹쳐도 되도록 참조를 uuid로 잡고, 사람과 에이전트에게는 이름을 함께 보입니다.
  명령은 이름을 받아 uuid로 바꾸며, 이름이 하나로 정해지지 않으면 고르지 않고 거부합니다.
- **읽는 길**: World는 `world_query`, World 밖 엔진 내부는 `engine_state`, 한 엔티티의 내부는 `entity_inspect`, 측정값은 `perf_inspect`입니다.
  같은 값이 두 도구에 나오지 않게 합니다.
  응답과 도구 목록은 AI의 컨텍스트를 쓰므로 기본은 짧게 두고, 자세한 것은 이름으로 골라 요청하게 합니다(`world_query`의 `ShowComponents`·`Schemas`, `engine_state`의 부분 이름).
- **배치 알림** (`plana_runtime::placement`): 에이전트가 `entity_spawn`·`prefab_spawn`·`entity_patch`로 무언가를 놓거나 옮기면, 떠 있는 높이와 겹친 상대, 빠져나올 최단 이동을 같은 응답에 싣습니다.
  일부러 띄우거나 묻는 것도 많으므로 막거나 옮기지 않고 알리기만 합니다.
  사람은 화면에서 보므로 재지 않습니다.
- **되돌리기**: 사람과 에이전트의 편집이 `UndoStack` 하나에 시간순으로 쌓이고 명령 하나가 한 칸입니다(드래그와 AI 답변 하나는 묶음).
  편집 명령(`EditorCommand::edit`)은 월드 대신 `WorldEditor`만 받고, 드래그 중인지 확인하기, 되돌리기 기록, 변경 세트, 전역 좌표 갱신은 `WorldEditor`가 합니다.
  에이전트는 자기 편집만 되돌립니다.
- **저장**: 편집은 월드에 바로 적용되고 변경 세트에 쌓이며, `scene_save`는 편집한 필드만 씁니다.
  시뮬레이션이 바꾼 값은 저장하지 않고, 에이전트는 요청받았을 때만 저장합니다.
- **프리팹 편집**: 프리팹은 따로 만든 편집기가 아니라 `scene_load`로 연 씬과 같은 길을 씁니다.
  둘레의 조명·바닥·카메라(`PreviewStage`)는 실행 중 생성 엔티티라 어떤 저장에도 들어가지 않습니다.
  루트의 `Transform`은 놓인 인스턴스마다 다르므로 여기서 고칠 수 없습니다.
  변형은 원본의 부분까지 모두 보이게 열리고 다른 값만 저장되며, 변형을 깨뜨리는 원본 저장은 거절합니다.
- **파티클 편집**: 파티클도 `scene_load`로 파일 하나만 열고, 같은 `PreviewStage` 위에서 바로 재생됩니다.
  효과는 엔티티가 아니라 파일의 값이라 변경 세트에 들어가지 않습니다: 머티리얼처럼 켠 채로 바꾸고(`particle_patch`) 저장할 때만 파일에 씁니다.
  이미터는 이름, 모듈은 종류로 가리키므로 순서가 바뀌어도 같은 값을 고칩니다.
  저장 안 된 값이 있으면 디스크에서 바뀐 파일로 덮지 않고, 저장도 그 파일을 덮어쓰지 않습니다.
- **짧은 녹화** (`render_record`): 뷰포트에 보이는 그림을 고정 간격으로 녹화해 시간별 그림 한 장과 MP4를 만들고, Editor의 녹화 버튼과 에이전트가 같은 녹화기를 씁니다.
  프레임은 ffmpeg의 표준 입력으로 바로 보내고, 창에서는 실제 시간보다 빨리 가지 않아 사람이 플레이하면서 녹화할 수 있습니다.
  30초까지이고, 게임 소리는 영상에 담기며 듣지 못하는 AI를 위해 크기, 좌우, 음역이 숫자로도 나옵니다.
  MP4와 그림 파일에는 캡처 PNG와 같은 재현 정보에 더해 0.1초 간격의 카메라·게임 시간·프레임 시간·움직인 엔티티의 위치, 입력, 로그, 리플레이가 들어 있습니다.
  영상만 받은 에이전트는 `capture_read`의 `AtSec`로 문제가 난 순간을 읽고, `replay_play`로 같은 플레이를 다시 돌린 뒤 `sim_rewind`로 그 순간의 모든 상태를 봅니다.
- **비정상 종료 뒤 복구** (`scene_recover`): Editor는 저장 안 된 편집(씬, tuning, 머티리얼, 파티클)을 AI Chat 상태 폴더의 파일에 최대 1초 간격으로 베껴 두고 정상 종료할 때 지웁니다.
  시작할 때 파일이 남아 있으면 지난 실행이 비정상 종료된 것이므로, 되살릴지 묻습니다.
  답을 미루면(`Action`의 `put_off`) 보관했다가 다음에 켤 때 다시 묻고, 함께 꺼진 다른 Editor의 편집도 차례로 묻습니다.
  크래시는 막지 않고 리포트를 남긴 뒤 Editor가 스스로 다시 켜져(`--after-crash`) 편집을 되살리고 콜스택을 AI Chat에 넘깁니다.
  다시 켜진 실행이 1분을 못 버티고 또 크래시 나면 멈추므로, 시작하자마자 나는 크래시가 끝없이 반복되지 않습니다.
- **편집/플레이 분리** (`sim_stop`): Stop은 플레이를 시작한 씬을 다시 불러오고 저장 안 된 편집을 얹습니다.
  시뮬레이션이 바꾼 것은 사라지고, 플레이 중에 명령으로 한 편집과 되돌리기 기록은 남습니다.
- **난수 시드**: 사람이 창이나 Editor에서 하는 플레이는 시작할 때마다(Editor는 Stop마다) 새 시드를 뽑고, 에이전트·스크립트·headless 실행은 고정 시드를 써서 고치기 전후를 비교할 수 있습니다.
  프로젝트 설정에는 두지 않습니다: 개발 중에 고정한 값이 그대로 배포되기 쉽습니다.
  시드는 로그, 캡처 메타데이터, 크래시 리포트, 리플레이에 남고 `--seed`로 다시 씁니다.
- **컷신 미리 보기** (`sequence_preview`): 편집 중에 게임을 시작하지 않고 `.sequence.json`의 한 순간을 보여 줍니다.
  시뮬레이션은 멈춘 채로 두고, 재생할 때도 시퀀스의 시계·소리·애니메이션만 움직입니다(`TimePause::SequencePreview`).
  컷신이 움직인 값은 따로 되돌리지 않고 Stop과 같은 길로 씬을 다시 불러와 버리므로, 저장에도 이어지는 플레이에도 남지 않습니다.
  게임이 플레이 중에 만들어 연결하는 대상은 트랙의 `PreviewPrefab`이 대신 보여 줍니다.
- **되감기와 리플레이** (`sim_rewind`, `replay_play`): 기록한 입력을 다시 돌립니다.
  그래서 시뮬레이션에 들어오는 튜닝 변경과 요청은 모두 기록되는 길(`Runtime`의 함수)로만 넣습니다.
  리플레이는 씬 시작부터, 되감기는 플레이 중 게임 시간 몇 초마다 메모리에 남긴 키프레임 중 목표 직전 것부터 돌리고, 맞는 키프레임이 없거나 복원이 거절되면 씬 시작부터 돌립니다.
  씬 시작은 씬 파일에 저장 안 된 편집, 게임이나 Fast Restart가 불러온 세이브, 열려 있던 UI 화면, 첫 틱을 기다리던 요청을 더한 상태입니다.
  플레이어의 그래픽 품질은 되돌리지 않습니다: 그 플레이가 아니라 플레이어의 설정입니다.
  키프레임은 씬 시작부터 다시 돌린 결과와 같아야 하므로, 다시 돌릴 수 없는 변경(플레이 중 편집, 핫 리로드) 뒤와 래그돌·시퀀스가 도는 동안에는 남기지 않습니다.
  개수가 상한을 넘으면 하나 걸러 버리고 간격을 두 배로 늘려, 긴 플레이도 메모리가 일정합니다.
  키프레임은 `World::capture_snapshot`(엔티티 할당 상태·컴포넌트 풀·리소스·요청 큐·물리 상태) 하나로 담습니다.
- **Editor의 상한선**: 손으로 만드는 UI는 리플렉션 Details, 튜닝 슬라이더, 색·커브 편집, 진단, 피킹·기즈모·스냅, 복제·삭제, Content Browser, 되돌리기까지입니다.
  컴포넌트별 패널, 종류마다 따로 만든 프리뷰 창(에셋 하나를 여는 창은 모두 같은 에디터와 `PreviewStage`), 지형·스플라인·노드 그래프·시퀀서 편집 UI는 두지 않습니다: AI가 텍스트로 더 잘하고 명령 대칭을 깨기 쉽습니다.
  엔진 크레이트는 `plana_editor`를 모르고, 출시하는 게임도 링크하지 않습니다.
- **Editor의 틀** (`tools/editor`): `Editor`가 `Runtime`의 프레임에 붙어, 게임이 받기 전의 입력을 먼저 보고 게임 화면 위에 자기 `UiWorld`를 그립니다.
  패널은 `Panel` 하나이고, 화면은 `content/editor/ui/panels/`의 파일, 화면이 보여 주는 값은 `Panel::View` 리소스입니다: 코드는 값만 바꾸고 노드를 만들지 않습니다.
  사람이 누른 것은 이름 있는 동작(`Panel::ACTIONS`, `ShortcutCommand`, `menus.rs`의 줄)으로 오고, 화면에 쓰인 이름에 답하는 코드가 없으면 그 화면은 열리지 않습니다.
  동작은 모두 `EditorContext`를 받고, 씬과 파일은 `EditorContext::invoke`로 에이전트와 같은 엔진 명령을 불러 고칩니다.
  다른 패널이나 다음 프레임이 할 일은 `EditorContext::later`로 미루고, 물어볼 것은 `Dialog`로 엽니다.
- **Editor Preferences**: 사람마다 다른 Editor 설정(언어, 단축키, 안 쓰는 에이전트 엔진을 끄는 시간)은 사용자 데이터 폴더의 `editor_preferences.json`에 있고 프로젝트와 git에는 들어가지 않습니다.
  게임 결과를 바꾸는 값은 여기에 두지 않습니다.
- **Editor 언어**: 언어를 고르지 않으면 운영체제 언어를 따르고, 사람에게 보이는 문장은 `content/editor/localization/<언어>.json`에 모두 둡니다.
  컴포넌트와 필드 이름, 로그, AI에게 보내는 글은 코드와 AI가 같은 말을 쓰도록 영어로 둡니다.
- **엔진 도움말**: 언어마다 파일이 하나이고([한국어](../content/editor/ui/help_ko.md), [영어](../content/editor/ui/help_en.md)), 단축키는 글자로 적지 않고 `{keys:save_scene}`처럼 `shortcuts.rs`의 이름으로 적어 바꾼 키가 그대로 나옵니다.
- **AI 연결**: Editor AI 채팅은 사용자의 로컬 에이전트를 Agent Client Protocol로 연결하고, 엔진은 LLM을 부르거나 API 키를 다루지 않습니다.
  PC에 없는 에이전트는 공식 ACP 목록에서 실행 파일 옆 `ai_agents/`로 받고 PC에는 아무것도 설치하지 않습니다.
  목록에 실행 파일이 없는 에이전트만 같은 폴더에 받은 Node.js로 실행하고, 런처의 제거가 이 폴더도 지웁니다.
  로그인은 에이전트가 알려 주는 방식을 채팅의 버튼으로 시작하고, 계정 정보는 에이전트만 가집니다.
  AI가 일하는 중에 생긴 경고·에러는 MCP 도구 응답에 함께 싣고, 쉬는 중에는 바뀐 파일(에셋, 셰이더, JSON)이 반영되지 못했을 때만 엔진이 먼저 말을 겁니다.
  채팅의 에이전트는 엔진의 에이전트 서버에 MCP over HTTP로 바로 붙고(요청마다 토큰, 웹 페이지의 요청은 거절), 저장소에서 연 에이전트 세션은 중계 `scripts/dev/plana_mcp.py`로 붙습니다.
  어느 쪽이든 세션 하나가 엔진 하나를 점유합니다.
  중계가 창 없이 따로 띄운 엔진은 세션이 끝나거나 정한 시간(Editor Preferences) 동안 도구 호출이 없으면 중계가 끕니다: MCP에는 에이전트의 작업이 끝났다는 신호가 없습니다.
  첫 메시지는 실행마다 만든 토큰이고, RPC의 파일 경로는 VFS 논리 경로만 받습니다(막는 대상은 웹 페이지와 다른 OS 계정).
- **입력 포커스**: 사람의 입력은 뷰포트에 포커스가 있을 때만, 에이전트와 테스트의 입력은 언제나 게임에 갑니다.
- **실행 파일**: 만드는 동안에는 프로그램 `plana` 하나가 `--game <이름>`으로 게임의 라이브러리를 열고, 플레이어는 게임마다 있는 파일 하나짜리 프로그램(`games/<이름>/src/main.rs`)을 받습니다.
  플레이어의 프로그램은 `plana_launch`만 링크해 `agent`·`editor`·Slang이 없고, 입력 기록과 Hot Reload도 하지 않습니다.
- **실행 옵션**: 두 프로그램에 다 있는 옵션은 `plana_launch::options`에, 만드는 사람의 옵션은 `tools/cli`에 한 번씩만 선언합니다.
  플레이어의 프로그램에 만드는 사람의 옵션을 주면 모르는 옵션이라는 오류로 끝납니다.
- **배포와 런처**: 소스를 받지 않는 사람에게는 인스톨러(`PlanaEngineSetup.exe`) 하나만 줍니다.
  인스톨러는 폴더를 만들고 런처(`PlanaLauncher.exe`)를 받아 켜며, 설치와 업데이트, 복구, 삭제는 모두 런처가 합니다.
  기본 설치 위치는 `C:\Plana`이고, 설치하는 사용자와 관리자만 그 폴더에 쓸 수 있습니다.
  런처는 이 저장소의 최신 GitHub 릴리스에서 `manifest.json`을 읽고, 바뀐 묶음(pack)만 받습니다.
  사용자가 고친 파일은 덮어쓰지 않고 `kept_changes/`로 옮깁니다.
  엔진을 실행할 수 있는 그래픽 드라이버인지는 엔진과 같은 조건(`plana_rhi::check_graphics`)으로 검사해 알리고, 드라이버를 설치하지는 않습니다.
- **지형**: 높이 그림 한 장(`<이름>.terrain.json`과 16비트 회색 `.terrain.heights.png`, 땅 재질을 섞는 `.terrain.layers.png`)을 쿠커가 구우면 `Terrain` 모양의 콜라이더가 그 지형이 되고, 같은 엔티티의 `Terrain`가 그 콜라이더를 그립니다.
  그래서 보이는 땅은 언제나 막힌 땅입니다.
  그리는 삼각형, 충돌, `Terrain::sample`이 답하는 높이가 모두 같은 데이터의 같은 삼각형입니다.
  64칸씩 타일로 나눠 타일마다 LOD를 고르고, 틈은 타일 가장자리에서 아래로 늘어뜨린 면이 가립니다.
  실행 중에 데이터를 바꾸면(`AssetManager::RegisterMemoryTerrain`) 달라진 타일만 다시 만듭니다.
  땅 재질은 네 겹까지이고, `TerrainSurface.slang`이 재질 색의 알파(높이)로 경계를 섞으며 가파른 곳은 옆에서 입힙니다.
- **풀과 꽃**: 부딪힐 일이 없는 풀·꽃·자갈은 `GroundCover`가 넓이·간격·시드로 심고, 부딪히거나 자리를 골라 놓는 것(나무, 바위)은 언제나 엔티티입니다.
  위치 목록을 받지 않으므로 물건 하나를 놓는 두 번째 방법이 되지 않습니다.
  둘레에 지형이 있으면 그 위에 서고, 경사와 땅 재질마다 얼마나 자랄지 정합니다.
- **소품 모델 만들기** (`scripts/content/make_model.py`): 모델 하나가 파이썬 레시피 하나이고, AI가 레시피를 쓰고 고쳐 가며 다듬습니다.
  스크립트가 Blender를 창 없이 돌려 점 약 200만 개짜리 형태를 조각하고, 그 표면을 게임용 메시의 텍스처로 구워 `.glb` 하나로 씁니다.
  결과 `.glb`를 커밋하므로 빌드, CI, 게임에는 Blender가 필요 없고, 켜 둔 엔진은 바뀐 `.glb`를 스스로 다시 쿠킹해 바꿔 끼웁니다.
  Editor에 모델링 화면을 두지 않는 것은 레시피가 텍스트라 AI가 고치고 비교하기 쉽기 때문입니다.
  중간 거리에서 보는 단단한 소품과 건축에 맞고, 코앞에서 보는 물건, 캐릭터, 식물은 만들지 않습니다.
  Blender가 GPL이라 이를 부르는 스크립트도 GPL이므로 배포본과 게임 패키지에 넣지 않습니다(만든 모델은 해당하지 않음).
  그래서 소스 없이 설치한 Editor에서는 쓸 수 없습니다.
- **흐르는 물**: 강과 개울의 흐름은 실행 중에 계산하지 않고, 쿠커가 지형 모델 위에서 얕은 물 시뮬레이션을 안정될 때까지 돌려 칸마다 수면 높이·깊이·속도·거품을 저장합니다.
  수면을 그릴 메시도 `<키>/surface`로 함께 구우며, 정점의 Uv1이 속도(m/s)이고 정점 색의 파랑이 거품입니다.
  화면과 게임 규칙이 같은 흐름 맵을 읽으므로 부력과 떠내려감이 매번 같습니다.
  씬에는 지형과 같은 자리에 `River`를, 흐르지 않는 물에는 `StillWater`를 놓고, 어느 자리의 수면·깊이·유속은 `Waters::find`로 묻습니다.
  강 옆의 땅과 물에 잠긴 물건은 구운 수면 높이까지 저절로 젖어 보입니다.
  물에 들어간 Dynamic 강체는 따로 설정하지 않아도 콜라이더 부피와 `MassKg`로 뜨거나 가라앉으므로, 뜨는 높이는 질량으로 정합니다.
  래그돌은 콜라이더가 몸보다 가늘어 부피 대신 사람의 밀도로 뜹니다.
  안정되지 않는 물길은 저장하지 않고 실패하며, 맨 위 표면만 바닥으로 보므로 다리와 지붕은 지형 모델에 넣지 않습니다.
- **바다**: `Sea`의 바람 세기와 바람이 분 거리로 파도를 정하고, `SeaWaves`가 틱마다 CPU에서 FFT로 수면을 한 번 계산합니다.
  수면은 게임 시각만으로 정해져 리플레이와 되감기에서 같고, 부력은 `Waters::find`로 그 수면을 읽습니다.
  그리는 쪽은 파도를 따로 계산하지 않고 같은 수면을 텍스처로 올려, 카메라 둘레에서 촘촘하고 멀수록 성긴 격자를 컴퓨트 셰이더로 움직입니다.
  밀물과 썰물은 바다 엔티티의 높이를 옮겨 만듭니다.
- **해안**: 얕을수록 파도가 느려지는 것으로 각 자리에 파도가 닿는 시각을 쿠커가 바다 높이별로 구워 두고(`.shore.json`), 실행 중에는 그 시각만 읽어 부서지는 파도와 모래를 오르내리는 물을 만듭니다.
  지형과 같은 자리에 `SeaShore`를 놓으며, 바람 파도는 얕은 곳에서 낮아집니다.
  화면의 식(`SeaShore.slang`)과 부력의 식(`shore_waves.rs`)은 같아야 하고, 테스트가 둘의 높이를 비교합니다.
  물이 지나간 땅과 그 위의 물건은 재질을 따로 정하지 않아도 젖어 보입니다.
- **물 표면의 모습**: 굴절·흡수·거품·물가·잔물결은 엔진 셰이더 모듈 `WaterSurface` 한 곳에 있고, 물마다의 셰이더는 기울기·흐름·거품·색만 넣어 줍니다.
- **물에 닿아 생기는 물결**: 물에 걸친 강체와 캐릭터는 따로 설정하지 않아도 물을 밀어내고, 그 물결은 카메라 둘레 20 m의 수면 높이를 GPU에서 파동 방정식으로 풀어 만듭니다.
  게임 규칙은 물결을 읽을 수 없고, 수면 셰이더만 `Input.Ripples`로 높이와 기울기를 읽어 더합니다.
  물이 있는 엔티티에 `WaterSplash`를 붙이면 빠르게 떨어진 물체 자리에 프리팹(물보라)이 생깁니다.
- **검증 도구**: 테스트·골든·벤치마크만 쓰는 씬·프리팹·소리는 테스트용 게임 콘텐츠 폴더인 [tests/content/](../tests/content)에 두고 `game://`로 읽습니다.
  - Capture Metadata: 엔진이 저장하는 PNG에는 그 화면을 다시 띄우는 정보가 있어, 사람이 보낸 스크린숏을 `capture_restore`로 봅니다.
  - `playtest_run`: 시나리오는 에이전트와 같은 도구로만 플레이하고, 실행기는 게임 규칙을 모릅니다.
  - Offline Movie Output: `--write-movie`가 결정적 클럭으로 그려 GPU 없는 CI에서도 리뷰 영상을 만듭니다.

### 3.8 `plana_asset`, `plana_cooker`

- **불러오기**: `plana_asset`은 쿠킹된 바이너리를 CPU 쪽으로만 읽고 GPU 업로드는 `render`가 하므로, GPU 없는 서버도 같은 경로로 읽습니다.
  쿠킹 형식(`format.rs`)과 그 읽기는 `plana_asset`에만 있고 쿠커도 같은 타입으로 씁니다.
- **경로**: `engine://`는 루트 `content/`, `game://`는 `games/<이름>/content/`이고 폴더든 `.pak`이든 같은 경로로 읽습니다.
  쿠킹한 에셋의 경로는 확장자까지 원본 파일의 경로와 같고(`game://ui/hero.png`), 모델 안의 메시나 클립은 그 뒤에 이어 적습니다(`game://models/hero.glb/mesh_0`).
  그래서 확장자만 다른 두 파일이 겹치지 않습니다.
- **교체**: 매니페스트를 다시 읽으면 쓰고 있는 에셋 중 쿠킹 결과가 바뀐 것만 새것으로 바꿉니다.
- **쿠커**: 임포트·압축은 쿠커에만 있고, Editor의 가져오기도 `plana_cooker`를 자식 프로세스로 돌립니다.
  FBX는 쿠커 안에서 메모리의 glTF로 바꿔 glTF와 같은 코드로 쿠킹합니다.
- **같은 입력은 같은 바이트**: 쿠킹한 파일의 이름이 내용의 해시라서, 스레드 수가 달라도 결과가 같아야 합니다.
  외부 형식을 읽고 압축하는 라이브러리는 모두 crate라 `vcpkg`가 필요 없고, 결과를 바꿀 수 있는 버전은 `Cargo.lock`이 고정합니다.
- **패키지**: Editor만 쓰는 콘텐츠는 `content/editor/`에 두고 게임 패키지에는 넣지 않습니다.
  텍스처 압축은 배포 빌드만 하고, 노멀은 언제나 X·Y에서 Z를 다시 계산합니다.
- **바뀐 것만 쿠킹**: `plana_cooker --content <폴더>`는 에셋마다 쿠킹이 읽은 파일(모델의 텍스처, 재질의 부모까지)을 쿠킹 폴더의 `cooked_sources.json`에 적고, 그중 하나라도 바뀐 에셋만 다시 쿠킹합니다.
  쿠커 프로그램이 달라지면 전부 다시 쿠킹합니다.
  `plana`가 게임을 열 때마다 스스로 하므로, 소스에서 일하는 사람이 쿠킹을 따로 돌릴 일은 없습니다.

### 3.9 `plana_net`, `plana_particles`

- **역할**: 한 PC가 호스트이고, 각 PC가 자기 캐릭터를, 호스트가 나머지 월드를 정해 상태를 복제합니다.
  락스텝 대신 상태 동기화라 플랫폼 간 결정적 물리는 요구하지 않습니다.
- **무엇이 복제되나**: `#[field(replicated(...))]`로 표시한 필드입니다.
  그런 필드가 있는 엔티티, 캐릭터, 움직이는 물리 바디와 `KinematicMover`는 엔진이 스스로 모든 PC에 나눕니다.
  게임 시스템만 위치를 바꾸는 엔티티에만 `Replicated` 컴포넌트를 직접 붙입니다.
  표시에는 누가 정하는지(보통은 호스트, `owner`를 적으면 그 엔티티를 조종하는 PC)와 보낼 정밀도(`precision`)를 적습니다.
  위치는 틱 번호와 함께 보내 받는 쪽이 조금 늦게 이어 그리고, 물리 바디와 캐릭터는 그 위치를 따라가기만 합니다.
  호스트가 정하는 물체를 다른 PC의 캐릭터가 밀면, 호스트가 그 캐릭터의 막힌 속도(`BlockedVelocityMps`)로 대신 밉니다.
  상호작용은 조종하는 PC가 거리를 검사해 끝내고, `InteractionMessage`는 모든 PC에 옵니다.
  그 밖에 다른 PC가 호스트의 물체에 하는 일은 캐릭터의 `owner` 필드로 알립니다(예: 1인칭 샘플의 발사).
- **시스템은 어디서 도나**: 모든 PC에서 똑같이 돌고, 게임 코드는 혼자 하는 게임처럼 짭니다.
  결과의 주인은 엔진이 지킵니다: 들어온 PC가 나누는 엔티티를 만들거나 지우거나 컴포넌트를 붙이고 떼는 명령은 버리고, 다른 PC가 정하는 필드는 틱이 끝날 때 원래 값으로 되돌립니다.
  나누지 않는 엔티티(효과, 장식)는 PC마다 따로 만들고 지웁니다.
  그래서 들어온 PC의 시스템은 한 틱 동안만 자기가 계산한 값을 봅니다.
  한 번만 나야 하는 효과는 나누는 필드의 변화를 보고 만듭니다(예: 1인칭 샘플의 탄착).
  클라이언트가 보낸 씬 이동·저장·불러오기·인원 요청은 버립니다.
- **플레이어 ID**: `PersonId`는 PC의 `save://player_profile.json`에 한 번 만들어 두는 사람의 ID이고, 세이브와 재접속이 이것으로 자기 캐릭터를 찾습니다.
  입력 슬롯은 이 PC에 앉은 사람에게만 있습니다.
  나간 사람의 `Player`와 캐릭터는 월드에 남고, 같은 ID로 다시 들어오면 그대로 이어 조종합니다.
  ID가 정말 그 사람 것인지는 확인하지 않습니다(예정 Stage 7, EOS).
- **들어오기와 레벨 이동**: 들어온 PC는 호스트의 씬을 평소 씬 이동과 같은 길로 읽고, 다 읽으면 호스트가 지금 상태를 보냅니다.
  연결이 끝나면 월드는 그 PC 혼자의 게임으로 이어지며, 타이틀로 갈지는 게임이 `Multiplayer` 리소스를 보고 정합니다.
- **길**: 게임은 `HostGameRequest`·`JoinGameRequest`·`LeaveGameRequest`를, 사람은 `--host`·`--join`을 씁니다.
  패킷을 나르는 쪽은 `Transport` trait(UDP, 테스트용 루프백)뿐이고 재전송·순서·쪼개기는 그 위의 `Connection`에 한 번만 있습니다.
  호스트와 들어온 PC가 각각 하는 일은 `Session` 안에서 다른 타입이라, 한쪽 상태를 다른 쪽에서 쓰는 코드는 컴파일되지 않습니다.
- 멀티플레이 중에는 되감지 않고, 그 구간의 입력 기록은 리플레이하지 않습니다.
- **받은 값은 믿지 않음**: 상대가 보낸 필드 값은 파일의 값과 똑같이 범위와 허용 목록을 검사하고, 번호와 길이는 넘치지 않는지 확인한 뒤에만 셈합니다.
  깨진 패킷은 그 패킷만 버립니다.
- **파티클**: 저작 컴포넌트는 `world`에, 어떤 효과가 언제 몇 개를 내보내는지는 `plana_particles`에, 이를 엔티티와 잇는 시스템은 `render_extract`에 있습니다.
  파티클 하나하나는 GPU에만 있는 표시용이라 저장·네트워크·결정성 대상이 아닙니다.
  한 번 터지는 효과도 엔티티입니다.
  `plana_particles`는 `world`를 모르므로 `Instances`를 월드의 리소스로 감싸는 일도 `render_extract`가 합니다.
- **효과 파일의 값**: 파일의 객체마다 `#[derive(Reflect)]` struct가 하나씩 있고(`effect.rs`), 범위와 설명은 그 필드에 적습니다.
  파일 읽기, `particle_patch`, AI가 보는 스키마, Editor의 Details가 모두 이것을 모은 `sections.rs`의 목록에서 나옵니다.
  Sprite, Ribbon, Mesh, Light는 `Render` enum이라, 한 렌더러의 값을 다른 렌더러에서 읽을 수 없습니다.
  후보 여러 개를 나란히 비교하는 순서는 `scripts/capture/particle_preview.py` 머리말에 있습니다.

---

## 4. 기술 선택 (C++ 기준)

버전과 의존성은 `vcpkg.json`과 `CMakePresets.json`이 원본이고, 여기에는 이유가 필요한 선택만 적습니다.

- **게임 로직은 C++ 하나**: 스크립트 VM 없이 AI가 한 언어로 디버깅하고, 빠른 반복은 튜닝 JSON과 게임 DLL 교체가 맡습니다.
- **Debug에서도 핵심 모듈은 최적화** (`plana_optimize_in_debug`): 실행기가 Debug 빌드로 씬을 열므로 Debug에서도 60 FPS여야 합니다.
- **PC 빌드는 컴파일 결과를 worktree끼리 나눠 씀** (`cmake/CompilerCache.cmake`): 병렬 컴파일이 이미 CPU를 다 쓰므로 같은 것을 다시 컴파일하지 않는 것이 가장 빠릅니다.
- **플랫폼**: Windows 창과 Headless, Linux는 Headless입니다(서버 후보, 창은 실험적).
- **영상은 AV1**: 로열티 없는 코덱이고 같은 파일로 하드웨어 디코딩으로 옮길 수 있습니다.

### 4.1 명령어 모음 (C++ 기준)

빌드·테스트·포맷은 [AGENTS.md](../AGENTS.md) 2절에 있습니다.
옵션과 예시는 각 스크립트의 머리 주석과 `--help`(`plana`, `plana_cooker`)가 원본입니다.
`.ps1`은 `powershell -ExecutionPolicy Bypass -File`로, `.py`는 `python`으로 실행합니다.

| 하려는 일 | 명령 |
| --- | --- |
| 빌드 후 Editor / 실행기 메뉴 | `run_plana.bat` / `run_plana.bat menu` |
| Visual Studio 솔루션 만들고 열기 | `open_solution.bat` (`build/visual-studio`, 커밋하지 않음) |
| 게임 플레이하기 | `cargo build` 뒤 `target/debug/plana --game <이름>` |
| 게임을 Editor로 열기 | `scripts/dev/launcher.ps1 -Action game:<이름>` |
| 새 게임 | `scripts/dev/new_game.py <이름>` |
| 게임 패키지 (셰이더 굽기까지, 출력은 체크아웃 밖) | `scripts/dev/package_game.py <이름> --output <폴더>` |
| 게임 JSON 검사 | `plana --game <이름> --content-check` (틀린 파일이 있으면 종료 코드 1, AI는 `content_check`) |
| 게임 하나의 테스트 | `cargo test -p <게임>` |
| 성능 게이트 (`windows-release`) | `scripts/capture/benchmark.ps1` |
| 시스템별 프레임 시간 (`windows-profile`) | Tracy 프로파일러를 실행 중인 `plana.exe`에 연결 |
| 룩데브 전후 비교 | `scripts/capture/lookdev_capture.py`, `lookdev_compare.py` |
| 파티클 후보 나란히 비교 | `scripts/capture/particle_preview.py` |
| 오프라인 영상 → MP4 | `plana --scene <씬> --write-movie <폴더> --frames <N>`, `scripts/capture/encode_movie.py <폴더>` |
| 실시간 창 녹화 (소리 포함) | `scripts/capture/record_realtime.ps1` |
| 캡처 PNG의 재현 정보 | `scripts/capture/capture_info.py` |
| 모션 품질 / 변형을 실제 모캡과 비교하며 다듬기 | `cargo test -p third_person_sample motion::quality -- --nocapture` / `scripts/capture/motion_variants.py measure <폴더>` |
| 빠진 동작의 모션 클립 찾아 심사하기 / 추가한 클립의 효과 재기 | `scripts/capture/motion_clips.py find` / `scripts/capture/motion_variants.py clips` |
| 모든 샘플 플레이테스트 | `scripts/ci/playtests.py` |
| 도구 한 번 호출 | `plana --game <이름> --rpc '{"jsonrpc":"2.0","id":1,"method":"playtest_run","params":{"Path":"game://playtests/<이름>.playtest.json"}}'` (통과하지 못하면 종료 코드 5) |
| 내비게이션 굽기 | `--rpc`로 `sim_step`(1프레임) 다음 `navigation_bake` |
| 로컬 전용 씬 점검 | `scripts/dev/smoke_scenes.ps1` |
| 배포본 만들기·공개 | 사용자가 받는 파일이 바뀐 main 커밋에서 CI가 모두 통과하면 GitHub Actions의 `Release`가 스스로 실행 (`scripts/release/`. 런처는 자기에게 든 공개 키와 짝인 키로 서명한 배포본만 받고, 그 키는 `main`만 쓸 수 있는 environment `release`에 있음) |
| 잘못 나간 배포본 되돌리기 | main에서 되돌리면 CI 통과 뒤 `Release`가 실행됨 (런처는 옛 버전을 받지 않으므로 되돌린 상태가 새 버전으로 나감) |
| 인스톨러와 런처 빌드 | `cargo build -p plana_launcher --profile shipping` |
| 바뀐 에셋 모두 쿠킹 (게임을 열면 저절로 함) | `plana_cooker --content <content 폴더>` |
| 라이브러리 라이선스와 취약점 검사 | `cargo deny --workspace check` |
| 에셋 하나 쿠킹 | `plana_cooker --input <파일> --output content/cooked --prefix engine://<content/ 아래 파일 경로>` |
| 지형 굽기 | 게임 콘텐츠의 `<이름>.terrain.json`은 게임을 열 때 구움. 손으로는 `plana_cooker --input <이름>.terrain.json --output <쿠킹 폴더> --prefix game://<이름>.terrain.json` |
| 레시피로 소품 모델 만들기 | `uv run --script scripts/content/make_model.py <레시피>` (`uv`는 `python -m pip install uv`) |
| 물길 굽기 | 게임 콘텐츠의 `<이름>.water.json`은 게임을 열 때 구움. 손으로는 지형 모델을 먼저 쿠킹한 뒤 `plana_cooker --input <이름>.water.json --output <같은 폴더> --prefix game://water/<이름>.water.json` |
| 해안 굽기 | 게임 콘텐츠의 `<이름>.shore.json`은 게임을 열 때 구움. 손으로는 지형 모델을 먼저 쿠킹한 뒤 `plana_cooker --input <이름>.shore.json --output <같은 폴더> --prefix game://water/<이름>.shore.json` |
| UI 화면 미리보기 | `plana --window --ui-screen engine://ui/<화면>.ui.json` (바인딩이 있으면 그 게임의 `--game`) |

창이 있는 빌드는 창을 띄우고, `--frames`, `--render`, `--rpc`처럼 혼자 도는 실행의 옵션이 있으면 `--window`나 `--editor` 없이는 Headless로 돕니다.

골든은 안티에일리어싱을 끈 Lavapipe 프레임이고, 의도한 화면 변경일 때만 다시 만들어 커밋에 이유를 적습니다.
PNG를 지우고 CI를 돌리면 실패하면서 새 이미지를 `test-images-*`와 `GOLDEN64` 로그 줄로 남깁니다.

---

## 5. 저장소 구조 (C++ 기준)

- `engine/<모듈>/`, `tools/`(cli, cooker, editor, launcher), `games/<이름>/`, `tests/`(모듈별 테스트, 테스트 씬, 골든)
- `content/`: `engine://` 원본, `cmake/`: 빌드 도우미와 구조 검사, `docs/research/`: 참고용 조사
- `scripts/`: `dev/`(빌드·실행), `check/`(PR 전 검사·포맷), `content/`(에셋 생성·변환·씬 마이그레이션), `capture/`(캡처·영상·벤치마크), `ci/`, `cloud/`, `release/`(배포본)
