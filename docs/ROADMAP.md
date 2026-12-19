# PlanaEngine Milestone Roadmap

실사 PBR과 **명조(Wuthering Waves)급 이상의 하이엔드 서브컬처(NPR/PBR 하이브리드) 표현력**을 아우르는 AAA 오픈월드 게임 엔진이 최종 목표입니다.
마일스톤마다 엔진 기능을 하나씩 만들고, 묶음 끝의 Stage 샘플 게임에서 그 기능들을 함께 써서 검증합니다(Stage 1 MMD 공연 → Stage 2 샘플 게임 2종 → Stage 3 공포 샘플 → Stage 4 4인 코옵 전투 게임 → Stage 5 오픈월드 게임).
작은 무대에서 캐릭터·조명·시청각 코어를 먼저 완성하고, 작은 레벨에서 멀티플레이와 전투를 검증한 뒤 오픈월드로 넓히며, 매 마일스톤마다 실행 가능하고 AI가 자동 검증할 수 있는 결과물을 남깁니다.

---

## 로드맵 한눈에 보기

```mermaid
flowchart TB
    subgraph Done["완료: 엔진 코어 · 캐릭터 · 무대"]
        direction LR
        M0["M0~M8<br/>코어·렌더·물리·애니메이션<br/>Toon·오디오·타임라인"] --> S1(["Stage 1<br/>MMD 공연"])
    end
    subgraph Stage2["게임플레이 기반"]
        direction LR
        M9["M9<br/>Play-time Development"] --> M10["M10<br/>Locomotion"] --> M11["M11<br/>Particles"] --> M12["M12<br/>Prefabs"] --> S2(["Stage 2<br/>샘플 게임 2종"])
    end
    subgraph Stage3["게임 루프 기반"]
        direction LR
        M13["M13<br/>Interaction & Game Flow"] --> M14["M14<br/>Game Audio"] --> M15["M15<br/>NPC AI"] & M16["M16<br/>Runtime UI"]
        M15 & M16 --> M17["M17<br/>Save System"] --> M18["M18<br/>Realtime GI & Post Process"] --> M19["M19<br/>AI Playtest"] --> M20["M20<br/>Packaging"] --> S3(["Stage 3<br/>공포 샘플"])
    end
    subgraph Tools["편집 도구"]
        direction LR
        M21["M21<br/>Editor Commands & Undo"] --> M22["M22<br/>Editor"]
    end
    subgraph Stage4["멀티플레이·전투"]
        direction LR
        M23["M23<br/>Multiplayer"] --> M24["M24<br/>Combat"] --> S4(["Stage 4<br/>4인 코옵 전투 게임"])
    end
    subgraph Stage5["오픈월드"]
        direction LR
        M25["M25<br/>Vehicles"] --> M26["M26<br/>Streaming"] --> M27["M27<br/>Atmosphere & Time of Day"] --> M28["M28<br/>Living Open World"] --> S5(["Stage 5<br/>오픈월드 게임"])
    end
    Done --> Stage2 --> Stage3 --> Tools --> Stage4 --> Stage5

    classDef done fill:#d9f2e3,stroke:#2e8b57,color:#1b4d33
    classDef stage fill:#fff1c9,stroke:#c99a06,color:#5c4500,font-weight:bold
    class M0,M9,M10,M11,M12,M13,S1,S2 done
    class S3,S4,S5 stage
```

- **마일스톤은 엔진 기능 하나 (확정)**: 범위·완료 조건·후보는 그 마일스톤 절에만 적습니다.
  번호는 만드는 순서이고, 서로 기다리지 않는 마일스톤은 동시에 진행합니다(M15와 M16).
  같은 기능을 나중에 크게 넓히는 일은 새 마일스톤입니다(Runtime UI는 M16, Editor를 그 UI로 옮기는 일은 M22).
- **Stage 게임은 엔진 검증 샘플 (확정)**: 게임의 분량과 완성도는 목표가 아니고, Stage 절에는 구성, 마일스톤을 쓰는 순서, 검증 항목만 적습니다.
  마일스톤 완료 조건은 그 묶음의 Stage 샘플에서 기능이 동작하고 자동 테스트가 CI에서 통과하는 것입니다.
  엔진 기능은 다음 Stage에서의 두 번째 쓰임새가 있어야 합니다(AGENTS.md 규칙 `tuning-not-constants`).
- **주 작업 방식은 플레이하며 개발하기**: 게임을 플레이하다가 Editor의 AI 채팅에서 AI와 대화하며 그 자리에서 고칩니다.
  편집·재시작 기능(M21, M22)은 이 대화 흐름에 붙는 것을 기준으로 설계합니다.
- **AI가 할 수 있는 것은 사람도 할 수 있음 (확정)**: 모든 엔진 명령은 등록된 명령 하나이고 Editor UI와 AI(MCP)는 두 입구입니다(ARCHITECTURE 3.7).
  에디터 명령 층(M21)과 사람 편집 UI(M22)는 Stage 3 뒤에 넣고, Stage 3 레벨은 AI 채팅으로 배치합니다.
- **Stage 종료 시 재계획**: Stage가 끝나면 그 결과(엔진 결함·누락, 제작 속도, 성능 실측)로 다음 묶음의 범위와 순서를 다시 정합니다.
- **표시**: 파일 형식·ID 규칙·컴포넌트 구조와 사용자가 정한 방향만 **(확정)**이고, 나머지와 M21 이후 전체는 착수 때 다시 보는 초안입니다.
  **완료 조건 밖 후보**는 그 기능에 속하지만 완료에 필요하지 않은 항목이고, 적힌 필요가 생길 때 넣습니다.

---

## 공통 성능 게이트 기준 (Performance Gate Baseline)
- **기준 하드웨어**: 개발 PC(RTX 5080 · i7-14700KF), `windows-release`, 1920×1080 Headless 오프스크린, `scripts/benchmark.ps1`.
- **최소 사양 목표**: RTX 4060급 GPU에서 1080p 60 FPS.
  실기기 대신 기준 PC에서 예산을 줄여 근사하고(RTX 5080 ≈ RTX 4060의 2.5~3배), 실기기 검증은 M20 배포 패키지에서 한 번, Stage 4·5에서 다시 합니다.
- **완료 조건의 "1080p 60 FPS"는 두 게이트를 모두 통과**: GPU 프레임 시간 6.0ms 이하(최소 사양 근사), 평균 프레임 벽시계 시간 60 FPS 이상(기준 PC 실시간).
  앞 30프레임(셰이더 컴파일 등 시작 비용)은 집계에서 빼고, 파일 감시는 끕니다.
- CI(Lavapipe)는 기능·시각 회귀만 판정하고 시간으로 실패하는 테스트는 두지 않습니다: 러너마다 속도가 달라 코드가 아니라 서버 때문에 깨지기 때문입니다.
  시간 예산은 기준 PC 벤치마크에만 있고, 마일스톤 끝 점검에서 돌립니다.
- 기준이 바뀌면 이 절과 스크립트 기본값을 함께 고치고 이전 벤치마크를 다시 잽니다.

---

## 완료된 마일스톤 (M0~M12, Stage 1, Stage 2)
무엇이 들어갔는지는 코드와 git 기록이, 경계와 원칙은 [ARCHITECTURE.md](ARCHITECTURE.md)가 원본이라, 여기에는 마일스톤마다 한두 줄과 그때 정한 결정만 둡니다.

- **M0~M4 엔진 코어**: 빌드·CI, Vulkan RHI와 골든 이미지, ECS와 `.scene.json`, 에이전트 제어(MCP), Bindless PBR과 쿠커, Jolt 물리.
- **M5~M8 캐릭터·무대**: VRM 애니메이션, Toon과 SpringBone, 다중 광원과 볼류메트릭 안개, MMD 타임라인.
  무대 빔 기본값은 해석적 빔이고 `Raymarch`는 화질 기준선입니다.
- **Stage 1 MMD 공연 (로컬 전용)**: 모델·모션·음원은 AGENTS.md 규칙 `local-only-content`의 무시 경로에만 둡니다.
  후보: 캐릭터 키에 맞춘 VMD 카메라 보정(M22).
