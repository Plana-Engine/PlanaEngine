# PlanaEngine 설계 검토 — 문제점 목록 (2026-12-01, 개정 1)

> **성격**: 다른 세션에서 검토하기 위한 임시 검토 노트입니다. 확정된 설계 결정이 아니며, 채택된 항목만 [ARCHITECTURE.md](ARCHITECTURE.md) / [ROADMAP.md](ROADMAP.md)에 반영합니다(AGENTS.md 규칙 10).
> **기준 시점**: `main` @ `b8f707a` + 미커밋 M6 작업 트리. 작업 트리는 검토 중에도 계속 바뀌었습니다(1차 측정 81개 파일, 2차 측정 82개 파일 +4,813/−502줄, untracked 35개). 아래 행 번호는 2차 측정 시점 기준이므로 커밋·수정 후에는 어긋날 수 있습니다.
> **검토 범위**: 문서(ARCHITECTURE.md, ROADMAP.md, AGENTS.md) 정독 + 코드 구조 확인. 빌드·테스트·벤치마크는 실행하지 않았습니다.
> **검증**: 초안을 독립 서브에이전트가 반박하는 관점으로 교차 검증했습니다. 그 결과를 반영해 수치·인용을 바로잡고, 심각도를 조정하고, 항목 1개를 철회하고, 2개를 추가했습니다. 핵심 정정(B7, A7, B9)은 작성자가 코드에서 다시 확인했습니다. 상세 내역은 맨 끝 "변경 이력"에 있습니다.
> **전체 평가**: 설계 철학(AI-First 4대 원칙, 엄격한 모듈 DAG, Render Extraction, Vulkan 단일 백엔드, 에디터 미구축, Stage 1 도그푸딩 선행)은 적절하고 코드에도 대체로 충실히 반영되어 있습니다. 아래는 그 전제 위에서 발견한 문제점만 모은 것입니다.

---

## 심각도 요약

| ID | 제목 | 심각도 |
|---|---|---|
| A1 | 범위 대비 자원 불균형 | 높음 |
| A2 | "에디터 없음" 원칙과 Stage 1 요구의 충돌 | 중 |
| A7 | Agent IPC 무인증 + 임의 경로 파일 쓰기 | 중 (상향) |
| A8 | 미커밋 M6 작업 | 중 |
| B1 | Runtime.cpp 책임 혼재 (B4~B10의 상위 항목) | 중 |
| B2 | 공개 헤더 노출과 넓은 재빌드 범위 | 중 |
| B3 | RenderSync가 읽기 전용으로 보장되지 않음 | 중 |
| A3 | JSON 씬 파일의 규모 한계 (셀 분할) | 낮~중 (하향) |
| A4 | 대형 단일 파일 | 낮~중 (하향) |
| B4 | TAA 이력 소유와 플래그 의미 혼용 | 낮~중 |
| B9 | 캡처가 상태를 바꿈 | 낮~중 (신규) |
| A5 | 시각 반복 도구가 늦게 옴 | 낮음 |
| A6 | 문서에서 원칙과 상세가 섞임 | 낮음 |
| B5 | `DemoSceneKind` 분기 산재 | 낮음 |
| B6 | 입력 래칭 엣지 케이스 테스트 부재 | 낮음 (하향) |
| B10 | `SimulationSpeedScale`에 클램프 없음 | 낮음 (신규) |
| B8 | 장르 특화 기본 동작 내장 | 경미 |
| B7 | Tuning 도메인 등록 보일러플레이트 | **철회** |

---

## A. 설계 철학·로드맵 수준

### A1. 범위 대비 자원 불균형 (심각도: 높음)
- **현상**: 최종 목표는 AAA 오픈월드 + 명조급 NPR + 월드 스트리밍/HLOD + 군중·교통 AI + 서버 권위 멀티플레이(M9~M11)입니다. 현재 engine+tools C++ 코드는 약 6만 줄(59,947줄), 테스트는 약 1만 줄(10,340줄)입니다.
- **문제**: M9·M10·M11은 각각 대형 팀 기준으로도 수년 단위 작업입니다.
- **보정**: ROADMAP 3행과 Stage 1 절(223~233행)이 이미 "Stage 1에서 검증한 뒤 확장"이라는 관문을 두고 있습니다. 빠진 것은 "Stage 1 종료 후 M9~M11을 **재계획**한다"는 명시적 문구입니다.
- **검토 포인트**: 재계획 문구를 넣을지, M11을 선택 항목으로 내릴지.

