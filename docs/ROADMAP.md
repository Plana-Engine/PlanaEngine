# PlanaEngine Milestone Roadmap

GTA급 AAA 오픈월드 게임 제작을 최종 목표로 하되, **매 마일스톤마다 실행 가능하고 AI가 자동으로 검증할 수 있는 결과물**을 확보하는 점진적 로드맵입니다.

---

## 로드맵 한눈에 보기

```mermaid
flowchart LR
    M0["M0<br/>Foundation &<br/>AI Harness"] --> M1["M1<br/>RHI (Vulkan) &<br/>Visual Diff"]
    M1 --> M2["M2<br/>ECS, Scene &<br/>Agent Control"]
    M2 --> M3["M3<br/>3D PBR &<br/>Asset Pipeline"]
    M3 --> M4["M4<br/>Physics &<br/>Vehicles"]
    M4 --> M5["M5<br/>Open-World<br/>Streaming"]
    M5 --> M6["M6<br/>Spatial Audio &<br/>Open-World Sound"]
    M6 --> M7["M7<br/>Runtime Game UI &<br/>HUD (RmlUi)"]
    M7 --> M8["M8<br/>AAA Mini-City<br/>Vertical Slice"]
    M8 --> M9["M9<br/>Multiplayer &<br/>Dedicated Server"]
```

---

## M0: Foundation & AI-First Harness (완료)
**목표**: 10초 이내 증분 빌드가 가능한 C++20/23 기반 코드베이스와 Headless 테스트 하네스 구축

- **핵심 산출물**
  - [x] `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json` (`window` feature로 `sdl3` 분리), `vcpkg-configuration.json`, `.gitattributes`
  - [x] `plana::core`: 로거, 어설션, 타이머, 프레임/풀 메모리 할당자, GLM 기반 수학 계층(`WorldPos64`), 잡 시스템 v1 (`Dispatch`, `ParallelFor`, `Wait`)
  - [x] `plana::platform`: `PLANA_HEADLESS_ONLY` 옵션 지원 + SDL3 기반 윈도우/입력(`InputFrame`) 및 순수 Headless 실행 모드 (Windows/Linux CI 호환)
  - [x] `plana::runtime`: 최소 프레임 루프 및 `RuntimeConfig` (Headless / Window 모드 전환)
  - [x] `plana::cli`: Headless 실행 진입점 (`plana --headless --frames 10`)
  - [x] `AGENTS.md` 및 GitHub Actions CI (자동 빌드 + 테스트)
- **완료 조건 (Exit Criteria)**
  - [x] 단일 명령으로 Configure → Build → Test 통과
  - [x] 잡 시스템 멀티스레드 스트레스 테스트 통과

---

## M1: Vulkan 1.3 Backend & Automated Visual Verification (완료)
**목표**: 얇은 `plana::rhi` 경계 위의 Vulkan 1.3 백엔드 및 초기 `plana::render` 기반을 구축하고, AI가 스스로 렌더링 결과를 검증하는 루프 완성

- **핵심 산출물**
  - [x] `plana::rhi`: Device, Queue, CommandList, Buffer, Texture, Pipeline, Fence/Timeline Semaphore 얇은 래퍼 및 Vulkan 1.3 백엔드 (Dynamic Rendering, Sync2, Bindless Descriptor Indexing, Buffer Device Address, VMA)
  - [x] 외부 전역 `VULKAN_SDK` 수동 설치에 의존하지 않도록 `vcpkg.json` 매니페스트(`vulkan-headers`, `volk`, `vulkan-memory-allocator`, `vulkan-validationlayers`, `shader-slang`, `lodepng`) 기반 재현 가능 그래픽스 툴체인 구성
  - [x] 셰이더 컴파일 파이프라인 (**Slang → SPIR-V**, 모듈 `import` 및 내장 리플렉션 연계)
  - [x] `plana::render` 기초 & **Render Graph v1**: 자동 Sync2 배리어 합성, 위상 정렬 패스 스케줄링, Dead Pass 컬링 (`plana::rhi`와 모듈 분리, 초기 셰이더·뷰 규약부터 Camera-Relative `float32` 좌표 기준 채택)
  - [x] **Headless 오프스크린 렌더 + Golden Image Diff 테스트** (PNG 출력 및 하드웨어 GPU ↔ CI Lavapipe 간 미세 보간 편차를 허용하는 SSIM/RMSE 임계치 자동 비교)
  - [x] 윈도우 모드에서 삼각형/회전 큐브 실시간 렌더링 (`plana --window`, `--scene cube|triangle`)