- **M9 Play-time Development**: Editor AI 채팅, 입력 기록·재생, AI 직접 플레이(`sim_step`), Fast Restart(재빌드 후 실행 중 월드에서 이어 가기).
- **M10 Locomotion Animation**: **(확정)** 플레이어 기본은 블렌드 공간 그래프이고 모션 매칭은 실험용이며, 저장소에는 재배포 가능한 모캡만 넣습니다.
- **M11 Particle System**: `.particle.json` 이펙트와 GPU 시뮬레이션이고, 노드 그래프·식 언어는 두지 않습니다([PARTICLE_SYSTEM_SURVEY.md](research/PARTICLE_SYSTEM_SURVEY.md)).
  후보: 화면 밖 충돌, 이벤트·서브 이미터, 발광, 왜곡.
- **M12 Prefabs**: **(확정)** 실행 중 만드는 물체와 커밋된 씬의 모든 엔티티는 `.prefab.json` 인스턴스이고, 게임 C++는 `Prefabs.h` 이름으로만 가리킵니다([PREFAB_SCENE_FORMAT_COMPARISON.md](research/PREFAB_SCENE_FORMAT_COMPARISON.md)).
  후보: 중첩 프리팹·인스턴스 오버라이드는 프리팹이 너무 늘어날 때.
- **Stage 2 샘플 게임 2종**: `games/first_person_sample/`과 `games/third_person_sample/`은 새 게임의 출발점이고, 편집 불편은 [STAGE2_EDIT_PAIN_POINTS.md](research/STAGE2_EDIT_PAIN_POINTS.md)에 모읍니다.

---

## M13: Interaction & Game Flow (`plana::gameplay`) — 완료
**목표**: 바라보는 물건을 이름 있는 액션 하나로 다루고, 메뉴 → 플레이 → 끝 → 다시 하기를 게임 흐름 상태 하나로 관리하며, 게임 규칙 사건을 메시지로 주고받습니다.

- **들어간 것**: 어포던스 기반 상호작용 프레임워크(다중 행동·선택지 순환·보조 입력, 플레이어별 카메라 시선과 근접 센서·가림·히스테리시스·UUID 동점 처리, 주체별 `InteractorAffordances` 오버라이드, NPC 공통 `InteractRequest`, Hold/Toggle 지속 작업과 취소 사유, 단발 중복 방지와 `Free → Claimed → Occupied` 슬롯 예약; [GAME_INTERACTION_SYSTEM_SURVEY.md](research/GAME_INTERACTION_SYSTEM_SURVEY.md)), 키네마틱 이동(문·승강기), 게임 흐름 상태(Bevy `States`·`DespawnOnExit` 구조), `SceneLoadRequest`로 다시 하기.
  후보 탐색·지속 진행·슬롯 중재는 엔진에 두고(Stage 4 코옵 동시 상호작용, M25 차량 좌석 승하차, Stage 5 오픈월드 활동이 재사용), 열쇠가 맞는지 같은 규칙은 게임에 둡니다.
- **게임 메시지**: 게임은 자기 메시지(`IsMessage = world::GameMessageTag`)를 `RegisterGameMessage<T>`로 등록하고, 게임 시스템이 `Writes<>`로 쓰고 `Reads<>`로 읽습니다.
  "열쇠 주움·잡힘·탈출" 같은 사건 하나를 효과음·UI·세이브 시스템이 각자 읽고, 보내는 쪽은 받는 쪽을 모릅니다.
  엔진 메시지는 그 모듈만 쓰고 게임은 읽기만 합니다.
  게임이 정의하는 요청은 두지 않습니다: 요청은 가져가는 시스템 하나가 정해진 엔진 명령이고, 게임끼리는 컴포넌트 필드와 메시지로 충분합니다.
- **트리거 볼륨**: 콜라이더에 필드 없는 `Sensor` 컴포넌트를 붙이면 아무것도 막지 않고, 물리 단계가 안에 든 것을 `SensorRuntime`에 두며 들어옴·나감을 `SensorEnteredMessage`·`SensorExitedMessage`로 냅니다.
  들어왔을 때 무엇을 할지는 게임이 메시지로 정합니다.
- **게임 타이머**: `core::GameTimer`는 컴포넌트·게임 리소스 필드에 두고 시스템이 틱 시간으로 진행시키는 값입니다(Bevy `Timer`); 콜백으로 부르는 타이머 관리자는 두지 않습니다.
  M15 NPC 감지의 "놓침·수색" 시간도 같은 값을 씁니다.
- **공포 샘플에서 확인**: 문·서랍·열쇠·메모를 엔진 상호작용으로 다루고, 에이전트가 액션 입력만으로 타이틀 → 플레이 → 탈출 → 타이틀, 잡힘 → 다시 하기를 지나는 Headless 시나리오가 돕니다.
  타이틀·결과 화면 표시는 M16 UI 때 붙입니다.
- **완료 조건 밖 후보**: 엔티티 출처(씬·셀) 표시와 여러 씬을 함께 두는 일은 M26과 함께 정합니다.
- **완료 조건**
  - 공포 샘플의 문·서랍·열쇠·메모를 엔진 상호작용으로 다루고, 에이전트가 액션 입력만으로 문을 열고 아이템을 줍는 Headless 시나리오 통과
  - 메뉴 → 플레이 → 게임 오버 → 메뉴 전환에서 상태별 시스템과 `DespawnOnExit` 엔티티가 맞게 동작하는 회귀 테스트 통과

---

## M14: Game Audio (`plana::audio`)
**목표**: 효과음, 3D 음향, 사운드 큐, 벽 차폐, 방별 잔향, 환경음을 갖춥니다.
도시 규모 음원 관리·도플러·스트리밍은 M26·M28입니다.

- **들어간 것**: 단발 효과음과 3D 음향(`world::SoundPlayRequest`), 위치 없는 2D 효과음(`Spatial` false인 요청, 씬이 바뀌어도 끝까지 재생), 사운드 큐 `.soundcue.json`, 발소리, 환경음, 벽 차폐, 방별 잔향.
  게임이 낸 소리 요청이 M15 소리 감지의 사운드 이벤트도 되고, 음악·시퀀스 소리는 효과음 버스(잔향)를 거치지 않습니다.
- **완료 조건 밖 후보**: 보이스 립싱크는 대사가 있는 타이틀이 생길 때.
- **완료 조건**
  - 공포 샘플에서 발소리·문소리가 그 위치에서 들리고, 벽 너머 소리가 줄며, 방을 옮기면 잔향이 바뀜
  - 사운드 카드 없는 CI에서 오프라인 결정적 오디오 회귀 테스트(감쇠, 차폐, 잔향 전환) 통과
  - 효과음과 3D 음향을 켠 실시간 씬 60 FPS

---

## M15: NPC AI (`plana::ai`, `plana::navigation`, `plana::physics`)
**목표**: NPC가 길을 찾고, 시야와 소리로 대상을 감지하며, 데이터로 정한 행동을 고정 틱에서 결정적으로 실행합니다.
첫 사용처는 공포 샘플의 추적자(찾고, 쫓고, 숨으면 놓침)이고, 소리 감지가 M14 효과음을 쓰므로 그 뒤에 합니다.

- **길찾기**: Recast/Detour(PIMPL)로 정적 콜라이더에서 오프라인 베이킹한 NavMesh(닫힌 문 지나가기 포함), 경로 추종은 `CharacterMoveInputComponent`에 씁니다.
  들어감: `navigation::NavigationMesh`(삼각형에서 빌드, 경로·가장 가까운 점 질의)와 레벨 삼각형(`CollectNavigationTriangles`: 정적 콜라이더만, 그래서 문·서랍 같은 키네마틱 몸체는 닫혀도 열려도 메시에 없고 닫힌 문은 지나감).
  들어감: 경로 추종(`navigation::NavigationAgentComponent`, `NavigationMoveRequest`/`NavigationStopRequest`, `navigation.follow_paths`가 `CharacterMoveInputComponent`에 씀).
  `navigation::NavigationSurfaceComponent`가 있는 장면은 첫 틱에 정적 콜라이더에서 한 변이 기본 64셀인 타일을 병렬로 만듭니다.
  플레이 중에는 `navigation::NavigationRebuildRequest`를 보낸 경우에만 정적 지오메트리를 다시 수집하고 입력이 바뀐 타일을 비동기로 구워 다음 고정 틱에 반영합니다.
  문을 열 때는 갱신하지 않습니다.
  오프라인 베이킹은 게임의 헤드리스 실행에서 `navigation_bake`로 정적 타일을 저장합니다.
  첫 틱에는 정적 콜라이더를 수집하고 설정과 입력이 일치하는 타일을 재사용합니다.
  `NavigationObstacleComponent`는 전역 위치의 축 정렬 상자로 통행을 막으며 변경된 타일 레이어만 DetourTileCacheBuilder로 다시 만듭니다.
  베이킹 시 장애물이 닿은 타일의 원래 높이 레이어도 저장하며 장애물 자체는 저장하지 않습니다.
  M26 타일 스트리밍은 아직 구현하지 않았습니다.