### A2. "에디터 없음" 원칙과 Stage 1 요구의 충돌 (심각도: 중)
- **현상**: DevTools 상한선은 타임라인 시퀀서와 노드 그래프 에디터를 금지합니다. 그런데 Stage 1 후보 타이틀(데이트 시뮬레이션)의 핵심 제작 작업은 대사·시나리오, 카메라 컷, 연출 타이밍입니다.
- **문제**: JSON + AI 에이전트만으로 연출을 저작하는 방식이 사람 디자이너에게 실용적인지 아직 검증되지 않았고, 다시 평가할 기준도 없습니다.
- **순서 문제**: DevTools "영구 동결"은 M7에 예정되어 있습니다(ROADMAP 199행). 즉 이 가설을 검증할 Stage 1보다 동결이 먼저 옵니다.
- **참고**: 연출 규칙을 `games/*`에 두는 것 자체는 의도된 결정입니다(ROADMAP 230행).
- **근거**: [AGENTS.md](../AGENTS.md) 규칙 8, [ARCHITECTURE.md](ARCHITECTURE.md) 225행, ROADMAP Stage 1 절.
- **검토 포인트**: Stage 1을 이 가설의 공식 검증 무대로 지정하고 재평가 기준(예: 연출 1컷 반복 시간)을 정할지. 동결 시점을 Stage 1 이후로 미룰지.

### A3. JSON 씬 파일의 규모 한계 (심각도: 낮~중)
- **현상**: 씬은 `.scene.json` 한 파일입니다. M9 목표는 4km×4km, M7 ECS 벤치마크 기준은 엔티티 10만 개입니다.
- **문제**: 단일 파일로는 diff, 병합 충돌, LLM 컨텍스트 비용을 감당할 수 없습니다. 셀 단위 파일 분할 규약을 M7 프리팹 설계 때 함께 정하지 않으면, M9에서 포맷을 바꿔야 합니다.
- **보정**: 키 정렬은 이미 보장됩니다. `nlohmann::json` 기본 객체가 정렬 맵이고, 저장 시 `dump(2)`로 출력합니다(`engine/world/src/SceneSerializer.cpp` 386행 부근). 남는 쟁점은 셀 분할 하나입니다.

### A4. 대형 단일 파일 (심각도: 낮~중)
- **현상**:

  | 파일 | 줄 수 |
  |---|---|
  | `engine/render/src/Renderer.cpp` | 4,935 |
  | `engine/rhi/src/Device.cpp` | 3,410 |
  | `tools/cooker/src/GltfCooker.cpp` | 2,978 |
  | `engine/asset/src/AssetManager.cpp` | 2,722 |
  | `engine/anim/src/AnimationSystem.cpp` | 2,554 |
  | `engine/runtime/src/Runtime.cpp` | 2,204 |

- **문제**: 에이전트에게 파일 크기는 곧 컨텍스트 비용이고 수정 충돌 범위입니다. 헤더 격리(빌드 속도)는 가드레일로 두었지만, 파일 단위 크기에 대한 가드레일은 없습니다.
- **보정**: grep과 부분 읽기(offset)로 비용이 어느 정도 완화되므로 중에서 낮~중으로 내렸습니다.

### A5. 시각 반복 도구가 시각 작업보다 늦게 옴 (심각도: 낮음, 교훈)
- **현상**: 셰이더 비중이 가장 컸던 M6가 끝난 뒤에야 Slang 셰이더 Hot Reload가 M7 선행 작업으로 잡혀 있습니다(ROADMAP 188행).
- **문제**: 원칙 1(Hot Reload)이 정작 가장 필요한 시점에 없었습니다. "시각 작업 마일스톤 전에 반복 속도 도구를 먼저 갖춘다"는 원칙이 문서에 없습니다.
- **참고**: 그동안 Headless 골든 재실행이 일부 역할을 대신해 왔습니다.

### A6. 문서에서 원칙과 구현 상세가 섞임 (심각도: 낮음)
- **현상**: [ARCHITECTURE.md](ARCHITECTURE.md)의 각 항목이 설계 원칙과 구현 세부(타입명, 파일명)를 한 문단에 담습니다(예: 187행 물리, 188행 애니메이션).
- **보정**: 진행 상태는 이미 `[완료 Mn]`/`[예정 Mn]`/`[부분]` 태그로 구분되어 있습니다(ARCHITECTURE 144행). 남는 문제는 "바꾸면 안 되는 결정"과 "구현 상세"를 구분하기 어렵다는 점 하나입니다.

