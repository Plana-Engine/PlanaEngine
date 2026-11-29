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
    M5 --> M6["M6<br/>AAA Mini-City<br/>Vertical Slice"]
```

---

## M0: Foundation & AI-First Harness
**목표**: 10초 이내 증분 빌드가 가능한 C++20/23 기반 코드베이스와 Headless 테스트 하네스 구축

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

---

## M1: Vulkan 1.3 Backend & Automated Visual Verification
**목표**: 얇은 `plana::rhi` 경계 위의 Vulkan 1.3 백엔드 구축 및 AI가 스스로 렌더링 결과를 검증하는 루프 완성

- **핵심 산출물**
  - `plana::rhi`: Device, Queue, CommandList, Buffer, Texture, Pipeline, Fence/Semaphore 얇은 래퍼 및 Vulkan 1.3 백엔드 (Dynamic Rendering, Sync2, Bindless 기초)
  - 셰이더 컴파일 파이프라인 (Slang 또는 HLSL → SPIR-V)
  - **Render Graph v1**: 자동 배리어 삽입 및 패스 스케줄링
  - **Headless 오프스크린 렌더 + Golden Image Diff 테스트** (PNG 출력 및 SSIM/RMSE 자동 비교)
  - 윈도우 모드에서 삼각형/회전 큐브 실시간 렌더링
- **완료 조건 (Exit Criteria)**
  - CI 또는 Headless CLI에서 오프스크린 렌더링 결과를 생성하고 기준 이미지와 자동 비교 통과
  - Vulkan Validation Layers 에러/경고 0건

---

## M2: Declarative World, ECS & Agent Control Plane
**목표**: PlanaEngine을 진정한 "AI-First 엔진"으로 만드는 핵심 제어 평면 완성

- **핵심 산출물**
  - `plana::world`: 데이터 지향 ECS, 경량 리플렉션, 결정적 Fixed-Timestep 시뮬레이션 루프
  - 선언적 텍스트 씬 포맷(`.plana.scene.json`) 로더/세이버
  - `plana::agent`: 로컬 IPC / JSON-RPC 서버 및 **MCP 서버 브리지**
    - 지원 명령: `world.query`, `subsystem.inspect`, `entity.spawn`, `entity.patch`, `sim.step`, `render.capture`, `perf.snapshot`
  - 핫리로드 v1 (씬 파일 변경 감지 시 런타임 자동 반영)
- **완료 조건 (Exit Criteria)**
  - AI 에이전트가 MCP/CLI 명령만으로 빈 씬에 엔티티를 배치하고, 카메라를 이동하고, 렌더링 이미지를 캡처해 결과를 검증하는 E2E 시나리오 통과

---

## M3: 3D PBR Renderer & Async Asset Pipeline
**목표**: 실사급 3D 에셋을 로드·렌더링할 수 있는 현대적 렌더 파이프라인 구축

- **핵심 산출물**
  - `plana::asset`: 비동기 런타임 에셋 로더 + 오프라인 `tools/cooker` (glTF 2.0 임포터, Content-Addressed 바이너리 쿠커)
  - Bindless PBR 머티리얼(Albedo, Normal, Roughness/Metallic), IBL 환경광, Directional Shadow (CSM)
  - GPU-Driven Frustum Culling (Indirect Draw)
  - Tracy 프로파일러 연동 및 `plana::editor` 기본 뷰포트 + ImGui 인스펙터
- **완료 조건 (Exit Criteria)**
  - Sponza 또는 동등한 복잡도의 3D 씬을 1080p 60 FPS 이상으로 렌더링
  - 에셋 쿠킹 및 런타임 로딩이 비동기 잡 시스템에서 프레임 드랍 없이 동작

---

## M4: Physics, Character & Vehicle Sandbox
**목표**: GTA 스타일 게임플레이의 핵심인 "걷고, 운전하고, 충돌하는" 물리 샌드박스 완성

- **핵심 산출물**
  - `plana::physics`: Jolt Physics 통합, 리지드바디/콜라이더, 레이캐스트, 물리 디버그 드로우
  - 3인칭 캐릭터 컨트롤러 + 기본 스켈레탈 애니메이션(`plana::anim`)
  - 4륜 차량 물리(서스펜션, 휠 레이캐스트, 드리프트/브레이크 튜닝)
  - Headless 결정적 물리 회귀 테스트 (예: 특정 입력 시퀀스로 차량 주행 후 위치/속도 검증)
- **완료 조건 (Exit Criteria)**
  - 테스트 트랙에서 캐릭터 승하차 및 차량 주행/충돌이 60Hz 고정 물리 스텝으로 안정 동작
  - 동일 플랫폼·동일 빌드 내 동일 시드/입력으로 Headless 1,000프레임 재현 시 오차 0

---

## M5: Open-World Streaming & Large-Scale Architecture
**목표**: 단일 레벨의 한계를 넘어 수 km² 규모의 심리스(Seamless) 오픈월드 기반 확보

- **핵심 산출물**
  - 64-bit 월드 좌표계(`double`) + Camera-Relative Rendering / Origin Rebasing
  - 월드 파티션(Grid Cell) 기반 비동기 스트리밍 로더 & 언로더
  - HLOD(Hierarchical LOD) 및 원거리 임포스터 파이프라인
  - 지형(Terrain) 및 도로 스플라인(Road Spline) 기반 도시 블록 생성 도구(AI 에이전트 제어 가능)
  - 타일 기반 스트리밍 NavMesh
- **완료 조건 (Exit Criteria)**
  - 최소 4km × 4km 테스트 월드에서 고속 차량 주행 시 메모리 누수 및 스트리밍 히치(Hitch) 없이 주행 가능
  - 스트리밍 셀 로드/언로드 Headless 자동 스트레스 테스트 통과

---

## M6: AAA Vertical Slice ("Mini-City")
**목표**: GTA급 게임의 핵심 루프를 집약한 소규모 도시 버티컬 슬라이스 완성

- **핵심 산출물**
  - `plana::ai`: 도로 그래프 기반 차량 교통(Traffic) + 보행자 군중(Crowd) 시뮬레이션
  - `plana::audio`: 3D 공간 음향 (엔진 사운드, 충돌, 도시 환경음)
  - 동적 시간대(Day/Night Cycle), 대기 산란, 날씨 기초
  - `plana::gameplay`: C++ 네이티브(+ 핫리로드) 기반 미션/이벤트 계층 (필요 시 Luau 등 스크립팅 언어 도입 검토) + AI 에이전트 자동 생성·플레이테스트 워크플로
  - `plana::net`: Headless `plana::runtime` 기반 전용 서버(Dedicated Server) 프로토타입, `InputFrame` 기반 클라이언트 예측/스냅샷 복제 및 월드 파티션 AOI 검증
  - 자동화 장시간 부하 테스트(Soak Test) 및 16.6ms(60 FPS) 프레임 예산 대시보드
- **완료 조건 (Exit Criteria)**
  - 보행자·교통·차량 주행·낮/밤 전환·공간 음향이 통합된 도시 구역에서 60 FPS 유지
  - AI 에이전트가 Headless/실시간 환경에서 자동 플레이테스트 및 성능 리포트 생성 가능

---

## 다음 즉시 실행 항목 (Next Immediate Action)
- **M0 착수**: C++20/23 CMake/Ninja 프로젝트 스캐폴딩, `plana::core` 최소 구현, `AGENTS.md` 작성, 첫 빌드 및 유닛 테스트 실행