- **감지**: 시야각·거리 + 레이캐스트 차단, 소리는 거리와 벽 수로 줄어드는 들림 정도.
  들어감: `ai::PerceptionComponent`/`PerceivableComponent`, 게임이 보내는 `ai::NoiseRequest`, `ai.perceive`가 가장 가까이 보이는 대상과 가장 크게 들린 소리를 `PerceptionRuntimeComponent`에 씀.
- **물리 (`plana::physics`)**: 겹침 질의와 데이터로 정하는 충돌 레이어.
  들어감: `ColliderComponent::Layer`(`StringId`, 기본 `"default"`)와 `PhysicsLayersTuningParams`(`config/physics_layers.json`, 최대 32개 대칭 충돌 행렬, Jolt `NonMoving`/`Moving` Broadphase는 `MotionKind`로 분리), `SensorComponent::DetectLayers`(콜라이더 레이어를 덮어쓰지 않음), 공통 `PhysicsQueryFilter`와 `OverlapSphere`/`OverlapBox`/`OverlapCapsule`·`SweepSphereAll`/`SweepCapsuleAll`(엔티티 중복 병합과 결정적 정렬).
- **행동**: 선언적 상태 머신.
  들어감: `.behavior.json` 상태 머신(시작 상태와 전이: 보임·놓침·들림·도착·도달 불가·상태 시간·게임 이벤트), AI 컨트롤러의 `ai::BehaviorComponent`가 파일을 가리키고 `ai.run_behaviors`가 조종 대상이 감지한 것으로 `BehaviorRuntimeComponent`의 상태를 옮김.
  들어감: 공포 샘플 추적자(순찰·추적·수색 상태, 내비 메시 이동, 길을 막은 문 열기, 뛰는 소리·문소리 듣기).
  들어감: 공포 샘플 옷장 4개(센서와 문); 보이는 플레이어만 잡히고, 숨는 걸 본 추적자만 옷장을 엽니다.
  행동 트리는 상태 머신으로 모자란 NPC가 생길 때 더합니다.
  엔진은 장르 중립 실행기와 감지까지, 추적자의 상태·수치와 숨는 곳 규칙은 게임에 둡니다.
- **조종 관계**: AI 컨트롤러도 플레이어와 같은 컨트롤러 → 조종 대상(`world::EntityRef`) 관계를 써서, 입력 라우팅·카메라·승하차가 같은 원본을 읽습니다.
  들어감: `ai::AiControllerComponent::Controlled`(`gameplay::PlayerComponent::Controlled`와 같은 뜻); 컨트롤러는 결정(`Behavior`, 게임의 AI 상태), 조종 대상은 감각과 다리(`Perception`, `NavigationAgent`)를 가지며, 공포 샘플 추적자는 몸과 컨트롤러 두 엔티티입니다.
- **ECS 규모 벤치마크 (`plana::world`)**: 엔티티 수가 처음 커지는 때라 1천·1만·10만 엔티티 기준선을 잡고, 변경 감지가 필요한지 이 수치로 정합니다([BEVY_ECS_COMPARISON.md](research/BEVY_ECS_COMPARISON.md) 2.4).
  들어감: `tests/world/TestWorldScalePerf.cpp`(`[world][perf]`, `scripts/benchmark.ps1 -Benchmark World`)가 스폰·순회·틱·해제 시간을 적고, 예산은 기준 PC 첫 측정 뒤에 붙입니다.
  첫 측정(클라우드 Linux Release, 4코어): 아무것도 바뀌지 않은 틱이 엔티티당 약 0.7 µs(1천 0.7 ms, 1만 7.3 ms, 10만 74 ms)로 모두 움직인 틱과 같고, 그 거의 전부가 트랜스폼 동기화 네 번(`world.sync_*transforms`)과 틱 시작 포즈 기록(`runtime.record_tick_start_poses`)입니다.
  판단: 공포 샘플 규모(수백 개)에서는 변경 감지가 필요 없고, 10만 엔티티를 다루는 M26의 첫 일(트랜스폼 동기화 증분화)에 블록 단위 변경 버전으로 넣습니다.
- **완료 조건**
  - 추적자가 순찰 → 감지 → 문을 지나 추적 → 숨은 플레이어를 놓침 → 수색 후 복귀하는 Headless 시나리오 통과
  - 같은 입력으로 1,000프레임 재현 시 NPC 위치·상태 오차 0(멀티스레드 포함)
  - 추적자가 도는 공포 샘플 1080p 60 FPS

---

## M16: Runtime UI (`plana::ui`)
**목표**: 게임의 메뉴·HUD·안내 화면을 자체 ECS UI로 만듭니다.
같은 UI가 M22에서 Editor도 그리므로, 게임과 편집 도구가 UI 코드 하나를 씁니다.
설계는 ARCHITECTURE 3.5, 근거는 [RUNTIME_UI_ARCHITECTURE_RESEARCH.md](research/RUNTIME_UI_ARCHITECTURE_RESEARCH.md)입니다.

- **(확정) 결정**
  - UI 노드는 엔티티이고 화면은 씬 형식의 `.ui.json`이며, 외부 UI 라이브러리(`RmlUi`, Noesis, HTML 엔진)는 쓰지 않습니다.
  - UI 월드는 게임 월드와 다른 타입 `ui::UiWorld`이고, 매 프레임 실시간 UI 시계로 돕니다; UI 전용 스케줄러나 틀은 두지 않고 `world::World`와 `SystemScheduler`를 그대로 씁니다.
  - 게임과 잇는 길은 둘: 게임 → UI는 화면 모델 `GameResource`를 `UiBind`/`UiList`가 복사, UI → 게임은 `UiActionRequest`.
    게임은 `gameplay`만 링크하므로 게임이 쓰는 UI 타입은 게임 월드 쪽에 둡니다.
  - 이름은 Bevy UI를 따르고, 다른 점은 별도 UI 월드, 스타일 이름으로만 고르는 모양, `UiBind`/`UiList`, 옵저버 대신 요청입니다.
  - 모양은 이름 붙은 스타일로만 고르고(`game://ui/styles.json`이 `engine://ui/default_styles.json`을 이름으로 덮어씀), 노드에 색·글꼴 필드는 없습니다(키프레임 `UiClip`의 색 키만 예외).
  - 화면 문자열은 모두 문자열 표 키이고, 게임은 `plana_project.json`에 지원 언어와 기본 언어를 반드시 적습니다.