- **완료 조건 (Exit Criteria)**
  - [x] CI 또는 Headless CLI에서 오프스크린 렌더링 결과를 생성하고 기준 이미지와 자동 비교 통과 (`tests/golden/*.png`)
  - [x] Vulkan Validation Layers 에러/경고 0건 (`headless-debug` 및 `windows-debug` 검증 완료)

---

## M2: Declarative World, ECS & Agent Control Plane (완료)
**목표**: PlanaEngine을 진정한 "AI-First 엔진"으로 만드는 핵심 제어 평면 완성

- **핵심 산출물**
  - [x] `plana::world`: 인스턴스 소유(무싱글턴) 데이터 지향 ECS (`Transform` 월드 좌표는 초기부터 `WorldPos64` 채택하여 M5 대규모 월드 전환 시 스키마 호환성 보장), 경량 리플렉션, `DebugDrawBuffer`, 결정적 Fixed-Timestep 시뮬레이션 루프
  - [x] 절차적 기본 도형(Box/Sphere/Plane) 렌더 컴포넌트 및 `plana::runtime` `RenderSync` 스냅샷(`RenderScene`) 추출 v1 (M3 에셋 로더 도입 전에도 렌더링·캡처 검증이 완결되도록 구성)
  - [x] 선언적 텍스트 씬 포맷(`.scene.json`) 로더/세이버
  - [x] `plana::agent`: 로컬 IPC / JSON-RPC 서버(포트는 `RuntimeConfig`로 주입하여 다중 인스턴스 동시 진단 지원) 및 **MCP 서버 브리지**
    - 지원 명령(총 14종): 핵심 7종(`world.query`, `subsystem.inspect`, `entity.spawn`, `entity.patch`, `sim.step`, `render.capture`, `perf.snapshot` — `perf.snapshot`은 엔진 내장 CPU 스테이지 타이머·GPU 타임스탬프 쿼리 기반으로 우선 제공하며 M3에서 Tracy 심층 프로파일링과 연동) + 씬·튜닝·디버그·수명 보조 7종(`scene.load`, `scene.save`, `scene.clear`, `tuning.get`, `tuning.patch`, `debug.draw`, `agent.shutdown`)
  - [x] 핫리로드 v1 (씬 및 선언적 밸런스·파라미터 JSON 변경 감지 시 재컴파일·재시작 없이 런타임 즉시 반영)
- **완료 조건 (Exit Criteria)**
  - [x] AI 에이전트가 MCP/CLI 명령만으로 빈 씬에 엔티티를 배치하고, 카메라를 이동하고, 렌더링 이미지를 캡처해 결과를 검증하는 E2E 시나리오 통과

---

## M3: 3D PBR Renderer & Async Asset Pipeline (완료)
**목표**: 실사급 3D 에셋을 로드·렌더링할 수 있는 현대적 렌더 파이프라인 구축

- **핵심 산출물**
  - [x] `plana::asset` (CPU 전용 경계, `plana::rhi` 비의존): `VirtualFileSystem::ReadRange` 기반 비동기 런타임 에셋 로더(청크 단위 비동기 읽기 `ReadChunkAsync` 및 `.paudio`·스켈레톤/애니메이션 공유 바이너리 헤더 확장 규약 포함, GPU 업로드·캐시는 `plana::render::GpuAssetCache` 소유) + 오프라인 `tools/cooker` (`plana::asset`의 바이너리 포맷 헤더/스키마를 직접 공유하는 `fastgltf` + `stb` + `meshoptimizer` 기반 glTF 2.0 임포터 및 Content-Addressed `.passet` 바이너리 쿠커, 카툰 아웃라인·커스텀 셰이딩을 위해 `COLOR_0`/`TEXCOORD_1` 등 선택적 버텍스 속성 보존 및 향후 M5 블록 압축을 위한 `BC1`~`BC7` 열거형 예약)
  - [x] `plana::rhi` 및 `RenderGraph` v2 고도화: 비동기 에셋 스트리밍·언로드를 위한 Timeline Semaphore 기반 **지연 삭제 큐(Deferred Deletion)** 및 **Bindless 슬롯 지연 회수(Free-List)**, **Compute Pipeline(`Dispatch`)**, **Indirect Draw(`DrawIndexedIndirectCount`) 및 `ResourceState::IndirectArgument` Sync2 배리어**, HDR 포맷(`RGBA16Float`), Cubemap/2D Array/Mipmap 서브리소스 뷰 및 PCF 비교 샘플러, `RenderGraph` 레이어/밉 어태치먼트 타깃(`WriteColorSubresource`/`WriteDepthSubresource`)
  - [x] Bindless PBR 머티리얼(Albedo, Normal, Roughness/Metallic/Occlusion — 카툰/NPR 등 다중 스타일 확장을 위한 `ShadingModel` `LitPBR`/`Unlit`/`Toon` 및 커스텀 슬롯 포함), Split-Sum IBL 환경광 베이킹, 4-캐스케이드 Directional Shadow (CSM)
  - [x] 포스트 프로세싱 기초: HDR Tone Mapping(`ACES`/`AgX`/`Neutral` 선언적 Live Tuning 교체), 휘도 히스토그램 Auto-Exposure, Anti-Aliasing(`FXAA`/`TAA`)
  - [x] GPU-Driven Frustum Culling (`CullInstances.slang` Compute + 통합 기하 아레나 `DrawIndexedIndirectCount`)
  - [x] Tracy 프로파일러 연동(`PLANA_ENABLE_TRACY` 토글, `plana::core::Profiler` 헤더 격리) 및 `plana::editor` 도킹 뷰포트 + 리플렉션 기반 ImGui 인스펙터(`OverlayDrawList` Bindless 2D 패스 경유로 raw Vulkan/SDL3 핸들 비노출 유지, `plana_editor` 및 `plana --editor` 진입점 제공, `PLANA_HEADLESS_ONLY=ON` 빌드 제외)
