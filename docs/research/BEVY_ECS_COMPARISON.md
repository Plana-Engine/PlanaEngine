# Bevy vs PlanaEngine 심층 비교

> 기준: PlanaEngine `main` e128321(C++로 만들던 때).
> 분석 문서이며 설계 결정이 아닙니다.
> 결정은 [ARCHITECTURE.md](../ARCHITECTURE.md)·[ROADMAP.md](../ROADMAP.md)가 원본입니다.
> 여러 엔진 비교는 [GAME_ENGINE_DESIGN_COMPARISON.md](GAME_ENGINE_DESIGN_COMPARISON.md), Unreal Mass/UE6는 [UNREAL_ECS_COMPARISON.md](UNREAL_ECS_COMPARISON.md), Unity Entities는 [UNITY_ECS_COMPARISON.md](UNITY_ECS_COMPARISON.md)에 있습니다.
> 그 문서들의 결론(Sparse-Set 유지, 조합 쿼리 개선, 읽기 전용 API와 읽기/쓰기 구분, 리소스 접근 기록, 지연 명령 확장과 정렬 키, 프리팹 Uuid 규칙과 월드 밖 템플릿, 블록 단위 쓰기 버전, 파이프라인 렌더링, 쿠킹 해시)은 반복하지 않습니다.
> 여기서는 Bevy가 **다르게 풀었거나 최근(0.18~0.20)에 바꾼 부분**만 깊게 봅니다.

## 0. 범위와 출처 표기

**대상 버전**: Bevy **0.20.1**(태그 `v0.20.1`). 0.19, 0.20 릴리스 노트도 읽었습니다.
기존 멀티엔진 문서가 "0.19 BSN은 제목 수준만 확인"이라고 남긴 미확인 항목을 이번에 채웁니다.

**Plana 쪽 기준**: `main` f1291d4의 `engine/world`(`World.h`, `ComponentPool.h`, `SystemScheduler.h`, `World.cpp`의 `SyncTransforms`), `engine/agent/src/AgentDispatcher.cpp`, ROADMAP의 프리팹·오픈월드 스트리밍·멀티플레이.

**출처 표기**
- **[문서]**: Bevy 소스의 공식 문서 주석(docs.rs에 그대로 실리는 `///`·`//!`)이나 bevy.org 릴리스 노트에서 이번에 원문을 읽고 확인한 내용.
  짧은 인용을 붙였습니다.
- **[소스]**: 문서 주석이 아니라 Bevy 구현 코드를 읽고 확인한 동작.
  문서로 보장된 계약은 아니므로 버전에 따라 바뀔 수 있습니다.
- **[추론]**: 문서에 직접 쓰여 있지 않고, 문서 내용과 Plana 코드에서 이끌어 낸 판단.

**이미 내려진 결정(이 문서도 따름)**
- 시스템 모호성 검사를 넣지 않습니다.
  고정 단계 + After/Before + 등록 순서 동률이면 순서가 충분히 정해집니다(사용자 결정).
- 필요 컴포넌트(required components) 관계를 강제하지 않습니다.
  필요해지면 그때 넣습니다(사용자 결정).

---

## 1. 한눈에 보기

| 구분 | Bevy 0.20 | PlanaEngine `plana::world` |
| --- | --- | --- |
| 저장 | 컴포넌트별 선택: `Table`(기본, 아키타입 열 저장) 또는 `SparseSet` [문서] | 타입별 Paged Sparse-Set 하나 |
| 아키타입 | 컴포넌트 집합마다 하나. SparseSet 컴포넌트도 아키타입을 나눔(테이블만 공유). 빈 아키타입은 월드가 끝날 때까지 남음 [문서] | 없음 |
| 순회 순서 | 테이블/아키타입 순서. 보장 없음 [추론] | `Each`: EntityId 오름차순 |
| 시스템 순서 | 스케줄(`Update` 등) + 시스템 세트 계층 + `before/after/chain`, 실행 조건(`run_if`) [문서] | 고정 8단계 + 단계 안 After/Before, 동률은 등록 순서 |
| 모호성 검출 | 있음, **기본값 `Ignore`**. 0.20에 순서 무작위화(`shuffle_seed`) 추가 [문서] | 없음(결정: 넣지 않음) |
| 구조 변경 | `Commands` → `ApplyDeferred` 동기화 지점, 의존 간선에 자동 삽입 [문서] | 즉시 반영, 지연은 `QueueDestroyEntity`만 |
| 변경 감지 | 엔티티×컴포넌트마다 `added`/`changed` 틱. 0.20에 열 요약 틱(opt-in) [문서] | 없음 |
| 필요 컴포넌트 | `#[require(B)]`: A 삽입 시 B가 없으면 생성자로 삽입, 재귀 [문서] | 없음(결정: 강제 안 함) |
| 생명주기 반응 | 컴포넌트 훅 5종(Add/Insert/Discard/Remove/Despawn) + 옵저버(여럿, 런타임 추가) [문서] | 풀마다 `OnConstruct`/`OnRemove` 하나 + 월드 엔티티 생성/파괴 콜백 |
| 계층 | `ChildOf(Entity)`가 원본, `Children`은 훅이 유지하는 역방향 목록. 부모 despawn 시 자식도 despawn [문서] | `TransformComponent::ParentUuid`가 원본, 역방향 목록 없음. 부모 파괴가 자식에 전파되지 않음 |
| 씬/프리팹 | 0.19 BSN(`bsn!`, 패치 합성), 저장 형식은 `DynamicWorld`(리플렉션). `.bsn` 로더는 아직 없음 [문서] | `.scene.json` 직접 로드, Patch-Back 저장, 프리팹 계획 |
| 원격 제어 | BRP(JSON-RPC): `world.query`, `world.*_components`, `+watch`, `schedule.graph`, `registry.schema` [문서] | MCP/IPC: `world_query`(스키마 포함), `entity_*`, `sim_step observe`, `subsystem_inspect` |
| 렌더 | 별도 Render World + 동기화·추출, 0.19에 렌더 그래프를 ECS 스케줄로 대체, wgpu [문서] | `RenderSync`에서 `RenderScene` 스냅샷, 자체 RenderGraph v2(Vulkan 배리어 자동 생성) |

---

## 2. 축별 비교

### 2.1 저장: Table + SparseSet 혼합의 실제 모습

**Bevy [문서]**
- `StorageType::Table`은 "fast and cache-friendly iteration, but slower addition and removal", `SparseSet`은 "fast addition and removal of components, but slower iteration"입니다.
  기본은 Table입니다([component/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/component/mod.rs)).
