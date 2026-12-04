# PlanaEngine Milestone Roadmap

실사 PBR과 **명조(Wuthering Waves)급 이상의 하이엔드 서브컬처(NPR/PBR 하이브리드) 표현력**을 아우르는 AAA 오픈월드 게임 엔진을 최종 목표로 하되, **마일스톤 사이사이에 실제 결과물인 Stage를 끼워 넣어 엔진을 단계적으로 실전 검증** 하며(Stage 1 MMD 공연 → Stage 2 샘플 게임 2종 → Stage 3 오픈월드 게임), 소규모 무대에서 최상급 캐릭터·조명·시청각 코어를 먼저 완성한 뒤 대규모 심리스 오픈월드와 멀티플레이로 확장하고 매 마일스톤마다 실행 가능하고 AI가 자동 검증할 수 있는 결과물을 확보하는 점진적 로드맵입니다.

---

## 로드맵 한눈에 보기

```mermaid
flowchart TB
    subgraph Core["엔진 코어 (완료)"]
        direction LR
        M0["M0<br/>Foundation & AI Harness"] --> M1["M1<br/>Vulkan RHI & Visual Diff"] --> M2["M2<br/>ECS, Scene & Agent"] --> M3["M3<br/>PBR & Asset Pipeline"]
    end
    subgraph Character["캐릭터 & 물리 (완료)"]
        direction LR
        M4["M4<br/>Physics & Vehicles"] --> M5["M5<br/>Humanoid & Animation"] --> M6["M6<br/>Toon & SpringBone"]
    end
    subgraph Stage1["Stage 1 트랙"]
        direction LR
        M7["M7<br/>Engine Prep & Stage Lighting"] --> M8["M8<br/>Music & Motion Timeline"] --> S1(["Stage 1<br/>MMD 공연"])
    end
    subgraph Stage2["Stage 2 트랙"]
        direction LR
        S2(["Stage 2<br/>샘플 게임 2종"])
        AIC["AI 채팅<br/>(DevTools에서 대화로 작업, 병행)"]
    end
    subgraph Stage3["Stage 3 트랙"]
        direction LR
        M9["M9<br/>DevTools & Editing Workflow"] --> M10["M10<br/>Game Services<br/>& Enemy AI"] --> M11["M11<br/>Runtime UI<br/>& Spatial Audio"] --> M12["M12<br/>Packaging & Shipping"] --> M13["M13<br/>Atmosphere & Time of Day"] --> M14["M14<br/>Open-World Streaming"] --> M15["M15<br/>Living Open-World"] --> S3(["Stage 3<br/>오픈월드 게임"])
    end
    subgraph Beyond["이후"]
        direction LR
        M16["M16<br/>Multiplayer & Dedicated Server"]
    end
    Core --> Character --> Stage1 --> Stage2 --> Stage3 --> Beyond

    classDef done fill:#d9f2e3,stroke:#2e8b57,color:#1b4d33
    classDef stage fill:#fff1c9,stroke:#c99a06,color:#5c4500,font-weight:bold
    class M0,M1,M2,M3,M4,M5,M6,M7,M8,S1 done
    class S2,S3 stage
```