- **완료 조건 (Exit Criteria)**
  - [x] 로컬 벤치마크: Sponza(`scripts/fetch_sponza.ps1`) 및 PBR/CSM/IBL 씬 1080p 60 FPS 이상 렌더링 검증(`scripts/benchmark_m3.ps1`)
  - [x] CI/Headless 자동 시각 회귀: 저장소 내 경량 glTF PBR 테스트 씬(`content/scenes/m3_pbr_showcase.scene.json`)의 Headless 렌더링(PBR + CSM + Tone Mapping) Golden Image Diff 통과(`tests/golden/m3_gltf_pbr_csm_320x240.png`)
  - [x] 비동기 로딩: 에셋 쿠킹 및 런타임 로딩이 비동기 잡 시스템에서 프레임 드랍 없이 동작(`TestAssetAndCooker`, `TestPbrAndRenderM3`)
  - [x] 품질·호환성 게이트: Vulkan Validation Layers 에러/경고 0건(Deferred Deletion, Bindless Free-List, Compute→Indirect Sync2 배리어 포함) 및 `PLANA_HEADLESS_ONLY=ON` 빌드·테스트 통과(`plana::editor` 제외, `plana::asset`·`tools/cooker`·Headless PBR 정상 동작)

---

## M4: Physics, Character & Vehicle Sandbox
**목표**: GTA 스타일 게임플레이의 핵심인 "걷고, 운전하고, 충돌하는" 물리 샌드박스 완성

- **핵심 산출물**
  - `plana::physics`: Jolt Physics 통합(`JPH::JobSystem` 어댑터로 `plana::core::JobSystem` 단일 스레드 풀 공유, `WorldPos64` 및 M9 멀티플레이 전용 서버 일관성을 위해 **`JPH_DOUBLE_PRECISION`** 기본 채택), 리지드바디/콜라이더, 레이캐스트, 물리 디버그 드로우, 물리·오디오·VFX 공통 `SurfaceType` 재질 태그
  - 3인칭 캐릭터 컨트롤러 + 기본 스켈레탈 애니메이션(`plana::anim`) + 3인칭 카메라 리그(Spring-Arm 충돌 회피, 차량 속도 연동 FOV/추적, 승하차 블렌딩)
  - 선언적 JSON 기반 Input Action / Context 매핑(보행·차량·UI 입력 컨텍스트 전환 및 게임패드 데드존/커브)
  - 4륜 차량 물리(서스펜션, 휠 레이캐스트, 드리프트/브레이크 튜닝 — 캐릭터 이동 및 차량 핸들링 수치는 C++ 하드코딩 대신 선언적 JSON으로 외부화하여 주행 중 실시간 Live Tuning 및 Headless 배치 밸런싱 지원)
  - Headless 결정적 물리 회귀 테스트 (예: 특정 입력 시퀀스로 차량 주행 후 위치/속도 검증)
- **완료 조건 (Exit Criteria)**
  - 테스트 트랙에서 캐릭터 승하차 및 차량 주행/충돌이 60Hz 고정 물리 스텝으로 안정 동작
  - 동일 플랫폼·동일 빌드 내 동일 시드/입력으로 Headless 1,000프레임 재현 시 오차 0