### A7. Agent IPC 무인증 + 임의 경로 파일 쓰기 (심각도: 중, 상향)
- **현상 1 — 인증 없음**: `AgentIpcServer`는 `127.0.0.1`에만 바인딩하지만, 줄바꿈으로 구분한 JSON을 인증 없이 받습니다(`engine/agent/src/AgentIpcServer.cpp` 155–166, 363–408행).
- **현상 2 — 절대 경로 허용**:
  - `Runtime::Initialize`가 `VfsCfg.AllowPhysicalPathFallback = true`를 하드코딩합니다([Runtime.cpp](../engine/runtime/src/Runtime.cpp) 365행).
  - 이 설정이면 `VirtualFileSystem`의 쓰기 경로 해석이 절대·드라이브·UNC 경로를 그대로 돌려줍니다(`engine/platform/src/FileSystem.cpp` 450–455행).
  - 결과적으로 `scene.save` RPC(`engine/agent/src/AgentDispatcher.cpp` 1178–1184행) → `Runtime::SaveScene`이 디스크의 임의 경로에 쓸 수 있습니다.
- **문제**:
  - 같은 PC의 임의 프로세스가 인증 없이 임의 경로에 파일을 쓸 수 있습니다.
  - [ARCHITECTURE.md](ARCHITECTURE.md) 228행의 "마운트 루트 탈출 차단 샌드박스(… 절대 경로 이스케이프 거부)" 서술과 모순됩니다.
  - 브라우저가 HTTP 본문을 보내는 교차 프로토콜 요청도 가능성은 있으나, 브라우저의 로컬 네트워크 차단 정책에 달려 있어 확인하지 않았습니다.
- **보정**: 초안은 "배포 빌드에서 agent가 제외된다"며 개발 환경 한정 문제로 보았습니다. 그러나 그 근거인 `PLANA_SHIPPING`은 M10 예정이며 아직 존재하지 않습니다.

### A8. 미커밋 M6 작업 (심각도: 중, 프로세스)
- **현상**: M6 작업 전체가 `main`에 커밋되지 않은 채 남아 있습니다(2차 측정: 82개 파일, +4,813/−502줄, untracked 35개, 검토 중에도 증가). 그런데 ROADMAP은 M6를 "(완료)"로 표기하고 있습니다.
- **문제**:
  - 회귀가 생겨도 이분 탐색(bisect)을 할 수 없습니다.
  - 문서상 완료 상태와 저장소 상태가 어긋납니다.
  - 이후 리팩터링과 충돌할 위험이 있습니다.
- **보정**: 초안은 이를 "원칙 4(작게 검증)" 위반으로 인용했지만, 오인용이었습니다. ARCHITECTURE 33–34행의 원칙 4는 자동 검증 하네스이며 커밋 단위를 규정하지 않습니다. 이 항목은 원칙 위반이 아니라 프로세스 위험으로 봅니다.

---

## B. `plana::runtime` 구조 (Composition Root 비대화)

> B1은 상위 항목이고, B4~B10은 B1을 구성하는 개별 문제입니다.

### B1. Runtime.cpp에 성격이 다른 책임이 혼재 (심각도: 중)
`engine/runtime/src/Runtime.cpp` 2,204줄:

| 책임 | 행 | 분량 |
|---|---|---|
| world→render 열거형 변환 | 22–99 | ~80 |
| Tuning 도메인 11종 등록 (수작성 5종 + 헬퍼 6종) | 118–326 | ~210 |
| 초기화·종료 순서 | 335–605 | ~270 |
| 씬·Tuning 입출력 + Hot Reload | 666–864 | ~200 |
| RenderSync 추출 (`BuildWorldRenderScene`) | 865–1443 | ~580 |
| 오프스크린 캡처 | 1444–1474 | ~30 |
| 프레임 루프 (입력 래칭, 고정 틱, 스테이지 호출) | 1476–1831 | ~360 |
| 기본 PlayerControlled 캐릭터 입력 연결 | 1646–1667 | ~25 |
| 통계, perf 스냅샷, `Inspect()` | 1861–2064 | ~200 |
| 자유 카메라, 초점 이동 | 2065–2204 | ~140 |