- **주 작업 방식은 DevTools AI 채팅**: 앞으로 프라나 엔진의 주 작업 방식은 실행 중인 게임의 DevTools에서 `Enter`를 눌러 AI와 대화하며 그 자리에서 게임을 고치는 것입니다. 아래 [AI 채팅](#ai-채팅-devtools에서-대화로-작업하기-주-작업-방식-stage-2와-병행) 항목을 Stage 2와 병행해 먼저 만들고, 이후 마일스톤의 편집·재시작 기능(M9 통일 편집 모델, M10 Fast Restart)은 이 대화 흐름에 붙는 것을 기준으로 설계합니다.

- **Stage 2 재정의**: Stage 2는 장르 표준 샘플 게임 2종(First Person Sample, Third Person Sample)입니다. 샘플은 이미 있는 입력·캐릭터 이동·물리·카메라 위에 작은 엔진 보강만 더해 만들 수 있으므로 M9 앞에 두고, 원래 Stage 2 트랙이던 M9~M12(편집 도구, 게임 서비스·적 AI, 런타임 UI, 배포 패키징)는 Stage 3 트랙 앞쪽으로 옮겼습니다. 배포 패키지 검증은 M12에서 샘플 게임으로 먼저 하고, Stage 3에서 오픈월드 규모로 다시 합니다.
- **Stage 종료 시 재계획**: 각 Stage가 끝나면 그 결과(엔진 결함·누락 목록, 제작 속도, 성능 실측)로 다음 트랙 마일스톤의 범위와 순서를 다시 계획합니다. 아래 M9 이후 내용은 현재 시점의 초안이며, 특히 M16 멀티플레이는 진행 여부 자체를 Stage 3 결과로 결정합니다.
- **확정과 후보**: 데이터가 쌓인 뒤에 바꾸면 마이그레이션이 필요한 결정(파일 형식, ID 규칙, 컴포넌트 구조, 씬 스키마)만 **(확정)**으로 표시해 지금 정해 둡니다. 나머지 구현 세부는 마일스톤마다 **후보 — 착수 시 재검토** 묶음에 두고, 근거는 `docs/`의 조사 문서에 남깁니다. 후보는 그 마일스톤을 시작할 때 앞선 Stage 결과와 함께 다시 정하며, 그대로 채택하거나 버릴 수 있습니다. M10 이후 마일스톤은 범위만 정한 초안이므로, 별도 표시가 없는 산출물·완료 조건도 착수 시 다시 검토합니다.

---

## 공통 성능 게이트 기준 (Performance Gate Baseline)
- **측정 기준 하드웨어**: 현재 개발 PC(NVIDIA GeForce RTX 5080 · Intel Core i7-14700KF), Release 빌드(`windows-release`), 1920×1080 Headless 오프스크린 렌더, `scripts/benchmark_m*.ps1`.
- **최소 사양 목표**: **RTX 4060급 GPU에서 1080p 60 FPS**. 실기기 대신 기준 PC에서 예산을 줄여 근사하며(RTX 5080 ≈ RTX 4060의 약 2.5~3배 래스터 성능), 실기기 검증은 M12 배포 패키지(샘플 게임)에서 1회 수행하고, 오픈월드 규모는 Stage 3에서 다시 확인합니다.
- **각 마일스톤 완료 조건의 "1080p 60 FPS"는 다음 두 게이트를 모두 통과해야 합니다**:
  1. **최소 사양 근사 GPU 예산**: 프레임 전체를 감싸는 GPU 타임스탬프(`renderer.last_frame_stats.gpu_frame_time_ms`)가 **6.0ms 이하**(`-MaxGpuFrameMs`, 기본 6.0)
  2. **기준 PC 실시간 하한**: 평균 프레임 벽시계 시간(`stats.avg_frame_time_ms`, CPU 시뮬레이션 + 렌더 제출 + 대기 포함) 기준 **60 FPS 이상**(`-TargetMinFps`)
- **워밍업 제외**: 벤치마크는 `--frames 180 --warmup-frames 30`으로 실행합니다. 앞 30프레임(셰이더 컴파일·파이프라인 생성·첫 업로드 등 시작 비용, 첫 프레임 약 150ms)은 정상 실행되지만 벽시계·CPU 스테이지 집계(`total`/`avg`/`max`)에서 제외되며(`RuntimeConfig::TimingWarmupFrames`, `stats.timed_frames`), 평균이 측정 프레임 수에 따라 흔들리지 않습니다. 플레이 중 파이프라인 컴파일 히치는 이 게이트가 아닌 M7 셰이더 `Hot Reload`·M14 스트리밍 히치 검증에서 다룹니다.
- **M6 완료 시점 실측(워밍업 30프레임 제외)**: GPU 0.16~0.88ms(M3 PBR 쇼케이스 0.16 · M3 콜로네이드 스트레스 0.22 · M5 휴머노이드 0.23 · M6 측광/역광 0.39 · M6 클로즈업 DoF 0.88), 평균 벽시계 1.4~2.7ms(M3 쇼케이스 1.36 · M6 3종 약 1.5 · M5 1.71 · M3 콜로네이드 2.68). 현재 테스트 씬은 예산 대비 여유가 매우 크므로, 이 게이트는 M7(100+ 무대 광원·볼류메트릭 빔) 이후 실질적인 회귀 감지 수단이 됩니다. CPU 전용 예산 게이트는 CPU 부하가 커지는 M11(UI·공간 음향)·M15(군중·교통) 시점에 도입합니다.
- **Headless Hot Reload 폴링과 벤치마크**: Headless 모드는 기본으로 매 프레임 `Runtime::PollHotReload()`를 호출하고 `FileWatcher::PollChanges(ForceContentRead=true)`로 감시 파일 전체를 읽어 해시하므로 Input 스테이지 비용이 커집니다. 즉시 재로드에 의존하는 테스트(`TestWorldEcsAndScene`, `TestSpringBone`)를 위해 이 기본값은 유지하고, 벤치마크 스크립트는 `--no-hot-reload`로 감시를 끕니다. 폴링 간격은 `RuntimeConfig::HotReloadPollIntervalMs`(CLI `--hot-reload-poll-ms`)로 바꿀 수 있습니다. M6 완료 시점 실측(위)은 이 옵션 도입 전 값이라 폴링 비용이 포함돼 있습니다.
- CI(GitHub Actions)·Lavapipe 환경은 성능 게이트가 아닌 기능·시각 회귀(Golden Image Diff)만 판정하며, Catch2 하드웨어 GPU 예산 테스트(예: `TestCharacterRenderM6`)는 16.67ms 하한만 확인합니다.
- 기준 하드웨어나 최소 사양 목표가 바뀌면 이 절과 스크립트 기본값을 함께 갱신하고, 이전 마일스톤 벤치마크를 다시 측정합니다.

---

## M0: Foundation & AI-First Harness (완료)
**목표**: 10초 이내 증분 빌드가 가능한 C++20 기반 코드베이스와 Headless 테스트 하네스 구축

- **핵심 산출물**
  - `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json` (`window` feature로 `sdl3` 분리), `vcpkg-configuration.json`, `.gitattributes`
  - `plana::core`: 로거, 어설션, 타이머, 프레임/풀 메모리 할당자, GLM 기반 수학 계층(`WorldPos64`), 잡 시스템 v1 (`Dispatch`, `ParallelFor`, `Wait`)
  - `plana::platform`: `PLANA_HEADLESS_ONLY` 옵션 지원 + SDL3 기반 윈도우/입력(`InputFrame`) 및 순수 Headless 실행 모드 (Windows/Linux CI 호환)
  - `plana::runtime`: 최소 프레임 루프 및 `RuntimeConfig` (Headless / Window 모드 전환)
  - `plana::cli`: Headless 실행 진입점 (`plana --headless --frames 10`)
  - `AGENTS.md` 및 GitHub Actions CI (자동 빌드 + 테스트)
- **완료 조건 (Exit Criteria)**
  - 단일 명령으로 Configure → Build → Test 통과
  - 잡 시스템 멀티스레드 스트레스 테스트 통과
  - **완료 확인**: 위 완료 조건 모두 통과

---

## M1: Vulkan 1.3 Backend & Automated Visual Verification (완료)
**목표**: 얇은 `plana::rhi` 경계 위의 Vulkan 1.3 백엔드 및 초기 `plana::render` 기반을 구축하고, AI가 스스로 렌더링 결과를 검증하는 루프 완성

- **핵심 산출물**
  - `plana::rhi`: Device, Queue, CommandList, Buffer, Texture, Pipeline, Fence/Timeline Semaphore 얇은 래퍼 및 Vulkan 1.3 백엔드 (Dynamic Rendering, Sync2, Bindless Descriptor Indexing, Buffer Device Address, VMA)
  - 외부 전역 `VULKAN_SDK` 수동 설치에 의존하지 않도록 `vcpkg.json` 매니페스트(`vulkan-headers`, `volk`, `vulkan-memory-allocator`, `vulkan-validationlayers`, `shader-slang`, `lodepng`) 기반 재현 가능 그래픽스 툴체인 구성
  - 셰이더 컴파일 파이프라인 (**Slang → SPIR-V**, 모듈 `import` 및 내장 리플렉션 연계)
  - `plana::render` 기초 & **Render Graph v1**: 자동 Sync2 배리어 합성, 위상 정렬 패스 스케줄링, Dead Pass 컬링 (`plana::rhi`와 모듈 분리, 초기 셰이더·뷰 규약부터 Camera-Relative `float32` 좌표 기준 채택)
  - **Headless 오프스크린 렌더 + Golden Image Diff 테스트** (PNG 출력 및 하드웨어 GPU ↔ CI Lavapipe 간 미세 보간 편차를 허용하는 SSIM/RMSE 임계치 자동 비교)
  - 윈도우 모드에서 삼각형/회전 큐브 실시간 렌더링 (`plana --window`, `--scene cube|triangle`)
- **완료 조건 (Exit Criteria)**
  - CI 또는 Headless CLI에서 오프스크린 렌더링 결과를 생성하고 기준 이미지와 자동 비교 통과 (`tests/golden/*.png`)
  - Vulkan Validation Layers 에러/경고 0건 (`headless-debug` 및 `windows-debug` 검증 완료)
  - **완료 확인**: 위 완료 조건 모두 통과

---

## M2: Declarative World, ECS & Agent Control Plane (완료)
**목표**: PlanaEngine을 진정한 "AI-First 엔진"으로 만드는 핵심 제어 평면 완성

- **핵심 산출물**
  - `plana::world`: 인스턴스 소유(무싱글턴) 데이터 지향 ECS (`Transform` 월드 좌표는 초기부터 `WorldPos64` 채택하여 M14 대규모 월드 전환 시 스키마 호환성 보장), 경량 리플렉션, `DebugDrawBuffer`, 결정적 Fixed-Timestep 시뮬레이션 루프
  - 절차적 기본 도형(Box/Sphere/Plane) 렌더 컴포넌트 및 `plana::runtime` `RenderSync` 스냅샷(`RenderScene`) 추출 v1 (M3 에셋 로더 도입 전에도 렌더링·캡처 검증이 완결되도록 구성)
  - 선언적 텍스트 씬 포맷(`.scene.json`) 로더/세이버
  - `plana::agent`: 로컬 IPC / JSON-RPC 서버(포트는 `RuntimeConfig`로 주입하여 다중 인스턴스 동시 진단 지원) 및 **MCP 서버 브리지**
    - 지원 명령(총 14종): 핵심 7종(`world.query`, `subsystem.inspect`, `entity.spawn`, `entity.patch`, `sim.step`, `render.capture`, `perf.snapshot` — `perf.snapshot`은 엔진 내장 CPU 스테이지 타이머·GPU 타임스탬프 쿼리 기반으로 우선 제공하며 M3에서 Tracy 심층 프로파일링과 연동) + 씬·튜닝·디버그·수명 보조 7종(`scene.load`, `scene.save`, `scene.clear`, `tuning.get`, `tuning.patch`, `debug.draw`, `agent.shutdown` — 이후 `engine.quit`으로 이름 변경, `scene.reload` 추가)
  - 핫리로드 v1 (씬 및 선언적 밸런스·파라미터 JSON 변경 감지 시 재컴파일·재시작 없이 런타임 즉시 반영)
- **완료 조건 (Exit Criteria)**
  - AI 에이전트가 MCP/CLI 명령만으로 빈 씬에 엔티티를 배치하고, 카메라를 이동하고, 렌더링 이미지를 캡처해 결과를 검증하는 E2E 시나리오 통과
  - **완료 확인**: 위 완료 조건 모두 통과

---

## M3: 3D PBR Renderer & Async Asset Pipeline (완료)
**목표**: 실사급 3D 에셋을 로드·렌더링할 수 있는 현대적 렌더 파이프라인 구축

- **핵심 산출물**
  - `plana::asset` (CPU 전용 경계, `plana::rhi` 비의존): `VirtualFileSystem::ReadRange` 기반 비동기 런타임 에셋 로더(청크 단위 비동기 읽기 `ReadChunkAsync` 및 `.paudio`·스켈레톤/애니메이션 공유 바이너리 헤더 확장 규약 포함, GPU 업로드·캐시는 `plana::render::GpuAssetCache` 소유) + 오프라인 `tools/cooker` (`plana::asset`의 바이너리 포맷 헤더/스키마를 직접 공유하는 `fastgltf` + `stb` + `meshoptimizer` 기반 glTF 2.0 임포터 및 Content-Addressed `.passet` 바이너리 쿠커, 카툰 아웃라인·커스텀 셰이딩을 위해 `COLOR_0`/`TEXCOORD_1` 등 선택적 버텍스 속성 보존 및 향후 M14 블록 압축을 위한 `BC1`~`BC7` 열거형 예약)
  - `plana::rhi` 및 `RenderGraph` v2 고도화: 비동기 에셋 스트리밍·언로드를 위한 Timeline Semaphore 기반 **지연 삭제 큐(Deferred Deletion)** 및 **Bindless 슬롯 지연 회수(Free-List)**, **Compute Pipeline(`Dispatch`)**, **Indirect Draw(`DrawIndexedIndirectCount`) 및 `ResourceState::IndirectArgument` Sync2 배리어**, HDR 포맷(`RGBA16Float`), Cubemap/2D Array/Mipmap 서브리소스 뷰 및 PCF 비교 샘플러, `RenderGraph` 레이어/밉 어태치먼트 타깃(`WriteColorSubresource`/`WriteDepthSubresource`)
  - Bindless PBR 머티리얼(Albedo, Normal, Roughness/Metallic/Occlusion — 카툰/NPR 등 다중 스타일 확장을 위한 `ShadingModel` `LitPBR`/`Unlit`/`Toon` 및 커스텀 슬롯 포함), Split-Sum IBL 환경광 베이킹, 4-캐스케이드 Directional Shadow (CSM)
  - 포스트 프로세싱 기초: HDR Tone Mapping(`ACES`/`AgX`/`AgxPunchy`/`Neutral`/`Gt`/`Gt7`/`TonyMcMapface` 선언적 `Tuning` + `Hot Reload` 교체), 휘도 히스토그램 Auto-Exposure, Anti-Aliasing(`FXAA`/`TAA`)
  - GPU-Driven Frustum Culling (`CullInstances.slang` Compute + 통합 기하 아레나 `DrawIndexedIndirectCount`)
  - Tracy 프로파일러 연동(`PLANA_ENABLE_TRACY` 토글, `plana::core::Profiler` 헤더 격리) 및 `plana::devtools` 도킹 뷰포트 + 리플렉션 기반 ImGui 인스펙터(`OverlayDrawList` Bindless 2D 패스 경유로 raw Vulkan/SDL3 핸들 비노출 유지, `plana_devtools` 및 `plana --devtools` 진입점 제공, `PLANA_HEADLESS_ONLY=ON` 빌드 제외)
- **완료 조건 (Exit Criteria)**
  - 로컬 벤치마크: Sponza(`scripts/fetch_sponza.ps1`) 및 PBR/CSM/IBL 씬 1080p 60 FPS 이상 렌더링 검증(`scripts/benchmark_m3.ps1`)
  - CI/Headless 자동 시각 회귀: 저장소 내 경량 glTF PBR 테스트 씬(`content/scenes/m3_pbr_showcase.scene.json`)의 Headless 렌더링(PBR + CSM + Tone Mapping) Golden Image Diff 통과 (이 골든은 이후 룩뎁 골든 `lookdev_day_full`·`lookdev_night_face`로 통합되어 삭제)
  - 비동기 로딩: 에셋 쿠킹 및 런타임 로딩이 비동기 잡 시스템에서 프레임 드랍 없이 동작(`TestAssetAndCooker`, `TestPbrAndRenderM3`)
  - 품질·호환성 게이트: Vulkan Validation Layers 에러/경고 0건(Deferred Deletion, Bindless Free-List, Compute→Indirect Sync2 배리어 포함) 및 `PLANA_HEADLESS_ONLY=ON` 빌드·테스트 통과(`plana::devtools` 제외, `plana::asset`·`tools/cooker`·Headless PBR 정상 동작)
  - **완료 확인**: 위 완료 조건 모두 통과

---

## M4: Physics, Character & Vehicle Sandbox (완료)
**목표**: GTA 스타일 게임플레이의 핵심인 "걷고, 운전하고, 충돌하는" 물리 샌드박스 완성

- **핵심 산출물**
  - `plana::physics`: Jolt Physics 5.7.0 통합(`vcpkg` 오버레이 포트 `DOUBLE_PRECISION=ON`으로 **`JPH_DOUBLE_PRECISION`** 기본 채택, `JPH::JobSystemWithBarrier` 어댑터로 `plana::core::JobSystem` 단일 스레드 풀 공유, `<Jolt/...>` `.cpp` PIMPL 완전 격리), 리지드바디/콜라이더(CPU 메시 콜라이더 포함), 레이캐스트 및 구·캡슐 스윕, `world::DebugDrawBuffer` 물리 디버그 드로우, 물리·오디오·VFX 공통 `SurfaceType` 재질 태그(`content/config/physics_surfaces.json`)
  - 3인칭 캐릭터 컨트롤러(`JPH::CharacterVirtual` 계단 오르기·코요테 타임·동적 프롭 밀기·`ExternalControl` 외부 제어 훅, `content/config/character_tuning.json`) + 엔드투엔드 스켈레탈 애니메이션(`tools/cooker` glTF 스킨/애니메이션 `.passet` 쿠킹, `plana::anim` 1D 로코모션 블렌드·크로스페이드·`CustomState`/범용 2-Bone IK, `plana::render` PBR/CSM/TAA/아웃라인 4-Weight GPU 스키닝) + 범용 프로필 블렌딩 3인칭 카메라 리그(`CameraRigSystem`: 구 스윕 벽 충돌 회피, 동적 `Focus`(`EntityRef`)/프로필 보간, 속도 연동 FOV, `content/config/camera_tuning.json`)
  - 선언적 JSON 기반 범용 Input Action / Context 매핑(`plana::platform::InputActionMap` + `content/config/input_bindings.json`: 원시 물리 `KeyCode` 및 동적 문자열 컨텍스트·액션·1D 축 바인딩, SDL3 게임패드 핫플러그 및 방사형+축별 데드존/응답 커브)
  - 순수 4륜 물리 제약(`plana::physics`: `JPH::VehicleConstraint` + `JPH::WheeledVehicleController` + 원통 스윕 휠 충돌, 노면 `SurfaceType` 타이어 마찰, 비주얼 4륜 동기화, `content/config/vehicle_tuning.json`) 및 엔진/컨텐츠 경계 분리(`plana::gameplay` `IGameModule` 선제 도입 + `world::TuningDomainRegistry` + `games/vehicle_sandbox` `VehicleSandboxModule`: 차량 승하차·도어 캡슐 스윕, 보행↔운전 입력/카메라 전환, GTA식 아케이드 주행 어시스트, 차량-보행자 OBB 래그돌 트리거, 스티어링 휠 Hand IK — `games/vehicle_sandbox/content/config/vehicle_gameplay_tuning.json`(당시 `content/config/`, Content split 이후 게임 콘텐츠로 이동) 무재시작 `Hot Reload` 및 `AgentDispatcher`/`DevToolsApp` 범용 도메인 통합)
  - Headless 결정적 물리 회귀 테스트 및 샌드박스 씬 검증(`games/vehicle_sandbox/content/scenes/m4_vehicle_sandbox.scene.json`) (이 씬의 골든은 이후 룩뎁 골든 `lookdev_day_full`·`lookdev_night_face`로 통합되어 삭제)
- **완료 조건 (Exit Criteria)**
  - 테스트 트랙(`m4_vehicle_sandbox.scene.json`)에서 캐릭터 계단 이동·승하차·차량 가속/드리프트/프롭 충돌이 60Hz 고정 물리 스텝으로 안정 동작(`TestPhysicsJolt`, `TestVehicleCharacterSandbox`)
  - 동일 플랫폼·동일 빌드 내 동일 시드/입력으로 멀티스레드 Headless 1,000프레임 재현 시 위치·회전·속도 오차 `0.0` 검증 통과(`TestVehicleCharacterSandbox`)
  - **완료 확인**: 위 완료 조건 모두 통과

---

## M5: Humanoid Character & Advanced Animation (완료)
**목표**: M4의 경량 마네킹 기반 스켈레탈 파이프라인을 **VRoid(`.vrm`) 및 오픈소스 glTF 휴머노이드를 즉시 투입·조종할 수 있는 풀 리그 인간형 캐릭터 시스템(리타게팅·실전 IK·래그돌·표정·모듈형 파츠·LOD)**으로 고도화하여 플레이어와 M15 보행자 군중의 기반 완성 *(피부 SSS·얼굴 SDF·눈·헤어 전용 셰이딩 및 천/머리카락 2차 물리는 직후 M6에서 집중 완성)*

- **핵심 산출물**
  - **표준 휴머노이드 규격(VRM 1.0 호환 55본) & VRoid/오픈소스 네이티브 쿠킹 (`plana::asset`, `tools/cooker`, `plana::anim`)**:
    - 오른손 Y-Up · `+Z` 정면 · 발바닥 원점 · T-Pose 기준의 표준 휴머노이드 아바타 매핑(`.avatar.json`, 필수 15본 + 선택 손가락/어깨/눈/발끝 최대 55본, `HumanoidTypes`)
    - `tools/cooker` `.vrm`(VRM 1.0 `VRMC_vrm` 및 VRM 0.x `VRM` `-Z→+Z` 180° Y 자동 정규화, 표정 프리셋 바인딩, MToon → `ShadingModelId::Toon` 매핑) 및 오픈소스 glTF(Mixamo·ReadyPlayerMe·Blender Rigify·UE Mannequin, 다중 스킨 병합 및 A-Pose → T-Pose 보정) 자동 아바타 매핑(`HumanoidAutoMapper`) 생성
    - 서로 다른 비율·본 네이밍의 휴머노이드 캐릭터 간 클립을 공유하는 **휴머노이드 리타게팅**(`HumanoidRetargeter`: T-Pose 회전 델타 + 골반 높이 스케일 보정) 및 **본 소켓(Bone Sockets)** 시스템(`RightHandSocket`, `LeftHandSocket`, `BackSocket`, `HeadSocket`, `PelvisSocket` + `SocketAttachmentComponent`)
  - **고급 로코모션 & 블렌딩 (`plana::anim` v2)**:
    - **2D BlendSpace**(Gradient Band Interpolation 기반 속도 × 방향 스트레이핑) 및 선언적 애니메이션 그래프(`content/config/humanoid_locomotion.animgraph.json` 무재시작 `Hot Reload`)
    - **상·하체 레이어 블렌딩(Bone Mask & Additive Layer)**: 이동 중 상체 독립 동작(`Wave`·`HitRecoil`) 합성
    - **Root Motion** 추출(`ConsumeRootMotionDelta`) 및 `CharacterControllerComponent` 연동, 결정적 발 접지 **애니메이션 이벤트 훅(`AnimationNotifyEvent`: `FootstepLeft`/`FootstepRight`)**, 워커 스레드별 제로 할당 스크래치 버퍼 재사용
  - **실전 IK & Jolt 물리 래그돌 (`plana::anim` ↔ `plana::physics`, `plana::runtime` 조율)**:
    - 해석적 2-Bone IK를 `Runtime` 물리 레이캐스트와 결합한 **Foot Placement IK + Pelvis 높이 보정**(경사로·계단 접지, Pole Vector Swivel 및 발바닥 법선 정렬), 시선·머리 **Look-At IK**(`SolveLookAtIk`), 범용 양손 **Hand IK**(`HandIkComponent`, 스티어링 휠 타깃 연결은 `games/vehicle_sandbox` 컨텐츠 계층에서 주입)
    - `plana::physics` 11-림브 **`JPH::Ragdoll`**(`SwingTwistConstraint`/`HingeConstraint`), `PhysicsLayer::{Ragdoll, Hitbox}` 및 자가·캡슐 충돌 필터(`JPH::GroupFilterTable`) 통합(`content/config/humanoid_ragdoll.ragdoll.json` `Tuning` + `Hot Reload`): 고속 차량/충격 피격 시 애니메이션 → 물리 래그돌 전환 및 안착 후 기상(`GetUpFront`/`GetUpBack`) 포즈 크로스페이드 복귀
  - **표정(Morph Targets), 모듈형 파츠, 반투명 패스 & 스키닝 LOD (`plana::asset`, `plana::render`, `plana::agent`)**:
    - `.passet` 바이너리 포맷 및 `tools/cooker`에 **Morph Target 델타 스트림(`MRHD`/`MRNM`/`MRP0`, 16바이트 해시 심 보존 `meshoptimizer` 리매핑 + Sparse Accessor 지원)** 및 `AnimationTargetProperty::MorphWeights` 쿠킹 확장, 스파스 활성 모프 GPU 평가(`GlobalMorphDeltaArena` + `ActiveMorphBuffers`: 표정·눈 깜빡임·립싱크, PBR/Toon·4-CSM·TAA `PreviousWeight`·`SelectionOutline` 일관 지원, 비모프 메시 제로 오버헤드)
    - **`AlphaMode::Blend` 반투명 PBR 패스(`HdrTransparentPbrPass`)** 추가(단일 컬러 타깃 백투프론트 정렬 합성, VRoid 눈 하이라이트·바이저 정상 렌더링) 및 다중 스킨드 메시 프리팹 자동 전개
    - `MasterPose` 본 팔레트 Zero-Copy 공유 기반 **모듈형 캐릭터 파츠 조합**(머리·헤어·상의·하의·신발·액세서리를 파츠별 `SkeletalMesh` 엔티티로 교체, 처음의 슬롯형 `ModularCharacterComponent`는 같은 일을 하는 길을 하나로 줄이며 제거)
    - 거리별 메시 **LOD(`Lods[0..3]`) 선택**, 원거리 애니메이션 업데이트 주기 쓰로틀링(`AnimationLodThrottleConfig`), 래그돌 동적 바운딩 구 갱신, 순수 리플렉션 자동 인스펙터 연동 및 `AgentDispatcher` `"ragdoll"`·`"animgraph"` 도메인 연동
  - **표준 풀 리그 휴머노이드 레퍼런스 에셋 & 자동 검증 (`content/`, `scripts/`, `tests/`)**:
    - CI/Headless 오프라인 재현용 오픈소스 휴머노이드 캐릭터 2종(`mpfb2_human.glb` 공식 CC0 MPFB2 53본 A-Pose + `vroid_sample_a.vrm` 공식 Pixiv VRoid 서브컬처 여성 캐릭터, `scripts/build_mpfb2_human.py`) 쿠킹 및 쇼케이스 씬(`content/scenes/m5_humanoid_showcase.scene.json`) 구성
    - Headless 결정적 회귀 테스트(`TestHumanoidAndVrmCooker`, `TestAnimationRetargetAndGraph`, `TestRagdollAndHumanoidIk`) 및 오프스크린 렌더 검증(`TestHumanoidRenderM5`) (이 씬의 골든은 이후 룩뎁 골든 `lookdev_day_full`·`lookdev_night_face`로 통합되어 삭제)
- **완료 조건 (Exit Criteria)**
  - 표준 풀 리그 인간형 캐릭터(및 VRoid `.vrm`/오픈소스 `.glb` 쿠킹 에셋)가 계단·경사로 Foot IK 접지, 차량 주행 Hand IK, 상하체 레이어 블렌딩 및 충돌 시 Jolt Ragdoll 전환·기상까지 60Hz 고정 물리 스텝으로 안정 동작(`TestRagdollAndHumanoidIk`, `TestAnimationRetargetAndGraph`)
  - 동일 플랫폼·동일 빌드 내 Root Motion 및 `JPH::Ragdoll` 전환을 포함한 멀티스레드 Headless 1,000프레임 결정적 시뮬레이션 회귀 오차 `0.0` 검증 통과(`TestRagdollAndHumanoidIk`)
  - 서로 다른 골격 비율의 휴머노이드 2종 간 애니메이션 리타게팅, 모듈형 파츠 교체, Morph Target 표정 및 `AlphaMode::Blend` 렌더링이 Headless 오프스크린 Golden Image Diff 및 Vulkan Validation Layers 에러/경고 0건 통과(`TestHumanoidRenderM5`)
  - `PLANA_HEADLESS_ONLY=ON` 빌드·테스트 통과 및 다수 휴머노이드(56 인스턴스) 동시 스키닝·LOD 시뮬레이션 60 FPS 예산 유지(`TestHumanoidRenderM5`)
  - **완료 확인**: 위 완료 조건 모두 통과

---

## M6: Subculture Character Rendering & Secondary Physics (완료)
**목표**: M5의 55본 휴머노이드 파이프라인 위에 **명조(Wuthering Waves)급 이상의 하이엔드 서브컬처(NPR/PBR 하이브리드) 캐릭터 셰이딩, 머리카락·의상 2차 물리(`SpringBone`), 인물 중심 시네마틱 포스트 프로세싱** 완성

- **핵심 산출물**
  - **RHI 스텐실 & Depth/Stencil Prepass 기반 (`plana::rhi`, `plana::render`)**:
    - `Format::D32FloatS8Uint`, 파이프라인 정적 `StencilState`(Compare/Pass/Fail/DepthFail Op·Mask·Reference), 결합 깊이/스텐실 레이아웃 전이 및 샘플링용 깊이 전용 뷰
    - 전용 `D32FloatS8Uint` 타깃에 기록하는 `DepthStencilPrepass`(포워드 패스와 동일한 지터 ViewProj, Toon 인스턴스가 있을 때만 실행하여 순수 PBR 씬은 제로 오버헤드) — 깊이는 림라이트·앞머리 그림자가 샘플링하고, 스텐실은 "가장 앞의 불투명 표면이 머리카락인 픽셀"을 표시
  - **하이엔드 서브컬처 캐릭터 셰이딩 (`ShadingModel::Toon` 서브프로필 / `ToonShading.slang`)**:
    - 머티리얼 파츠 역할(`MaterialPartRole`: `Face`/`Skin`/`Hair`/`Eye`/`Brow`/`Cloth`/`Metal`)을 `tools/cooker`가 VRM/VRoid 머티리얼 이름에서 자동 추론하고 `<model>.cook.json` 사이드카(역할·`face_sdf`·`ramp`·`matcap`·외곽선 옵션)로 오버라이드, Bindless Uber-Shader 동적 분기로 `ToonDefault`·`ToonFace`·`ToonHair`·`ToonEye` 평가
    - **얼굴 SDF 그림자 & 구면 법선 보정**: 헤드 본 바인드 포즈 델타 기반 `FaceForward`/`FaceRight`/얼굴 중심을 `RenderSync`에서 추출, `FaceSdf` 텍스처 연결 시 광원 방위각 임계 SDF 그림자, 미연결 에셋은 구면 법선 보정 + 완화 Ramp 자동 폴백
    - **다층 Ramp & NPR/PBR 하이브리드**: 파츠 역할별 행을 가진 전역 Ramp LUT 아틀라스(튜닝에서 런타임 베이크) + 머티리얼 Ramp 텍스처, MToon Shade Color/Texture 보존, 피부 SSS 웜 틴트, 밴드 양자화 GGX 스페큘러 + MatCap(절차적 폴백), IBL 간접광 평탄화, 깊이 오프셋 화면 공간 림라이트 및 앞머리→얼굴 깊이 오프셋 그림자
    - **헤어 & 아이**: Kajiya-Kay 이방성 엔젤링(2-로브), 패럴랙스 홍채 + 캐치라이트, 스텐실 기반 눈·눈썹 앞머리 투과(`ToonSeeThroughPass`, 정면 응시 페이드)
    - **`CharacterOutlinePass`**: 쿠커가 위치 용접·각도 가중으로 계산한 스무딩 법선(`ExtraMeshVertex::CustomFlags` 옥타헤드럴 인코딩) Inverted Hull, `COLOR_0` 알파 두께 제어, FOV/거리 보정 픽셀 폭 + 월드 최대 폭 클램프, 알베도 다크 틴트, GPU-Driven 단일 Indirect 드로우 및 TAA 속도 기록
  - **머리카락·의상·장신구 2차 물리 (`SpringBone` 솔버)**:
    - `tools/cooker`: VRM 1.0 `VRMC_springBone` 및 VRM 0.x `secondaryAnimation`을 단일 정규화 표현으로 변환하여 `.avatar.json` `spring_bones`(구/캡슐 콜라이더·콜라이더 그룹·체인)로 쿠킹
    - `plana::anim`: 고정 타임스텝/서브스텝 결정적 Verlet **SpringBone 솔버**(본 길이 보존, 구/캡슐 관통 해소, 급기동 관성 클램프·텔레포트/래그돌 리셋, 시뮬레이션 시간 기반 결정적 바람 필드, 애니메이션 LOD 쓰로틀 캐치업), 옵트인 `SpringBoneComponent`, `engine://config/humanoid_springbone.springbone.json` `Tuning` + `Hot Reload` 및 `"springbone"` 도메인
  - **시네마틱 포스트 프로세싱 (`plana::render`, `plana::runtime`)**:
    - 얇은 렌즈 CoC 기반 **Bokeh DoF**(렌즈 상태는 `CameraComponent` 소유: 수동 초점 거리 또는 `TrackTarget` 추적 초점 — 휴머노이드는 얼굴 중심, 지수 보간 포커스 풀 — 과 F-Stop·센서 높이), 다단계 **Mip-chain Dual-Kawase Bloom**(소프트 니 프리필터), `GT` 톤맵 추가, Shadow/Midtone/Highlight 틴트·채도·대비 및 Adobe `.cube` **3D LUT**(언랩 스트립) 색보정
    - 씬별 룩 프로필: `"toon"`(`engine://config/character_toon.toon.json`)·`"postprocess"`(`engine://config/post_process.postprocess.json`) `Tuning` 도메인 + `Hot Reload`, `EnvironmentComponent::ToonProfile`/`PostProcessProfile`로 선택
  - **레퍼런스 에셋 & 자동 검증 (`content/`, `scripts/`, `tests/`)**:
    - 완전 절차적 CC0 Toon 테스트 킷(`scripts/build_m6_toon_kit.py`: FaceSdf·Ramp·MatCap·홍채 텍스처, `COLOR_0` 외곽선 두께, `.cook.json` 사이드카, `anime_soft.cube` LUT — 이후 Neutral 톤매퍼 기본값에서 햇빛 받은 툰 피부를 흰색으로 밀어 올려 제거, 캐릭터 프로필은 틴트·채도만 사용) 및 측광·역광·클로즈업 쇼케이스 씬 3종(`scripts/build_m6_showcase_scenes.py`)
    - `TestCharacterRenderM6`(골든 3종·패스 스케줄·VVL 0건·튜닝 핫패치·쿠커 역할/스무딩 법선·`.cube` 파서·스텐실 포맷·1080p 예산), `TestSpringBone`(쿠커 정규화·솔버·결정성), `scripts/benchmark_m6.ps1`
- **완료 조건 (Exit Criteria)**
  - 역광·측광·클로즈업 다각도 서브컬처 캐릭터 쇼케이스 Headless 오프스크린 Golden Image Diff 통과(`tests/golden/m6_character_{backlight,closeup}_320x240.png`) (이후 일반 조명·셰이딩 골든은 룩뎁 골든 `lookdev_day_full`·`lookdev_night_face`로 통합되어 이 골든은 삭제) 및 1080p 60 FPS 유지(`scripts/benchmark_m6.ps1`, `TestCharacterRenderM6`)
  - 동일 플랫폼·동일 빌드 내 `SpringBone` + 바람 외력 + 콜라이더 충돌을 포함한 멀티스레드 Headless 1,000프레임 결정성 회귀 오차 `0.0` 및 Vulkan Validation Layers 에러/경고 0건 검증 통과(`TestSpringBone`, `TestCharacterRenderM6`)
  - **완료 확인**: 위 완료 조건 모두 통과

---

## M7: Engine Prep & Stage Lighting (`plana::runtime`, `plana::agent`, `plana::render`) (완료)
**목표**: M8 오디오·타임라인을 얹기 전에 **엔진 정비(Runtime 분리·Agent IPC 보안)와 Slang 셰이더 `Hot Reload`**를 끝내고, Stage 1 무대에 필요한 **다중 광원·볼류메트릭 빔**을 완성

- **핵심 산출물**
  - **엔진 정비 (`plana::runtime`, `plana::agent`)**:
    - **`Runtime.cpp` 책임 분리**: M8이 오디오 클럭·타임라인을 `plana::runtime`에 더하기 전에, 공개 API(`GetWorld`·`GetRenderer`·`RenderAndCaptureOffscreen` 등)는 그대로 둔 채 내부를 분리합니다. Tuning 도메인 등록, 엔진 시스템 등록(`SystemScheduler`에 올리는 `runtime.*`·`physics.*`·`anim.*` 등 `SystemDescription`, AGENTS.md 규칙 `scheduled-systems`), `RenderSync` 추출(`BuildWorldRenderScene`), 입력 래칭, 자유 카메라를 별도 파일로 옮기고, 비공개 상태는 PIMPL로 감춰 `Runtime.h` 포함 범위의 재빌드를 줄입니다. TAA 모션 이력은 렌더 쪽 소유로 옮기고 `AgeDebugPrimitives` 플래그의 이중 의미를 나눕니다. `RenderSync`와 오프스크린 캡처(`render.capture`)가 월드 상태를 바꾸지 않음을 캡처 전후 결정성 비교 테스트로 고정합니다.
    - **충돌→래그돌 정책 이전**: 차량·보행자 고속 충돌 시 래그돌 전환 판정(옮기기 전 엔진 시스템 `runtime.ragdoll_impact_triggers`, `HumanoidRuntimeBridge`, 지금은 게임 시스템 `vehicle_sandbox.ragdoll_impact`)은 장르 규칙이므로, 엔진에는 "래그돌 전환" 수단만 남기고 판정은 `IGameModule::OnRegisterSystems`로 등록하는 게임 시스템(`games/vehicle_sandbox`)으로 옮깁니다(M6 계획에서 이월, M4·M5 결정성 회귀 테스트 유지).
    - **Agent IPC 보안**: 로컬 IPC에 실행마다 생성하는 접속 토큰 인증을 추가하고, `scene.save` 등 파일 쓰기 RPC는 VFS 쓰기 마운트 안의 논리 경로만 허용합니다(`AllowPhysicalPathFallback` 고정값 제거, 절대·드라이브·UNC 경로 거부 회귀 테스트). `PLANA_SHIPPING`(M12)에서 agent를 제외하기 전까지 개발 빌드를 보호합니다.
  - **Slang 셰이더 `Hot Reload` (무대 광원 셰이더 작업 전 선행)**: `FileWatcher`에 셰이더 디렉터리를 등록하고, 변경 시 영향받는 파이프라인(초기에는 전체)을 런타임 `ShaderCompiler`로 재컴파일·교체하며 이전 파이프라인은 M3 지연 삭제 큐로 회수합니다. 컴파일 실패 시 이전 파이프라인을 유지하고 에러를 로그 및 렌더러 `Inspect()` JSON으로 노출해 AI 에이전트가 MCP로 확인할 수 있게 합니다(`PLANA_HEADLESS_ONLY` 오프스크린 재컴파일·교체 회귀 테스트 포함).
  - **무대 다중 광원 (Clustered Forward Point & Spot Light)**: 무대 스포트·무빙 라이트·LED 패널용 수백 개 동적 광원을 화면 타일 × 지수 깊이 슬라이스 클러스터로 분류(CPU, 결정적, 클러스터 통계를 `Inspect()`로 노출), Toon은 키 광원 하나만 Ramp·얼굴 SDF에 쓰고 나머지는 색 추가광 + 림으로 더함. 광원 색·강도는 타임라인 키로 구동할 수 있게 `PointLightComponent`·`SpotLightComponent` 필드로 노출
  - **스포트 그림자 아틀라스**: 우선순위로 고른 스포트를 하나의 깊이 아틀라스에 타일로 배치(`local_shadow_max_lights`·`local_shadow_atlas_resolution` 튜닝), 타일마다 GPU 컬링 슬롯·뷰포트, 법선 오프셋 PCF
  - **볼류메트릭 산란 + 높이 안개**: 프록셀 산란(태양·클러스터 광원·그림자 반영, 시간 재투영) + 우선순위 상위 스포트의 원뿔 레이마치 빔 혼합, `"environment"` `Tuning` 도메인(`engine://config/atmosphere.environment.json`) + `Hot Reload`, `EnvironmentComponent::FogProfile`로 선택. 프록셀만 쓰는 프로필과 혼합 프로필을 같은 씬에서 비교 가능. 기준 PC 비교(1080p 무대 쇼케이스) 결과 원거리 무대 컷에서는 빔 16개 × 24스텝이 GPU 약 3.6ms를 더하면서 화면 차이는 거의 없어(평균 1.5/255), 무대 기본 프로필(`stage_show`)은 프록셀만 쓰고 빔 레이마치는 가까이 잡는 연출용 프로필(`stage_haze_beams`, `m7_volumetric_beams`)로 남김
  - **무대 쇼케이스 & 자동 검증**: `scripts/build_m7_stage_scene.py`(절차적 무대 + VRoid 샘플 + 100개 이상의 스포트·점광원 + 프록셀 안개 + Bloom/DoF), `scripts/benchmark_m7.ps1`, `TestLightClusters`·`TestLocalLightsM7`·`TestLocalShadowsM7`·`TestVolumetricsM7`·`TestStageLightingM7`
  - *(선택, 보류)* 다중 광원 클로즈업에서 4-CSM + 얼굴 SDF 조합의 품질이 부족할 때만 캐릭터 전용 Per-Object Shadow Map 도입
- **완료 조건 (Exit Criteria)**
  - 100+ 무대 광원 + 볼류메트릭 안개 + Bloom/DoF 무대 전경 씬(캐릭터와 무대 전체를 담는 중거리 컷)이 Headless Golden Image Diff 통과, 1080p 60 FPS 유지, Vulkan Validation Layers 에러/경고 0건 — 수치 단언·VVL·골든은 CI(`TestStageLightingM7`), 1080p는 기준 PC `scripts/benchmark_m7.ps1` 실측(워밍업 30프레임 제외): GPU 약 1.7ms, 평균 벽시계 약 1.95ms(약 510 FPS)
  - 셰이더 `Hot Reload` 회귀 테스트 통과(컴파일 실패 시 이전 파이프라인 유지 포함, `TestShaderHotReload`)
  - 인증 토큰 없는 IPC 연결과 VFS 쓰기 마운트 밖 경로로의 `scene.save`가 거부되고, `render.capture` 전후 시뮬레이션 결과가 캡처하지 않은 실행과 비트 단위로 같음
  - 충돌→래그돌 판정을 게임 시스템으로 옮긴 뒤에도 M4·M5 결정성·래그돌 회귀 테스트 통과
  - **완료 확인**: 위 완료 조건 모두 통과

---

## M8: Music & Motion Timeline (`plana::audio`, `plana::anim`, `tools/cooker`, `plana::runtime`) (완료)
**목표**: Stage 1 MMD 공연에 필요한 **음악 재생·오디오 클럭, MMD 모션·카메라 타임라인 재생**을 M7 무대 광원 위에 완성

- **핵심 산출물**
  - **첫 단계: 무대 빔 방식 결정 + M7 안개 후속 수정 (`plana::render`)**: M8 타임라인이 광원을 움직이기 전에 끝냅니다.
    - **빔 방식 비교**: M7 무대 쇼케이스와 같은 컷에서 더 싼 원뿔 레이마치(절반 해상도·스텝 축소)와 메시 빔(원뿔 메시 + 부드러운 가장자리 셰이더, 아트 조정 쉬움)을 비교하고(해석적 닫힌 식은 선택 후보), 하나를 무대 기본값으로 켭니다. M7 레이마치는 빔 16개에 GPU 약 3.6ms라 기본에서 꺼 두었고, 프록셀만으로는 얇은 스포트 원뿔이 색 띠로 번집니다. (완료: 네 후보 `Raymarch`·`RaymarchHalf`·`Mesh`·`Analytic`을 기준 PC에서 비교한 뒤 `Analytic`을 기본값으로 정하고 `RaymarchHalf`·`Mesh`와 비교용 프로필은 지웠습니다. `Raymarch`는 화질 기준선으로 남깁니다)
      - **비교 결과와 결정 (RTX 5080 1080p 미드 컷, 빔 16/32개 비용)**: 레이마치 1.85/3.83ms, 절반 해상도 0.24/0.41ms, 메시 0.65/0.99ms, 해석적 0.38/0.63ms. 화면은 거의 같고, 절반 해상도는 업샘플 무늬로 자글거리며 메시는 4탭 그림자의 대각선 줄무늬가 남았습니다. 사용자 결정: **해석적 + 그림자 확인**. 그림자 아틀라스 타일이 있는 스포트만 현을 8구간으로 나눠 구간마다 디더 그림자 탭 1번(TAA가 섞음), 나머지 빔은 그림자 없는 3구간 닫힌 식 그대로입니다. 키 스포트를 2.6m로 낮춘 역광(`backlit`) 컷에서 그림자 줄기가 레이마치와 0.3/255 이내로 일치했고(16빔 비용 0.31ms), 넓게 덮는 빔의 대각선 디더 줄무늬는 그림자 탭만 구간 안에서 흔들고 디더를 PCG 해시로 바꿔 줄였습니다. 결과: 프로젝트 파일 `reviews/M8_Beam_Compare.md`, 외부 사례: `docs/research/LIGHT_SHAFT_ENGINE_SURVEY.md`
      - **기본값 확정**: `stage_show`가 해석적 빔(`BeamMethod` 기본값 `Analytic`, `BeamMaxLights` 기본 8개)을 켭니다. 원신 수준처럼 광원은 많고 빔은 드문 게임을 기준으로, 빔은 `volumetric_scale`로 고른 스포트에만 쓰고 그림자 스포트는 빔마다 그림자 탭 32번(8구간 × 4번)이 더해지므로 적게 둡니다(무대 쇼케이스 6개). 화질 기준선 프로필 `stage_show_raymarch`, 빔 없는 비교용 `stage_show_froxels`. 디더 노이즈는 테스트(`M8 analytic beams cut a shadow shaft`)가 레이마치 대비 상한으로 지킵니다.
      - **알려진 한계와 후속 후보**: 해석적 식은 구간마다 안개 밀도를 한 점에서 잡으므로 균일·높이 안개 전제입니다. 연기 기계 같은 3D 밀도 볼륨을 넣으면 다시 검토합니다. 그림자 쪽 옅은 알갱이가 실시간에서도 거슬리면 NVIDIA식(그림자맵 깊이로 빛 받는 구간을 잘라 해석적으로 적분)으로 바꿉니다. **태양 갓레이**(나무·창문 사이 방향광 빛줄기)는 프록셀 해상도로만 나오므로, 필요해지면 원신처럼 절반 해상도 레이마치 + 섀도 캐스케이드 전용 패스를 둡니다(후보, M8 범위 밖).
    - **프록셀 안개 시간 이력 거부**: 지금은 이력 거부가 없어 광원 색·강도가 바뀌면 안개가 6~7프레임 늦게 따라옵니다. 광원 키 변화에 맞춰 이력을 버리거나 약하게 섞도록 고칩니다.
    - **프록셀 격자 무늬**: 8px 타일 경계가 보이는 문제를 XY 지터 + 블러로 없앱니다.
    - **R2 구현**: 환경 프로필 `StableFroxels`(기본 켬)가 세 가지를 한 설계로 묶습니다. ① 주입 위치에 Z와 같은 16프레임 주기의 Halton(3, 5) 서브타일 XY 지터, ② 주입은 원시 값만 쓰고 새 `TemporalFroxels` 패스가 재투영 이력을 원시 이웃(자기 + 6면 이웃)의 평균 ± 1.25σ 상자(최소/최대 안)로 클램프한 뒤 섞기, ③ 적용 패스에서 픽셀 자신의 깊이 슬라이스로 반 타일 폭 회전 4탭 읽기. 클램프만으로는 빔 주변 공간 기울기 때문에 상자가 넓어져 광원이 꺼질 때 7~13프레임 꼬리가 남아(CI 측정), 태양·로컬 광원의 안개 산란 가중치가 한 프레임에 10% 넘게 바뀌면(무대 조명 큐) 이력을 버립니다. 테스트는 광원 계단 입력 후 2프레임 이내 95% 도달, 정지 장면 프레임 간 차이가 M7 경로(`stage_haze_m7` 프로필, `StableFroxels: false`) 이하, 셀 중심 열의 휘도 곡률 비(격자 지표)가 M7 경로보다 작음을 단언합니다. 기준 PC 비교(M7 무대 미드 컷 1080p 정지 카메라, 자동 노출 끔, 예열 48프레임 뒤 17장): 프레임 간 차이(/255)·격자 비는 FXAA + M7 경로 0.832·1.045, FXAA + Stable 0.359·1.043, TAA + M7 경로 0.556·1.003, TAA + Stable 0.196·1.004. `StableFroxels`가 프레임 간 노이즈를 FXAA에서 57%, TAA에서 65% 줄이고, 남은 격자 비는 TAA가 거의 없앱니다(FXAA + M7 경로에서 보이던 8px 격자는 Stable에서 사라짐).
  - **`plana::audio` 코어**: `miniaudio` 백엔드(`.cpp` PIMPL 격리, `ma_node_graph` 커스텀 DSP 경계), `tools/cooker` `.paudio` 쿠킹(48kHz 통일, Raw `Opus` 패킷·`SeekTable`·Preload Head 스트리밍), 음악 스트림 재생·일시정지·탐색, 그리고 **샘플 단위 오디오 클럭**(재생 위치를 시뮬레이션 시간의 기준으로 노출). 믹싱은 항상 `miniaudio` `noDevice` 오프라인 펌핑(`audio.update`가 고정 틱마다 한 틱 분량을 당김)이라 Headless/CI가 결정적이고, 창 모드 사운드 카드는 출력 링을 비우기만 하며 링 수위가 틱 속도를 정합니다(A3). 공간 음향·사운드 큐·립싱크는 M11에서 확장
  - **MMD 모션 파이프라인 (`tools/cooker`, `plana::anim`)**:
    - `tools/cooker`: `.vmd` 본·모프·카메라·조명 키프레임을 `.passet` 애니메이션 클립으로 쿠킹(일본어 본/모프 이름 → PMX 변환 스켈레톤 매핑, VMD 베지어 보간 곡선 보존). PMX 모델은 기존 `scripts/convert_pmx_to_gltf.py` 경로를 유지하되, MMD IK 체인·부여(付与) 회전/이동 본·강체/조인트 정보를 glTF `extras` + `.cook.json`으로 함께 내보내도록 확장(변환기 쪽 완료: 본 노드 `extras.mmd`에 원래 본 이름, glTF 루트 `extras.mmd`에 변형 계층·IK·부여·강체·조인트·모프 이름표와 그룹 모프 전개를 엔진 좌표로 기록, CTest `plana_pmx_converter_test`가 절차적 PMX로 왕복 검증. 쿠커는 이 표의 변형 순서·IK·부여 본을 스켈레톤 `.passet`의 `SKMR` 청크(정준 JSON)로 옮깁니다)
      - **`.vmd` 쿠킹 완료**: `plana_cooker motion.vmd --model model.gltf`가 VMD 베지어 곡선을 60Hz로 미리 구워(D1, 런타임 샘플러는 선형 그대로) 허용 오차 안에서 키를 줄인 `.passet` 클립을 씁니다. 본은 변환기가 남긴 CP932 이름(`name_sjis`, VMD처럼 15바이트로 잘라 비교)으로 스킨 관절에, 표정은 `<model>/mesh_0` 모프 가중치에 묶입니다. 카메라는 새 대상 종류 `CameraOrbit`(중심 3·오일러 3·거리·FOV), 조명은 `EntityField`(`DirectionalLight.color`·`DirectionalLight.sun_direction`), IK 켜기/끄기는 `IkEnabled`(Step)로 같은 클립에 담고(D2), 한 프레임 간격 카메라 키는 컷으로 보고 새 `ANCT` 청크의 컷 시각 목록에 기록합니다. 런타임 포즈 샘플러는 관절 채널만 읽고 나머지는 타임라인 바인딩 작업에서 사용합니다. 카메라 회전 부호는 Stage 1에서 실제 카메라 VMD 2개(키 496개)로 확인했습니다: VMD 카메라 각도는 카메라가 아니라 화면(뷰)의 회전이라 음수 X가 위에서 내려다보는 쪽이며(saba·three.js MMDLoader와 같은 해석), 그대로 읽으면 키 27개에서 카메라가 바닥 아래로 내려갑니다
    - `plana::anim`: MMD 다리·발끝 IK(CCD, 각도 제한) 및 부여 본 평가 순서를 지원하는 MMD 호환 포즈 평가(완료: `SolveMmdRig`가 변형 순서대로 부여 회전·이동과 CCD IK를 풀고 무릎처럼 한 축만 열린 링크는 경첩 평면에서 풀며, 단일 클립의 VMD IK 켜기/끄기 키를 반영. 엔티티 `Inspect()`의 `mmd_rig`에 남은 IK 오차 노출), MMD 강체·조인트를 SpringBone 체인으로 근사 변환(물리 연산 결과는 결정적 유지. 완료: 변환기가 동적 강체가 붙은 본을 체인으로, 본 추종 강체를 MMD 충돌 그룹별 콜라이더로 만들고 조인트 회전 한계를 `extras.plana.maxAngle`로 넘기면 솔버가 휴지 방향 기준 원뿔로 흔들림을 제한합니다. 회전 범위가 0인 조인트는 Bullet의 무른 구속처럼 작은 원뿔(6도) 안에서 중력 없이 관성으로만 흔들리게 넘기고, 솔버는 애니메이션 자세로 매 60Hz 스텝 일정 비율씩 끌어당기는 `extras.plana.posePull`(KawaiiPhysics의 Stiffness, 서브스텝 수와 무관)도 읽지만 변환기는 쓰지 않습니다(Chisa에서 감쇠 0.3·당김 0.1은 흔들림이 과했음). 변환기의 `--rigid-locked-joints`를 주면 `extras.plana.rigid`로 넘겨 바로 위 흔들리는 관절과 한 덩어리로 움직입니다(그 관절의 꼬리는 다음 흔들리는 관절), 서브스텝은 관절·콜라이더를 지난 틱 자세에서 이번 틱 자세로 보간해 틱 하나의 움직임이 첫 서브스텝 속도로 몰리지 않게 합니다. 체인은 솔버가 건드리지 않는 가장 가까운 조상 본(머리카락은 머리, 치마는 허리)을 기준 본으로 삼고, 기준 본 움직임 중 `inertia.anchor_inertia_scale`(엔티티 `SpringBone.anchor_inertia_scale` 배율)만큼만 흔들림으로 남기며 나머지는 체인을 통째로 따라 옮깁니다(KawaiiPhysics의 WorldDamping과 같은 방식). 바인드 자세에서 이미 꼬리를 품은 콜라이더(치마를 감싼 허벅지 강체 등)는 그 겹침 깊이를 넘는 관통만 밀어내므로, 첫 틱에 뒤집히지 않으면서 다리가 치마를 뚫지 못합니다. 변환기는 PMX 강체의 충돌 마스크를 "켜진 비트 = 그 그룹과 충돌"로 읽고(MMD 비충돌 체크는 꺼진 비트), 끝까지 회전 범위가 0인 체인 중 콜라이더가 있는 것은 흔들리지 않는 막대로 풀어 애니메이션 자세로 돌아가되 콜라이더에 닿을 때만(막대 길이 전체로) 밀려나게 합니다. 이런 막대 체인의 강체는 다른 체인의 콜라이더도 되며, 솔버가 움직이는 본의 콜라이더는 그 본을 움직인 관절이 풀린 직후의 자세를 따르므로 먼저 풀리는 안쪽 치마를 바깥 외투가 피합니다. 동적 강체가 없는 모델은 기존 본 이름 접두사 규칙으로 폴백. 엔티티 `Inspect()`의 `spring_bones`에 관통 해소·각도 제한 횟수와 최대 각속도 노출. 강성·감쇠·중력 환산 계수는 Stage 1에서 실제 모델로 조정). 치마·긴 머리처럼 강체 간 조인트·충돌이 중요한 부위에서 근사 품질이 부족하면 Stage 1에서 Jolt 강체·조인트 시뮬레이션으로 전환할지 판단합니다(`plana::anim`은 `plana::physics`에 의존할 수 없으므로 이 경우 `plana::runtime`이 둘을 연결)
  - **타임라인 재생 (`plana::runtime`)**: 본 모션·표정 모프·카메라(FOV 포함)·광원 키(M7 광원 컴포넌트 필드)를 하나의 오디오 클럭에 묶어 재생하는 범용 타임라인 컴포넌트(장르 중립, 시퀀서 UI 없음 — 타임라인 데이터는 쿠킹된 클립과 `.scene.json`으로만 정의). 오디오 클럭이 없을 때는 시뮬레이션 시간으로 폴백
    - **T1 구현**: `world::TimelineComponent`(클립·카메라 클립·음원 경로, 연주자·카메라·조명 `EntityRef`, 재생/일시정지, 탐색 요청)와 `runtime.timeline` 시스템(`audio.update` 바로 뒤, `anim.step` 앞). 시각은 매 틱 재생·탐색 시점의 기준(시각, 오디오 클럭 프레임)에서 다시 계산하고 더하지 않습니다. 연주자는 `Animator`의 외부 구동 필드(`external_drive_active`·`external_clip_path`·`external_time_sec`, 저장 안 됨)로 매 틱 클립과 시각만 받고, `anim.step`이 이를 소비해 저장된 애니메이터·표정 설정은 건드리지 않은 채 그 틱만 `SingleClip`으로 평가하고 자동 깜빡임을 쉽니다(타임라인이 사라지면 다음 틱부터 원래 설정으로 돌아감), 카메라는 `CameraOrbit` 채널(중심 + R=Ry·Rx·Rz 궤도, FOV), 해는 `DirectionalLight.color`·`sun_direction` 필드 채널을 따릅니다. 재생 중 컷 시각을 지나는 틱과 탐색 틱은 `CameraComponent::MarkCut()`. 탐색은 음원 위치를 옮기고 연주자 SpringBone을 리셋해 같은 시각이면 이전 위치와 무관하게 같은 결과입니다. 음원 오프셋이 음수면 음악은 그만큼 늦게 샘플 단위로 시작하고, 길이(클립·음악 끝 중 가장 긴 것)를 지난 첫 틱에 길이 시각에서 자동 일시정지합니다(M8 리뷰 후속). 사운드 카드 출력은 시뮬레이션 속도가 정확히 1일 때만 링에 들어가고, 그 밖의 속도(일시정지·슬로모션·빨리감기)에서는 무음이며 페이서도 멈추고, 실시간으로 돌아오면 목표 지연까지 무음을 채웁니다. 탐색 직전 0.5초 예열은 넣지 않았고(리셋 후 애니메이션 자세에서 다시 시작하므로 튀지는 않음), 실제 MMD 공연에서 머리카락이 어색하면 추가합니다.
    - **T2 에이전트 RPC**: `timeline.play`·`timeline.pause`·`timeline.seek`(`time_sec` 0~86400초, 선택 `play`)·`timeline.inspect`(MCP 도구 `timeline_*`). 대상은 `uuid` 또는 고유한 `name`, 생략 시 엔티티 순서상 첫 타임라인. 응답은 재생 여부, 다음 틱에 적용될 탐색 대기 시각, 마지막 평가 시각·길이, 오디오 클럭(프레임·초·샘플레이트), 연주자·카메라·조명 바인딩(해석 여부·이름)입니다.
    - **T3 무대 통합**: `scripts/build_m8_stage_scene.py`가 M7 무대 씬에 `StageTimeline` 엔티티를 더한 `m8_stage_timeline` 씬과 절차적 미디어를 만듭니다. `content/motions/m8_stage_camera.vmd`(카메라 4샷·컷 3번, 달빛 색·방향 키, 빌드 때 빈 MMD 리그 `m8_stage_rig.gltf`에 쿠킹되어 `motions/m8_stage_camera`)와 `content/audio/m8_stage_tone.wav`(120BPM 클릭 + 샷마다 다른 화음, 8비트 모노 11025Hz로 저장소 용량 절약, 런타임에서 바로 디코딩)입니다. 연주자는 비워 두었습니다: VRoid 샘플에는 MMD 본 이름표가 없어 VMD 춤을 받을 수 없으므로 춤은 Stage 1에서 PMX 모델로 확인합니다. 테스트는 쿠킹된 클립의 컷·카메라·달빛 값, 렌더 없이 14,400틱(4분) 누적 시각 오차·컷 수·스키닝 유한성, 그리고 고정 시각 골든 4장(5초, 첫 컷 2프레임 뒤, 25초, 35초; 7틱 앞으로 탐색 후 재생해 이력을 채움)입니다. 골든은 기준 PC에서 `PLANA_CAPTURE_GOLDENS=1`로 Catch2 `[golden][m8]`을 실행하면 없는 파일만 저장되고, 그 전에는 건너뜁니다. 1080p 성능은 `scripts/benchmark_m8.ps1`(40초 전체 2400프레임)로 잽니다. 움직이는 스포트 라이트 키(Transform 채널)는 타임라인이 조명 하나(태양)만 묶는 지금 구조에서 빠졌고, 여러 광원 바인딩이 필요해지면 Stage 1에서 넣습니다.
    - **탐색 시 이월 상태 처리**: 타임라인 탐색(특히 뒤로)은 시간만 옮기므로, SpringBone 입자·포즈 크로스페이드처럼 이전 틱에서 넘어오는 상태는 탐색 직후 리셋하고 탐색 지점 직전 구간을 짧게 예열(pre-roll)해 튕김 없이 이어 재생합니다. 같은 시각으로 탐색한 결과는 탐색 전 위치와 무관하게 같아야 합니다(M10 틱 스냅샷 리와인드 전까지의 결정적 탐색 규칙).
  - **실행 방식 (AGENTS.md 규칙 `scheduled-systems`)**: 오디오 갱신과 타임라인 평가는 `Runtime::StepFrame` 직접 호출이 아니라 `audio.*`·`runtime.timeline` 이름의 스케줄된 시스템으로 등록하고(타임라인은 `anim.*` 포즈 평가보다 앞, `Reads`/`Writes` 선언), 샘플 단위 오디오 클럭은 매 틱 World 리소스(`World::SetResource`)로 노출해 타임라인·게임 모듈이 같은 값을 읽게 합니다.
- **완료 조건 (Exit Criteria)**
  - 재배포 가능한 대체 에셋(VRoid 샘플 + 저장소에서 절차적으로 생성한 테스트 VMD·테스트 톤 음원)으로 구성한 무대 씬이 Headless 오프라인 오디오 클럭 기준 고정 시각들에서 Golden Image Diff 통과, Vulkan Validation Layers 에러/경고 0건
  - 4분 길이 재생에서 오디오 클럭 대비 모션·카메라 누적 어긋남 1프레임 미만, 동일 입력 재생 결정성 오차 `0.0`(MMD IK·부여 본·SpringBone 근사 포함)
  - 사운드 카드 없는 Headless 실행과 `PLANA_HEADLESS_ONLY` 빌드에서 `plana::audio`가 실제 오디오 장치를 열지 않고 `noDevice` 오프라인 믹싱으로만 동작
  - 무대 기본 안개 프로필에서 R1에서 고른 빔 방식이 켜진 상태로 골든 통과, 광원 계단 입력 후 안개 2프레임 이내 수렴
  - 1080p 성능 게이트: 기준 PC GPU 6.0ms 이하, 평균 60 FPS 이상(`scripts/benchmark_m8.ps1`)
  - 창 모드 4분 재생에서 장치 재생 위치와 틱 클럭 차이 1프레임 이내(수동 확인, A3)
  - **완료 확인 (기준 PC RTX 5080)**: 빔이 켜진 `stage_show` 골든(M7 무대, M8 고정 시각 4장) 통과, 광원 계단 2프레임 이내 수렴(R2 테스트), 렌더 없는 4분 누적 시각 오차 테스트 통과. `benchmark_m8.ps1` 2400프레임 GPU 평균 2.29ms·최대 2.70ms, 평균 프레임 2.45ms(약 410 FPS). A3는 사람이 1프레임을 귀로 판별하기 어려워 기계적으로 쟀습니다: 실제 사운드 카드 창 모드 248초 동안 2초마다 `audio`·`timeline.inspect`를 읽어, 장치 위치(콜백이 가져간 프레임 − 프리필 − 언더런)와 틱 클럭 차이가 고정 출력 지연 3프레임(2400샘플) 기준 평균 0.41·최대 1.2프레임 벗어남(틱 800샘플 단위 측정 양자화), 앞·뒤 절반 평균 −0.04·+0.003프레임으로 누적 어긋남 없음, 실행 중 새 언더런·오버플로 0(시작 때 씬 로드 중 무음 언더런 1회만).
  - `Runtime::Inspect()`의 `systems`에 오디오·타임라인 시스템이 이름·순서대로 나타남

---

## Stage 1: MMD 공연 (내부 검증, 로컬 전용) (완료)
**목표**: M6 서브컬처 캐릭터 렌더링과 M7 무대 광원·M8 음악·모션 타임라인 위에서, **PMX 모델 + VMD 댄스 모션·카메라 + 음악을 재생하는 MMD 공연**을 로컬 씬으로 만들어 캐릭터 품질과 시청각 동기화를 실전 검증

- **성격: 내부 검증 (외부 배포 없음)**
  - 주 모델은 로컬 전용 MMD 모델이며 MMD 모델·모션·음원 대부분이 재배포를 금지하므로, 모델·모션·음원·씬·캡처 등 파생물은 모두 AGENTS.md 규칙 `local-only-content`의 무시 경로(`content/local/<종류>/`)에만 둡니다. 저장소에 커밋되는 씬과 테스트는 재배포 가능한 대체 에셋(VRoid 샘플, 절차적 테스트 모션·음원)만 참조하고, 로컬 에셋이 없으면 건너뜁니다.
  - 패키징·Shipping 빌드는 전제하지 않고 개발 빌드(`--window`, `--devtools`, `--headless`)로 재생·검증합니다.
- **검증 항목**
  - 캐릭터 룩: Toon 셰이딩·외곽선·얼굴 SDF·헤어 투과가 MMD 변환 모델(재질 이름·텍스처 규약이 VRM과 다름)에서도 `.cook.json` 오버라이드만으로 맞춰지는지
  - 모션 재현: 원본 MMD 재생과 비교한 IK·부여 본·손가락·표정 모프 정확도(M8에서 넘어온 실제 VMD 카메라 회전 부호·무릎 방향 확인과 MMD 강체 SpringBone 근사의 강성·감쇠·중력 환산 계수 조정 포함), 빠른 안무에서 SpringBone 근사 안정성(관성 클램프, 관통)과 이를 위한 SpringBone `center` 공간 시뮬레이션·`VRMC_springBone_extended_collider` 지원 필요 여부
  - 동기화·연출: 음악 대비 모션·카메라 컷 동기(PMX 연주자에 VMD 춤 적용 포함), DoF·Bloom·색보정 룩 튜닝을 DevTools + `Tuning` `Hot Reload`만으로 반복할 수 있는지(시퀀서 UI 없이 버틸 수 있는지)
  - 성능: 1080p 60 FPS(캐릭터 1~3인 + 무대 광원)
- **Stage 1 중 추가한 렌더링 항목**
  - 화면 공간 AO·태양 접촉 그림자: 깊이 프리패스에서 GTAO(Intel XeGTAO 방식, MIT)와 태양 방향 짧은 화면 공간 광선(Bend Studio Screen Space Shadows 방식, Apache-2.0)을 RG16F 한 장에 계산하고 4x4 깊이 인식 블러로 다듬어 포워드 패스가 읽습니다. AO는 `post_process` 프로필의 `AoEnabled`·`AoRadiusM`·`AoFalloffRange`·`AoPower`·`AoSliceCount`·`AoStepsPerSlice`(`character_showcase`·`character_closeup`·`stage_show`에서 켬), 접촉 그림자는 `DirectionalLight.contact_shadow_length_m`(0 = 끔)입니다. AO는 환경광·IBL만 어둡게 하고(직접광은 그대로), Toon은 `character_toon`의 `ScreenAoStrength`(기본 0.5)만큼만 받으며 얼굴·눈썹·눈 파트는 AO·접촉 그림자를 받지 않습니다(얼굴 SDF·앞머리 그림자가 담당). 디버그 뷰 `render_debug_view: ScreenOcclusion`으로 결과만 볼 수 있습니다. 스포트·포인트 광원의 접촉 그림자는 아직 없습니다.
- **산출물**: 낮·밤 공연 로컬 씬, 발견된 엔진 결함·누락 목록과 Stage 2 트랙(M9~M12) 반영 계획
- **완료 기준**: 로컬 모델로 곡 1개를 처음부터 끝까지 음악·모션·카메라가 동기된 상태로 재생하고, 위 검증 항목별 결과와 Stage 2 트랙(M9~M12) 반영 목록을 정리
- **검증 결과**: 로컬 전용 씬에서 PMX 모델 2종으로 낮 공연 1곡(2분 40초)과 밤 공연 1곡(3분 35초)을 처음부터 끝까지 재생했습니다.
  - 캐릭터 룩: 변환 모델도 `.cook.json`의 파츠 역할 지정만으로 Toon 셰이딩이 적용됩니다. MMD 스피어·툰 텍스처는 아직 쓰지 않아 원본 MMD와 색감이 다를 수 있습니다.
  - 모션 재현: 실제 VMD 춤과 카메라가 끝까지 재생되고 카메라 회전 부호를 바로잡았습니다. 원본 MMD 재생과 나란히 놓고 수치로 비교하지는 않았습니다.
  - SpringBone: 빠른 안무의 떨림·관통은 서브스텝, 기준 본 관성, 콜라이더 개선으로 줄였고, 다리가 치마를 뚫던 문제는 옆 가닥끼리 흔들림을 나누는 방식(`--link-strands`)으로 고쳤습니다.
  - 동기화: 음악·모션·카메라는 하나의 오디오 클럭에 묶여 재생됩니다. 1280×720 창 녹화에서 두 곡 모두 화면 갱신 누락과 오디오 끊김이 없었습니다.
  - 성능: 1080p Headless 평균 프레임 시간은 낮 2.1ms, 밤 2.3ms이고 마지막 프레임 GPU 시간은 1.1ms, 2.3ms입니다(기준 PC, 캐릭터 1명). 캐릭터 2~3명은 재지 않았습니다.
- **이후 트랙 반영 후보**
  - M9: 캐릭터 키에 맞춘 VMD 카메라 크기 보정(지금은 VMD 파일을 따로 고쳐 다시 쿠킹)
  - 에셋 파이프라인: MMD 스피어·툰 텍스처 변환, 모델마다 손으로 정하는 SpringBone 변환 옵션 줄이기

---

## Stage 2: 샘플 게임 2종 (First Person Sample · Third Person Sample)
**목표**: 입력·캐릭터 이동·카메라·물리·레이캐스트 같은 기본 게임플레이 기능을 **장르 표준 샘플 게임 두 개**로 실전 검증하고, 새 게임을 시작할 때 복사해 쓰는 출발점으로 삼습니다.

- **성격: 장르 표준 샘플 (저장소에 커밋)**
  - 다른 엔진의 템플릿 프로젝트처럼 장르의 일반적인 구성(1인칭 사격, 3인칭 이동)만 따르고, 다른 엔진의 에셋·캐릭터 이름·레벨 배치는 가져오지 않습니다. 저장소에 들어가는 에셋은 자체 생성 또는 CC0처럼 재배포 가능한 것만 씁니다(AGENTS.md 규칙 `local-only-content`).
  - 타이틀 고유 규칙은 각 샘플의 `IGameModule`에만 두고, 두 샘플이 함께 쓰는 기능(1인칭 카메라, 마우스 잠금 등)은 장르 중립 엔진 기능으로 넣습니다. 상태 변경은 고정 틱 시스템에서만 하고 입력은 이름 있는 액션으로만 읽습니다(AGENTS.md 규칙 `multiplayer-ready`).
  - 실행기의 Debug 빌드로 열어도 부드럽게 플레이되어야 합니다.
- **프로젝트 (확정)**: `games/first_person_sample/`, `games/third_person_sample/`. 폴더 이름이 `plana_project.json`의 `name`, `game://` 마운트, 게임 시스템 이름 접두사가 되므로 나중에 바꾸지 않습니다. 기존 `games/vehicle_sandbox`는 그대로 둡니다.
- **First Person Sample**: 1인칭 시점으로 걷기·질주·점프, 마우스로 시점 회전(커서 잠금), 발사하면 탄이 날아가 쌓아 둔 블럭 더미에 물리 반응을 일으킵니다. 화면 가운데 조준점을 표시합니다.
- **Third Person Sample**: 마네킹 캐릭터가 걷기·달리기·점프로 계단·경사로·높이가 다른 발판이 있는 코스를 돌아다니고, 3인칭 스프링암 카메라가 벽에 막히면 당겨집니다.
- **엔진 현황 (Stage 2 착수 전 점검)**
  - 이미 있음: Jolt 물리(동적 강체, `RaycastClosest`·`SweepSphereClosest`, `AddImpulseAtPosition`을 `GamePhysics`로 게임에 노출), `CharacterController`(Jolt CharacterVirtual: 걷기·질주·앉기·점프·코요테 타임·계단·경사), `ThirdPersonCamera` 스프링암(벽 충돌 당김, 프로필 전환), `InputActionMap`의 이동 벡터·`LookDelta`·`primary_action`, 보행 애니메이션(`Animator`의 Idle·Walk·Run·Jump), 게임 모듈·실행기 등록(`plana_project.json`), 재배포 가능한 사람 모델(`content/models/mpfb2_human` CC0 53본·클립 13개). Third Person Sample에 필요한 기능은 `games/vehicle_sandbox`의 보행 부분에 거의 다 있습니다.
  - 부족함: 마우스 상대 이동 모드(커서 잠금, 지금은 우클릭 드래그만), 1인칭 카메라 리그, 게임 화면용 2D 그리기(조준점; `RmlUi`는 M11), 게임이 쓸 단발 효과음 API(지금 오디오는 타임라인 음악만), 빠른 탄의 터널링을 막는 강체 연속 충돌(CCD) 설정, 총 모델.
  - Debug 빌드의 물리 비용 (기준 PC, 1080p Headless, 계속 움직이는 상자): 300개 2.0ms, 1000개 4.9ms, 2000개 9.8ms/프레임. 블럭 더미 크기는 이 값으로 정합니다.
- **후보 — 착수 시 재검토**
  - 발사 방식: 물리 탄(작은 구 강체, CCD, 수명 후 삭제)을 기본으로 하고, 즉시 판정(레이캐스트 + 충격량)은 비교용으로만 둡니다. 물리 탄은 눈에 보이고 블럭과 주고받는 충돌을 그대로 검증합니다.
  - 1인칭 카메라: 장르 중립 `FirstPersonCamera` 컴포넌트를 `plana::runtime` 카메라 리그에 추가(눈 높이 오프셋, 피치 제한, 감도는 `Tuning` 프로필). 총은 카메라를 따라가는 메시로 시작하고, 벽 파고듦을 막는 별도 FOV 뷰모델 패스는 필요해질 때 넣습니다.
  - 조준점: 런타임 오버레이에 최소 2D 그리기(선·사각형)를 열어 쓰고, 메뉴·HUD 체계는 M11 `RmlUi`에서 다시 만듭니다.
  - 효과음: 게임 모듈이 고정 틱에서 "이 소리를 재생해" 요청을 남기고 오디오가 프레임에서 처리하는 단발 사운드 API. 없으면 무음으로 시작합니다.
  - 블럭·코스·총은 엔진 내장 도형(`engine://primitives/box`·`sphere`·`plane`·`capsule`·`cylinder`·`cone`·`ramp`)과 씬 생성 스크립트로 만듭니다.
- **검증 항목**
  - 실행기에서 두 샘플을 Debug 빌드로 열어 기준 PC 60 FPS 유지, Release Headless 1080p 성능 게이트 통과
  - AI 직접 플레이: 에이전트가 MCP `sim.step` 입력만으로 First Person Sample에서 블럭을 쏘아 위치가 바뀌는 것을, Third Person Sample에서 점프로 높은 발판에 오르는 것을 확인하는 자동 테스트
  - 샘플마다 고정 시점 골든 이미지 1장 이상
- **산출물**: 샘플 게임 프로젝트 2개, 추가한 장르 중립 엔진 기능, 샘플을 만들며 드러난 편집·제작 불편 목록(M9 범위 재계획에 사용)
- **진행**: Third Person Sample 첫 버전(`games/third_person_sample`): 표준 마네킹(`mpfb2_human/mesh_7`, ARCHITECTURE "표준 휴머노이드"), 0.6m 단 4개를 점프로 올라 목표 발판에 닿는 코스, 계단·경사로·밀 수 있는 상자·아치, 목표 판정(트리거 콜라이더 `CourseGoal` + 캐릭터마다 결과를 가진 `CourseRunner`), 에이전트가 `sim.step` 입력만으로 목표에 닿는 테스트. 씬은 `scripts/build_third_person_sample_scene.py`로 만듭니다. 마네킹은 표준 휴머노이드로 정했고, 자체 생성 `character_mannequin`은 지우고 `vehicle_sandbox`와 테스트도 표준 마네킹으로 옮겼습니다. First Person Sample 첫 버전(`games/first_person_sample`): 엔진에 장르 중립 `FirstPersonCamera`(눈 높이, 피치 제한·감도·FOV는 카메라 `Tuning`의 `first_person` 프로필)와 마우스 잠금(`lock_mouse`: 화면 클릭으로 잠금, 다른 창으로 전환하면 풀림, 두 샘플 모두 켬)을 넣었고, 게임 모듈은 `primary_action`으로 CCD 구 강체를 쏘는 `ProjectileLauncher`(수명·최대 개수)와 처음 맞힌 물체를 기록하는 `Projectile`만 가집니다. 블럭 벽·피라미드·탑 40개, 조준점과 총은 카메라를 따라가는 내장 도형 메시(2D 오버레이 없이 시작), 에이전트가 쏜 공이 블럭 벽을 움직이는 테스트. 씬은 `scripts/build_first_person_sample_scene.py`로 만들고, 두 씬 스크립트의 공통 부분은 `scripts/sample_scene_parts.py`에 있습니다. PC Debug 빌드 플레이 확인, 효과음, 골든은 남았습니다.
- **완료 기준**: 두 샘플을 실행기에서 처음부터 플레이할 수 있고(1인칭: 이동·조준·발사로 블럭 더미를 무너뜨림, 3인칭: 코스를 걷고 뛰고 점프해 끝까지 도달), 위 자동 테스트와 골든이 CI에서 통과

---

## AI 채팅: DevTools에서 대화로 작업하기 (주 작업 방식, Stage 2와 병행)
**목표**: 게임을 플레이하다가 DevTools에서 `Enter`를 누르면 바로 AI와 대화하고, AI가 실행 중인 게임을 보고 고치며(월드 편집·튜닝·캡처), 필요하면 C++ 코드를 고쳐 다시 빌드한 뒤 같은 대화로 이어서 작업합니다. 이것이 프라나 엔진의 주 작업 방식이며, 사람이 코드를 직접 고치지 않는다는 전제(ARCHITECTURE 1장)를 사용자 화면까지 끌어옵니다. Stage 2 샘플을 이 방식으로 만들며 다듬습니다.

- **후보 — 착수 시 재검토** (아래는 권장안이며 사용자 선택에 따라 바뀝니다)
  - **AI 백엔드: 사용자의 로컬 AI 코딩 에이전트를 엔진이 자식 프로세스로 실행 (에이전트 중립)**: DevTools는 특정 회사의 CLI에 묶이지 않고 Agent Client Protocol(ACP, Zed 등 여러 편집기가 쓰는 공용 규약: 줄 단위 JSON-RPC)로 에이전트와 대화합니다. 기본 목록은 Claude Code(`claude-agent-acp` 어댑터), Codex/ChatGPT(`codex-acp` 어댑터), Gemini CLI(`gemini --acp`)이고, 실행 파일 옆 `ai_chat/agents.json`에 다른 ACP 에이전트를 더할 수 있습니다. 이미 있는 MCP 원격 브리지(`plana --mcp --connect-port <포트>`)를 ACP `mcpServers`로 넘기므로 어느 에이전트든 MCP 도구로 실행 중인 게임을 조작하고, 자기 도구로 저장소 코드를 고치고 빌드·테스트를 돌립니다. 인증은 각 에이전트의 사용자 로그인이며 엔진은 API 키를 다루지 않습니다. 엔진 안에 LLM 호출·코드 편집 도구를 직접 만드는 안은 도구·권한·대화 저장을 모두 새로 만들어야 해서 택하지 않습니다.
  - **채팅 UI (`plana::devtools`)**: 텍스트 입력 위젯이 포커스를 잡고 있지 않을 때 `Enter`는 화면 아래 채팅 입력줄을 열고, `Esc`는 닫습니다. 입력 중에는 게임 입력을 막습니다(지금의 `WantTextInput` 처리와 같음). 대화 기록 패널은 AI 답과 함께 AI가 부른 도구(예: `entity.patch`, 파일 수정, 빌드)를 한 줄씩 접어서 보여 주고, 중지 버튼으로 진행 중인 응답을 멈춥니다. 플레이 모드 오버레이(`F1`)와 편집 모드 모두에서 씁니다. 채팅 패널은 저작 UI가 아니므로 Scope Cap과 충돌하지 않습니다(월드 편집은 여전히 에이전트가 함).
  - **AI에게 자동으로 주는 맥락**: 메시지마다 짧은 상태 머리말(열린 씬 경로, 선택한 엔티티 UUID·이름, 틱 번호, 일시정지 여부, 게임 프로젝트 이름, MCP 포트)을 붙입니다. 화면 캡처는 매번 보내지 않고 AI가 필요할 때 `render.capture`로 직접 찍습니다(토큰 절약). 엔진 규칙(`AGENTS.md`)은 에이전트가 저장소에서 그대로 읽습니다.
  - **권한**: 에이전트가 묻는 동작(ACP `session/request_permission`)은 DevTools 채팅에 에이전트가 준 선택지 버튼(허용, 항상 허용, 거절 등)으로 묻습니다. 묻지 않고 할 범위는 에이전트의 세션 모드로 정하며, 채팅은 파일 수정을 묻지 않는 모드(Claude `acceptEdits` 등)를 먼저 고르고 창 위 모드 선택으로 바꿀 수 있습니다. 씬 저장은 지금 규칙대로 사람의 `Ctrl+S`·"저장해" 요청으로만 합니다.
  - **코드 수정 → 재빌드 → 이어서 작업**: 실행 중인 exe는 링크할 수 없으므로, AI가 C++를 고친 뒤 새 에이전트 명령(재빌드 후 재시작)을 부르면 엔진은 AI의 현재 응답이 끝나기를 기다렸다가 재개 정보(씬, 카메라, 대화 세션 ID)를 VFS 쓰기 마운트에 저장하고 종료합니다. 별도 재시작 스크립트가 증분 빌드를 하고, 성공하면 새 exe를 같은 씬으로 띄우며, DevTools가 같은 대화를 다시 열고(ACP `session/load`, 없으면 `session/resume`) "빌드 성공, 재시작됨"을 AI에게 알립니다. 빌드가 실패하면 이전 exe로 다시 띄우고 빌드 오류를 대화에 넣어 AI가 고치게 합니다. M10 Fast Restart 전까지는 씬을 처음 상태로 다시 불러오고, Fast Restart가 생기면 멈춘 자리에서 이어집니다.
  - **대화 저장**: 대화 기록은 에이전트가 관리하는 세션에 남으므로 엔진을 껐다 켜도 이어 갈 수 있고, DevTools에는 "새 대화" 버튼을 둡니다.
- **진행**: 1단계(채팅)와 2단계(승인·재빌드 후 재시작)를 만들었고, 사용자 PC에서 실제로 써 본 결과로 다듬습니다.
  - 채팅: DevTools `AI Chat` 창(`Enter`로 열고 입력줄에 커서, `Esc`로 게임 복귀, 에이전트·모드 선택, `Stop`·`New Chat`), `agent::AiChatSession`(ACP 클라이언트: 에이전트를 자식 프로세스로 실행, 응답 스트리밍·도구 호출/결과 표시·중지·종료 감지·로그인 요청 처리), `platform::ChildProcess`(stdin/stdout 파이프, Windows는 kill-on-close 잡 오브젝트·`.cmd` 실행), 채팅 전용 에이전트 서버(포트 자동) + 엔진 MCP 서버 자동 연결, 새 대화의 첫 메시지에 작업 안내, 메시지마다 상태 머리말, 고른 에이전트와 대화 ID를 실행 파일 옆 `ai_chat` 폴더에 저장해 다음 실행에서 이어 감, 한글 글꼴 병합(Windows 맑은 고딕).
  - 승인: 에이전트가 묻는 동작은 채팅에 에이전트가 준 선택지 버튼으로 뜹니다.
  - 에이전트 중립: Claude Code만 쓰던 stream-json 연결을 ACP로 바꿔 Claude Code·Codex(ChatGPT)·Gemini CLI와 `agents.json`의 다른 ACP 에이전트를 같은 코드로 씁니다. Gemini CLI는 2026년 6월부터 유료 Gemini API 키나 Gemini Code Assist Standard/Enterprise 라이선스로만 쓸 수 있습니다(Google AI Pro/Ultra 구독은 Antigravity CLI로 옮겨졌고, Antigravity CLI가 ACP를 지원하면 `agents.json`에 더합니다).
  - 재빌드 후 재시작: AI가 C++를 고친 뒤 MCP `engine_rebuild_restart`를 부르면, 응답이 끝날 때 DevTools가 재시작 계획(`restart_plan.json`)을 쓰고 `scripts/rebuild_and_restart.ps1`(Windows, VS 개발자 셸 자동 진입)·`scripts/rebuild_and_restart.sh`를 띄운 뒤 종료합니다. 스크립트는 엔진 종료를 기다려 실행 중이던 실행 파일과 `plana_cli` 타깃을 빌드하고 결과를 남긴 뒤 같은 인자·같은 씬으로 다시 띄웁니다(실패해도 이전 실행 파일로). 다시 뜬 DevTools는 같은 대화를 이어 열고 빌드 결과(실패면 빌드 출력 끝부분)를 AI에게 보냅니다. Fast Restart 전까지 씬은 파일 상태로 다시 시작합니다.
  - 검증: 가짜 ACP 에이전트(`plana_test_fake_acp_agent`)로 대화·도구 호출·모드 선택·승인 선택지·중지·실패·종료·이어 하기(대화 재생)·로그인 요청·설치 안내를 테스트하고, 재시작 스크립트(리눅스, 가짜 빌드)·결과 전달·`engine.rebuild_restart` 사용 조건도 테스트합니다. 실제 에이전트(어댑터 포함)와 Windows 화면·실제 재빌드는 사용자 PC에서 확인합니다.
- **완료 조건 (Exit Criteria)**
  - 창 모드 DevTools에서 `Enter` → 입력 → AI 답이 흘러나오며 표시되고, AI가 MCP 도구로 바꾼 값이 다음 프레임 화면에 반영됨(사용자 손 확인 + 녹화 클립)
  - 실제 에이전트 대신 정해진 응답을 내는 가짜 ACP 에이전트로 채팅의 메시지 해석·도구 호출 표시·중지·권한 질문·이어 하기를 검사하는 Headless 회귀 테스트 통과(CI에는 AI 로그인 불필요)
  - 재빌드 후 재시작: 성공하면 같은 씬·같은 대화로 돌아오고, 실패하면 이전 exe로 돌아와 빌드 오류가 대화에 들어가는 흐름을 가짜 빌드 명령으로 검사하는 회귀 테스트 통과
  - 고른 에이전트가 설치되지 않았거나 로그인하지 않았으면 채팅 패널에 설치·로그인 안내가 뜨고 게임은 그대로 동작
  - Claude Code·Codex·Gemini CLI 중 둘 이상으로 같은 작업(MCP로 값 바꾸기, C++ 수정 후 재빌드)을 해 보고 차이를 기록(사용자 손 확인)

---

## M9: DevTools & Editing Workflow (`plana::devtools`, `plana::agent`, `plana::world`, `plana::runtime`, `tools/cooker`)
**목표**: Stage 3 게임 콘텐츠를 본격적으로 만들기 전에, **사람(DevTools)과 AI(MCP 에이전트)가 같은 규칙으로 월드를 고치고 저장하는 편집 워크플로**와 선언적 프리팹을 완성합니다. 범위는 Stage 1 결과(DevTools·`Tuning`만으로 연출을 반복할 수 있었는지)와 Stage 2 샘플 게임을 만들며 겪은 편집 불편을 반영해 확정합니다.

- **핵심 산출물**
  - **통일 편집 모델: 저장 안 된 변경 목록 + 필드 단위 저장 (`plana::runtime`, `plana::devtools`, `plana::agent`)**: 사람(Inspector·`Tuning`·기즈모)이 바꾸든 에이전트(`entity.*`·`component.*`·`prefab.*`)가 바꾸든 모든 변경은 실행 중인 월드에 즉시 적용되고, 엔티티 UUID + 필드 경로 단위의 **변경 세트(Pending Changes)**에 출처(사람/에이전트)와 함께 쌓입니다. 저장(DevTools `Ctrl+S`, 에이전트 `scene.save`)은 변경 세트에 있는 필드만 디스크 파일에 Patch-Back하므로 시뮬레이션이 움직인 값은 저장되지 않고 다른 사람의 변경도 보존됩니다(에이전트 `scene.save`는 먼저 전환됨: `world::SceneEditSet`에 적용 직후 값을 기록하고 로드된 파일에 그 변경만 적용. M9에서 DevTools Inspector 변경도 같은 세트로 합침).
    - **저장 의도는 추측하지 않음**: 에이전트는 "차 10대 띄워봐"(테스트)와 "가로등 2m 옮겨"(영구 변경)를 구분하려 하지 않습니다. 저장은 사람의 `Ctrl+S`·"저장해" 요청, 또는 DevTools 없이 도는 헤드리스 일괄 작업이 끝에 명시적으로 부르는 `scene.save`로만 일어나며, 에이전트는 필요하면 "저장할까요?"라고 묻는 보조 역할만 합니다.
    - 변경 세트는 항목별 저장·폐기를 지원하고, 저장하지 않고 씬을 다시 불러오면 모두 사라집니다. 씬 전환·종료 시 미저장 변경 개수를 경고합니다.
    - 엔진이 직접 쓴 파일 변경은 파일 감시가 전체 씬 `Hot Reload`로 처리하지 않습니다(자기 쓰기 무시 또는 바뀐 필드만 적용). 플레이가 끊기지 않아야 합니다.
  - **에이전트 월드 편집 명령 완비 (`plana::agent`, 기즈모보다 먼저)**: DevTools는 엔티티·컴포넌트 생성/삭제 UI를 두지 않고 월드 편집을 에이전트가 맡으므로, 현재 `entity.spawn`/`entity.patch`만 있는 명령 세트를 `entity.destroy`, `component.add`, `component.remove`, `prefab.spawn`까지 확장하고 MCP 도구로 1:1 노출합니다. 또한 `render.capture`에 카메라 위치·방향(또는 카메라 엔티티 UUID) 지정을 추가해, 에이전트가 배치 → 지정 시점 캡처로 결과 확인 → 수정 루프를 스스로 닫을 수 있게 합니다. 모든 명령은 기존 변경 RPC와 같은 선검증 + 트랜잭션 규약을 따릅니다.
    - **부모 삭제 시 자식 처리**: 지금 `World::DestroyEntity`는 자식(`TransformComponent::ParentUuid`로 이 엔티티를 가리키는 엔티티)에 전파되지 않아 자식이 고아로 남아 마지막 위치에 멈춥니다. `entity.destroy`는 하위 트리 전체를 함께 삭제하고, 응답에 삭제된 엔티티 UUID 목록을 돌려줍니다(Bevy `ChildOf`/`Children` despawn 전파와 같은 규칙).
    - **컴포넌트 교체 시 반영 규칙**: `component.add`·`entity.patch`가 이미 있는 컴포넌트를 바꾸면 지금은 값만 대입되고(`ComponentPool::EmplaceOrReplace`, 훅 없음) 서브시스템이 다시 만들지 않습니다. 서브시스템마다 컴포넌트 값으로 외부 상태(GPU 리소스, 애니메이션 캐시 등)를 만드는 곳이 교체를 감지하는지 점검해 목록으로 정리하고, 감지하지 못하는 곳은 교체 시 외부 상태를 다시 만들도록 합니다. 물리는 이미 셰이프·설정 해시 비교로 바디를 다시 만들므로 같은 방식을 기준으로 삼습니다.
  - **AI 직접 플레이 경로 (`plana::agent`, `plana::gameplay`, `plana::platform`, M8 전에 선행 완료)**: 에이전트가 MCP로 "보고 → 입력 → 진행"을 반복하며 게임을 직접 플레이하고, Stage 2 샘플 게임과 M10 적 AI를 스스로 플레이테스트할 수 있게 합니다.
    - **게임 규칙 상태 보기**: `IGameModule::Inspect()`가 컴포넌트만으로는 알 수 없는 게임 상태(운전 중인지, 점수, 미션 단계 등)를 JSON으로 돌려주고, `subsystem.inspect`의 `game` 대상과 `Runtime::Inspect()["game_module"]["state"]`로 노출합니다(`vehicle_sandbox`가 먼저 구현: 플레이어 상태·차량 속도/운전자·넘어진 보행자 수).
    - **액션 이름 입력**: `sim.step`의 `inputs[]`에 `actions: ["jump"]`, `axes: {"throttle": 1.0}`를 받아 입력 바인딩으로 바꿔 넣습니다. 현재 컨텍스트 → `Default` → 나머지 컨텍스트 순으로 찾으므로, 차에 타기 전에 미리 넣은 `throttle`도 `Vehicle` 컨텍스트 바인딩으로 들어갑니다. 결과의 `resolved_inputs`에 이름별로 쓰인 컨텍스트를 돌려주고, 없는 이름은 쓸 수 있는 이름 목록과 함께 프레임 진행 전에 오류로 거부합니다.
    - **진행 + 관찰 한 번에**: `sim.step`에 `observe: {entities, subsystems, game, input, capture}`를 주면 진행 직후 상태(엔티티별 상세, 서브시스템, 게임 상태, 마지막 해석 입력, 선택적 캡처)를 같은 응답으로 돌려줍니다. `observe` 형식 오류는 진행 전에 거부하고, 진행 뒤 개별 항목 실패(없는 엔티티 등)는 항목별 `error`로 돌려줍니다.
    - **평소 성능 영향 없음**: 세 기능 모두 에이전트 요청을 처리할 때만 실행되고 매 프레임 비용을 추가하지 않습니다.
  - **DevTools 플레이 / 편집 두 모드 (`plana::devtools`)**: 레이아웃·카메라·시뮬레이션 상태를 두 모드로 묶습니다.
    - **플레이 모드(Play)**: 일반 창 실행(`--window`) 중 `F1`로 토글하는 인게임 오버레이. 게임이 계속 돌고 게임 카메라를 유지하며 Inspector·`Tuning` 슬라이더·Diagnostics로 실시간 조정합니다. 기즈모는 쓰지 않습니다.
    - **편집 모드(Edit)**: 도킹 레이아웃(Hierarchy·Inspector 확대), 시뮬레이션 일시정지 + 한 프레임 진행(일시정지 `F9`·1틱 진행 `F10`과 `Runtime::RequestSimulationStep`, 일시정지 중 에이전트 `sim.step`의 틱 진행은 M8 전에 선행 완료, 한 프레임 뒤로는 M10 틱 스냅샷), 자유 카메라, 뷰포트 클릭 피킹 + 3D 이동/회전/스케일 트랜스폼 기즈모. 단축키 하나로 전환하며, 편집 모드에서 나오면 멈춘 지점에서 이어서 플레이합니다(저장된 배치로 리셋하지 않음).
    - 모드는 저장 규칙을 바꾸지 않습니다. 어느 모드든 위 통일 편집 모델을 따릅니다.
  - **변경 표시 (`plana::devtools`)**: Inspector에서 변경 세트에 든 필드를 색으로 강조, 상단에 미저장 변경 개수 배지, 변경 목록에 출처(사람/에이전트) 표시. 사람이 규칙을 외우지 않아도 "강조된 것만 저장된다"가 보이게 합니다.
  - **선언적 프리팹(`.prefab.json`) 스폰 (`plana::world`, `plana::agent`)**: 계층형 엔티티 묶음(무대·레벨 모듈·소품·캐릭터 세트) 프리팹 에셋화, 비파괴 핫리로드. **(확정) 인스턴스 오버라이드 없이 시작합니다**(근거는 [PREFAB_SCENE_FORMAT_COMPARISON.md](research/PREFAB_SCENE_FORMAT_COMPARISON.md)): 씬의 인스턴스는 프리팹 경로와 루트 `Transform`(위치·회전·스케일·`parent_uuid`, 인스턴스 자체 데이터)만 가지며, 다르게 만들려면 프리팹을 하나 더 만듭니다.
    - **(확정) 인스턴스 안 엔티티 UUID는 결정적**: `Hash(인스턴스 루트 Uuid, 프리팹 안 로컬 Uuid)`로 만들고(중첩 프리팹은 단계마다 같은 규칙 반복), 프리팹 내부 참조(`parent_uuid`, 엔티티 참조 필드)도 같은 규칙으로 바꿉니다. 프리팹 파일의 로컬 Uuid는 에이전트·DevTools가 다시 만들지 않습니다. 재로드해도 UUID가 같아야 `render.capture`·에이전트 명령이 인스턴스 안 엔티티를 안정적으로 가리키고, 나중에 오버라이드를 추가해도 기존 씬 형식을 바꾸지 않아도 됩니다.
    - **인스턴스 안 수정은 원본에 저장**: DevTools·에이전트로 인스턴스 안 엔티티를 고치면 실행 중에는 그 인스턴스에만 즉시 적용되고(변경 세트에 쌓임), 저장하면 프리팹 원본(`.prefab.json`)에 Patch-Back되어 같은 프리팹의 모든 인스턴스에 반영됩니다. 저장 전에 영향받는 인스턴스 개수를 사람에게 보여 줍니다.
    - **인스턴스 오버라이드는 필요해질 때 추가**: 필드 값 덮어쓰기(`overrides`), `prefab.apply`/`prefab.revert`, 부품 삭제, 변형(Variant)은 Stage 3 콘텐츠에서 "프리팹이 너무 늘어난다"는 실제 필요가 생기면 위 UUID 규칙 위에 붙입니다.
  - **Blender 에셋 경로 (`tools/cooker`, `scripts`)**: Blender는 **에셋만** 만듭니다. 모델·모듈형 건물 키트·지형(하이트맵/메시)·도로/보도 커브 같은 형상 데이터를 glTF(커스텀 프로퍼티 `extras` 포함)로 내보내고 `tools/cooker`가 에셋으로 쿠킹합니다. Blender 경로는 `.scene.json`/`.prefab.json`을 만들거나 덮어쓰지 않으며, 씬은 그 에셋을 참조하는 엔티티와 Transform만 가집니다. 따라서 씬 파일을 쓰는 주체는 에이전트와 DevTools뿐이고 둘 다 필드 단위로 저장해, 에셋을 다시 내보내도 배치·튜닝이 덮이지 않습니다. 에이전트는 필요하면 Blender CLI 헤드리스 내보내기로 같은 경로를 실행할 수 있지만, CI는 Blender 없이 저장소에 커밋된 내보내기 결과(glTF)만으로 검증합니다.
  - **ECS 규모 회귀 벤치마크 (프리팹 착수 전 선행, `plana::world`)**: 1천·1만·10만 엔티티(25% 계층) 기준 `EachDeterministic`·`SyncTransforms`·대량 스폰 시간을 측정하는 Catch2 벤치마크를 추가해 기준선을 확보하고, 프리팹 도입으로 생기는 성능 회귀를 감지합니다. Release 실측 기준선(10만 엔티티): `EachDeterministic<Transform>` 1.13ms(삭제·재생성으로 dense 순서가 섞인 뒤 2.50ms), 25% 계층 `SyncTransforms` 2.19ms(틱당 2회 + 렌더 씬 구성 1회로 프레임당 3~4회 호출), 빈 슬롯 5만 개 상태에서 2만 개 재생성 65ms.
- **후보 — 착수 시 재검토** (근거: [BEVY_ECS_COMPARISON.md](research/BEVY_ECS_COMPARISON.md) 2.8·4): Bevy 비교에서 나온 구현안입니다. 프리팹 구현 때 실제 필요(대량 스폰 시간, 게임 모듈이 인스턴스 완성 시점을 기다려야 하는지)를 확인하고 정합니다. 씬·프리팹 파일 형식은 바꾸지 않습니다.
  - **프리팹 해석 결과 캐시**: 프리팹 JSON은 처음 쓸 때 한 번 해석(중첩 프리팹 평탄화, 기본값 채움, 에셋 키 해석)해 캐시하고, 인스턴스 스폰 때는 UUID 재매핑과 루트 `Transform`만 얹습니다. 프리팹 원본이 바뀌면(핫리로드) 캐시를 버립니다. M14 프리팹 대량 스폰(2만 엔티티) 무히치 목표의 전제입니다(Bevy BSN 씬 캐시와 같은 방식).
  - **프리팹 인스턴스 준비 완료 콜백**: 인스턴스 스폰은 한 호출 안에서 동기로 끝내고, 모든 엔티티·컴포넌트가 생긴 뒤 인스턴스 루트 단위로 게임 모듈 콜백을 한 번 부릅니다(여러 인스턴스는 생성 순서대로). 씬의 `IGameModule::OnSceneLoaded`에 해당하는 프리팹 단위 지점이며, 의존 에셋 로드를 기다리지 않습니다(엔티티 생성 시점을 로드 타이밍과 무관하게 유지).
  - 채택하면 완료 조건에 추가: 준비 완료 콜백이 인스턴스의 모든 엔티티·컴포넌트가 생긴 뒤 인스턴스 루트마다 정확히 한 번, 생성 순서대로 호출되는 회귀 테스트(중첩 프리팹 포함)
- **후보 — 엔진 내장 실시간 녹화 (`plana::agent`, `plana::render`, `plana::audio`)**: 지금은 `scripts/record_realtime.ps1`이 창 모드 실행을 화면 영역 캡처(ffmpeg `gdigrab`)와 WASAPI 루프백으로 녹화하고, `perf.snapshot {"gpu": false}`로 엔진이 놓친 화면 갱신 수(경과 시간 × 주사율 − 출력 프레임)와 오디오 언더런을 함께 기록해 드롭이 녹화기 쪽인지 엔진 끊김인지 판정합니다(Windows 전용, 외부 ffmpeg 필요). 원격 확인 요청이 계속 잦으면 엔진이 스왑체인 이미지와 믹서 출력을 직접 인코더에 넘기는 `record.start`/`record.stop` 에이전트 명령·MCP 도구로 옮깁니다(녹화기 드롭과 창 합성 영향이 사라지고 리눅스·헤드리스에서도 동작). 착수 시 스크립트 사용 빈도와 드롭 판정 결과로 필요성을 다시 정합니다.
- **완료 조건 (Exit Criteria)**
  - 에이전트가 액션 이름 입력만으로 차량 샌드박스에서 차에 타고 달린 뒤, 같은 `sim.step` 응답의 `observe`로 게임 상태("Driving")·차량 속도를 확인하는 Headless 회귀 테스트 통과 (M8 전에 선행 완료)
  - 에이전트 명령만으로 엔티티·컴포넌트·프리팹 인스턴스를 만들고 지우고, 카메라를 지정한 `render.capture`로 결과를 확인하는 MCP E2E 시나리오 통과
  - 에이전트로 배치 → 시뮬레이션 진행 → 일부 필드 수정 후 저장했을 때, 디스크 파일의 변경이 수정한 필드뿐이고(정규 JSON 기준 해당 줄만 diff) 시뮬레이션이 움직인 값은 포함되지 않는 회귀 테스트 통과(변경 세트 API로 Headless 검증)
  - 저장하지 않은 변경이 씬 재로드로 폐기되고, 항목별 저장·폐기가 동작하며, 엔진 자신의 저장이 전체 씬 `Hot Reload`를 일으키지 않음
  - 플레이/편집 모드: 편집 모드로 들어가면 시뮬레이션이 멈추고(틱 번호 고정), 1틱 진행이 정확히 1틱만 진행하며, 편집 모드에서 나오면 저장된 배치로 리셋하지 않고 멈춘 지점에서 이어 진행하는 회귀 테스트 통과
  - 기즈모 이동·회전·스케일이 변경 세트에 해당 엔티티 `Transform` 필드로만 정확히 기록되고(출처 사람), 저장 시 그 필드만 디스크에 반영되는 회귀 테스트 통과
  - 변경 표시: Inspector 강조·미저장 개수 배지·출처 표시가 변경 세트와 일치하고 저장·폐기 후 사라지는 회귀 테스트 통과(DevTools 상태 `Inspect()` 기준)
  - `entity.destroy`가 하위 트리 전체를 삭제하고 삭제된 UUID 목록을 돌려주며 고아 엔티티가 남지 않는 회귀 테스트 통과
  - 컴포넌트 교체: `component.add`·`entity.patch`로 이미 있는 컴포넌트(메시·스켈레탈 메시·조명·리지드바디 등 점검 목록의 대상)를 바꾸면 렌더·애니메이션·물리 외부 상태가 다시 만들어져 다음 프레임 결과에 반영되는 회귀 테스트 통과
  - `PLANA_HEADLESS_ONLY=ON` 프리팹 스폰 검증 통과(재로드 후 인스턴스 안 UUID 동일, 인스턴스 안 수정이 프리팹 원본에 필드 단위로 저장), ECS 규모 벤치마크가 위 기준선 대비 회귀 없음
  - 형상만 다른 glTF 테스트 에셋 두 버전(Blender에서 미리 내보내 저장소에 커밋, CI에는 Blender 불필요)을 차례로 쿠킹해도 그 에셋을 참조하는 씬 파일과 배치·튜닝 값이 바뀌지 않는 회귀 테스트 통과

---

## M10: Game Services & Enemy AI (`plana::gameplay`, `plana::ai`)
**목표**: Stage 3 게임의 규칙 쪽 기반인 **게임 서비스(이벤트·세이브·Fast Restart·틱 스냅샷 리와인드)와 적 NPC AI 기초(정적 NavMesh·시야 감지·행동)**를 완성(선언적 프리팹은 M9)

> **착수 시 재검토**: 아래 "핵심 산출물"은 범위이고, 구현 방식은 "후보" 묶음에 있습니다. 후보는 사전 조사에서 나온 설계안이므로 M10을 시작할 때 Stage 1·M9 결과로 다시 정합니다.

- **핵심 산출물**
  - **게임 서비스 (`plana::gameplay`, `IGameModule` 경계는 선제 도입 완료)**: 장르 중립 이벤트 버스, `IGameModule::SaveState()`/`LoadState()` JSON 훅(타이틀 상태 + 현재 씬 ID)과 VFS 쓰기 마운트 기반 세이브 슬롯 경로 규약. 게임 타이틀 세이브/로드와 아래 Fast Restart가 같은 훅을 씁니다(런타임 상태까지 담는 범용 직렬화·델타 저장·스키마 버전 관리는 M15).
  - **Fast Restart: C++ 재빌드 후 이어 플레이**: 기획자가 샌드박스에서 플레이하다 없는 기능을 만나면 AI 에이전트에게 C++로 구현시키고, 재빌드가 끝나면 **멈춘 그 자리에서 이어 플레이**합니다. 엔진은 정적 링크이고 DLL 핫리로드를 하지 않으므로 실행 중 월드를 파일로 저장하고 프로세스를 다시 띄워 복원합니다. 재빌드 없이 지금 씬을 처음 상태로 되돌리는 **씬 재시작**은 Fast Restart가 아니라 아래 틱 스냅샷의 0틱 복원입니다. 저장 형식 원칙은 [ARCHITECTURE.md](ARCHITECTURE.md) Fast Restart 항목을 따릅니다.
  - **틱 스냅샷 & 리와인드**: 시뮬레이션을 과거 틱으로 되돌리고 거기서 이어 플레이하는 메모리 내 스냅샷. 디버깅·제작 도구로 만들며(게임 기능으로서의 되감기는 각 타이틀이 이 위에 얹음), 씬 재시작과 M16 클라이언트 예측 보정이 재사용합니다. 되감기는 시뮬레이션만 되돌리고 M9 미저장 변경은 지킵니다.
  - **적 NPC AI 기초 (`plana::ai`, 원래 오픈월드 스트리밍 단계에서 앞당김)**: 한 장소 규모의 정적 NavMesh 경로 탐색, 시야 감지, 데이터로 정의하는 행동(순찰·추적·공격·후퇴 등). 피해·체력·공격 판정 같은 전투 규칙은 `games/<title>/`의 `IGameModule` 시스템에 둡니다. `ai.*` 스케줄된 시스템(AGENTS.md 규칙 `scheduled-systems`)으로 고정 틱 결정적으로 실행하고 NPC 상태를 `Inspect()`로 노출합니다.
- **후보 — 착수 시 재검토** (근거: [REWIND_SNAPSHOT_RESEARCH.md](research/REWIND_SNAPSHOT_RESEARCH.md), [BEVY_ECS_COMPARISON.md](research/BEVY_ECS_COMPARISON.md), [GAME_ENGINE_DESIGN_COMPARISON.md](research/GAME_ENGINE_DESIGN_COMPARISON.md))
  - **Fast Restart 흐름**: 에이전트 `runtime.fast_restart`(또는 DevTools 버튼)가 이어하기 파일 저장 후 종료 → Ninja 증분 빌드 → 같은 씬·실행 옵션으로 다시 띄워 복원 → 일시정지 상태로 시작. 빌드 실패 시 기존 실행 파일로 같은 지점에 돌아가고 빌드 오류를 에이전트에게 돌려줌.
  - **Fast Restart 저장 범위**: 모든 엔티티(실행 중 스폰 포함)·컴포넌트의 저장 가능 필드를 리플렉션 이름 기준 JSON으로, 게임 모듈 `SaveState()`·카메라·활성 입력 컨텍스트·적용 중인 `Tuning` 패치·M9 미저장 변경 세트를 함께 저장(이어하기 파일은 VFS 쓰기 마운트 로컬 경로, 씬 파일은 건드리지 않음). 런타임 전용 컴포넌트와 서브시스템 캐시는 다시 만들고 SpringBone 등은 M8 탐색과 같은 리셋 + 예열, 틱 스냅샷 이력은 버림(결정성 대상 아님). 필드가 추가되면 기본값, 삭제·이름/타입 변경·컴포넌트 타입 삭제는 복원하지 않고 빠진 항목 목록을 로그와 `Inspect()`로 보고. 게임 모듈 `LoadState()` 실패 시 월드만 복원하고 알림.
  - **스냅샷 내용**: 모든 컴포넌트 풀(런타임 전용 포함, 바이너리), World 리소스·엔티티 할당기·UUID 카운터·틱 번호, Jolt `PhysicsSystem::SaveState()`. 서브시스템 캐시는 저장하지 않고 복원 후 재구성(AGENTS.md 규칙 `ecs-state-placement`). Jolt `RestoreState`의 바디 수·BodyID 일치 조건은 엔티티→BodyID를 함께 저장하고 `CreateBodyWithID`로 맞춤(조사 문서 2.2·5.2).
  - **키프레임 + 재시뮬레이션**: 일정 틱(예: 30틱)마다 키프레임을 링 버퍼(시간·메모리 예산 `Tuning`)에 쌓고 매 틱 `InputFrame`을 기록. 틱 t 이동 = 가장 가까운 이전 키프레임 복원 + 재시뮬레이션, 재시뮬레이션 중에는 `GameStepInfo` 플래그로 효과음·디버그 드로우·로그를 막고 음악은 M8 오디오 클럭 탐색으로 맞춤.
  - **리와인드 조작**: DevTools 편집 모드 한 프레임 뒤로·타임라인 스크럽, 에이전트 `sim.seek`(뒤로 가기는 이 명령으로만). 되감은 지점에서 진행하면 이후 기록 폐기. 되감기·재시뮬레이션 직후 M9 미저장 변경을 월드에 다시 적용(예: 100틱에 밝기 10→20, 50틱으로 되감으면 복원 직후 20 재적용).
  - **비용 목표**: 현재 규모 씬(엔티티 수백, 캐릭터 1~3명)에서 스냅샷 1개 1MB 미만, 임의 틱 이동 50ms 미만, 기록 중 프레임 비용 증가 0.5ms 미만. 오픈월드 규모 델타 스냅샷은 M15에서 판단.
  - **AI 구현 선택**: NavMesh는 Recast/Detour(`vcpkg` `recastnavigation`, `.cpp` PIMPL 격리)로 정적 콜라이더에서 오프라인 베이킹(`tools/cooker`, 씬 파일은 쓰지 않음), 경로 추종은 `CharacterControllerComponent` 이동 입력으로 연결(셀 단위 타일·스트리밍은 M14). 감지는 시야각·거리 + 레이캐스트 차단(소리 감지는 필요해지면 M11 사운드 이벤트와 연결). 행동은 선언적 상태 머신/행동 트리(`.behavior.json` `Tuning` + `Hot Reload`).
  - **조종 관계 통일** (적 NPC가 `CharacterControllerComponent`를 함께 쓰기 전에 판단): 지금 "누가 무엇을 조종하는가"는 `CharacterControllerComponent::PlayerControlled`, 게임 모듈의 `VehicleOccupantComponent::OccupiedVehicle`↔`VehicleGameplayComponent::Driver` 양방향 링크, 카메라 리그의 `Target`/`Focus`(`EntityRef`, 이름 fallback은 제거됨)에 흩어져 있습니다. 컨트롤러(플레이어 또는 AI) → 조종 대상 하나의 `world::EntityRef` 관계로 통일해 입력 라우팅·카메라 추적·승하차가 같은 원본을 읽게 하는 안. 컴포넌트 구조가 바뀌므로 채택 시점에 확정하고 기존 씬은 마이그레이션 스크립트로 변환.
  - **C# 게임플레이 스크립트** (마일스톤에 묶지 않고 아래 조건이 생기면 판단): 미션·수배·NPC 행동·차량 조작 규칙·상점·무기 같은 게임플레이 시스템을 C#으로 짜서 C++ ECS 컴포넌트를 쿼리하는 안. 렌더·물리·애니메이션·스트리밍·네트워크 동기화 같은 엔진 핵심은 C++에 둡니다. 지금은 AI가 C++로 바로 구현하고 Fast Restart로 이어 플레이하므로 스크립트 언어의 이득(빠른 수정)이 작고, .NET 런타임·바인딩·멀티플레이 규칙 적용 비용만 생겨 보류합니다. **착수 조건**: 게임플레이 코드가 늘어 C++ 재빌드 시간이 Fast Restart를 방해하거나, AI 없이 콘텐츠를 직접 짜는 사람이 합류할 때. **지금 지킬 준비 원칙**: 게임플레이 로직은 ECS 컴포넌트와 공개 쿼리·`gameplay::*` 공개 API만 씁니다(AGENTS.md 규칙 `multiplayer-ready`와 같은 경계). 그래야 나중에 같은 표면에 C# 바인딩만 붙이면 됩니다.
  - **자동 검증**: `SaveState`/`LoadState` 왕복·Fast Restart 회귀 테스트, NPC 상태·경로 `Inspect()` 어설션, 게임 프로젝트·쇼케이스 씬마다 "스냅샷 → N틱 → 복원 → N틱" 월드 해시 일치 테스트(숨은 이월 상태 검출).
- **완료 조건 (Exit Criteria)**
  - 세이브 슬롯 저장 → 재시작 → 로드 후 타이틀 상태·현재 씬이 그대로 복원되는 회귀 테스트 통과
  - 차량 샌드박스에서 주행 중 Fast Restart(컴포넌트 필드를 바꾼 빌드로 재시작)를 하면 플레이어·차량 위치·속도·승하차 상태·게임 모듈 상태·미저장 변경 세트가 이어지고, 복원하지 못한 필드가 보고되는 Headless 회귀 테스트 통과
  - 차량 샌드박스와 적 NPC 테스트 장소에서 진행 후 임의 틱으로 되감아 같은 입력으로 다시 진행했을 때 월드 해시가 처음 진행과 일치(물리·애니메이션·AI 포함)하고, 되감은 뒤 M9 미저장 변경이 월드에 다시 적용됨
  - 테스트 장소에서 적 NPC 여러 명이 순찰 → 플레이어 감지 → 추적 → 공격 → 놓침 후 복귀를 거치는 Headless 시나리오가 통과하고, 같은 입력으로 1,000프레임 재현 시 NPC 위치·상태 오차 `0.0`(멀티스레드 포함)
  - 적 NPC 여러 명이 있는 테스트 장소에서 1080p 60 FPS 유지

---

## M11: Runtime UI & Spatial Audio (`plana::ui`, `plana::audio`)
**목표**: Stage 3 게임의 시청각 쪽인 **`RmlUi` 런타임 UI(메뉴·HUD·설정)와 공간 음향·사운드 큐·립싱크**를 완성

> **착수 시 재검토**: 범위만 정한 초안입니다. 산출물 세부는 후보이며, 착수 시 앞선 Stage 결과로 다시 정합니다.

- **핵심 산출물**
  - `plana::ui`: `RmlUi`(MIT, `vcpkg` `rmlui` + `freetype`/`svg`) `.cpp` PIMPL 격리, `.rml`/`.rcss` 선언적 레이아웃·스타일 핫리로드, 다국어 폰트 아틀라스, C++ Data Binding(MVVM), `UiSync → UiDrawList` 추출 및 `RenderGraph` 최종 `UiOverlayPass` Bindless 합성, `InputFrame` 기반 키보드·마우스·게임패드 포커스 내비게이션(`nav-*`)
  - **공간 음향·사운드 큐·보이스 립싱크 (`plana::audio` 확장)**: `AudioSync → AudioFrame` 읽기 전용 스냅샷 추출(Listener-Relative `float32` 좌표/도플러, `World`/`Physics` 비의존), `PCM16`/`ADPCM` Resident 로드, 논리/물리 보이스 분리 가상화, 선언적 `.soundcue.json` `Tuning` + `Hot Reload`(범용 RTPC 파라미터 기반 엔진음/슬립·M5 발소리 `AnimationNotifyEvent`·환경음), 시분할 물리 레이캐스트 차폐(Occlusion LPF) 및 Reverb Zone, 보이스 오디오 엔벨로프/대역 분석 → 휴머노이드 구형 모프 타깃(`A/I/U/E/O` `MorphWeights`) 실시간 가중치 매핑
  - **Headless/CI 자동 검증**: `RmlUi` DOM 트리 `Inspect()` 어설션 및 HUD 포함 오프스크린 Golden Image Diff 회귀 테스트, 오디오/립싱크 `Inspect()` JSON 및 PCM 이상 검출
- **완료 조건 (Exit Criteria)**
  - 윈도우 없는 `PLANA_HEADLESS_ONLY` / CI 환경에서 선언적 `.rml`/`.rcss` UI Golden Diff·포커스 이동 자동 테스트 통과
  - 사운드 카드 없는 `PLANA_HEADLESS_ONLY` / CI 환경에서 오프라인 결정적 오디오·보이스 립싱크 가중치 회귀 테스트 통과
  - Headless 실행과 `PLANA_HEADLESS_ONLY` 빌드에서 `plana::ui` 초기화 생략 확인 및 실시간 씬 60 FPS 유지

---

## M12: Packaging & Shipping Build (`plana::platform`, `tools/cooker`, `scripts`)
**목표**: **배포 패키징(`.pak`·오프라인 `.spv`·`PLANA_SHIPPING`)**으로 개발 도구 없이 단독 실행되는 배포 패키지를 만들 수 있게 하고, Stage 2 샘플 게임으로 첫 배포 패키지를 검증

> **착수 시 재검토**: 범위만 정한 초안입니다. 산출물 세부는 후보이며, 착수 시 앞선 Stage 결과로 다시 정합니다.

- **핵심 산출물**
  - **VFS `.pak` 아카이브**: 개발 폴더 ↔ `.pak` 투명 전환(동일 논리 경로), 청크 단위 읽기(M14 스트리밍 대비)
  - **오프라인 `.spv` 셰이더 쿠킹**: `tools/cooker`가 Slang → SPIR-V를 미리 컴파일하고, Shipping 빌드는 런타임 `ShaderCompiler` 없이 쿠킹된 `.spv`만 로드
  - **`PLANA_SHIPPING` 배포 빌드**: `plana::agent`·`plana::devtools`·런타임 Slang 컴파일러·Validation Layers를 컴파일 타임 제외
  - **프로젝트별 패키지 스크립트**: `plana_project.json` 기반으로 실행 파일 + `.pak` + 런타임 DLL + 라이선스 고지를 하나의 배포 폴더/압축 파일로 생성. 패키지에는 재배포 가능 에셋만 포함되도록 로컬 전용 경로(`content/local/`)를 패키징 단계에서 거부합니다.
- **완료 조건 (Exit Criteria)**
  - `.pak` 마운트 상태에서 기존 골든 테스트 재통과
  - Stage 2 샘플 게임 2종과 `games/vehicle_sandbox`를 `PLANA_SHIPPING` + `.pak` 패키지로 만들어 개발 도구·Vulkan SDK가 없는 깨끗한 Windows PC에서 단독 실행 검증 통과(설치·실행·세이브 경로 확인, RTX 4060급 실기기 1080p 60 FPS 1회 측정)
  - 로컬 전용 경로의 에셋을 참조하는 프로젝트는 패키징이 실패하는 회귀 테스트 통과

---

## M13: Urban Atmosphere & Time of Day (`plana::render`)
**목표**: 시간대·대기·반사 표현을 도시 규모로 확장하고, 그 위에서 Toon 캐릭터 라이팅이 시간대에 맞게 따라가도록 함

> **착수 시 재검토**: 범위만 정한 초안입니다. 산출물 세부는 후보이며, 착수 시 앞선 Stage 결과로 다시 정합니다.

- **핵심 산출물**
  - **Thin Normal/Roughness Prepass**: M6 `DepthStencilPrepass`에 Thin Normal/Roughness 타깃 1장을 추가하고 포워드 패스가 프리패스 깊이를 공유하는 Early-Z로 전환(SSR·림라이트 공통 입력)
  - **동적 시간대(Day / Sunset / Night) · 대기 산란 & 반사**: 태양/달 궤도, 대기 산란 스카이, 시간대별 시분할 IBL 환경광 갱신, 거리/높이 볼류메트릭 안개의 원거리 확장, 야간 조명 자동 점등, 노면 러프니스(젖음) 반응 및 화면 공간 반사(SSR, Thin Prepass 입력) 기초(선언적 `.environment.json` `Tuning` + `Hot Reload`)
  - **TOD 연동 캐릭터 라이팅**: 시간대·광원 환경에 따른 Toon 캐릭터 밝기·Ramp 자동 커브(`"toon"` `Tuning` 프로필 연동)
- **완료 조건 (Exit Criteria)**
  - 주간·일몰·야간 도시 거리 테스트 씬(다중 광원 + SSR/Bloom/DoF) Golden Image Diff 통과 및 1080p 60 FPS 유지
  - 시간대 전환 중 Toon 캐릭터 클로즈업이 `"toon"` 프로필 커브를 따라 Golden Image Diff 통과

---

## M14: Open-World Streaming (`plana::world`, `plana::asset`, `plana::render`, `plana::ai`)
**목표**: Stage 1~2에서 다듬은 캐릭터·프리팹 자산을 수 km² 규모의 심리스(Seamless) 오픈월드로 확장

> **착수 시 재검토**: 범위만 정한 초안입니다. 산출물 세부는 후보이며, 착수 시 앞선 Stage 결과로 다시 정합니다.

- **핵심 산출물**
  - **ECS 규모 대응 (스트리밍 착수 전 선행, `plana::world`)**: 스트리밍이 셀 단위 대량 스폰·해제를 반복하므로, M9 ECS 규모 벤치마크 기준선으로 확장성 병목을 찾아 해소합니다(결정적 순회 순서 유지). 계층 표현은 `TransformComponent::ParentUuid` 그대로이며 씬·프리팹 형식은 바뀌지 않습니다(확정).
  - 대규모 월드 좌표 정밀도 검증(수십 km 영역 Camera-Relative Rendering 및 `JPH_DOUBLE_PRECISION` 물리 무결성 검증)
  - 월드 파티션(Grid Cell) 기반 비동기 스트리밍 로더 & 언로더(M9 `.prefab.json` 대량 배치·스트리밍 연동, `.pak` 청크 단위 스트리밍)
  - **텍스처 블록 압축(`BC1`~`BC7`) 쿠킹 및 VRAM 스트리밍 예산 관리**(밉맵 단계적 로드/해제 + `GpuAssetCache` 예산 제어)
  - HLOD(Hierarchical LOD v1: 셀 단위 병합 프록시 메시 및 거리 전환, 필요 시 원거리 임포스터 확장)
  - 지형(Terrain) 및 도로·보도 스플라인(Road/Sidewalk Spline) 기반 도시 블록 생성 파이프라인(대량 배치는 AI 절차적 생성·MCP, 정밀 지형·커브 형상은 M9 Blender 에셋 경로(glTF 커스텀 프로퍼티 `extras` → `tools/cooker` 에셋 쿠킹, 씬 파일은 쓰지 않음)를 확장해 에셋으로 만들고 배치는 에이전트·DevTools가 맡으며 C++ 에디터 저작 UI 미구축; 런타임 시각화는 `world::DebugDrawBuffer` 기반 셀 스트리밍·스플라인 디버그 드로우 토글로 제공)
  - `plana::ai` 확장: M10 정적 NavMesh를 셀 단위 타일 기반 스트리밍 NavMesh로 확장
- **후보 — 착수 시 재검토** (근거: [UNITY_ECS_COMPARISON.md](research/UNITY_ECS_COMPARISON.md), [BEVY_ECS_COMPARISON.md](research/BEVY_ECS_COMPARISON.md) 2.1·2.7): ECS 규모 대응의 구체 순서입니다. 착수 시 벤치마크로 실제 병목을 다시 확인하고 정합니다(`[determinism]`·`[world]` 테스트로 검증).
  1. **`World::CreateEntity` 빈 슬롯 재사용 O(log F)**: `FreeIndices`의 `min_element` + `erase`(O(F))를 min-heap으로 교체해 최소 인덱스 우선 재사용(결정성)을 유지하면서 대량 스폰 히치를 제거합니다.
  2. **`EachDeterministic` 고정 비용 축소**: 첫 번째 템플릿 타입 대신 가장 작은 풀을 순회 기준으로 자동 선택하고(`Transform`을 첫 타입으로 두면 카메라 1개 조회도 전체 Transform을 순회), 풀별 정렬 상태 캐시로 매 호출 정렬을 생략하며, 후보 버퍼를 재사용하고 엔티티당 중복 sparse 조회를 제거합니다.
  3. **`SyncTransforms` 증분화**: 매 호출 살아있는 전체 엔티티를 순회하는 대신 부모가 있는 엔티티 목록과 변경(dirty) 플래그를 `World` 내부 캐시로 유지해 해당 엔티티만 처리합니다(계층 표현은 기존 `TransformComponent::ParentUuid` 그대로이며 씬·프리팹 형식은 바뀌지 않음).
- **완료 조건 (Exit Criteria)**
  - 최소 4km × 4km 테스트 월드에서 고속 이동·차량 주행 시 메모리·VRAM 누수 및 스트리밍 히치(Hitch) 없이 60 FPS 유지
  - 스트리밍 셀 로드/언로드, `BC1`~`BC7` 텍스처 스트리밍 및 대규모 프리팹 스폰 Headless 자동 스트레스 테스트 통과
  - ECS 규모 벤치마크(10만 엔티티, 25% 계층)가 M9 기준선 대비 개선되고, 프리팹 대량 스폰(2만 엔티티)이 단일 프레임 히치 없이 완료

---

## M15: Living Open-World (`plana::ai`, `plana::render`, `plana::gameplay`)
**목표**: 대규모 보행자 군중·교통 AI와 날씨/물리 VFX, 범용 세이브 시스템을 통합해 Stage 3 오픈월드 게임을 만들 수 있는 엔진 기능을 완성하고, 도시 버티컬 슬라이스(`games/mini_city`)로 검증

> **착수 시 재검토**: 범위만 정한 초안입니다. 산출물 세부는 후보이며, 착수 시 앞선 Stage 결과로 다시 정합니다.

- **핵심 산출물**
  - `plana::ai`: 도로 그래프 기반 차량 교통(Traffic) + 보행자/동행 NPC 군중(Crowd, M5 모듈형 파츠·스키닝 LOD 및 M6 서브컬처 셰이딩 연동) 시뮬레이션
  - **날씨 & 물리 연동 VFX/파티클·데칼 (`plana::render`)**: 비·눈·꽃잎 등 환경/이펙트 GPU/CPU 파티클, `SurfaceType` 연동 타이어 스키드마크·발자국·충돌 데칼 파이프라인
  - `plana::gameplay` 고도화(M10 `SaveState`/`LoadState` 훅 위에 선언적 JSON 이벤트/트리거 `Hot Reload` 및 델타 상태 세이브/로드·스키마 버전 관리 확장 — Stage 2 세이브 요구사항 반영) 및 검증용 도시 슬라이스(`games/mini_city`) 조립 + AI 에이전트 자동 플레이테스트 워크플로(M9 AI 직접 플레이 경로 위에 시나리오·리포트 자동화)
  - 자동화 장시간 부하 테스트(Soak Test), 크래시 직전 `InputFrame` 시퀀스 자동 리플레이 덤프 및 16.6ms(60 FPS) 프레임 예산 대시보드
- **완료 조건 (Exit Criteria)**
  - 보행자 군중·교통·차량 주행·주/야간 다중 광원·날씨 VFX·공간 음향·런타임 UI가 통합된 오픈월드 도시 구역에서 60 FPS 유지
  - AI 에이전트가 Headless/실시간 환경에서 자동 플레이테스트 및 성능 리포트 생성 가능, 오픈월드 규모 `PLANA_SHIPPING` + 스트리밍 `.pak` 단독 실행 검증 통과

---

## Stage 3: 오픈월드 게임
**목표**: M13~M15의 오픈월드 엔진 위에 **서브컬처 오픈월드 게임**을 `games/<title>/`로 제작하여 PlanaEngine의 최종 목표(AAA 오픈월드)를 실제 타이틀로 검증

- **성격**: Stage 1의 캐릭터 품질, Stage 2 샘플 게임의 기본 조작, M9~M12의 편집 도구·게임 루프·UI·패키징, M13~M15의 시간대·스트리밍·군중·날씨를 하나로 묶는 첫 대형 타이틀입니다. 세부 기획(배경 도시·이동 수단·퀘스트 구조)은 M12 종료 후 구체화하며, 배포 패키지에는 재배포 가능한 에셋만 넣습니다.
- **검증 항목**
  - 심리스 도시 탐험(보행·차량)에서 스트리밍 히치 없이 60 FPS, 장시간 플레이 Soak Test
  - 퀘스트·대화·컷신(Stage 1 타임라인 재사용)·세이브/로드를 타이틀 계층만으로 구현할 수 있는지
  - 오픈월드 규모 배포 패키지의 실기기(RTX 4060급) 성능 재확인
- **산출물**: 오픈월드 게임 프로젝트와 배포 패키지, M16 멀티플레이에서 지원할 범위(동행·협동 등) 결정
- **완료 기준**: 배포 패키지로 도시 전역을 보행·차량으로 이동하며 주요 퀘스트 라인을 끝까지 플레이하고, 실기기에서 60 FPS와 장시간 플레이 안정성 확인

---

## M16: Multiplayer & Dedicated Server (`plana::net`)
**목표**: M0~M15 동안 유지해 온 멀티플레이 친화 기반(`InputFrame`, `NetId`, Grid Cell) 위에 서버 권위 멀티플레이 계층 완성

> **착수 시 재검토**: 범위만 정한 초안입니다. 산출물 세부는 후보이며, 착수 시 앞선 Stage 결과로 다시 정합니다.

- **핵심 산출물**
  - `plana::runtime` 시뮬레이션 전용 서버 모드(렌더링·오디오·UI 비활성 경량 Dedicated Server 구동)
  - `plana::net`: `INetTransport` 추상화(실제 UDP 소켓 + 단일 PC 디버깅·자동 테스트용 지연/손실 주입 인메모리 루프백), 안정 `NetId` 매핑 및 리플렉션 `Replicated` 속성 기반 엔티티 상태 직렬화/복제
  - `InputFrame` 스트림 전송, 서버 권위 시뮬레이션 + 보행 캐릭터 클라이언트 예측/보정(Reconciliation, M10 틱 스냅샷·입력 기록·재시뮬레이션 재사용) 및 차량/원격 엔티티 스냅샷 보간·예측
  - `plana::world` 월드 파티션(Grid Cell) 연동 관심 영역(AOI, Area of Interest) 선별 복제
  - 다중 Headless 클라이언트 ↔ 전용 서버 자동 통합/패킷 손실 시뮬레이션 테스트
- **완료 조건 (Exit Criteria)**
  - 단일 프로세스/다중 프로세스 Headless 환경에서 전용 서버 1대 + 다수 가상 클라이언트가 Mini-City 구역을 주행·상호작용하며 AOI 복제 및 예측/보간 검증 통과
  - 인위적 네트워크 지연/패킷 손실 조건에서도 서버 크래시·상태 발산(Desync) 없이 안정 복구
  - Dedicated Server 모드에서 렌더링·`plana::audio`·`plana::ui` 초기화 완전 생략 확인

---

## 다음 즉시 실행 항목 (Next Immediate Action)
- **AI 채팅 실사용 점검**: 사용자 PC에서 DevTools `Enter` 채팅(Claude Code·Codex·Gemini CLI)·승인 버튼·재빌드 후 재시작을 써 보고 나온 문제를 고친 뒤, Stage 2 샘플 작업에 바로 씁니다.
- **Stage 2 시작**: Stage 2 후보 중 첫 묶음(마네킹 선택, 발사 방식, 1인칭 카메라·마우스 잠금·조준점)을 정하고 Third Person Sample부터 만듭니다. Stage 2가 끝나면 그 결과로 M9 범위를 다시 정합니다.