---

## M5: Open-World Streaming & Large-Scale Architecture
**목표**: 단일 레벨의 한계를 넘어 수 km² 규모의 심리스(Seamless) 오픈월드 기반 확보

- **핵심 산출물**
  - 대규모 월드 좌표 정밀도 검증(수십 km 영역 Camera-Relative Rendering 및 `JPH_DOUBLE_PRECISION` 물리 무결성 검증)
  - 월드 파티션(Grid Cell) 기반 비동기 스트리밍 로더 & 언로더
  - HLOD(Hierarchical LOD v1: 셀 단위 병합 프록시 메시 및 거리 전환, 필요 시 원거리 임포스터 확장)
  - 지형(Terrain) 및 도로 스플라인(Road Spline) 기반 도시 블록 생성 도구(AI 에이전트 제어 가능)
  - `plana::ai` 기초: 타일 기반 스트리밍 NavMesh
- **완료 조건 (Exit Criteria)**
  - 최소 4km × 4km 테스트 월드에서 고속 차량 주행 시 메모리 누수 및 스트리밍 히치(Hitch) 없이 주행 가능
  - 스트리밍 셀 로드/언로드 Headless 자동 스트레스 테스트 통과

---

## M6: Spatial Audio & Open-World Sound (`plana::audio`)
**목표**: `miniaudio` + `Opus` 기반 3D 공간 음향, 보이스 가상화, 물리 연동 차량/충돌 사운드 및 Headless 결정적 오디오 검증 파이프라인 완성

- **핵심 산출물**
  - `plana::audio`: `miniaudio` 코어 백엔드(`.cpp` PIMPL 격리, `ma_node_graph` 커스텀 DSP 경계로 추후 `Steam Audio` 선택 확장 대비) 및 `AudioSync` → `AudioFrame` 읽기 전용 스냅샷 추출(Listener-Relative `float32` 좌표/도플러, `World`/`Physics` 비의존)
  - 오디오 쿠커 & 스트리밍: `tools/cooker` `.paudio` 쿠킹(48kHz 통일, 3D Mono 다운믹스, `PCM16`/`ADPCM` Resident + Raw `Opus` 패킷·`SeekTable`·`PreSkip`/`PreRoll`·Preload Head 0ms 스트리밍)
  - 오픈월드 사운드 시스템: 논리/물리 보이스 분리 가상화(가상 재생 커서 유지), 선언적 `.soundcue.json` Live Tuning(차량 다중 RPM 레이어·타이어 슬립 RTPC·충돌 임펄스/쿨다운), 시분할 물리 레이캐스트 차폐(Occlusion LPF) 및 Reverb Zone
  - Headless/CI 자동 검증: `miniaudio` Null 백엔드 고정 타임스텝 오프라인 펌핑(`StepOffline`), `Inspect()` JSON 상태 검증 및 오프라인 PCM 신호 이상(NaN/클리핑/좌우 패닝 방향) 회귀 테스트
- **완료 조건 (Exit Criteria)**
  - 사운드 카드 없는 `PLANA_HEADLESS_ONLY` / CI 환경에서 오프라인 결정적 오디오 회귀 테스트(Opus Seek/Loop 무결성, 300보이스→64물리 가상화, 차량 RPM/충돌/벽 차폐 `Inspect()` 수치) 통과
  - M4/M5 테스트 월드 주행 시 엔진·타이어·충돌·환경음이 스트리밍 underrun 및 클리핑 없이 60 FPS 유지

---

## M7: Runtime Game UI & HUD (`plana::ui`)
**목표**: `RmlUi` 기반 선언적 게임 런타임 HUD·메뉴 시스템과 AI 자동 UI 검증 파이프라인 완성

- **핵심 산출물**
  - `plana::ui`: `RmlUi`(MIT, `vcpkg` `rmlui` + `freetype`/`svg`) `.cpp` PIMPL 격리, `.rml`/`.rcss` 선언적 레이아웃·스타일 핫리로드, 다국어 폰트 아틀라스 및 C++ Data Binding(MVVM) 연동
  - `UiSync → UiDrawList` 추출 격리 및 `plana::render` `RenderGraph` 최종 `UiOverlayPass`(Vulkan 1.3 + Bindless 2D 배칭, 미니맵 등 오프스크린 RenderTarget 바인딩)
  - `InputFrame` 기반 키보드·마우스·게임패드 포커스 내비게이션(`nav-*`) 및 입력 컨텍스트 소비
  - Headless/CI 자동 검증: DOM 트리·위젯 텍스트/가시성 `Inspect()` JSON 어설션 및 HUD 포함 오프스크린 Golden Image Diff 회귀 테스트