- **들어간 것**: `core::UiDrawList`, Yoga 배치, 글자(FreeType SDF + HarfBuzz, Pretendard), `.ui.json` 불러오기·`Hot Reload`, 현지화, 스타일, `UiBind`/`UiList`, `ImageNode`와 스크롤·잘라내기, `UiTransform`·`UiTransition`·키프레임 UI 클립(`UiClip`), 해상도·안전 영역, 성능 게이트(`scripts/benchmark.ps1 -Benchmark Ui`), `Button`·`InteractionRuntime`·`InputFocus`·`UiAction`(UI가 입력을 먼저 씀), 버튼 클릭 소리(버튼 스타일 `click_sound`, 2D 효과음), 화면 미리보기(`--ui-screen`, 목록 조각은 `preview_item`), 화면 스택(`OpenScreenRequest`/`CloseScreenRequest`, `input_mode`, `cancel_action`, 포커스 복원), 에이전트 UI 조회·클릭(`world_query` `"world": "ui"`, `engine_state ui`, `sim_step` `pointer`), 월드 위치를 따라가는 화면 UI(`UiWorldAnchor`, 위치는 `UiBind`로 받음, 공포 샘플 상호작용 안내가 씀), 값을 가진 버튼 `Checkbox`·`Slider`(값은 `UiBind`로 받고 바뀐 값은 `UiActionRequest::Input`로 보냄, 설정 메뉴와 M22 Inspector가 씀), 드롭다운(`Dropdown`, 목록은 `Popup` 자식으로 `GlobalZIndex`를 달아 화면 위에 열림, 고른 번호를 `UiActionRequest::Input`로 보냄), 마우스 휠 스크롤과 포커스를 따라가는 스크롤, 보이는 줄만 만드는 가상 목록(`UiList` `virtual`, 줄 높이는 템플릿 뿌리의 고정 px, M22 Content Browser가 씀), 펼치고 접는 트리(`UiTree`, 깊이 우선 항목의 `depth`, 줄 안 `TreeToggle` 체크박스, M22 Hierarchy가 씀), 한 줄 글자 입력칸(`TextInput`, 한글 IME 조합·커서·선택·복사·붙여넣기, 바뀐 글자는 `UiActionRequest::Text`로 보내고 Enter로 마치면 `Input` 1, 포커스 이동으로 마치면 `Input` 2로 한 번 더 보냄, 프로그램이 `UiWorld::EditText`로 입력을 시작시킬 수 있음, 이름 입력과 M22 Inspector·AI 채팅이 씀), 항목마다 고르는 줄 템플릿(`UiList` `item_templates`, 항목 객체의 `template`, M22 Inspector가 씀), 목록 줄 안 컨트롤이 보내는 요청의 줄 정보(`UiActionRequest::Item`·`List`), 목록 줄 안 목록 한 단계(`UiList` `from`이 줄 항목의 배열 필드, 예 `item.options`, M22 Inspector enum 드롭다운이 씀), `UiBind` 대상 `Node.width`·`Node.height`·`Button.disabled`·`DragSource.payload`·`TextureNode.texture`(M22 성능 그래프·AI 채팅·Content Browser가 씀), First Person Sample 조준점.
- **공포 샘플 화면 (들어감)**: 상태마다 화면 하나(타이틀, HUD, 잡힘, 탈출)를 그 상태의 `OnEnter`/`OnExit`에서 열고 닫으며, HUD는 바라보는 물건 위 상호작용 안내(`UiWorldAnchor`), 읽은 메모의 글, 가진 열쇠 목록(`UiList`)을 게임 리소스 `HorrorHud`에서 받습니다.
  도킹은 M22에서 처음 쓰는 위젯과 함께 받습니다.
- **완료 조건 밖 후보**: DPI·터치, 게임패드 버튼 아이콘·진동, 3D 공간에 놓인 UI 패널(원근·가림), UI 머티리얼 효과, UI 파티클, UI 안의 오프스크린 3D, 시퀀스가 움직이는 UI.
  전투 HUD는 M24입니다.
- **완료 조건**
  - 공포 샘플의 안내·메모·인벤토리·메뉴와 First Person Sample 조준점이 `plana::ui`로 동작
  - CI에서 `.ui.json` 골든·포커스 이동 자동 테스트 통과
  - Headless와 `PLANA_HEADLESS_ONLY`에서 UI 초기화 생략, 실시간 씬 60 FPS

---

## M17: Save System (`plana::gameplay`)
**목표**: 게임 진행을 세이브 슬롯과 체크포인트에 저장하고, 플레이어 파일이 엔진 버전이 바뀌어도 읽히게 합니다.

- **들어간 것**: 세이브 슬롯 파일 `save://<slot>.save.json`(`gameplay::SaveGameRequest`/`LoadGameRequest`)에 씬·흐름 상태·게임 리소스·표시한 엔티티, 버전 올리기 단계 `core::UpgradeSchemaVersion`, 읽지 못하는 세이브는 실행 중인 게임을 건드리기 전에 거절.
- **저장 대상은 게임이 고름 (확정)**: 게임이 등록한 게임 리소스는 모두 저장되고, 엔티티는 게임이 `gameplay::SavedComponent`를 단 것과 그 자식만 저장합니다(실행 중 생긴 엔티티 포함).
  불러오면 씬을 다시 읽은 위에 저장된 값을 덮어쓰고, 표시했는데 세이브에 없는 엔티티는 지웁니다.
  저장된 캐릭터를 조종하던 플레이어는 그 캐릭터를 조종한 채 돌아오므로 다시 참가하지 않습니다(`AddOnPlayerJoined`가 다시 돌지 않음).
- **게임 상태 저장**: 세이브는 게임의 반사 컴포넌트와 게임 리소스를 타입 이름으로 담고, 모듈마다 두는 저장 훅은 없습니다(`IGameModule`에는 상태가 없음); Fast Restart도 같은 길을 씁니다.
- **세이브 슬롯**: VFS 쓰기 마운트 기반 경로 규약; 범용 직렬화·델타 저장은 M28.
- **체크포인트**: 첫 구현은 "씬 다시 불러오기 + 작은 진행 기록(주운 열쇠, 연 문, 체크포인트 ID)"이고, 깨진 파일을 포함한 왕복 테스트로 지킵니다.
  들어감: 공포 샘플은 열쇠를 주울 때마다 `checkpoint` 슬롯에 저장하고, 잡히면 그 슬롯을 불러옵니다; 문과 서랍은 저장 엔티티가 아니고(움직이는 물체의 쉬는 자세가 불러온 위치가 되므로) 게임 리소스 `Checkpoint`에 연 문·서랍을 적어 불러온 뒤 다시 엽니다.
- **플레이어 파일 버전 이전**: 세이브·설정·입력 바인딩 파일에 버전을 적고, 옛 형식은 엔진 C++가 새 형식으로 옮겨 읽습니다.
- **완료 조건**
  - 공포 샘플에서 저장 → 재시작 → 로드 후 타이틀 상태·씬·문과 아이템·추적자 위치·흐름 상태가 그대로 복원되는 회귀 테스트 통과
  - 옛 버전 세이브·설정·입력 바인딩 파일을 불러오는 회귀 테스트 통과

---

## M18: Realtime GI & Post Process (`plana::render`, `plana::rhi`)
**목표**: 어두운 실내를 손전등으로 탐색하는 공포 샘플에 맞춰 실시간 간접광과 후처리를 넓힙니다.

- **들어간 것**: 데칼(`world::DecalComponent`), 스포트라이트 쿠키와 IES 배광, 자동 노출 적응 속도, 카메라 `PostProcess`의 자동 노출 범위(최대를 0 EV 가까이 두면 어두운 실내가 밝아지지 않음), 비네트와 필름 그레인(기본 꺼짐).
- **들어간 것: 실시간 프로브 GI**: 방마다 `world::GiVolumeComponent` 상자의 프로브 격자를 하드웨어 레이 쿼리로 프레임마다 나눠 다시 추적합니다(DDGI 방식).
  조명은 굽지 않습니다: 손전등과 움직이는 광원의 튄 빛이 그대로 따라오고, 굽는 단계가 없어 씬을 고치면 바로 보이며, 시간대(M27)에도 같은 길이 그대로 쓰입니다.
  GI 경로는 이것 하나이고, 레이 트레이싱이 없는 GPU는 GI를 끄고 IBL만 씁니다(구운 볼륨 같은 두 번째 경로는 만들지 않음).
  GI는 확산광만 바꾸고 반사는 반사 프로브·SSR이 맡으며, 잔 그림자는 GTAO가 맡습니다.
- **들어간 것: TAA 기본값**: 기본 안티에일리어싱이 TAA입니다.
- **렌더 품질 단계**: 개발자 `render` 튜닝 한 벌 위에 플레이어 그래픽 설정(M20)이 상한을 씌웁니다.
- **공포 샘플 (들어감)**: 층 전체 GI 볼륨 하나, 손전등 빛줄기용 옅은 안개, 카메라 후처리(GTAO, 블룸, 색 보정, 비네트, 필름 그레인), 손전등으로 로비를 비춘 고정 시점 골든.
- 셰이더 변경은 전후 이미지를 나란히 놓고 확인합니다([LOOKDEV.md](LOOKDEV.md)).
- **완료 조건**
  - 공포 샘플의 어두운 방·손전등 고정 시점 골든 통과와 1080p 60 FPS
  - 손전등을 움직이면 벽에 튄 빛이 따라오고 벽 너머로 새지 않으며, 레이 트레이싱이 없는 장치(CI의 Lavapipe)는 GI 없이 IBL로 그림
  - 사용자가 공포 샘플을 플레이하며 분위기를 확인