- **문제**: M8(audio, ui), M9(ai, 스트리밍), M11(net)이 각각 멤버, 초기화 코드, Sync 코드를 이 파일에 더하는 구조입니다.
- **보정**: 초안은 "붙일 자리가 Runtime.cpp밖에 없다"고 했지만 과장이었습니다. `HumanoidRuntimeBridge.cpp`, `RenderLookTuning.cpp`처럼 자유 함수로 분리한 선례가 이미 있습니다. 다만 그렇게 분리해도 **상태**는 결국 `Runtime` 멤버(= 공개 헤더)로 모입니다.

### B2. 공개 헤더 노출로 재빌드 범위가 넓음 (심각도: 중)
- **현상**:
  - [Runtime.h](../engine/runtime/include/plana/runtime/Runtime.h)는 `plana/` 헤더 18개를 include합니다(서브시스템 공개 헤더 대부분).
  - 342–407행에 다음 비공개 상태가 그대로 들어 있습니다: 서브시스템 인스턴스 약 15개, TAA 이력 `unordered_map` 3개, 입력 래치 마스크, 타이머, 콜백 목록.
  - engine/tools/samples/tests 중 19개 파일이 `Runtime.h`를 include합니다.
- **문제**: 서브시스템 헤더나 Runtime 내부 상태를 바꾸면 이 19개 파일이 모두 재빌드됩니다. 이는 AGENTS.md 규칙 2(증분 빌드 10초 미만)의 취지와 어긋나며, 서브시스템이 추가될 때마다 범위가 넓어집니다.

### B3. "RenderSync = 읽기 전용 추출"이 코드로 보장되지 않음 (심각도: 중)
- **문서 주장**: [ARCHITECTURE.md](ARCHITECTURE.md) 160행, 167행("`RenderSync` 자체는 읽기 전용 추출로 유지").
- **실제**: `BuildWorldRenderScene` 안에서 다음 쓰기가 일어납니다.
  - `ActiveWorld.SyncTransforms()` (Runtime.cpp 867행)
  - TAA 이력 멤버 갱신 (1391–1393행)
  - `Physics.EmitDebugDraw` / `EmitHumanoidSkeletonDebugDraw`로 `DebugDrawBuffer`에 기록 (1403, 1407행)
  - `GetDebugDraw().EndFrame()` (1439행)
- **문제**:
  - `World::EachDeterministic`에 const 오버로드가 없어([World.h](../engine/world/include/plana/world/World.h) 213행), 읽기 전용 여부를 컴파일러가 강제할 수 없습니다.
  - ARCHITECTURE 160행이 전제한 향후 "Frame N+1 시뮬레이션 ↔ Frame N 렌더링" 병렬 파이프라이닝과 직접 충돌합니다.
  - M8 `AudioSync`/`UiSync`가 같은 패턴을 복제할 위험이 있습니다.

### B4. TAA 모션 이력의 소유 위치와 플래그 의미 혼용 (심각도: 낮~중)
- **현상**: 이전 프레임 변환, 본 팔레트, 모프 가중치 이력을 `Runtime` 멤버가 보관하고, `BuildWorldRenderScene`이 직접 갱신합니다. 테스트(11곳)와 agent는 루프 밖에서도 이 함수를 호출합니다.
- **문제**:
  - 렌더 관심사가 Composition Root에 남아 있습니다.
  - 디버그 프리미티브 수명을 뜻하는 이름의 플래그 `AgeDebugPrimitives`가 TAA 이력 갱신 여부까지 함께 제어합니다. 이름과 의미가 다른 셈입니다.
- **보정**: 초안은 갱신 규칙이 "암묵적"이라고 했지만, 플래그로 명시적으로 제어되고 있습니다. 문제의 본질은 플래그 의미가 섞여 있다는 점입니다.

### B5. `DemoSceneKind` 분기가 메인 루프 곳곳에 산재 (심각도: 낮음)
- **현상**: `StepFrame` 안에 `Config.DemoScene == render::DemoSceneKind::WorldScene` 검사가 10회 반복됩니다(Runtime.cpp 1646, 1674, 1689, 1695, 1702, 1730, 1765, 1771, 1783, 1791행).
- **문제**: M1 시절 cube/triangle 데모 경로가 월드 시뮬레이션 경로와 섞여 있어 프레임 순서를 읽기 어렵습니다. 분기를 하나 빠뜨리면 버그가 됩니다.