- 아키타입과 테이블은 다릅니다.
  "each archetype uniquely points to one table, but multiple archetypes may store their table components in the same table.
  These archetypes differ only by the SparseSet components."
  그리고 "Empty archetypes are not removed, and persist until the world is dropped"([archetype.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/archetype.rs)).
- 쿼리는 "exclusively dense (over tables) or archetypal (over archetypes)"로 돕니다([query/state.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/query/state.rs)). 0.19의 `contiguous_iter`는 테이블 슬라이스를 통째로 넘겨 자동 벡터화를 돕지만, 모든 컴포넌트가 Table이고 `Changed`/`Added` 필터가 없을 때만 됩니다([0.19 노트](https://bevy.org/news/bevy-0-19/)).

**Plana**: 모든 컴포넌트가 타입별 Sparse-Set입니다.
한 타입 순회는 연속 배열이고, 조합 순회는 엔티티마다 다른 풀을 조회한 뒤 EntityId로 정렬합니다.

**판단 [추론]**
- 기존 문서는 Bevy를 "기본 Archetype + 선택적 Sparse-Set"으로 소개하고 "자주 같이 도는 소수 컴포넌트만 묶음 저장"을 중간 단계로 들었습니다.
  이번에 확인한 세부가 이 그림을 조금 고칩니다.
  Bevy의 SparseSet 컴포넌트도 **아키타입 수는 늘립니다**.
  아키타입 이동 비용(테이블 행 복사)만 피할 뿐, 태그를 자주 붙였다 떼면 아키타입이 계속 생기고 지워지지 않습니다.
  즉 "혼합"은 Plana 쪽에서 보면 Sparse-Set 위에 **아키타입 색인을 추가로 유지하는 비용**을 뜻합니다.
- 따라서 Plana가 나중에 조합 순회가 정말 병목이 되더라도, Bevy식 혼합보다 ECS 규모 대응의 "`Each` 고정 비용 축소"(가장 작은 풀 기준, 정렬 상태 캐시)가 먼저입니다.
  결론은 기존과 같고, 근거가 하나 늘었습니다.

### 2.2 스케줄링: 시스템 세트, 실행 조건, 그리고 Bevy 스스로의 모호성 정책

**Bevy [문서]**
- `Main` 스케줄은 `First` → `PreUpdate` → `StateTransition` → `RunFixedMainLoop`(고정 틱 `FixedMain`을 0회 이상) → `Update` → `SpawnScene` → `PostUpdate` → `Last` 순입니다.
  렌더링은 메인 스케줄이 아니라 별도 `SubApp`에서 돕니다([main_schedule.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_app/src/main_schedule.rs)).
- 순서 제약에 함정이 문서화되어 있습니다.
  대상 세트가 실제로 스케줄에 등록되지 않았으면 `after/before`가 효과가 없고, 서로 다른 스케줄 사이의 순서 지정은 "will be silently ignored"입니다([schedule/config.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/schedule/config.rs)).
- 실행 조건은 "evaluated at most once (per schedule run)"이고, 여러 시스템에 나눠 붙이면(`distributive_run_if`) 평가 사이에 다른 시스템이 끼어 결과가 달라질 수 있다고 경고합니다(같은 파일).
- 모호성 검출의 기본값은 `LogLevel::Ignore`입니다([schedule.rs `ScheduleBuildSettings`](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/schedule/schedule.rs)).
- 0.20 노트는 충돌하는 무순서 시스템의 순서가 지금까지 "deterministically, but arbitrarily" 정해졌고 "making an unrelated change to the graph might suddenly put it in the wrong order"라고 설명하며, 해결책으로 검출을 강화하는 대신 **스케줄 무작위화**(`shuffle_seed`, `debug` 기능)를 넣었습니다([0.20 노트](https://bevy.org/news/bevy-0-20/)).
- 0.20의 `chain_weak`/`before_weak`/`after_weak`는 "ordering is only kept between systems whose data accesses actually conflict"입니다.
  단 "Dependencies the scheduler can't see (interior mutability on read-only accesses, global state, etc.) are **not** respected"(config.rs).

**Plana**: 고정 8단계, 단계 안 After/Before, 동률은 등록 순서, 순환은 빌드 오류.
등록 순서는 코드에 쓰인 대로라 "그래프와 무관한 변경으로 순서가 바뀌는" 문제가 구조적으로 없습니다.

**판단 [추론]**
- Bevy의 0.20 노트가 밝힌 문제(동률 해소가 임의적이라 무관한 변경에 순서가 흔들림)는 **Plana가 등록 순서 동률로 이미 피한 문제**입니다.
  Bevy조차 모호성 검출을 기본으로 끄고, 문제를 드러내는 도구로 검출 대신 무작위화를 택했다는 점은 "순서만으로 충분, 모호성 검사 없음" 결정과 맞습니다.
- `chain_weak`는 Unity 문서 2.3에서 정리한 "해결된 순서 + 충돌 간선" 병렬 DAG와 같은 발상입니다.
  Bevy가 "보이지 않는 의존은 지키지 않는다"고 명시한 것은, Plana가 나중에 병렬화할 때 **읽기/쓰기 구분 검증과 리소스 접근 기록이 선행 조건**이라는 기존 판단(Unity 문서 4장 1·2번)을 다시 확인해 줍니다.
  새 제안은 없습니다.
- Bevy의 세트 계층·실행 조건·여러 스케줄은 Plana에 들일 이유가 없습니다.
  위 "조용히 무시되는 순서 지정" 함정이 바로 이 유연성의 비용이고, Plana는 다른 단계의 이름을 After에 쓰면 "이미 만족", 뒤 단계면 빌드 오류로 처리해 같은 함정을 막고 있습니다(`SystemDescription` 주석).

### 2.3 Commands와 동기화 지점

**Bevy [문서]**
- `Commands`는 `ApplyDeferred`가 돌 때 "applied in sequence"입니다.
  `ApplyDeferred`는 기본적으로 스케줄 끝, 그리고 `Commands`를 가진 시스템에 의존하는 시스템 사이에 자동으로 들어갑니다.
  단 "Modifying a Schedule may change the order buffers are applied"([schedule/executor/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/schedule/executor/mod.rs)).
- 엔티티 명령은 실행 시점에 엔티티가 없으면 오류를 내고, 오류는 오류 처리기로 갑니다.
  기본 처리기는 panic입니다([system/commands/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/system/commands/mod.rs)). 0.20부터 시스템·명령·옵저버의 panic도 오류로 바뀌어 같은 처리기로 갑니다([0.20 노트](https://bevy.org/news/bevy-0-20/)).
- 병렬 순회용 `ParallelCommands`는 "command application order will depend on how many threads are ran, non-commutative commands may result in non-deterministic results"라고 문서에 적혀 있습니다([parallel_scope.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/system/commands/parallel_scope.rs)).
- [소스] 멀티스레드 실행기의 `apply_deferred`는 완료 순서가 아니라 **스케줄 안 시스템 인덱스 순서**(비트셋 순회)로 버퍼를 적용합니다(`multi_threaded.rs`).
- 0.19에 `commands.delayed().secs(1.0)`로 명령을 미래에 실행하는 기능이 생겼고, 취소 수단은 아직 없습니다([0.19 노트](https://bevy.org/news/bevy-0-19/)).

**판단 [추론]**
- Bevy도 시스템 단위로는 "스케줄 순서대로 적용"이라 결정적이고, 시스템 **안의** 병렬 기록(`ParallelCommands`)만 비결정적이라고 인정합니다.
  Unity 문서 2.2에서 제안한 정렬 키 `(시스템 순번, EntityId, 기록 순번)`이 정확히 이 구멍을 메우는 장치이므로, 그 제안을 유지합니다.
- 새로 더할 점 하나: 지연 명령을 늘리면 **"실행 시점에 대상이 없을 때"의 정책**이 필요합니다.
  Bevy는 오류 + 처리기(기본 panic)입니다.
  Plana는 에이전트 명령이 이미 선검증 + 트랜잭션 규약을 따르므로, 엔진 내부 지연 명령은 "대상이 없으면 건너뛰고 `Inspect()`에 개수만 기록"이 결정성과 진단 모두에 맞습니다(지금 `QueueDestroyEntity`가 죽은 엔티티를 무시하는 것과 같은 방향).
  지연 명령을 확장할 때 함께 정할 세부입니다.
- 지연 명령(`delayed`)은 게임 서비스(이벤트·타이머) 범위라 엔진 ECS에 넣지 않습니다.

### 2.4 변경 감지: 엔티티 단위 틱 + 열 요약 틱

**Bevy [문서]**
- 컴포넌트마다, 엔티티마다 `added`/`changed` 틱을 둡니다(`ComponentTicks`, [change_detection/tick.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/change_detection/tick.rs)).
  `Changed<T>`는 "simply *mutably dereferencing* a component is considered a change"이고 "Bevy does not compare components to their previous values"입니다.
  값이 같을 때 변경을 피하려면 `set_if_neq`를 씁니다.
- `Changed<T>`는 아키타입 필터가 아니라서 "if query matches million entities, `Changed<T>` filter will iterate over all of them even if none of them were changed"([query/filter.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/query/filter.rs)).
- 0.20에서 이 비용을 줄이려 `#[component(summary_tick)]`을 추가했습니다.
  열(테이블 컬럼) 요약 틱을 함께 써서 바뀐 것이 없는 열을 통째로 건너뜁니다.
  대가는 쓰기마다 틱 두 개 갱신이고, Table 저장 컴포넌트만 가능합니다.
  GPU 메시 추출에서 132배 빨라진 사례를 들었습니다([0.20 노트](https://bevy.org/news/bevy-0-20/)).
- 틱은 `u32`이고 주기적 `check_tick` 스캔으로 넘침을 막습니다.
  `CHECK_TICK_THRESHOLD = 518,400,000`은 "1000 ticks per frame * 144 frames per second * 3600 seconds per hour"에서 나온 값입니다([change_detection/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/change_detection/mod.rs)).
- `track_location` 기능을 켜면 컴포넌트마다 마지막으로 바꾼 **소스 위치**(`changed_by()`)도 저장됩니다.
  끄면 크기 0 타입이 되어 비용이 사라집니다(`maybe_location.rs`).

**판단 [추론]**
- Unity는 블록 단위만, Bevy는 엔티티 단위 + (0.20부터) 열 요약을 씁니다.
  Bevy가 엔티티 단위로 시작해 결국 상위 요약을 덧붙였다는 점이, Unity 문서 4장 6번 "블록 단위 쓰기 버전, 나중에 검토"를 지지합니다.
  Plana에 맞는 형태는 **페이지(1024칸) 또는 촘촘한 배열 블록 단위 버전 하나**이고, 엔티티 단위 틱은 쓰기 비용과 메모리(엔티티×컴포넌트×8바이트)에 비해 Plana의 쓰임새(`SyncTransforms`, `RenderSync` 부분 갱신, 멀티플레이 복제 선별)가 요구하지 않습니다.
  기존 제안에 이 근거만 더합니다.
- `changed_by`는 Unity 문서 2.7 "누가 이 값을 바꿨나"의 더 싼 변형입니다.
  Plana는 소스 위치 대신 **시스템 이름**이 맞습니다(에이전트가 `Inspect()`의 시스템 이름으로 바로 찾아갈 수 있음).
  디버그 빌드에서 블록 버전 옆에 "마지막 쓰기 시스템 인덱스" 하나를 두면 링 버퍼 없이도 대부분의 질문에 답합니다.
  여전히 읽기/쓰기 구분 뒤의 선택 항목입니다.

### 2.5 필요 컴포넌트(Required Components)

**Bevy [문서]** ([component/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/component/mod.rs))
- `#[require(B)]`면 "when A is inserted, B will also be initialized and inserted (if it was not manually specified)".
  기본은 `Default`, 인라인 값·생성자 식도 됩니다.
  관계는 재귀적입니다.
- 같은 타입이 트리 여러 곳에서 요구되면 "direct `#[require()]` ... is selected with priority", 아니면 깊이 우선 탐색으로 처음 찾은 생성자를 씁니다.
  그래서 요구 목록을 "importance order"로 쓰라고 합니다.
- "cycles in the component require tree will result in stack overflows", 런타임 등록은 "must currently be registered before the requiring component is inserted into the world for the first time.
  Registering requirements after this will lead to a panic."
- 0.20 노트의 다음 계획에 "More powerful required components"(에셋·다른 엔티티 값·리소스 참조)와 "Mutually exclusive components"가 있습니다([0.20 노트](https://bevy.org/news/bevy-0-20/)).
- 0.19의 `SceneComponent`는 "if the `Player` component is present, the full scene will also be present at spawn time"을 보장하는 다른 해법입니다.
  씬 컴포넌트를 씬 밖에서 직접 spawn하면 오류를 기록합니다([0.19 노트](https://bevy.org/news/bevy-0-19/)).

**판단 [추론]**: "강제하지 않음" 결정을 뒷받침하는 사실이 셋입니다.
(1) Bevy도 생성자 우선순위(직접 > DFS 순서)라는 숨은 규칙이 생겼고, 이것은 Plana의 "선언 순서가 결과를 바꾸지 않는다"는 데이터 원칙과 맞지 않습니다.
(2) 등록 시점 제약(첫 삽입 전에만)은 Plana처럼 게임 모듈이 `OnRegisterComponents`로 나중에 붙는 구조에서 순서 문제를 만듭니다.
(3) Bevy 스스로 "통째로 있어야 하는 묶음"은 필요 컴포넌트가 아니라 **씬 컴포넌트(=프리팹)**로 풀었습니다.
이는 "프리팹이 누락을 대부분 막는다"는 판단과 같습니다.
컴포넌트를 쪼갤 때 경고만 두자는 기존 후속안("X는 Y 없이 아무것도 안 함")도 그대로 유효합니다.

### 2.6 생명주기 훅과 옵저버

**Bevy [문서]** ([lifecycle.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/lifecycle.rs), [observer/distributed_storage.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/observer/distributed_storage.rs))
- 이벤트는 다섯 가지입니다.
  `Add`(없던 컴포넌트가 생김), `Insert`(이미 있어도 덮어쓰면 발생), `Discard`(교체 포함 제거), `Remove`(교체 없이 제거), `Despawn`.
  "To reliably synchronize data structures ... combine Insert and Discard to fully capture any changes."
- 훅은 컴포넌트당 이벤트마다 하나이고 "intended to be used for structural side effects ... not intended for general-purpose logic"입니다.
  옵저버는 런타임에 여러 개 붙일 수 있습니다.
- 순서: "when adding components, hooks are evaluated first, then observers; when removing components, observers are evaluated first, then hooks".
  같은 이벤트를 보는 옵저버끼리는 "Their ordering is considered to be arbitrary"이고 순서 지정 수단이 없습니다(이슈 #14890).
- 옵저버가 보낸 명령은 바로 적용되지 않고, 대기 중인 옵저버가 모두 돈 뒤 한꺼번에 적용됩니다(이슈 #19569). 0.19에 옵저버에도 `run_if`가 생겼습니다.
- 0.19에서 리소스를 싱글턴 엔티티의 컴포넌트로 저장하도록 바꿔, 리소스에도 훅·옵저버·관계를 쓸 수 있게 했습니다([0.19 노트](https://bevy.org/news/bevy-0-19/)).

**Plana**: `ComponentPool<T>`마다 `OnConstruct`/`OnRemove` 훅 하나씩(현재 엔진 `.cpp`에서 설정하는 곳 없음), 월드 단위 엔티티 생성/파괴 콜백(물리·애니메이션이 `SubscribeEntityDestroyed`로 사용).
`EmplaceOrReplace`는 이미 있으면 값만 대입하고 훅을 부르지 않습니다.
즉 Plana의 `OnConstruct`는 Bevy의 `Add`에 해당하고 `Insert`/`Discard`는 없습니다.

**판단 [추론]**
- 기존 Unreal 문서의 "관찰자 일괄화" 결론과 Plana의 등록 순서 콜백은 유지합니다.
  Bevy가 옵저버 순서를 "임의"로 남긴 것은 Plana가 따라가면 안 되는 지점입니다.
  콜백은 등록 순서(=모듈 초기화 순서)로 부르는 지금 방식이 결정성 원칙에 맞습니다.
- **에이전트 편집 명령에서 정할 세부 하나**: `component.add`가 이미 있는 컴포넌트에 오면 지금은 "교체 = 훅 없음"입니다.
  에이전트가 `component.add`/`entity_patch`로 **외부 상태를 만드는 컴포넌트**를 바꾸면, 그 외부 상태가 새 값을 반영해야 하는지가 문제가 됩니다.
  Bevy가 `Add`와 `Insert`를 나눈 이유가 이것입니다.
  물리는 이미 셰이프·설정 해시를 비교해 바디를 다시 만듭니다(`PhysicsWorld.cpp`).
  Plana는 훅을 늘리기보다, 다른 서브시스템도 같은 방식으로 교체를 감지하는지 점검하고 못 하는 곳만 "교체 시 재생성"을 두는 편이 단순합니다.
  이 점검은 에이전트 편집 명령 작업에 포함하면 됩니다.
- 리소스를 컴포넌트로 통합한 Bevy 0.19의 동기는 "도구·네트워크 코드가 엔티티+컴포넌트만 다루면 되게"입니다.
  Plana에서 같은 효과는 Unity 문서 4장 2번(리소스 접근을 `WorldAccessRecorder`에 기록)으로 대부분 얻습니다.
  저장 구조까지 바꿀 이유는 없습니다.

### 2.7 관계(Relationships)와 계층

**Bevy [문서]** ([relationship/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/relationship/mod.rs), [hierarchy.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/hierarchy.rs))
- 관계는 한 방향 컴포넌트(`Relationship`, 예: `ChildOf(Entity)`)가 "source of truth"이고, 대상 엔티티의 `RelationshipTarget`(예: `Children(Vec<Entity>)`)은 훅이 즉시 유지하는 역방향 목록입니다.
  대상 목록은 직접 고치지 못하게 필드를 비공개로 강제합니다.
- 일대다 또는 일대일만 됩니다(source는 대상 하나).
  `linked_spawn`이면 대상이 despawn될 때 source도 despawn됩니다.
  `Children`은 `linked_spawn`이라 "When a parent is despawned, all children (and their descendants) will also be despawned".
  자기 참조는 기본 금지(0.19에 `allow_self_referential` 추가).
- `Children`은 정렬 API(`sort_by` 등)가 있어 자식 순서를 명시적으로 관리합니다.
- 계층 쿼리를 숨기는 "비활성화"는 기본 쿼리 필터로 구현합니다.
  `Disabled`(또는 사용자 정의 `Prefab` 같은 비활성 컴포넌트)가 있으면 그것을 언급하지 않는 쿼리에서 빠지고, 이 필터는 모든 쿼리에 "a small performance cost"를 더합니다([entity_disabling.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/entity_disabling.rs)).
- 트랜스폼 전파는 "dirty bit"를 **조상 방향으로** 올려, 바뀐 것이 없는 하위 트리 전체를 건너뜁니다(`mark_dirty_trees`, `StaticTransformOptimizations`, 기본 켬).
  문서는 "If your scene is very dynamic, the cost of tracking these trees can exceed the performance benefits"라고 적습니다([bevy_transform/systems.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_transform/src/systems.rs)).

**Plana**: `TransformComponent::ParentUuid`(+ `LocalOffset`/`LocalRotation`)가 원본입니다.
역방향 자식 목록은 없고, `SyncTransforms`는 매 호출 살아있는 엔티티를 돌며 부모를 `FindEntityByUuid`로 찾아 깊이 8까지 재귀로 풉니다.
`DestroyEntity`는 자식에 전파되지 않아, 부모가 사라진 자식은 `ParentUuid`가 남은 채 마지막 위치에 머뭅니다.
관계를 Uuid로 저장하므로 저장·재로드·스냅샷에서 엔티티 매핑(Bevy의 `#[entities]`/`EntityMapper`)이 필요 없습니다.

**판단 [추론]**
- **원본은 자식 쪽 한 방향**이라는 점에서 Plana와 Bevy는 같은 선택입니다.
  저장되는 것은 `ParentUuid`(Bevy `ChildOf`)뿐이고 역방향 목록은 파생 데이터라는 원칙을 `SyncTransforms` 증분화 때도 지키면 됩니다.
  ROADMAP의 `SyncTransforms` 증분화 항목("부모가 있는 엔티티 목록과 dirty 플래그를 `World` 내부 캐시로", "씬·프리팹 형식은 바뀌지 않음")이 정확히 이 형태입니다.
- Bevy에서 가져올 세부는 두 가지입니다.
  1. **dirty를 조상 방향으로 올리는 방식**: dirty 플래그를 "엔티티별"로만 두면 여전히 부모가 있는 엔티티를 모두 확인합니다.
     Bevy처럼 바뀐 엔티티에서 루트까지 "하위 트리 변경" 비트를 올리고 루트에서 내려가며 비트가 없는 하위 트리를 통째로 건너뛰면, 정적 무대·도시 소품이 대부분인 오픈월드 장면에서 비용이 바뀐 트리에 비례합니다.
     Bevy가 동적 장면에선 손해일 수 있다고 적은 만큼, ECS 규모 벤치마크(25% 계층)에 "정적 99% / 동적 50%" 두 경우를 넣어 판단하면 됩니다.
     `SyncTransforms` 증분화의 구현 세부로, ROADMAP 변경 없이 그때 반영할 수 있습니다.
  2. **부모 파괴 시 자식 처리 규칙**: 지금은 암묵적으로 "자식은 고아로 남아 멈춤"입니다.
     프리팹이 계층형 묶음을 스폰하고 `entity_despawn`가 생기면 이 규칙이 겉으로 드러납니다.
     Unity 문서 2.6의 "인스턴스 단위 파괴"는 프리팹 그룹만 다룹니다.
     그와 별개로 **일반 계층에서 부모를 지우면 자식을 함께 지울지(Bevy 기본) 루트로 승격할지**를 `entity_despawn` 설계 때 정해야 합니다.
     결정성 측면에서는 둘 다 괜찮고, 에이전트에게 예측 가능한 쪽은 Bevy처럼 "하위 트리 전체 삭제 + 응답에 삭제된 엔티티 목록 반환"입니다.
- 기본 쿼리 필터(비활성 엔티티)는 따라가지 않습니다.
  Unity 문서의 "템플릿은 월드 밖" 결론과 같은 이유이고, Bevy 문서 스스로 모든 쿼리에 비용이 붙는다고 적습니다.
- 일반 관계(1급 관계, 다대다)는 필요가 보이지 않습니다.
  Plana는 `EntityRef`(Uuid 링크 + 캐시)로 임의 참조를 표현하고, 역방향 조회가 필요한 사례가 아직 없습니다.
  Transform의 부모 정보를 별도 컴포넌트로 분리하자는 제안(사용자 결정 대기)과 겹치는 부분은 여기서 다시 제안하지 않습니다.

### 2.8 씬: BSN과 `DynamicWorld` (기존 문서의 미확인 항목)

**Bevy [문서]** ([0.19 노트](https://bevy.org/news/bevy-0-19/), [0.20 노트](https://bevy.org/news/bevy-0-20/), [bevy_scene/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_scene/src/lib.rs), [bevy_world_serialization/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_world_serialization/src/lib.rs))
- 0.19부터 "씬"은 두 갈래입니다.
  **BSN**(`bevy_scene`, `bsn!` 매크로)은 저작용 합성 씬이고, 예전 리플렉션 기반 씬은 **`DynamicWorld`**(`bevy_world_serialization`, "previously called scenes")로 이름이 바뀌어 월드 일부 저장/복원을 맡습니다.
- BSN 식은 "a 'patch'; it does not write a 'full' instance of every type it defines".
  언급하지 않은 필드는 앞 패치나 기본값을 유지하고 "multiple patches merge rather than overwrite".
  다른 씬을 포함한 뒤 필드 하나만 덮어쓰는 것이 기본 사용법입니다.
- 컴포넌트는 `Default + Clone`이면 바로 쓰고, 에셋 핸들·엔티티 참조처럼 생성 시점 문맥이 필요한 필드는 `FromTemplate`로 "superpowered ECS-aware constructor"를 만듭니다.
  에셋은 경로 문자열로 적으면 템플릿이 핸들로 바꿉니다.
- 엔티티 참조 `#Name`은 `Name` 컴포넌트를 붙이고 같은 `bsn!` 범위 안에서 다른 엔티티가 그 엔티티를 가리키게 합니다.
- 씬 캐시(`:` 구문)는 포함된 씬을 한 번 해석해 저장해 두고, 다음 스폰부터 그 위에 패치만 "copy-on-write" 방식으로 얹습니다.
  첫 항목일 때만 되고, 지금은 씬 에셋에만 구현되어 있습니다.
- `queue_spawn_scene`은 의존 에셋이 로드될 때까지 기다렸다가 `SpawnScene` 스케줄(`Update`와 `PostUpdate` 사이)에서 스폰합니다. 0.20의 `Ready` 이벤트는 엔티티와 그 자손 스폰이 모두 끝난 뒤 아래에서 위로 발생합니다("`Add` ... runs top down (meaning children are not available)").
- `.bsn` 파일 로더는 0.20에도 없습니다. 0.20 노트의 다음 계획 첫 줄이 ".bsn asset format ... designed for tool-driven (read: editor) authoring"이고, "Assets as Entities", "Remote inspector"가 뒤따릅니다.

**Plana 프리팹 계획과 대조 [추론]**
- **같은 모델**: BSN의 "패치 합성"은 프리팹 계획의 "인스턴스별 컴포넌트 오버라이드, 엔티티 UUID + 필드 경로 단위"와 같은 모델입니다.
  Bevy가 수년 걸려 같은 결론("Granular overrides: overriding individual fields")에 도달했다는 점이 프리팹 설계 방향을 지지합니다.
- **Plana가 앞선 점**: BSN은 아직 코드 중심이고, 저장(편집 결과를 파일에 되쓰기)과 엔티티별 안정 ID가 없습니다.
  `#Name`은 한 `bsn!` 범위 안의 이름일 뿐이라, 편집기가 "이 인스턴스의 이 자식의 이 필드"를 저장하려면 별도 식별 체계가 필요해집니다.
  Plana는 엔티티 `Uuid`, 필드 단위 Patch-Back, 변경 세트를 이미 갖췄거나 프리팹에 계획했습니다.
  Unity 문서 2.6의 `인스턴스 Uuid = Hash(루트 Uuid, 로컬 Uuid)` 제안이 이 차이를 지키는 핵심입니다.
- **프리팹에 더할 세부 두 가지**(ROADMAP에 세부가 없는 항목)
  1. **해석 결과 캐시**: Unity 문서는 "템플릿은 에셋 캐시의 JSON"까지만 정했습니다.
     Bevy처럼 프리팹 JSON을 한 번 **해석(중첩 평탄화 + 기본값 채움 + 에셋 키 해석)한 결과를 캐시**하고, 인스턴스 스폰 때는 오버라이드 패치만 얹으면, 오픈월드 스트리밍 완료 조건 "프리팹 대량 스폰 2만 엔티티를 히치 없이"에 직접 도움이 됩니다.
     캐시는 프리팹 원본이 바뀌면(핫리로드) 버리면 됩니다.
  2. **인스턴스 준비 완료 시점**: Bevy가 `Ready`를 따로 만든 이유는 `Add` 훅이 위에서 아래로 돌아 자식이 아직 없기 때문입니다.
     Plana 프리팹 스폰도 게임 모듈이 "인스턴스 전체가 생긴 뒤" 한 번 반응할 지점이 필요합니다(씬에는 플레이어 참가 시스템 `GameSystemRegistrar::AddOnPlayerJoined`가 있음).
     스폰을 한 함수 안에서 동기로 끝내고 마지막에 인스턴스 루트 단위 콜백 하나를 **엔티티 생성 순서대로** 부르면, 결정성을 해치지 않고 같은 효과를 얻습니다.
- 씬 의존 에셋을 기다렸다 스폰하는 `queue_spawn_scene`은 따라가지 않습니다.
  Plana는 결정적 시뮬레이션을 위해 엔티티 생성 시점이 에셋 로드 타이밍에 흔들리면 안 됩니다.
  엔티티는 즉시 만들고 렌더·애니메이션이 에셋 준비 상태를 보는 지금 방식이 맞습니다.

### 2.9 에셋

**Bevy [문서]** ([bevy_asset/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_asset/src/lib.rs), [processor/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_asset/src/processor/mod.rs), [id.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_asset/src/id.rs))
- `Handle`은 참조 카운트이고, 0이 되면 에셋이 제거됩니다.
  문서는 약한 핸들을 너무 쓰면 "models or textures suddenly disappearing"이 생긴다고 경고합니다.
- `AssetId::Index`는 "unstable, opaque index"이고, `AssetId::Uuid`("stable-across-runs")는 명시적으로 그렇게 등록한 에셋만 씁니다.
  파일 에셋의 안정 식별자는 경로(+ 라벨)입니다. 0.19에서야 핸들을 경로로 직렬화/역직렬화하는 처리기가 생겼습니다.
- Asset Processor는 "Deterministic"을 핵심 가치로 들고, 소스·`.meta`·의존 에셋의 해시로 재처리 여부를 정하며, "write-ahead logging"으로 중단된 처리를 다음 실행에 다시 합니다.

**판단 [추론]**: Plana `AssetLease`는 Bevy `Handle`과 같은 RAII 참조 카운트이고, 씬은 쿠킹 키로 에셋을 참조하므로 Bevy가 0.19에 푼 "핸들 직렬화" 문제가 처음부터 없습니다.
쿠킹 해시는 기존 문서 제안과 같습니다.
Bevy 처리기의 **중단 복구(write-ahead 로그)**는 Plana Cooker가 원자적 저장을 이미 쓰므로, 매니페스트를 마지막에 원자적으로 쓰는 한 따로 필요 없습니다.
새 제안은 없습니다.

### 2.10 렌더링 구조

**Bevy [문서]**
- 렌더링은 별도 `SubApp`(Render World)에서 돌고, 매 프레임 먼저 엔티티를 동기화(`SyncToSubWorld`가 있는 엔티티를 서브 월드에 1:1로 만들고 `MainEntity`/`SubEntity`로 연결)한 뒤 `ExtractSchedule`에서 데이터를 복사합니다. 0.20에서 이 기능이 `bevy_extract` 크레이트로 분리되었습니다([bevy_extract/sync_world.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_extract/src/sync_world.rs)).
- 0.19에서 노드 기반 `RenderGraph`를 ECS 스케줄로 대체했습니다.
  "Render passes are now regular systems that run in schedules such as `Core3d`, `Core2d`."
  렌더 앱 스케줄은 `ExtractCommands` → `PrepareAssets` → `PrepareMeshes` → `CreateViews` → `Specialize` → `PrepareViews` → `Queue` → `PhaseSort` → `Prepare` → `Render` → `Cleanup` 세트로 나뉘고, 0.20에서는 이 세트들을 `chain_weak`로 묶어 병렬성을 늘렸습니다([0.19 노트](https://bevy.org/news/bevy-0-19/), [bevy_render/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_render/src/lib.rs), [renderer/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_render/src/renderer/mod.rs)).
- 0.19 대형 장면 최적화 목록에 "Sparse mesh uniform buffer uploads"(바뀐 메시 유니폼만 업로드), "Reduced previous transform copies"(변경된 경우에만), "Use change lists instead of ticks"(필요한 엔티티만 처리)가 있습니다. 55,000 엔티티 `bevy_city` 예제가 정적 19.3→11.8ms가 되었습니다.
- 0.19 "Render Recovery": 장치 손실·메모리 부족을 타입 있는 오류로 올리고 재초기화/렌더 중지/무시를 고를 수 있습니다.

**판단 [추론]**
- Bevy가 렌더 그래프를 버릴 수 있었던 것은 wgpu가 리소스 배리어를 대신 처리하기 때문입니다.
  Plana의 RenderGraph v2는 가상 리소스 의존으로 **Vulkan Sync2 배리어를 자동 생성**하고 패스를 제거하는 것이 핵심 역할이라, 같은 결정을 따라갈 수 없고 따라갈 이유도 없습니다.
  단일 Vulkan 백엔드 결정과 일관됩니다.
- Bevy의 엔티티 1:1 동기화(서브 월드에 엔티티를 미러링)보다 Plana의 `RenderScene` 스냅샷(평평한 배열)이 단순하고 결정성 검증(골든 이미지)에 유리합니다.
  유지합니다.
- Bevy 0.19 최적화 세 가지는 공통적으로 **"바뀐 것만 GPU로 보낸다"**이고, 그 입력이 변경 감지입니다.
  Plana에서는 도시 규모에서 `RenderSync`가 매 프레임 전체 스냅샷을 만드는 비용이 커질 때 필요하며, 2.4의 블록 단위 쓰기 버전이 그 입력이 됩니다.
  오픈월드 작업에서 렌더 프로파일링 결과를 보고 판단할 항목이고 지금 제안하지 않습니다.
- 장치 손실 복구는 배포 패키징 품질 항목입니다.
  현재 ROADMAP에 없으며, 배포 빌드에서 최소한 "장치 손실 시 정상 종료 + 로그"를 배포 체크 항목으로 둘지 사용자 판단이 필요합니다(4장 표 7번).

### 2.11 플러그인과 앱 구조

**Bevy [문서]** ([bevy_app/plugin.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_app/src/plugin.rs))
- 플러그인은 `fn(&mut App)`이면 됩니다.
  수명주기는 `build`(추가 즉시) → 모든 플러그인 `ready()`가 참이 될 때까지 대기 → `finish` → `cleanup`입니다.
  같은 이름 플러그인은 기본적으로 한 번만 추가됩니다.
- 엔진 전체가 플러그인 묶음(`DefaultPlugins`)이고 각 기능은 Cargo 기능 플래그로 뺄 수 있습니다(0.18 "Cargo Feature Collections").

**판단 [추론]**: Plana는 엔진 모듈을 CMake 정적 DAG(`VerifyModuleDag.cmake`)로 묶고, 게임 쪽 확장만 `IGameModule`로 받습니다.
Bevy식 "엔진도 전부 플러그인"은 모듈 순서·중복을 런타임에 풀어야 하는데, Plana는 그 문제를 빌드 시점 DAG로 미리 막았습니다.
Bevy의 `ready/finish` 2단계는 렌더러 비동기 초기화 때문인데, Plana `Runtime`은 초기화 순서가 코드에 고정되어 있어 필요 없습니다.
바꿀 것은 없습니다.

### 2.12 원격 제어 프로토콜(BRP) vs Plana 에이전트 명령

**Bevy [문서]** ([bevy_remote/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_remote/src/lib.rs))
- JSON-RPC 2.0 위에 `world.get_components`, `world.query`, `world.spawn_entity`, `world.despawn_entity`, `world.insert_components`, `world.remove_components`, `world.mutate_components`, `world.reparent_entities`, `world.*_resources`, `world.trigger_event`, `registry.schema`, `rpc.discover`, `schedule.list`, `schedule.graph`를 제공합니다.
  컴포넌트 이름은 완전한 Rust 타입 경로입니다.
- `+watch` 변형(`world.get_components+watch` 등)은 "components added or changed in the last tick"과 "removed"를 계속 돌려줍니다.
  변경 감지 위에 만든 스트리밍입니다.

**판단 [추론]**
- Plana는 이미 같은 범위를 갖췄거나 계획했습니다: `world_query`(+ `include_schemas`), `entity_spawn/patch`, `entity_despawn`·`component.add/remove`, `subsystem_inspect`의 시스템 일정(`Runtime::Inspect()["systems"]`).
  Plana는 짧은 리플렉션 이름("Transform")과 Uuid를 쓰므로 에이전트 입장에서 Bevy의 타입 경로 + 런타임 엔티티 ID보다 다루기 쉽습니다.
- `+watch`는 Plana에 필요 없습니다.
  Plana 에이전트는 `sim_step`으로 시간을 직접 진행하고 같은 응답의 `observe`로 결과를 받으므로, 실시간으로 흐르는 월드를 구독할 이유가 없습니다.
  결정적 재현이라는 점에서도 `sim_step observe`가 낫습니다.
- `world.reparent_entities` 같은 계층 전용 명령도 따로 둘 필요가 없습니다.
  Plana에서 부모는 `Transform.ParentUuid` 필드라 `entity_patch` 하나로 됩니다.
  단 2.7의 "부모 파괴 시 자식 규칙"은 `entity_despawn` 응답에 반영해야 합니다.

---

## 3. 따라가지 않을 것

| Bevy 기능 | 이유 |
| --- | --- |
| Table/아키타입 저장, SparseSet 혼합 | SparseSet도 아키타입을 늘리고 빈 아키타입이 남음(2.1). ECS 규모 대응의 쿼리 개선이 먼저(기존 결론) |
| 시스템 세트 계층, 여러 스케줄, 실행 조건 | 순서 지정이 조용히 무시되는 함정이 문서화됨(2.2). 고정 8단계로 충분 |
| 모호성 검출, 스케줄 무작위화 | 사용자 결정(모호성 검사 없음). 등록 순서 동률이라 Bevy가 무작위화로 잡으려는 문제가 구조적으로 없음 |
| 엔티티 단위 변경 틱 | 쓰기·메모리 비용 대비 Plana 쓰임새가 요구하지 않음. 블록 단위가 맞음(2.4) |
| 필요 컴포넌트 | 사용자 결정. 생성자 우선순위·등록 시점 제약이 생김. Bevy도 묶음 보장은 씬 컴포넌트로 풂(2.5) |
| 순서 없는 옵저버 | 결정성 원칙과 충돌. 등록 순서 콜백 유지(2.6) |
| 기본 쿼리 필터(`Disabled`) | 모든 쿼리에 비용. 템플릿은 월드 밖(기존 결론) |
| 의존 에셋 대기 후 스폰(`queue_spawn_scene`) | 엔티티 생성 시점이 로드 타이밍에 흔들림(2.8) |
| 렌더 그래프 → 스케줄 | wgpu가 배리어를 맡기에 가능했던 결정. Plana RenderGraph는 배리어 생성이 핵심(2.10) |
| 엔진 전체 플러그인화 | 빌드 시점 모듈 DAG가 같은 문제를 더 일찍 막음(2.11) |
| BRP `+watch` | `sim_step observe`가 결정적이고 충분(2.12) |

---

## 4. Plana에 주는 제안과 ROADMAP 대조

ROADMAP과 대조했습니다.
사용자 결정으로 3·4번을 ROADMAP 프리팹 세부로, 2·5번을 편집 명령 세부로 반영했고, 1·6·7번은 반영하지 않았습니다.
"이미 계획됨"이나 "기존 제안"은 새로 제안하지 않고 근거만 더했습니다.

| # | 항목 | ROADMAP 상태 | 제안 시점 |
| --- | --- | --- | --- |
| 1 | `SyncTransforms` 증분화에서 dirty를 **조상 방향으로 올려** 바뀌지 않은 하위 트리를 통째로 건너뜀. 벤치마크에 정적/동적 두 경우 | `SyncTransforms` 증분화(부모 목록 + dirty)에 포함되는 구현 세부. 형식 변경 없음 | ECS 규모 벤치마크에 경우 추가, 구현은 증분화 때 |
| 2 | 일반 계층에서 **부모 파괴 시 자식 규칙** 확정(권장: 하위 트리 삭제 + 삭제 목록 반환). 지금은 자식이 고아로 남아 멈춤 | 없음(프리팹 인스턴스 단위 파괴는 Unity 문서 제안 5번) | `entity_despawn` 설계 때 |
| 3 | 프리팹 **해석 결과 캐시**(평탄화·기본값·에셋 키 해석 1회, 스폰 때는 오버라이드 패치만) | 프리팹은 계획됨, 대량 스폰 무히치는 스트리밍 완료 조건. 캐시 세부는 없음 | 프리팹 구현 때(스트리밍 목표를 위해) |
| 4 | 프리팹 **인스턴스 준비 완료 콜백**: 동기 스폰 끝에 루트 단위로 한 번, 생성 순서대로 | 없음 | 프리팹 구현 때 |
| 5 | `component.add`가 기존 컴포넌트를 **교체할 때의 반영 규칙**: 외부 상태가 교체를 감지하는지 서브시스템별 점검(물리는 해시 비교로 이미 감지)과 "교체 시 재생성" 규칙 | 없음(`EmplaceOrReplace`는 교체 시 훅 없음) | 에이전트 편집 명령 확장 때 |
| 6 | 지연 명령 확장 시 "대상 없음" 정책: 건너뛰고 `Inspect()`에 개수 기록 | 지연 명령 확장 자체가 Unity 문서 제안 4번(없음) | 그 제안과 함께 |
| 7 | 배포 빌드의 GPU 장치 손실 처리(최소: 정상 종료 + 로그) | 없음 | 배포 패키징 때 검토. 사용자 판단 필요 |

**근거만 더한 기존 항목**
- 모호성 검사 없음(결정 유지): Bevy 기본값도 `Ignore`이고, Bevy의 0.20 무작위화가 겨냥한 "임의 동률"을 Plana는 등록 순서로 이미 피함(2.2).
- 병렬 실행 선행 조건(Unity 문서 1·2번): Bevy `chain_weak`도 "보이지 않는 의존은 지키지 않음"(2.2).
- 블록 단위 쓰기 버전(Unity 문서 6번): Bevy가 엔티티 단위에서 시작해 0.20에 열 요약을 덧붙임(2.4).
  디버그용 "마지막 쓰기 시스템"은 Unity 문서 8번의 싼 변형.
- 필요 컴포넌트 강제 안 함(결정 유지): 2.5.
- 프리팹 필드 단위 오버라이드: BSN 패치 합성과 같은 모델(2.8).

---

## 5. 미확인 목록

- 쿼리 순회 순서가 테이블/아키타입 순서이고 구조 변경으로 바뀐다는 점: 순서를 보장하지 않는다는 문장을 이번에 찾지 못했고 구현에서 추론했습니다.
- 멀티스레드 실행기가 `apply_deferred`를 시스템 인덱스 순서로 적용한다는 것은 0.20.1 구현에서 읽은 것이며 문서화된 계약이 아닙니다.
- 단일 스레드 실행기와 멀티스레드 실행기에서 무순서 충돌 시스템의 실제 순서가 같은지: 0.20 노트가 "multi-threaded executor can also produce orderings that are not possible in single-threaded execution"이라고만 적습니다.
- BSN이 포함된 씬의 **자식 엔티티 필드**를 바깥에서 덮어쓰는 문법이 있는지: 루트 엔티티 패치와 `#Name` 참조만 확인했습니다.
- `Ready` 이벤트가 같은 부모 안 형제끼리 어떤 순서로 발생하는지: 노트에 없습니다.
- 0.20 노트의 다음 계획(.bsn 형식, 에셋을 엔티티로, 원격 인스펙터, 강화된 필요 컴포넌트, 상호 배타 컴포넌트)은 계획일 뿐이며 일정·세부는 확인하지 않았습니다.
- `bevy_reflect` 내부(타입 레지스트리, `ReflectComponent`)와 0.19 "App Settings"는 이번에 읽지 않았습니다.
  Plana 리플렉션과의 비교는 다음 기회로 남깁니다.

---

## 참고 자료

**Bevy 소스(태그 `v0.20.1`, 문서 주석 포함)**
- ECS 저장: [component/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/component/mod.rs), [storage/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/storage/mod.rs), [archetype.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/archetype.rs), [query/state.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/query/state.rs)
- 스케줄: [schedule/schedule.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/schedule/schedule.rs), [schedule/config.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/schedule/config.rs), [schedule/executor/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/schedule/executor/mod.rs), [executor/multi_threaded.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/schedule/executor/multi_threaded.rs), [bevy_app/main_schedule.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_app/src/main_schedule.rs)
- 명령: [system/commands/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/system/commands/mod.rs), [parallel_scope.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/system/commands/parallel_scope.rs)
- 변경 감지: [change_detection/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/change_detection/mod.rs), [change_detection/tick.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/change_detection/tick.rs), [query/filter.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/query/filter.rs)
- 생명주기·옵저버: [lifecycle.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/lifecycle.rs), [observer/distributed_storage.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/observer/distributed_storage.rs)
- 관계·계층·비활성화: [relationship/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/relationship/mod.rs), [hierarchy.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/hierarchy.rs), [entity_disabling.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_ecs/src/entity_disabling.rs), [bevy_transform/systems.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_transform/src/systems.rs)
- 씬: [bevy_scene/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_scene/src/lib.rs), [bevy_world_serialization/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_world_serialization/src/lib.rs)
- 에셋: [bevy_asset/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_asset/src/lib.rs), [processor/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_asset/src/processor/mod.rs), [id.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_asset/src/id.rs), [meta.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_asset/src/meta.rs)
- 렌더: [bevy_render/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_render/src/lib.rs), [renderer/mod.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_render/src/renderer/mod.rs), [pipelined_rendering.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_render/src/pipelined_rendering.rs), [bevy_extract/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_extract/src/lib.rs), [bevy_extract/sync_world.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_extract/src/sync_world.rs)
- 앱·원격: [bevy_app/plugin.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_app/src/plugin.rs), [bevy_remote/lib.rs](https://github.com/bevyengine/bevy/blob/v0.20.1/crates/bevy_remote/src/lib.rs)

**Bevy 공식 릴리스 노트**
- [Bevy 0.18](https://bevy.org/news/bevy-0-18/)
- [Bevy 0.19](https://bevy.org/news/bevy-0-19/): Next Generation Scenes(BSN), Render Graph as Systems, Resources as Components, Contiguous Query Access, Delayed Commands, Serializing Asset Handles, Render Recovery, Render Big Scenes Faster
- [Bevy 0.20](https://bevy.org/news/bevy-0-20/): Weak System Ordering, Per-Column Change Ticks, Schedule Randomization, Catching Panics, Faster Bulk Despawning, `Ready` Event, What's Next