---

## M19: AI Playtest (`plana::agent`, `plana::runtime`, `scripts`)
**목표**: 사람이 보지 않는 동안 AI가 게임을 처음부터 끝까지 플레이해 결과를 스스로 확인합니다.
조작감·재미는 사용자의 플레이 피드백으로 정합니다.

- **자동 플레이테스트와 리포트**: AI 직접 플레이 경로 위에 시나리오 파일과 실행기를 두어, 샘플을 정해진 목표로 플레이하고 달성 여부·성능·짧은 영상을 남깁니다.
  시나리오 형식(`*.playtest.json`)과 실행기(`playtest_run`)가 들어갔고, CI 야간 실행이 `scripts/ci/playtests.py`로 모든 샘플의 시나리오를 돌려 결과표와 끝 15초 영상(리플레이를 다시 그림)을 `ai-playtests` 아티팩트로 남깁니다.
- **장시간 실행**: Soak Test와 프레임 예산 리포트.
- **완료 조건 밖 후보**: 크래시 직전 입력 기록(`.replay.json`) 자동 덤프와 재생 재현은 덤프로 원인을 못 찾는 크래시가 생길 때.
- **완료 조건**
  - 공포 샘플 처음부터 탈출까지와 Stage 2 샘플 2종의 시나리오가 사람 없이 매일 돌고 리포트를 남김

---

## M20: Packaging (`plana::platform`, `plana::launch`, `tools/cooker`, `scripts`)
**목표**: 개발 도구 없이 단독 실행되는 배포 패키지를 만듭니다.

- **들어간 것**: 옵션 표 하나(`plana::launch`)와 게임 진입점 분리; `PLANA_SHIPPING` 구성은 `agent`·`editor`·`cli_lib`·테스트를 만들지 않고, CI가 샘플 게임을 이 구성으로 빌드합니다.
  공포 샘플은 첫 뼈대부터 이 CI 빌드에 넣습니다.
- **VFS `.pak` (들어감)**: 개발 폴더와 같은 논리 경로로 읽는 묶음 파일(`platform::WritePakFile`, `VirtualFileSystem::MountPak`)이고, 압축 없이 저장해 범위 읽기가 `.pak` 안의 한 번의 탐색입니다(M26 청크 스트리밍 대비).
- **오프라인 셰이더 쿠킹 (들어감)**: Shipping 빌드는 Slang을 링크하지 않고 `plana --cook-shaders`가 만든 `.spv`만 읽으며, Validation Layers도 켜지 않습니다.
- **텍스처 블록 압축 (들어감)**: 배포 빌드만 색·데이터 `BC7`, 노멀 `BC5`로 쿠킹합니다.
  HDR 텍스처는 쿠킹하는 원본이 생기면 `BC6H`를 더합니다.
- **프로젝트별 패키지 (들어감)**: `plana_cooker --package <게임>`이 배포 빌드의 실행 파일(라이브러리와 Windows의 Visual C++ 런타임을 정적 링크)과 `Data/`(콘텐츠와 쿠킹된 셰이더를 담은 `.pak`, 라이선스 고지) 하나로 묶고, 로컬 전용 경로(`local/`)를 가리키는 콘텐츠는 거부합니다.
  CI가 샘플 게임마다 패키지를 만들어 실행합니다.
- **플레이어 그래픽 설정 (들어감)**: 품질 낮음·중간·높음을 게임이 요청(`world::GraphicsSettingsRequest`)으로 바꾸고 `save://settings.json`에 남으며, 높음은 개발자 `render` 튜닝 그대로, 아래 단계는 그림자·반사·GI·LOD 값에 상한만 씌웁니다.
  Stage 4·5 게임도 같은 설정 화면 길을 씁니다.
- **FSR 3 (보류)**: TAA를 유지합니다.
  RTX 4060급 1080p 60 FPS 측정이 모자랄 때만 AMD FSR 3.1 업스케일러 코드·셰이더(MIT)를 자체 렌더러 위로 옮깁니다(완성 DLL은 Vulkan을 렌더러 밖으로 내줘야 해서 쓰지 않음).
- **완료 조건 밖 후보**: 파이프라인 캐시(처음 보는 재질의 파이프라인 생성 끊김 제거).
- **완료 조건**
  - `.pak` 마운트 상태에서 골든 테스트 재통과
  - 공포 샘플과 Stage 2 샘플을 패키지로 만들어 개발 도구·Vulkan SDK 없는 Windows PC에서 단독 실행(RTX 4060급 1080p 60 FPS 1회 측정)
  - 로컬 전용 에셋을 참조하는 프로젝트는 패키징이 실패하는 회귀 테스트 통과

---

## Stage 3: 공포 샘플 (M13~M20 검증)
**목표**: M13~M20을 함께 써 보는 작은 공포 게임 샘플이고, 게임 루프 기반 기능이 한 게임 안에서 함께 동작하는지가 목적입니다.

- **구성 (확정)**: 1인칭, 전투 없음.
  회색 상자 건물 하나(방 여러 개), 손전등, 열쇠·메모, 문, 숨는 곳, 추적자 하나, 탈출 지점이고, 시작 메뉴 → 플레이 → 잡힘 또는 탈출 → 체크포인트에서 다시 하기의 흐름입니다.
  `games/horror_sample/`에 두고 First Person Sample 이동에서 시작하며, 추적자는 표준 마네킹과 M10 로코모션을 씁니다.
  재배포 가능한 에셋만 쓰고, 타이틀 규칙은 이 게임의 `IGameModule`에만 둡니다.
- **진행 순서 (확정)**
  1. 뼈대: 내장 도형·프리팹과 게임 코드로 구성을 만들고 곧장 다가오는 임시 추적자를 둡니다; 에이전트가 `sim_step`만으로 탈출하는 테스트와 `PLANA_SHIPPING` CI 빌드를 넣습니다.
  2. M13 Interaction & Game Flow
  3. M14의 효과음·3D 음향·사운드 큐
  4. M15 NPC AI와 M16 Runtime UI를 동시에
  5. M17 Save System
  6. 방을 늘려 M14 차폐·잔향·환경음, M18 실시간 프로브 GI 다음 후처리
  7. M19 AI Playtest
  8. M20 Packaging
- **샘플 코드 관례**: 기능마다 파일 하나(문, 열쇠, 추적자, 숨기, 손전등, 탈출)에 `Register(Components, Systems)` 함수 하나를 두고, `IGameModule`은 그것을 나열만 합니다.
  규칙은 `World` 없이 단위 테스트하는 순수 함수로 두어, Headless 시나리오 테스트는 흐름만 확인합니다.
- **막힘 목록**: 엔진에 없어 막힌 것은 목록에 적고, 지금 마일스톤 범위면 넣고 아니면 Stage 3 뒤 재계획 후보로 둡니다.
- **검증 항목**
  - 배포 패키지로 깨끗한 Windows PC에서 처음부터 탈출까지, RTX 4060급 1080p 60 FPS
  - 에이전트가 `sim_step` 입력만으로 탈출까지 가는 M19 자동 플레이테스트
  - 세이브 후 불러와 같은 상태에서 이어지는 자동 테스트
- **산출물**: 공포 샘플과 배포 패키지, 엔진 결함·제작 불편 목록

---

## M21: Editor Commands & Undo (`plana::runtime`, `plana::agent`, `plana::editor`, `plana::gameplay`)
**목표**: 사람과 AI의 모든 월드 편집을 등록된 명령 하나로 모으고, 시뮬레이션을 과거 틱으로 되감습니다.