### B6. 입력 래칭 엣지 케이스 테스트 부재 (심각도: 낮음, 하향)
- **현상**: 래치 마스크 4개, `LatchedScrollDelta`, `AccumulatedLookDelta`, `LatchedRigLookDelta`, `RightMouseLooking` 처리가 `StepFrame` 안 약 80줄에 흩어져 있습니다(Runtime.cpp 1542–1628행).
- **문제**: 다음 규칙들은 미묘한데, 이를 직접 겨냥한 테스트가 확인되지 않았습니다.
  - 한 프레임에 틱이 여러 번이면 Pressed/Released는 첫 틱에만 전달
  - 입력 억제 시 래치 초기화
  - 결정적 클럭과 실시간 클럭에서 자유 카메라 처리 경로가 다름
- **보정**: 초안은 "테스트 불가"라고 했지만 틀렸습니다. `Platform::InjectInput`(`engine/platform/include/plana/platform/Platform.h` 60행)으로 테스트할 수 있고, 입력을 주입하는 통합 테스트도 있습니다(`tests/TestVehicleCharacterSandbox.cpp` 142행 부근).

### B7. ~~Tuning 도메인 등록 보일러플레이트~~ (철회)
- **철회 사유**:
  - 범용 헬퍼 `RegisterProfiledTuningDomain`이 이미 있습니다([TuningDomainRegistry.h](../engine/world/include/plana/world/TuningDomainRegistry.h) 72행).
  - Runtime은 이 헬퍼로 6개 도메인(`vehicle`, `character`, `ragdoll`, `camera`, `toon`, `postprocess`, Runtime.cpp 159–199행)을 등록합니다.
  - `samples/vehicle_sandbox`도 헬퍼 1회 호출로 끝납니다(`VehicleSandboxModule.cpp` 161행).
  - 손으로 작성한 나머지 5개 도메인(`engine`, `animgraph`, `springbone`, `surfaces`, `input`)은 스토어 형태가 서로 달라, 일반화해도 얻는 게 작습니다.
- 초안이 헬퍼의 존재를 놓친 오류이므로 항목만 남기고 철회합니다.

### B8. 장르 특화 기본 동작이 Runtime에 내장됨 (심각도: 경미)
- **현상**:
  - `IGameModule::HandlesCharacterInput()`이 false이면, Runtime이 `PlayerControlled` 캐릭터에 이동·점프·상호작용 입력을 직접 연결합니다(Runtime.cpp 1646–1667행).
  - 고충격 래그돌 트리거(`EvaluateHighImpactRagdollTriggers`)도 틱 본문에 고정되어 있습니다.
- **참고**: `HandlesCharacterInput()`은 의도된 opt-out 장치입니다. 다만 장르 중립을 표방하는 Composition Root 안에 게임플레이 규칙이 섞여 있어 경계가 흐립니다.

### B9. 오프스크린 캡처가 상태를 바꿈 (심각도: 낮~중, 신규)
- **현상**: `Runtime::RenderAndCaptureOffscreen`(Runtime.cpp 1444–1474행)은 단순히 관찰하는 함수가 아니라 다음 일을 합니다.
  - `Anim.Step(dt = 0)`을 호출합니다(1450행). dt=0은 대부분 경로에서 가드됩니다.
  - 프레임 루프 밖에서 `FrameStage::RenderSync` 스테이지 콜백을 실행합니다(1459–1468행).
  - `BuildWorldRenderScene(false)`를 호출합니다. 물리·휴머노이드 디버그 드로우가 켜져 있으면 라인이 `DebugDrawBuffer`에 기록되지만 `EndFrame()`이 호출되지 않습니다(1403·1407·1438–1440행). 그래서 다음 프레임에 같은 라인이 한 번 더 그려집니다.
- **문제**: 에이전트가 프레임 사이에 `render.capture`를 호출하는 것은 AI-First 검증 루프의 핵심 동작입니다. 그런데 캡처가 상태를 바꾸지 않는다는 것을 보장하는 테스트가 없습니다. 캡처 전후 결정성 비교 같은 테스트가 확인되지 않았습니다.

### B10. `SimulationSpeedScale`에 클램프 없음 (심각도: 낮음, 신규)
- **현상**:
  - `EffectiveSimDt = FixedTimestep × SimulationSpeedScale`이 `Physics.Step`에 그대로 전달됩니다(Runtime.cpp 1584–1585, 1690행).
  - 이 값은 `FieldFlags::Default` Tuning 필드이고, 범위 클램프가 없습니다(`engine/world/src/TuningStore.cpp` 34–39행).