- **완료 조건 (Exit Criteria)**
  - `PLANA_HEADLESS_ONLY` / CI 환경에서 선언적 `.rml`/`.rcss` HUD 렌더링 Golden Diff 및 DOM `Inspect()` 상태·바인딩·게임패드 포커스 이동 자동 테스트 통과
  - Dedicated Server 모드에서 `plana::ui` 초기화 완전 생략 확인

---

## M8: AAA Single-Player Vertical Slice ("Mini-City")
**목표**: GTA급 오픈월드 싱글플레이의 핵심 루프를 집약한 소규모 도시 버티컬 슬라이스 완성

- **핵심 산출물**
  - `plana::ai`: 도로 그래프 기반 차량 교통(Traffic) + 보행자 군중(Crowd) 시뮬레이션
  - 도시 사운드스케이프 및 게임 HUD 통합: M6 `plana::audio` 교통/군중·날씨 환경음 및 Reverb Zone + M7 `plana::ui` 미니맵·속도계·미션 알림/메뉴 HUD 조립
  - 동적 시간대(Day/Night Cycle), 대기 산란, 날씨 기초 및 VFX/파티클·데칼(타이어 스키드마크, 연기/스파크, 날씨 파티클)
  - `plana::gameplay` 공통 프레임워크(`IGameModule` 정적 분리 + 선언적 JSON 이벤트/미션 Live Tuning + 게임 세이브/로드(델타 상태 직렬화·스키마 버전 관리) 및 월드 스냅샷 보존 고속 재시작) 및 개별 게임 타깃(`samples/mini_city`) 구축 + AI 에이전트 자동 생성·플레이테스트 워크플로
  - 자동화 장시간 부하 테스트(Soak Test), 크래시 직전 `InputFrame` 시퀀스 자동 리플레이 덤프 및 16.6ms(60 FPS) 프레임 예산 대시보드
- **완료 조건 (Exit Criteria)**
  - 보행자·교통·차량 주행·낮/밤 전환·공간 음향·게임 HUD가 통합된 도시 구역에서 60 FPS 유지
  - AI 에이전트가 Headless/실시간 환경에서 자동 플레이테스트 및 성능 리포트 생성 가능

---

## M9: Multiplayer & Dedicated Server (`plana::net`)
**목표**: M0~M8 동안 유지해 온 멀티플레이 친화 기반(`InputFrame`, `NetId`, Grid Cell) 위에 서버 권위 멀티플레이 계층 완성

- **핵심 산출물**
  - `plana::runtime` 시뮬레이션 전용 서버 모드(렌더링·오디오·UI 비활성 경량 Dedicated Server 구동)
  - `plana::net`: `INetTransport` 추상화(실제 UDP 소켓 + 단일 PC 디버깅·자동 테스트용 지연/손실 주입 인메모리 루프백), 안정 `NetId` 매핑 및 리플렉션 `Replicated` 속성 기반 엔티티 상태 직렬화/복제
  - `InputFrame` 스트림 전송, 서버 권위 시뮬레이션 + 클라이언트 예측(Client-Side Prediction) 및 스냅샷 보간(Snapshot Interpolation)
  - `plana::world` 월드 파티션(Grid Cell) 연동 관심 영역(AOI, Area of Interest) 선별 복제
  - 다중 Headless 클라이언트 ↔ 전용 서버 자동 통합/패킷 손실 시뮬레이션 테스트
- **완료 조건 (Exit Criteria)**
  - 단일 프로세스/다중 프로세스 Headless 환경에서 전용 서버 1대 + 다수 가상 클라이언트가 Mini-City 구역을 주행·상호작용하며 AOI 복제 및 예측/보간 검증 통과
  - 인위적 네트워크 지연/패킷 손실 조건에서도 서버 크래시·상태 발산(Desync) 없이 안정 복구

---

## 다음 즉시 실행 항목 (Next Immediate Action)
- **M4 착수**: `plana::physics` Jolt Physics(`JPH_DOUBLE_PRECISION` + `plana::core::JobSystem` 공유 어댑터) 통합, 3인칭 캐릭터 컨트롤러 & 스켈레탈 애니메이션(`plana::anim`), 선언적 Input Action/Context 매핑, 4륜 차량 물리 Live Tuning 및 Headless 1,000프레임 결정적 물리 회귀 테스트 구축