- **에디터 명령 층 (확정)**: M22에서 패널을 새 UI로 옮기기 전에, 패널이 처음부터 이 위에서 짜이도록 만듭니다.
  - 모든 월드 편집을 등록된 `EditorCommand` 하나로 만들고, MCP 도구와 Editor가 같은 명령을 부릅니다; 이어서 데이터 파일 값·실행 제어·확인 도구도 같은 등록부로 옮깁니다.
  - 되돌리기 기록은 하나(`UndoStack`, 지금의 `agent::AgentUndoJournal`을 대신함)이고 사람과 AI의 변경이 시간 순서로 쌓이며, AI 답변 하나가 한 칸입니다.
  - 출처 `EditSource`는 명령이 들어오는 입구가 채우고 입구 코드에 기본값이 없어, 빠뜨리면 컴파일 오류입니다.
  - 사람이 잡고 있는 엔티티를 바꾸려는 AI 명령은 실패해 서로의 작업을 덮지 않습니다.
- **틱 스냅샷 & 리와인드**: 메모리 내 스냅샷(키프레임 + 입력 재시뮬레이션)으로 과거 틱에서 이어 플레이하고, 씬 재시작과 M23 예측 보정이 재사용합니다.
  되감기는 시뮬레이션만 되돌리고 저장 안 된 편집은 지킵니다([REWIND_SNAPSHOT_RESEARCH.md](research/REWIND_SNAPSHOT_RESEARCH.md)).
- **편집/플레이 분리 (확정)**: Play가 편집 월드를 스냅샷으로 남기고 Stop이 되돌려(Unity Play Mode·Unreal PIE), 편집 상태에서 한 변경만 저장 대상입니다.
- **게임을 끄지 않고 고치기**: 켠 채로 빌드해 성공했을 때만 재시작, 에셋만 바뀌면 다시 쿠킹해 바꿔 끼우기; 실행 중 코드 교체(Live Coding)는 Fast Restart로 모자랄 때 판단합니다.
- **완료 조건**
  - 같은 편집을 MCP와 Editor로 했을 때 월드·변경 세트·되돌리기 기록이 같고, 섞인 변경이 시간 역순으로 한 칸씩 되돌려짐
  - 임의 틱으로 되감아 같은 입력으로 다시 진행한 월드 해시가 처음과 같음
  - Play → 이동·스폰 → Stop 뒤 월드 해시가 Play 직전과 같고 저장 대상 변경이 생기지 않음

---

## M22: Editor (`plana::ui`, `plana::editor`, `plana::agent`, `plana::world`, `plana::runtime`, `tools/cooker`)
**목표**: 사람(Editor)과 AI(MCP)가 같은 규칙으로 월드를 고치고 저장하는 편집 워크플로를 완성하고, Editor를 `plana::ui`로 옮깁니다.
범위는 Stage 2·3 편집 불편 목록으로 Stage 3 종료 재계획 때 확정합니다.

- **Editor는 `plana::ui` (확정)**: 모든 패널이 게임과 같은 UI로 그려지고 Dear ImGui는 쓰지 않습니다; 패널은 지금처럼 에이전트 도구를 부르다가 M21 뒤에는 그 명령을 부릅니다.
  편집 화면용 위젯은 메뉴(`Menu`, 메뉴 바와 하위 메뉴), `Tooltip`, `Tabs`, `Splitter`(영역 경계 끌기), `TextureNode`(3D 뷰 텍스처), 끌어다 놓기(`DragSource`/`DropTarget`)이고, 글자 입력칸·긴 목록·트리는 M16에 있습니다.
  도킹은 고정 영역과 탭, 경계 끌기만 두고, 패널을 다른 영역으로 끌어 옮기는 기능은 쓸 데가 생기면 더합니다.
- **통일 편집 모델**: 변경 세트에 출처를 함께 쌓고, 항목별 저장·폐기, 미저장 경고, 엔진 자신의 저장이 씬 `Hot Reload`를 일으키지 않는 것을 더합니다.
- **에이전트 명령 완비 (기즈모보다 먼저)**: `component_add`·`component_remove`, 카메라 시점을 지정하는 `render_capture`.
- **플레이 / 편집 두 모드**: 플레이 모드(인게임 오버레이)와 편집 모드(일시정지 + 한 틱 진행, 뷰어 카메라, 피킹 + 기즈모); 어느 모드든 저장 규칙은 같습니다.
- **기본 사람 편집 UI (확정)**: 프리팹 끌어다 놓기, 다중 선택, 복제·삭제, 스냅, 컴포넌트 추가·제거, 프리팹 만들기·적용, 되돌리기·다시 하기, 명령 검색창.
  모두 M21 명령의 입구이고 같은 MCP 도구가 있으며, Inspector와 검색창은 리플렉션과 명령 등록부에서 자동으로 나옵니다.
- **변경 표시**: 변경 세트에 든 필드 강조, 미저장 배지, 출처 표시로 "강조된 것만 저장된다"가 보이게 합니다.
- **Blender 에셋 경로**: Blender는 에셋만 glTF로 내보내고 씬·프리팹을 쓰지 않아, 다시 내보내도 배치·튜닝이 덮이지 않습니다.
- **화면 구성 (확정)**: 메뉴 바, Hierarchy, Viewport, Inspector, Chat, 아래쪽 Content Browser만 두고, 진단·성능·로그는 Debug 메뉴 아래입니다.
- **완료 조건 밖 후보**: 에셋 에디터(에셋 하나를 미리보기 장면에 띄우는 공용 창 하나, 프리팹 먼저, 종류마다 따로 만들지 않음), 정렬 같은 편집 편의, 아티스트용 미리 빌드한 에디터, 원본 에셋 감시 쿠킹.
  지형·식생 배치는 Stage 5에서 다시 봅니다.
- **완료 조건**
  - 에이전트 명령만으로 엔티티·컴포넌트·프리팹 인스턴스를 만들고 지우고, 카메라를 지정한 캡처로 확인하는 MCP E2E 통과
  - 저장하면 디스크 변경이 수정한 필드뿐이고, 미저장 변경은 씬 재로드로 폐기되며, 자신의 저장이 씬 `Hot Reload`를 일으키지 않음
  - 편집 모드의 1틱 진행이 정확히 1틱이고, 나오면 멈춘 지점에서 이어 진행
  - 사람 편집 UI의 각 동작이 같은 MCP 도구와 같은 결과·변경 세트를 내고 되돌려짐
  - 형상만 다른 glTF 두 버전을 차례로 쿠킹해도 씬 파일과 배치·튜닝이 바뀌지 않음
  - 모든 패널이 `plana::ui`로 그려지고 엔진이 Dear ImGui를 링크하지 않음

---

## M23: Multiplayer (`plana::net`, `plana::runtime`)
**목표**: 지금까지 지킨 멀티플레이 기반(`InputFrame`, `Uuid`, 고정 틱) 위에 서버 권위 멀티플레이를 완성하고, 플레이어 한 명이 호스트인 리슨 서버로 함께 플레이합니다.

- **리슨 서버·클라이언트 모드**: 호스트 프로세스가 서버 권위 시뮬레이션과 로컬 플레이어를 함께 돌립니다.
- **`plana::net`**: `INetTransport`(실제 UDP + 지연·손실을 넣는 인메모리 루프백), 안정 `NetId`, 리플렉션 기반 상태 복제.
- **복제 엔티티 `Uuid`**: 서버 엔티티는 서버 `Uuid`를 쓰고, 클라이언트가 예측으로 만드는 엔티티는 피어 번호 네임스페이스로 겹치지 않게 만든 뒤 서버 확인 때 맞춥니다.
- **예측과 보간**: 입력 스트림 전송, 보행 캐릭터 예측/보정(M21 스냅샷 재사용), 원격 엔티티 보간.
- **접속한 플레이어의 참가**: 한 명일 때와 같은 `AddOnPlayerJoined` 시스템으로 캐릭터를 만듭니다(ARCHITECTURE 3.6).
- **완료 조건**
  - 리슨 서버 1 + 클라이언트 3이 테스트 장소를 보행·상호작용하며 예측/보정과 보간 검증 통과
  - 인위적 지연·손실에서도 크래시·상태 발산 없이 복구

---

## M24: Combat (`plana::gameplay`, `plana::anim`, `plana::ai`, `plana::net`)
**목표**: Stage 4에 필요한 장르 중립 전투 기반을 처음부터 서버 권위로 만들어, 싱글 전투를 나중에 멀티플레이로 옮기는 일이 없게 합니다.