- **문제**:
  - 배율이 일정하면 틱당 dt도 일정하므로 결정성은 유지됩니다.
  - 그러나 큰 배율(예: 10×, 틱당 약 167ms)에서는 Jolt 안정성이 깨질 수 있습니다.
  - 실행 중 배율을 바꾸면 물리 dt가 가변이 되어, 고정 타임스텝 원칙(ARCHITECTURE 원칙 2)의 전제가 튜닝 값 하나로 무너집니다. 슬로모션 용도라면 dt를 바꾸기보다 틱 횟수로 조절하는 방식을 검토할 만합니다.

---

## C. 외부 의존 현황 (참고)

Runtime을 분리할 때 영향 범위를 판단하는 자료입니다. 아래는 Runtime 공개 API를 소비처별로 호출한 횟수입니다(`grep` 기준, 교차 검증에서 2칸 정정).

| API | agent | devtools | cli | samples | tests |
|---|---|---|---|---|---|
| `GetWorld` | 12 | 7 | 0 | 0 | 59 |
| `GetRenderer` | 4 | 21 | 1 | 0 | 20 |
| `GetAnimation` | 3 | 0 | 0 | 0 | 27 |
| `GetPlatform` | 5 | 3 | 0 | 0 | 16 |
| `GetTuning` | 1 | 0 | 0 | 2 | 14 |
| `RenderAndCaptureOffscreen` | 1 | 0 | 1 | 0 | 12 |
| `BuildWorldRenderScene` | 0 | 0 | 0 | 0 | 11 |
| `GetAssetManager` | 1 | 1 | 0 | 0 | 8 |
| `GetTuningRegistry` | 2 | 2 | 0 | 0 | 8 |
| `GetPhysics` | 3 | 1 | 0 | 0 | 6 |
| `GetInputActions` | 1 | 1 | 0 | 0 | 6 |
| `RegisterStageCallback` | 0 | 2 | 0 | 0 | 4 |

- 공개 API는 여러 소비처에 넓게 쓰이고 있습니다. 따라서 B절 문제는 공개 API를 그대로 둔 채 내부만 분리하는 방향으로 검토하는 것이 비용이 가장 적습니다.
- samples는 Runtime API를 직접 쓰지 않습니다. 표의 `GetTuning` 2회는 이름만 같은 `VehicleSandboxModule::GetTuning()`(자체 Tuning 스토어 접근자, `VehicleSandboxModule.h` 32·35행)이고, 엔진 접근은 `GameModuleContext`를 거칩니다. 게임 모듈 경계가 잘 지켜지고 있다는 좋은 신호입니다.

---

## 변경 이력

### 개정 1 (교차 검증 반영)
- **철회**: B7. 기존 헬퍼 `RegisterProfiledTuningDomain`을 놓쳤습니다.
- **추가**: B9(캡처의 부작용), B10(`SimulationSpeedScale` 클램프 없음). A7에 임의 경로 쓰기(`AllowPhysicalPathFallback`)를 통합했습니다.
- **심각도 조정**:
  - 상향: A7 낮음→중
  - 하향: A3 중→낮~중, A4 중→낮~중, B6→낮음
  - B절 전체에 심각도를 표기하고, 맨 앞에 요약 표를 추가했습니다.
- **수치·인용 정정**:
  - 엔진 코드 약 5만 줄 → 약 6만 줄(59,947줄). 테스트 10,340줄.
  - B1: 118–326행에서 등록하는 도메인 5종 → 11종.
  - B5: `DemoSceneKind` 검사 약 8회 → 10회.
  - B6: 래치 마스크 5개 → 4개(+ `LatchedScrollDelta`).
  - C 표: devtools `GetWorld` 6→7, `GetRenderer` 20→21.
  - A8: 작업 트리 수치를 갱신했고, "원칙 4" 오인용을 바로잡았습니다.
- **표현 보정**:
  - A1: 기존 Stage 1 관문을 인정
  - A2: 동결 시점 문제 추가
  - A3: 키 정렬 이미 보장
  - A6: 상태 태그 존재
  - B1: 자유 함수로 분리한 선례 존재
  - B2: include 범위로 근거 보강
  - B3: 파이프라이닝 전제와의 충돌 추가
  - B4: "암묵적" → 플래그 의미 혼용
  - B6: "테스트 불가" → "엣지 케이스 테스트 부재"