- **공격 판정**: 애니메이션 이벤트에 맞춰 켜지는 판정 영역과 레이캐스트·투사체; 서버가 고정 틱에서 판정하고 클라이언트는 예측해 보여 주며, 피해·체력 규칙은 게임에 둡니다.
- **지연 보정**: 쏜 순간의 클라이언트 화면 기준으로 과거 위치를 되돌려 판정합니다(M21 스냅샷).
- **피격 반응과 여러 적**: 피격 애니메이션, 여러 적이 함께 싸우는 M15 AI 확장.
- **완료 조건 밖 후보**: 체력·탄약 HUD, 모션 매칭 락온 이동(달리기 속도 옆·뒷걸음 캡처 필요), GPU 스킨 캐시(적 여러 명이 한 화면에 나오기 전에 패스별 정점 비용을 재고 판단).
- **완료 조건**
  - 리슨 서버 + 클라이언트 3이 지연·손실 조건에서 적 여러 명과 싸우는 Headless 시나리오에서 판정 결과 일치
  - 적 여러 명이 싸우는 테스트 장소 1080p 60 FPS

---

## Stage 4: 4인 코옵 전투 게임
**목표**: M23·M24 위에 전투가 있는 4인 협동 게임을 `games/<title>/`로 만들어 전투와 멀티플레이를 함께 검증합니다(레벨 몇 개 규모, 오픈월드 기술 없음).

- **성격 (확정)**: 최대 4명이 함께 적과 싸우고, 전투 규칙은 처음부터 서버 권위입니다.
- **완료 조건 밖 후보**: 시점, 근접·사격 여부, 방 만들기·참가 화면, 중간 참가·이탈.
- **검증 항목**
  - 리슨 서버 + 클라이언트 3이 지연·손실 조건에서 전투를 끝까지 진행하는 Headless 테스트
  - 에이전트 4명이 `sim_step` 입력만으로 함께 끝까지 진행하는 자동 테스트
  - 배포 패키지로 4명이 함께 플레이, RTX 4060급 1080p 60 FPS
- **산출물**: 코옵 전투 게임과 배포 패키지, 엔진 결함·제작 불편 목록

---

## M25: Vehicles (`plana::physics`, `plana::gameplay`)
**목표**: 오픈월드 이동과 교통(M28)이 쓰는 차량을 처음부터 M23 복제·예측 위에 넣고, M26 고속 스트리밍 검증에 씁니다.

- **차량 물리**: 바퀴·서스펜션·구동계는 엔진 물리(Jolt 차량 제약)이고 고정 틱 결정적, 되감기 대상입니다.
- **장르 규칙은 게임**: 승하차·운전 입력·튜닝 값은 게임에 두고 운전 입력은 이름 있는 액션입니다.
- **조종 관계**: 탑승자와 운전자 링크는 M15의 컨트롤러 → 조종 대상 관계를 그대로 씁니다.
- **완료 조건 밖 후보**: 노면별 마찰, 차량 카메라 리그, 타이어 스키드 데칼(M28).
- **완료 조건**
  - 테스트 코스에서 주행·제동·회전·승하차 Headless 시나리오 통과, 같은 입력 재현 오차 0
  - 되감기 후 같은 입력으로 다시 진행한 월드 해시 일치(차량 포함)
  - 리슨 서버 + 클라이언트 3이 함께 차량을 탈 때 예측/보간 검증 통과
  - 차량 여러 대가 달리는 테스트 장소 1080p 60 FPS

---

## M26: Open World Streaming (`plana::world`, `plana::asset`, `plana::render`, `plana::navigation`)
**목표**: 캐릭터·프리팹 자산을 수 km² 규모의 심리스 오픈월드로 넓힙니다.

- **ECS 규모 대응 (먼저)**: 셀 단위 대량 스폰·해제를 반복하므로 M15 기준선으로 병목을 찾아 풀고, 결정적 순회 순서는 지킵니다.
- 수십 km 좌표 정밀도 검증, 그리드 셀 비동기 스트리밍(프리팹 대량 배치, `.pak` 청크), VRAM 스트리밍 예산, HLOD.
- 지형과 도로·보도 스플라인: 대량 배치는 AI 절차적 생성·MCP, 정밀 형상은 Blender 에셋 경로로 만들고 C++ 저작 UI는 만들지 않습니다.
- `plana::navigation` 타일 스트리밍 NavMesh, `plana::net` 셀 기반 관심 영역 복제.
- **완료 조건 밖 후보**: 착수 때 벤치마크로 실제 병목을 다시 확인하고 정합니다([UNITY_ECS_COMPARISON.md](research/UNITY_ECS_COMPARISON.md), [BEVY_ECS_COMPARISON.md](research/BEVY_ECS_COMPARISON.md)).
  - ECS 순회·`SyncTransforms` 증분화(M15 기준선에서 바뀌지 않은 10만 엔티티 틱의 대부분)·시스템 병렬 실행, IO 전용 스레드와 잡 우선순위
  - 에셋 준비가 끝난 뒤 한 틱에 함께 시뮬레이션에 들어가기(결과가 에셋 도착 시점에 따라 달라지지 않게), GPU 업로드 비동기화
  - 애니메이션 클립 압축, 오디오 스트리밍, 식생, 프리팹 해석 결과 캐시
- **완료 조건**
  - 4km × 4km 테스트 월드에서 고속 이동·주행 시 누수와 스트리밍 히치 없이 60 FPS
  - 셀 로드/언로드, 텍스처 스트리밍, 대규모 프리팹 스폰 스트레스 테스트 통과
  - ECS 규모 벤치마크가 M15 기준선보다 낫고, 2만 엔티티 프리팹 스폰이 단일 프레임 히치 없이 끝남

---

## M27: Atmosphere & Time of Day (`plana::render`)
**목표**: 시간대·대기·반사를 도시 규모로 넓히고, Toon 캐릭터 라이팅이 시간대를 따라가게 합니다.

- **프리패스 Early-Z 공유**: 포워드 패스가 프리패스 깊이를 공유합니다.
- **동적 시간대와 대기**: 태양·달 궤도, 대기 산란 하늘, 시간대별 IBL, 원거리 안개, 야간 조명 자동 점등, 젖은 노면.
- **시간대 연동 캐릭터 라이팅**: 환경 엔티티의 `Toon` 컴포넌트가 시간대에 따라 밝기·Ramp를 따라갑니다.
- **프로브 시간대 연동**: M18 실시간 프로브 GI는 시간대를 그대로 따라가고, 반사 프로브를 시간대 동안 나눠 다시 굽는 예산을 정합니다.
- **완료 조건 밖 후보**: 배경·소품 PBR 품질(캐릭터는 Toon, 배경만 PBR), 렌더 그래프 일시 리소스 공유와 비동기 컴퓨트([GAME_ENGINE_DESIGN_COMPARISON.md](research/GAME_ENGINE_DESIGN_COMPARISON.md) 6).
- **완료 조건**
  - 주간·일몰·야간 도시 거리 테스트 씬 골든 통과와 1080p 60 FPS
  - 시간대 전환 중 Toon 캐릭터 클로즈업 골든 통과

---

## M28: Living Open World (`plana::ai`, `plana::render`, `plana::gameplay`, `plana::audio`)
**목표**: 군중·교통 AI, 날씨 VFX, 범용 세이브를 갖춰 Stage 5를 만들 수 있게 하고, 도시 버티컬 슬라이스(`games/mini_city`)로 검증합니다.
네 부분은 서로 기다리지 않고 따로 진행하며 부분마다 완료 조건이 있습니다.

- **군중·교통 (`plana::ai`)**: 도로 그래프 차량 교통과 보행자 군중(모듈형 파츠·스키닝 LOD 연동).
  후보: CPU가 병목이면 `RenderScene` 경계로 시뮬레이션 N+1과 렌더 N을 겹치고 그리기 명령을 병렬 기록합니다([GAME_ENGINE_DESIGN_COMPARISON.md](research/GAME_ENGINE_DESIGN_COMPARISON.md) 7).
  완료 조건: 군중·교통·주행이 도는 도시 구역 60 FPS.
- **날씨·데칼 (`plana::render`)**: 날씨 파티클(M11 위), 노면 연동 스키드마크·발자국·충돌 데칼.
  후보: 물(수면 반사·굴절, 비 웅덩이)은 기획에 물이 필요할 때.
  완료 조건: 날씨 VFX와 데칼을 켠 주/야간 도시 구역 60 FPS.
- **도시 음향 (`plana::audio`)**: 후보: 시분할 차폐 레이캐스트, 도플러, 보이스 가상화.
  완료 조건: 음원 수백 개인 도시 구역에서 믹싱 보이스 수가 상한 안이고 60 FPS.
- **세이브 확장·검증 도시 (`plana::gameplay`)**: M17 세이브 위에 델타 세이브와 스키마 버전, 검증 도시(`games/mini_city`)를 M19 자동 플레이테스트로 검증합니다.
  완료 조건: 통합 검증 도시 60 FPS, AI 자동 플레이테스트와 성능 리포트, 오픈월드 규모 패키지 단독 실행.

---

## Stage 5: 오픈월드 게임
**목표**: M25~M28 위에 자유롭게 돌아다니는 서브컬처 오픈월드 게임을 `games/<title>/`로 만들어 최종 목표를 실제 타이틀로 검증합니다.

- **성격 (확정)**: 정해진 퀘스트 줄기보다 자유 탐험이 중심이고, 처음부터 멀티플레이와 Stage 4 전투가 들어갑니다.
- **구성**: 앞 Stage들의 캐릭터 품질, 조작, 게임 루프, 편집 도구, 멀티플레이·전투와 M25~M28을 하나로 묶는 첫 대형 타이틀이고, 세부 기획은 Stage 4 뒤에 정합니다.
- **검증 항목**
  - 심리스 도시 탐험에서 히치 없는 60 FPS와 장시간 Soak Test
  - 떨어진 셀의 여러 플레이어가 있을 때 관심 영역 복제로 대역폭이 예산 안
  - 대화·컷신(Stage 3에서 만든 `.sequence.json` 시퀀서 재사용)·세이브를 타이틀 계층만으로 만들 수 있는지
  - 오픈월드 규모 패키지의 실기기 성능
- **산출물**: 오픈월드 게임과 배포 패키지, 엔진 결함·제작 불편 목록

---

## 마일스톤 밖 후보
마일스톤에 묶지 않고, 적힌 착수 조건이 생기면 판단합니다.

- **데디케이티드 서버**: 렌더링·오디오·UI를 뺀 시뮬레이션 전용 모드(`--server`), 서버 패키지, 운영, 가상 클라이언트 부하 테스트.
  **착수 조건**: 리슨 서버로 감당할 수 없는 접속자 수를 노리는 게임을 만들 때.
- **C# 게임플레이 스크립트**: 지금은 AI가 C++로 바로 짜고 Fast Restart로 이어 가므로 스크립트의 이득(빠른 수정)이 작고, 런타임·바인딩·멀티플레이 규칙 비용만 생겨 보류합니다.
  **착수 조건**: C++ 재빌드 시간이 Fast Restart를 방해하거나, AI 없이 콘텐츠를 짜는 사람이 합류할 때.
  **지금 지킬 준비**: 게임 로직은 ECS 컴포넌트와 `gameplay::*` 공개 표면만 써서(AGENTS.md 규칙 `multiplayer-ready`와 같은 경계) 나중에 같은 표면에 바인딩만 붙이면 되게 합니다.
- **화면 전용 계산을 렌더 프레임마다**: 지금 프레임마다 도는 시뮬레이션 밖 계산은 화면 쪽 상태(자유 카메라, 초점)와 파티클뿐입니다.
  아무것도 되읽지 않는 화면 전용 계산(SpringBone 흔들림, 카메라 흔들림, 발 IK)도 렌더 프레임마다 돌려, 틱보다 빠른 화면에서 계단 없이 보이게 합니다.
  틱 결과를 바꾸지 않아야 하므로, 게임 규칙·물리·저장이 그 값을 읽지 않는다는 것을 구조로 막은 뒤에 옮깁니다.
  **착수 조건**: 틱 주기가 화면보다 낮은 게임에서 흔들림이 계단처럼 보이거나, 틱 CPU 시간에서 이 계산이 크게 나올 때.
- **AI 채팅 에이전트 비교**: Claude Code·Codex·Gemini CLI로 같은 작업을 해 보고 차이를 기록합니다(연결 확인은 Claude Code뿐).
  **착수 조건**: 다른 에이전트로 작업할 때.
- **엔진 내장 실시간 녹화**: `scripts/record_realtime.ps1`(ffmpeg 화면 캡처, Windows 전용)을 엔진이 스왑체인과 믹서 출력을 직접 인코딩하는 명령으로 옮깁니다.
  **착수 조건**: 원격 확인 요청이 계속 잦을 때.
- **모션 매칭을 플레이어 기본 방식으로**: 상태별 검색 데이터베이스(점프·공중·착지)와 비행 시간에 맞춘 공중 클립을 더합니다.
  **착수 조건**: 점프·정지·Idle까지 맞는 모캡을 확보할 때.
- **Visualization mode 더하기**: 오버드로·셰이더 복잡도·밉/텍셀 밀도·트리거 볼륨.
  **착수 조건**: 그 문제를 찾아야 할 때.
- **선택형 어빌리티 모듈 (`plana::ability`)**: 수치(`Attributes` 컴포넌트), 효과·버프, 쿨다운, 상태 태그, 발동 요청과 결과 메시지, `.ability.json`·`.effect.json` 데이터를 쓰고 싶은 게임만 켜는 모듈입니다.
  미리 설계하지 않고, 첫 전투 게임(Stage 4)의 게임 코드에 먼저 만든 뒤 장르가 달라도 같은 공통 부분만 엔진으로 올립니다.
  타겟팅(범위·원뿔 안의 대상 찾기, 락온 대상 고르기)도 이 모듈에 두고, 물리 쿼리 위에 얇게 올립니다.
  Stage 4가 처음부터 서버 권위라 발동 요청은 서버의 고정 틱 시스템이 처리하고, 수치·효과 상태는 컴포넌트라 M23 상태 복제로 그대로 전해집니다.
  Unreal GAS를 참고하되 클라이언트 발동 예측은 지연이 손맛을 해칠 때만 넣습니다.
  **착수 조건**: 전투 게임에서 수치·효과·쿨다운 코드가 게임 시스템 여러 곳에 같은 모양으로 늘어날 때.
- **선택형 인벤토리 모듈**: 칸 그리드·무게·겹치기·장비 슬롯은 장르마다 달라 게임에 두고, 엔진에는 아이템 정의 데이터, 아이템을 담는 컴포넌트, 넣기·빼기 요청만 둡니다.
  넣기·빼기도 서버가 처리하는 요청이라 멀티플레이에서 같은 아이템이 두 번 들어가지 않습니다.
  **착수 조건**: 공포 샘플의 열쇠 보관과 두 번째 게임(전투 샘플)의 인벤토리를 만든 뒤 두 게임의 공통점이 확인될 때.
- **게임 시스템 묶음**(Bevy `SystemSet`의 `chain` + `run_if`): 지금은 시스템마다 `After`/`Before`와 상태를 적어, 묶음을 더하면 순서를 정하는 두 번째 길이 생기므로 두지 않습니다.
  **착수 조건**: 같은 단계·순서·상태 지정이 여러 게임 시스템에 거듭 나타날 때.

---

## 다음 즉시 실행 항목 (Next Immediate Action)
- **AI가 헷갈리는 구조 정리**: 큰 파일을 책임별로 나눕니다(`EditorApp.cpp`).
- **머지 큐 안정화**: ThreadSanitizer 작업이 검증 레이어의 펜스 스레드 경합과 테스트 멈춤으로 실패하지 않게 합니다.
- **테스트의 `value_or` 검사 정리**: 테스트에 남은 `CHECK`/`REQUIRE` 속 `value_or`를 `has_value()` 확인으로 바꾸고, 새로 생기지 않게 검사를 붙입니다(AGENTS.md 규칙 `absence-in-type`).
- 이어서 Stage 3 진행 순서 4(M15 NPC AI와 M16 Runtime UI)를 이어 갑니다.
